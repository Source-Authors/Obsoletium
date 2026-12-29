// Copyright Valve Corporation, All rights reserved.
//
// CShaderAPIDx11: matrices, lighting, fog, shader constants, command
// buffers and deformations.  Most of this file is shaderapidx8.cpp code which
// doesn't touch the device: keep it close to the D3D9 version to ease
// merging fixes between them.

#include "shader_api_dx11.h"

#include <DirectXMath/MatrixStack/DirectXMatrixStack.h>

#include "shader_device_dx11.h"
#include "shader_manager_dx11.h"
#include "shader_shadow_dx11.h"

#include "IHardwareConfigInternal.h"
#include "imaterialinternal.h"
#include "materialsystem/imaterialsystem.h"
#include "materialsystem/imorph.h"
#include "materialsystem/materialsystem_config.h"
#include "materialsystem/itexture.h"
#include "shaderapi/commandbuffer.h"
#include "shaderapi/ishaderutil.h"
#include "tier0/vprof.h"
#include "tier1/convar.h"
#include "tier1/strtools.h"

#include <algorithm>
#include <atomic>

#include "commandbufferreader.h"

#include "../stdshaders/common_hlsl_cpp_consts.h"  // hack hack hack!

// NOTE: This has to be the last file included!
#include "tier0/memdbgon.h"

using namespace DirectX;

namespace s1::shaderapidx11 {

// dimhotepus: D3D11 has no fixed function fog, so the pixel shader fogs every fog mode
// (ShouldUsePixelFogForMode). The ConVar stays for configs that set it, and says so.
static void OnPixelFogChanged( IConVar *pConVar, const char *, float )
{
  const ConVarRef var( pConVar );
  if ( !var.GetBool() )
  {
    Warning( "r_pixelfog 0 has no effect with DirectX 11: it has no hardware fog, so fog stays per pixel.\n" );
  }
}

static ConVar r_pixelfog( "r_pixelfog", "1", FCVAR_NONE,
  "Prefer pixel fog to hardware fog (DirectX 9). DirectX 11 always uses pixel fog.",
  OnPixelFogChanged );

#define MAX_LIGHTS 4

//-----------------------------------------------------------------------------
// Shader constants.  Stored in D3D9 register files, uploaded to constant
// buffers before draws (see CShaderAPIDx11::CommitConstants).
//-----------------------------------------------------------------------------
static int AdjustUpdateRange(float const *pVec, void const *pOut, int numVecs,
                             int *pSkip) {
  int skip = 0;
  const uint32 *pSrc = (const uint32 *)pVec;
  const uint32 *pDst = (const uint32 *)pOut;
  while (numVecs && !((pSrc[0] ^ pDst[0]) | (pSrc[1] ^ pDst[1]) |
                      (pSrc[2] ^ pDst[2]) | (pSrc[3] ^ pDst[3]))) {
    pSrc += 4;
    pDst += 4;
    numVecs--;
    skip++;
  }
  *pSkip = skip;
  if (!numVecs) return 0;

  const uint32 *pSrcLast = pSrc + numVecs * 4 - 4;
  const uint32 *pDstLast = pDst + numVecs * 4 - 4;
  while (numVecs > 1 &&
         !((pSrcLast[0] ^ pDstLast[0]) | (pSrcLast[1] ^ pDstLast[1]) |
           (pSrcLast[2] ^ pDstLast[2]) | (pSrcLast[3] ^ pDstLast[3]))) {
    pSrcLast -= 4;
    pDstLast -= 4;
    numVecs--;
  }

  return numVecs;
}

void CShaderAPIDx11::SetVertexShaderConstant(int var, float const *pVec,
                                             int numVecs, bool bForce) {
  Assert(pVec);
  if (var < 0 || numVecs <= 0) return;

  // Constants past the SM3 register file (hardware morph flex weights at
  // c1024+) are not supported.
  if (var + numVecs > static_cast<int>(kVSFloatRegisters)) {
    AssertMsg(false, "Vertex shader constant c%d..c%d out of range.", var,
              var + numVecs - 1);
    if (var >= static_cast<int>(kVSFloatRegisters)) return;
    numVecs = kVSFloatRegisters - var;
  }

  if (!bForce) {
    int skip = 0;
    numVecs = AdjustUpdateRange(
        pVec, &m_DynamicState.m_pVectorVertexShaderConstant[var], numVecs,
        &skip);
    if (!numVecs) return;
    var += skip;
    pVec += skip * 4;
  }

  memcpy(&m_DynamicState.m_pVectorVertexShaderConstant[var], pVec,
         numVecs * 4 * sizeof(float));
  MarkConstantsDirty(kConstantBlockVSFloat, var, numVecs);
}

void CShaderAPIDx11::SetPixelShaderConstant(int var, float const *pVec,
                                            int numVecs, bool bForce) {
  Assert(pVec);
  if (var < 0 || numVecs <= 0) return;

  if (var + numVecs > static_cast<int>(kPSFloatRegisters)) {
    AssertMsg(false, "Pixel shader constant c%d..c%d out of range.", var,
              var + numVecs - 1);
    if (var >= static_cast<int>(kPSFloatRegisters)) return;
    numVecs = kPSFloatRegisters - var;
  }

  if (!bForce) {
    int skip = 0;
    numVecs = AdjustUpdateRange(
        pVec, &m_DynamicState.m_pVectorPixelShaderConstant[var], numVecs,
        &skip);
    if (!numVecs) return;
    var += skip;
    pVec += skip * 4;
  }

  memcpy(&m_DynamicState.m_pVectorPixelShaderConstant[var], pVec,
         numVecs * 4 * sizeof(float));
  MarkConstantsDirty(kConstantBlockPSFloat, var, numVecs);
}

void CShaderAPIDx11::SetBooleanVertexShaderConstant(int var, BOOL const *pVec,
                                                    int numBools, bool bForce) {
  Assert(pVec);
  Assert(var >= 0 && var + numBools <= kMaxBoolIntConstants);
  if (var < 0 || var + numBools > kMaxBoolIntConstants) return;

  if (!bForce &&
      memcmp(pVec, &m_DynamicState.m_pBooleanVertexShaderConstant[var],
             numBools * sizeof(BOOL)) == 0) {
    return;
  }

  memcpy(&m_DynamicState.m_pBooleanVertexShaderConstant[var], pVec,
         numBools * sizeof(BOOL));
  // Bools follow the 16 int4 registers.
  MarkConstantsDirty(kConstantBlockVSIntBool, kMaxBoolIntConstants + var,
                     numBools);
}

void CShaderAPIDx11::SetIntegerVertexShaderConstant(int var, int const *pVec,
                                                    int numIntVecs,
                                                    bool bForce) {
  Assert(pVec);
  Assert(var >= 0 && var + numIntVecs <= kMaxBoolIntConstants);
  if (var < 0 || var + numIntVecs > kMaxBoolIntConstants) return;

  if (!bForce &&
      memcmp(pVec, &m_DynamicState.m_pIntegerVertexShaderConstant[var],
             numIntVecs * sizeof(IntVector4D)) == 0) {
    return;
  }

  memcpy(&m_DynamicState.m_pIntegerVertexShaderConstant[var], pVec,
         numIntVecs * sizeof(IntVector4D));
  MarkConstantsDirty(kConstantBlockVSIntBool, var, numIntVecs);
}

// Pixel shader int / bool registers: constant buffer b1 of the pixel shader,
// same layout as the vertex shader one (D3D9_INT_BOOL_CONSTANTS).
void CShaderAPIDx11::SetBooleanPixelShaderConstant(int var, BOOL const *pVec,
                                                   int numBools, bool bForce) {
  Assert(pVec);
  Assert(var >= 0 && var + numBools <= kMaxBoolIntConstants);
  if (var < 0 || var + numBools > kMaxBoolIntConstants) return;

  if (!bForce &&
      memcmp(pVec, &m_DynamicState.m_pBooleanPixelShaderConstant[var],
             numBools * sizeof(BOOL)) == 0) {
    return;
  }

  memcpy(&m_DynamicState.m_pBooleanPixelShaderConstant[var], pVec,
         numBools * sizeof(BOOL));
  MarkConstantsDirty(kConstantBlockPSIntBool, kMaxBoolIntConstants + var,
                     numBools);
}

void CShaderAPIDx11::SetIntegerPixelShaderConstant(int var, int const *pVec,
                                                   int numIntVecs, bool bForce) {
  Assert(pVec);
  Assert(var >= 0 && var + numIntVecs <= kMaxBoolIntConstants);
  if (var < 0 || var + numIntVecs > kMaxBoolIntConstants) return;

  if (!bForce &&
      memcmp(pVec, &m_DynamicState.m_pIntegerPixelShaderConstant[var],
             numIntVecs * sizeof(IntVector4D)) == 0) {
    return;
  }

  memcpy(&m_DynamicState.m_pIntegerPixelShaderConstant[var], pVec,
         numIntVecs * sizeof(IntVector4D));
  MarkConstantsDirty(kConstantBlockPSIntBool, var, numIntVecs);
}

void CShaderAPIDx11::SetFlexWeights(int nFirstWeight, int nCount,
                                    const MorphWeight_t *pWeights) {
  LOCK_SHADERAPI();
  // Hardware morphing (flex weights at c1024+) is not supported: the SM3
  // vertex register file has 256 registers.  Matches the D3D9 early out.
  if (g_pHardwareConfig->Caps().m_NumVertexShaderConstants <
      VERTEX_SHADER_FLEX_WEIGHTS + VERTEX_SHADER_MAX_FLEX_WEIGHT_COUNT)
    return;

  (void)nFirstWeight;
  (void)nCount;
  (void)pWeights;
}

const DirectX::XMMATRIX &CShaderAPIDx11::GetTransform(int i) {
  return *m_pMatrixStack[i]->GetTop();
}

void CShaderAPIDx11::UpdateVertexShaderFogParams() {
  if (g_pHardwareConfig->Caps().m_SupportsPixelShaders) {
    float ooFogRange = 1.0f;

    float fStart = m_VertexShaderFogParams[0];
    float fEnd = m_VertexShaderFogParams[1];

    // Check for divide by zero
    if (fEnd != fStart) {
      ooFogRange = 1.0f / (fEnd - fStart);
    }

    float fogParams[4];
    fogParams[0] = ooFogRange * fEnd;
    fogParams[1] = 1.0f;
    // Max fog density
    fogParams[2] = 1.0f - clamp(m_flFogMaxDensity, 0.0f, 1.0f);

    fogParams[3] = ooFogRange;

    float vertexShaderCameraPos[4];
    vertexShaderCameraPos[0] = m_WorldSpaceCameraPositon[0];
    vertexShaderCameraPos[1] = m_WorldSpaceCameraPositon[1];
    vertexShaderCameraPos[2] = m_WorldSpaceCameraPositon[2];
    vertexShaderCameraPos[3] = m_DynamicState.m_FogZ;  // waterheight

    // cFogEndOverFogRange, cFogOne, unused, cOOFogRange
    SetVertexShaderConstant(VERTEX_SHADER_FOG_PARAMS, fogParams, 1);

    // eyepos.x eyepos.y eyepos.z cWaterZ
    SetVertexShaderConstant(VERTEX_SHADER_CAMERA_POS, vertexShaderCameraPos);
  }
}

//-----------------------------------------------------------------------------
// Polygon offset.  D3D11 depth bias is an integer in units of the minimum
// resolvable depth difference (2^-24 for D24), D3D9 one is a float fraction
// of the depth range.
//-----------------------------------------------------------------------------
void CShaderAPIDx11::ApplyZBias(const ShadowState_t &shaderState) {
  MaterialSystem_Config_t &config = ShaderUtil()->GetConfig();
  float a = (config.m_SlopeScaleDepthBias_Decal != 0.0f)
                ? 1.0f / config.m_SlopeScaleDepthBias_Decal
                : 0.0f;
  float b = (config.m_SlopeScaleDepthBias_Normal != 0.0f)
                ? 1.0f / config.m_SlopeScaleDepthBias_Normal
                : 0.0f;
  float c = (config.m_DepthBias_Decal != 0.0f)
                ? 1.0f / config.m_DepthBias_Decal
                : 0.0f;
  float d = (config.m_DepthBias_Normal != 0.0f)
                ? 1.0f / config.m_DepthBias_Normal
                : 0.0f;

  float fSlopeScaleDepthBias, fDepthBias;
  if (shaderState.m_ZBias == SHADER_POLYOFFSET_DECAL) {
    fSlopeScaleDepthBias = a;
    fDepthBias = c;
  } else if (shaderState.m_ZBias == SHADER_POLYOFFSET_SHADOW_BIAS) {
    fSlopeScaleDepthBias = m_fShadowSlopeScaleDepthBias;
    fDepthBias = m_fShadowDepthBias;
  } else  // assume SHADER_POLYOFFSET_DISABLE
  {
    fSlopeScaleDepthBias = b;
    fDepthBias = d;
  }

  m_DynamicState.m_flSlopeScaleDepthBias = fSlopeScaleDepthBias;
  m_DynamicState.m_flDepthBias = fDepthBias;
}

//-----------------------------------------------------------------------------
// Creates the matrix stack
//-----------------------------------------------------------------------------
void CShaderAPIDx11::CreateMatrixStacks()
{
	MEM_ALLOC_D3D_CREDIT();

	for (auto &s : m_pMatrixStack)
	{
		s = new DirectX::MatrixStack();
	}
}

//-----------------------------------------------------------------------------
// Frees the matrix stack
//-----------------------------------------------------------------------------
void CShaderAPIDx11::FreeMatrixStacks()
{
	for (auto &s : m_pMatrixStack)
	{
		delete s;
		s = nullptr;
	}
}

//-----------------------------------------------------------------------------
// Set the values for pixel shader constants that don't change.
//-----------------------------------------------------------------------------
void CShaderAPIDx11::SetStandardVertexShaderConstants( float fOverbright )
{
	LOCK_SHADERAPI();
	if ( g_pHardwareConfig->GetDXSupportLevel() < 80 )
		return;

	// Set a couple standard constants....
	Vector4D standardVertexShaderConstant( 0.0f, 1.0f, 2.0f, 0.5f );
	SetVertexShaderConstant( VERTEX_SHADER_MATH_CONSTANTS0, standardVertexShaderConstant.Base(), 1 );

	// [ gamma, overbright, 1/3, 1/overbright ]
	standardVertexShaderConstant.Init( 1.0f/2.2f, fOverbright, 1.0f / 3.0f, 1.0f / fOverbright );
	SetVertexShaderConstant( VERTEX_SHADER_MATH_CONSTANTS1, standardVertexShaderConstant.Base(), 1 );

	int nModelIndex = g_pHardwareConfig->Caps().m_nDXSupportLevel < 90 ? VERTEX_SHADER_MODEL - 10 : VERTEX_SHADER_MODEL;

/*
	if ( g_pHardwareConfig->Caps().m_SupportsVertexShaders_3_0 )
	{
		Vector4D factors[4];
		factors[0].Init( 1, 0, 0, 0 );
		factors[1].Init( 0, 1, 0, 0 );
		factors[2].Init( 0, 0, 1, 0 );
		factors[3].Init( 0, 0, 0, 1 );
		SetVertexShaderConstant( VERTEX_SHADER_DOT_PRODUCT_FACTORS, factors[0].Base(), 4 );
	}
*/

	if ( g_pHardwareConfig->Caps().m_SupportsVertexShaders_2_0 )
	{
		float c[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
		SetVertexShaderConstant( VERTEX_SHADER_FLEXSCALE, c, 1 );
	}
	else
	{
		// These point to the lighting and the transforms
		standardVertexShaderConstant.Init( 
			VERTEX_SHADER_LIGHTS,
			VERTEX_SHADER_LIGHTS + 5, 
			// Use COLOR instead of UBYTE4 since Geforce3 does not support it
			// vConst.w should be 3, but due to about hack, mul by 255 and add epsilon
			765.01f,
			nModelIndex );	// DX8 has different constant packing

		SetVertexShaderConstant( VERTEX_SHADER_LIGHT_INDEX, standardVertexShaderConstant.Base(), 1 );
	}
}

void CShaderAPIDx11::Color3f( float r, float g, float b )
{
	unsigned int color = D3DCOLOR_ARGB( 255, (int)(r * 255), 
		(int)(g * 255), (int)(b * 255) );
	if (color != m_DynamicState.m_ConstantColor)
	{
		m_DynamicState.m_ConstantColor = color;
		SetRenderState( D3DRS_TEXTUREFACTOR, color );
	}
}

void CShaderAPIDx11::Color4f( float r, float g, float b, float a )
{
	unsigned int color = D3DCOLOR_ARGB( (int)(a * 255), (int)(r * 255), 
		(int)(g * 255), (int)(b * 255) );
	if (color != m_DynamicState.m_ConstantColor)
	{
		m_DynamicState.m_ConstantColor = color;
		SetRenderState( D3DRS_TEXTUREFACTOR, color );
	}
}

void CShaderAPIDx11::Color3fv( float const *c )
{
	Assert( c );
	unsigned int color = D3DCOLOR_ARGB( 255, (int)(c[0] * 255), 
		(int)(c[1] * 255), (int)(c[2] * 255) );
	if (color != m_DynamicState.m_ConstantColor)
	{
		m_DynamicState.m_ConstantColor = color;
		SetRenderState( D3DRS_TEXTUREFACTOR, color );
	}
}

void CShaderAPIDx11::Color4fv( float const *c )
{
	Assert( c );
	unsigned int color = D3DCOLOR_ARGB( (int)(c[3] * 255), (int)(c[0] * 255), 
		(int)(c[1] * 255), (int)(c[2] * 255) );
	if (color != m_DynamicState.m_ConstantColor)
	{
		m_DynamicState.m_ConstantColor = color;
		SetRenderState( D3DRS_TEXTUREFACTOR, color );
	}
}

void CShaderAPIDx11::Color3ub( unsigned char r, unsigned char g, unsigned char b )
{
	unsigned int color = D3DCOLOR_ARGB( 255, r, g, b ); 
	if (color != m_DynamicState.m_ConstantColor)
	{
		m_DynamicState.m_ConstantColor = color;
		SetRenderState( D3DRS_TEXTUREFACTOR, color );
	}
}

void CShaderAPIDx11::Color3ubv( unsigned char const* pColor )
{
	Assert( pColor );
	unsigned int color = D3DCOLOR_ARGB( 255, pColor[0], pColor[1], pColor[2] ); 
	if (color != m_DynamicState.m_ConstantColor)
	{
		m_DynamicState.m_ConstantColor = color;
		SetRenderState( D3DRS_TEXTUREFACTOR, color );
	}
}

void CShaderAPIDx11::Color4ub( unsigned char r, unsigned char g, unsigned char b, unsigned char a )
{
	unsigned int color = D3DCOLOR_ARGB( a, r, g, b );
	if (color != m_DynamicState.m_ConstantColor)
	{
		m_DynamicState.m_ConstantColor = color;
		SetRenderState( D3DRS_TEXTUREFACTOR, color );
	}
}

void CShaderAPIDx11::Color4ubv( unsigned char const* pColor )
{
	Assert( pColor );
	unsigned int color = D3DCOLOR_ARGB( pColor[3], pColor[0], pColor[1], pColor[2] ); 
	if (color != m_DynamicState.m_ConstantColor)
	{
		m_DynamicState.m_ConstantColor = color;
		SetRenderState( D3DRS_TEXTUREFACTOR, color );
	}
}

//-----------------------------------------------------------------------------
// The shade mode
//-----------------------------------------------------------------------------
void CShaderAPIDx11::ShadeMode( ShaderShadeMode_t mode )
{
	LOCK_SHADERAPI();
	D3DSHADEMODE shadeMode = (mode == SHADER_FLAT) ? D3DSHADE_FLAT : D3DSHADE_GOURAUD;
	if (m_DynamicState.m_ShadeMode != shadeMode)
	{
		m_DynamicState.m_ShadeMode = shadeMode;
		SetRenderState( D3DRS_SHADEMODE, shadeMode );
	}
}

void CShaderAPIDx11::SetDepthFeatheringPixelShaderConstant( int iConstant, float fDepthBlendScale )
{
	float fConstantValues[4];

	fConstantValues[0] = m_DynamicState.m_DestAlphaDepthRange / fDepthBlendScale;
	fConstantValues[1] = fConstantValues[2] = fConstantValues[3] = 0.0f; //empty

	SetPixelShaderConstant( iConstant, fConstantValues );
}

void CShaderAPIDx11::UpdateFastClipUserClipPlane( void )
{
	float plane[4];
	switch( m_DynamicState.m_HeightClipMode )
	{
	case MATERIAL_HEIGHTCLIPMODE_DISABLE:
		EnableFastClip( false );
		break;
	case MATERIAL_HEIGHTCLIPMODE_RENDER_ABOVE_HEIGHT:
		plane[0] = 0.0f;
		plane[1] = 0.0f;
		plane[2] = 1.0f;
		plane[3] = m_DynamicState.m_HeightClipZ;
		EnableFastClip( true );
		SetFastClipPlane(plane);
		break;
	case MATERIAL_HEIGHTCLIPMODE_RENDER_BELOW_HEIGHT:
		plane[0] = 0.0f;
		plane[1] = 0.0f;
		plane[2] = -1.0f;
		plane[3] = -m_DynamicState.m_HeightClipZ;
		EnableFastClip( true );
		SetFastClipPlane(plane);
		break;
	}
}

void CShaderAPIDx11::SetHeightClipZ( float z )
{
	LOCK_SHADERAPI();
	if( z != m_DynamicState.m_HeightClipZ )
	{
		FlushBufferedPrimitives();
		m_DynamicState.m_HeightClipZ = z;
		UpdateVertexShaderFogParams();
		UpdateFastClipUserClipPlane();
		m_DynamicState.m_TransformChanged[MATERIAL_PROJECTION] |= 
			STATE_CHANGED_VERTEX_SHADER | STATE_CHANGED_FIXED_FUNCTION;
	}
}

void CShaderAPIDx11::SetHeightClipMode( MaterialHeightClipMode_t heightClipMode )
{
	LOCK_SHADERAPI();
	if( heightClipMode != m_DynamicState.m_HeightClipMode )
	{
		FlushBufferedPrimitives();
		m_DynamicState.m_HeightClipMode = heightClipMode;
		UpdateVertexShaderFogParams();
		UpdateFastClipUserClipPlane();
		m_DynamicState.m_TransformChanged[MATERIAL_PROJECTION] |= 
			STATE_CHANGED_VERTEX_SHADER | STATE_CHANGED_FIXED_FUNCTION;
	}
}

void CShaderAPIDx11::SetClipPlane( int index, const float *pPlane )
{
	LOCK_SHADERAPI();
	Assert( index < g_pHardwareConfig->MaxUserClipPlanes() && index >= 0 );

	// NOTE: The plane here is specified in *world space*
	// NOTE: This is done because they assume Ax+By+Cz+Dw = 0 (where w = 1 in real space)
	// while we use Ax+By+Cz=D
	DirectX::XMVECTOR plane{ DirectX::XMVectorSet(pPlane[0], pPlane[1], pPlane[2], -pPlane[3]) };

	if ( memcmp( &plane, &m_DynamicState.m_UserClipPlaneWorld[index], sizeof(plane) ) != 0 )
	{
		FlushBufferedPrimitives();

		m_DynamicState.m_UserClipPlaneChanged |= ( 1 << index );
		m_DynamicState.m_UserClipPlaneWorld[index] = plane;
	}
}

//-----------------------------------------------------------------------------
// Converts a DirectX::XMMATRIX to a VMatrix and back
//-----------------------------------------------------------------------------
void XM_CALLCONV CShaderAPIDx11::XMMatrixToVMatrix( DirectX::FXMMATRIX in, VMatrix& out )
{
	DirectX::XMMATRIX result = DirectX::XMMatrixTranspose( in );
	DirectX::XMStoreFloat4x4( out.XmMBase(), result );
}

DirectX::XMMATRIX XM_CALLCONV CShaderAPIDx11::VMatrixToXMMatrix( const VMatrix& in )
{
	DirectX::XMMATRIX result = DirectX::XMMatrixTranspose( DirectX::XMLoadFloat4x4( in.XmMBase() ) );
	return result;
}

//-----------------------------------------------------------------------------
// Mark all user clip planes as being dirty
//-----------------------------------------------------------------------------
void CShaderAPIDx11::MarkAllUserClipPlanesDirty()
{
	m_DynamicState.m_UserClipPlaneChanged |= ( 1 << g_pHardwareConfig->MaxUserClipPlanes() ) - 1;
	m_DynamicState.m_bFastClipPlaneChanged = true;
}

//-----------------------------------------------------------------------------
// User clip plane override
//-----------------------------------------------------------------------------
void CShaderAPIDx11::EnableUserClipTransformOverride( bool bEnable )
{
	LOCK_SHADERAPI();
	if ( m_DynamicState.m_bUserClipTransformOverride != bEnable )
	{
		FlushBufferedPrimitives();
		m_DynamicState.m_bUserClipTransformOverride = bEnable;
		MarkAllUserClipPlanesDirty();
	}
}

//-----------------------------------------------------------------------------
// Specify user clip transform
//-----------------------------------------------------------------------------
void CShaderAPIDx11::UserClipTransform( const VMatrix &worldToProjection )
{
	LOCK_SHADERAPI();
	DirectX::XMMATRIX dxWorldToProjection{ VMatrixToXMMatrix( worldToProjection ) };

	if ( memcmp( &m_DynamicState.m_UserClipTransform, &dxWorldToProjection, sizeof(dxWorldToProjection) ) != 0 )
	{
		m_DynamicState.m_UserClipTransform = dxWorldToProjection;
		if ( m_DynamicState.m_bUserClipTransformOverride )
		{
			FlushBufferedPrimitives();
			MarkAllUserClipPlanesDirty();
		}
	}
}

//-----------------------------------------------------------------------------
// Enables a user clip plane
//-----------------------------------------------------------------------------
void CShaderAPIDx11::EnableClipPlane( int index, bool bEnable )
{
	LOCK_SHADERAPI();
	Assert( index < g_pHardwareConfig->MaxUserClipPlanes() && index >= 0 );
	if( ( m_DynamicState.m_UserClipPlaneEnabled & ( 1 << index ) ? true : false ) != bEnable )
	{
		FlushBufferedPrimitives();
		if( bEnable )
		{
			m_DynamicState.m_UserClipPlaneEnabled |= ( 1 << index );
		}
		else
		{
			m_DynamicState.m_UserClipPlaneEnabled &= ~( 1 << index );
		}
		SetRenderState( D3DRS_CLIPPLANEENABLE, m_DynamicState.m_UserClipPlaneEnabled );
	}
}

//-----------------------------------------------------------------------------
// Recomputes the fast-clip plane matrices based on the current fast-clip plane
//-----------------------------------------------------------------------------
void CShaderAPIDx11::CommitFastClipPlane( )
{
	// Don't bother recomputing if unchanged or disabled
	if ( !m_DynamicState.m_bFastClipPlaneChanged || !m_DynamicState.m_FastClipEnabled )
		return;

	m_DynamicState.m_bFastClipPlaneChanged = false;

	m_CachedFastClipProjectionMatrix = DirectX::XMMatrixIdentity();

	// Compute worldToProjection - need inv. transpose for transforming plane.
	DirectX::XMMATRIX viewToProj = GetTransform(MATERIAL_PROJECTION);
	// pull in zNear because the shear in effect 
	// moves it out: clipping artifacts when looking down at water 
	// could occur if this multiply is not done
	viewToProj.r[3] = DirectX::XMVectorSetZ( viewToProj.r[3], DirectX::XMVectorGetZ( DirectX::XMVectorScale( viewToProj.r[3], 0.5f ) ) );

	DirectX::XMMATRIX worldToView = GetUserClipTransform();
	DirectX::XMMATRIX worldToViewInv = DirectX::XMMatrixInverse( nullptr, worldToView );
	DirectX::XMMATRIX worldToViewInvTrans = DirectX::XMMatrixTranspose( worldToViewInv );

	DirectX::XMMATRIX viewToProjInv = DirectX::XMMatrixInverse( nullptr, viewToProj );
	DirectX::XMMATRIX viewToProjInvTrans = DirectX::XMMatrixTranspose( viewToProjInv );

	DirectX::XMVECTOR  plane = DirectX::XMPlaneNormalize( m_DynamicState.m_FastClipPlane );

	// transform clip plane into view space
	plane = DirectX::XMVector4Transform( plane, worldToViewInvTrans );

	// transform clip plane into projection space
	plane = DirectX::XMVector4Transform( plane, viewToProjInvTrans );
	
#define ALLOW_FOR_FASTCLIPDUMPS 0

#if (ALLOW_FOR_FASTCLIPDUMPS == 1)
	static ConVar shader_dumpfastclipprojectioncoords( "shader_dumpfastclipprojectioncoords", "0", 0, "dump fast clip projected matrix" );
	if( shader_dumpfastclipprojectioncoords.GetBool() )
		DevMsg( "Fast clip plane projected coordinates: %f %f %f %f", clipPlane.x, clipPlane.y, clipPlane.z, clipPlane.w );
#endif
	
	if( DirectX::XMVectorGetZ( plane ) * DirectX::XMVectorGetW( plane ) <= -0.4f ) // a plane with (z*w) > -0.4 at this point is behind the camera and will cause graphical glitches. Toss it. (0.4 found through experimentation)
	{
#if (ALLOW_FOR_FASTCLIPDUMPS == 1)
		if( shader_dumpfastclipprojectioncoords.GetBool() )
			DevMsg( "    %f %f %f %f\n",
				DirectX::XMVectorGetX( plane ),
				DirectX::XMVectorGetY( plane ),
				DirectX::XMVectorGetZ( plane ),
				DirectX::XMVectorGetW( plane ) );
#endif

		plane = DirectX::XMVector4Normalize( plane );

		//if ((fabs(clipPlane.z) > 0.01) && (fabs(clipPlane.w) > 0.01f))  
		{
			// put projection space clip plane in Z column
			auto &m = m_CachedFastClipProjectionMatrix;
			m.r[0] = DirectX::XMVectorSetZ( m_CachedFastClipProjectionMatrix.r[0], DirectX::XMVectorGetX( plane ) );
			m.r[1] = DirectX::XMVectorSetZ( m_CachedFastClipProjectionMatrix.r[1], DirectX::XMVectorGetY( plane ) );
			m.r[2] = DirectX::XMVectorSetZ( m_CachedFastClipProjectionMatrix.r[2], DirectX::XMVectorGetZ( plane ) );
			m.r[3] = DirectX::XMVectorSetZ( m_CachedFastClipProjectionMatrix.r[3], DirectX::XMVectorGetW( plane ) );
		}
	}
#if (ALLOW_FOR_FASTCLIPDUMPS == 1)
	else
	{
		if( shader_dumpfastclipprojectioncoords.GetBool() )
			DevMsg( "\n" ); //finish off the line above
	}
#endif

	m_CachedFastClipProjectionMatrix = viewToProj * m_CachedFastClipProjectionMatrix;

	// Update the cached polyoffset matrix (with clip) too:
	ComputePolyOffsetMatrix( m_CachedFastClipProjectionMatrix, m_CachedFastClipPolyOffsetProjectionMatrix );
}

//-----------------------------------------------------------------------------
// Sets the fast-clip plane; but doesn't update the matrices
//-----------------------------------------------------------------------------
void CShaderAPIDx11::SetFastClipPlane( const float *pPlane )
{	
	LOCK_SHADERAPI();
	DirectX::XMVECTOR plane{ pPlane[0], pPlane[1], pPlane[2], -pPlane[3] };
	if ( memcmp( &plane, &m_DynamicState.m_FastClipPlane, sizeof(plane) ) != 0 )
	{
		FlushBufferedPrimitives();		
		UpdateVertexShaderFogParams();

		m_DynamicState.m_FastClipPlane = plane;

		// Mark a dirty bit so when it comes time to commit view + projection transforms,
		// we also update the fast clip matrices
		m_DynamicState.m_bFastClipPlaneChanged = true;

		m_DynamicState.m_TransformChanged[MATERIAL_PROJECTION] |= 
			STATE_CHANGED_VERTEX_SHADER | STATE_CHANGED_FIXED_FUNCTION;
	}
}

//-----------------------------------------------------------------------------
// Enables/disables fast-clip mode
//-----------------------------------------------------------------------------
void CShaderAPIDx11::EnableFastClip( bool bEnable )
{
	LOCK_SHADERAPI();
	if( m_DynamicState.m_FastClipEnabled != bEnable )
	{
		FlushBufferedPrimitives();
		UpdateVertexShaderFogParams();

		m_DynamicState.m_FastClipEnabled = bEnable;

		m_DynamicState.m_TransformChanged[MATERIAL_PROJECTION] |= 
			STATE_CHANGED_VERTEX_SHADER | STATE_CHANGED_FIXED_FUNCTION;
	}
}

//-----------------------------------------------------------------------------
// Vertex blending
//-----------------------------------------------------------------------------
void CShaderAPIDx11::SetNumBoneWeights( int numBones )
{
	LOCK_SHADERAPI();
	if (m_DynamicState.m_NumBones != numBones)
	{
		FlushBufferedPrimitives();
		m_DynamicState.m_NumBones = numBones;

		if ( m_SnapshotTable.CurrentShadowState() )
		{
			SetVertexBlendState( m_SnapshotTable.CurrentShadowState()->m_VertexBlendEnable ? -1 : 0 );
		}
	}
}

void CShaderAPIDx11::EnableHWMorphing( bool bEnable )
{
	LOCK_SHADERAPI();
	if ( m_DynamicState.m_bHWMorphingEnabled != bEnable )
	{
		FlushBufferedPrimitives();
		m_DynamicState.m_bHWMorphingEnabled = bEnable;
	}
}

//-----------------------------------------------------------------------------
// Fog methods...
//-----------------------------------------------------------------------------
void CShaderAPIDx11::UpdatePixelFogColorConstant( void )
{
	Assert( HardwareConfig()->SupportsPixelShaders_2_b() );
	float fogColor[4];

	switch( GetPixelFogMode() )
	{
	case MATERIAL_FOG_NONE:
		{
			for( int i = 0; i != 3; ++i )
				fogColor[i] = 0.0f;
		}
		break;

	case MATERIAL_FOG_LINEAR:
		{
			//setup the fog for mixing linear fog in the pixel shader so that it emulates ff range fog
			for( int i = 0; i != 3; ++i )
				fogColor[i] = m_DynamicState.m_PixelFogColor[i];

			// dimhotepus: In the shader's output space.  On float render targets
			// (float HDR) sRGB write is off, but shaders that ask for it write
			// linear values there: their fog color was blended as gamma (too
			// bright).  Shaders that write gamma keep it gamma (DecalModulate and
			// modulate fog to grey 0.5, neutral for their mod2x blend).
			if( m_DynamicState.m_bShaderWritesLinear ) 
			{
				//since the fog color will assuredly get converted from linear to gamma, we should probably convert it from gamma to linear
				for( int i = 0; i != 3; ++i )
					fogColor[i] = GammaToLinear_HardwareSpecific( fogColor[i] );
			}

			// dimhotepus: Float HDR shaders scale their output by the exposure
			// too (FinalOutput), the fog color has to follow as in integer HDR.
			if( (!m_DynamicState.m_bFogGammaCorrectionDisabled) && (g_pHardwareConfig->GetHDRType() != HDR_TYPE_NONE) )
			{
				for( int i = 0; i != 3; ++i )
					fogColor[i] *= m_ToneMappingScale.x; // Linear
			}
		}
		break;

	case MATERIAL_FOG_LINEAR_BELOW_FOG_Z:
		{
			//water fog has been around a while and has never tonemap scaled, and has always been in linear space
			if( g_pHardwareConfig->NeedsShaderSRGBConversion() )
			{
				//srgb in ps2b uses the 2.2 curve
				for( int i = 0; i != 3; ++i )
					fogColor[i] = powf( m_DynamicState.m_PixelFogColor[i], 2.2f );
			}
			else
			{
				for( int i = 0; i != 3; ++i )
					fogColor[i] = GammaToLinear_HardwareSpecific( m_DynamicState.m_PixelFogColor[i] ); //this is how water fog color has always been setup in the past
			}

			// dimhotepus: Float HDR too, see MATERIAL_FOG_LINEAR.
			if( (!m_DynamicState.m_bFogGammaCorrectionDisabled) && (g_pHardwareConfig->GetHDRType() != HDR_TYPE_NONE) )
			{
				for( int i = 0; i != 3; ++i )
					fogColor[i] *= m_ToneMappingScale.x; // Linear
			}
		}
		break;
		
		default:
			Assert(0);
			unreachable();
	};

	fogColor[3] = 1.0f / m_DynamicState.m_DestAlphaDepthRange;

	SetPixelShaderConstant( LINEAR_FOG_COLOR, fogColor );
}

void CShaderAPIDx11::ApplyFogMode( ShaderFogMode_t fogMode, bool bSRGBWritesEnabled, bool bDisableFogGammaCorrection )
{
	HDRType_t hdrType = g_pHardwareConfig->GetHDRType();

	if ( fogMode == SHADER_FOGMODE_DISABLED )
	{
		if( hdrType != HDR_TYPE_FLOAT )
		{
			FogMode( MATERIAL_FOG_NONE );
		}

		if( m_DelayedShaderConstants.iPixelShaderFogParams != -1 )
			SetPixelShaderFogParams( m_DelayedShaderConstants.iPixelShaderFogParams, fogMode );

		return;
	}
	
	bool bShouldGammaCorrect = true;			// By default, we'll gamma correct.
	unsigned char r = 0, g = 0, b = 0;			// Black fog

	
	if( hdrType != HDR_TYPE_FLOAT )
	{
		FogMode( m_SceneFogMode );
	}

	if( m_DelayedShaderConstants.iPixelShaderFogParams != -1 )
		SetPixelShaderFogParams( m_DelayedShaderConstants.iPixelShaderFogParams, fogMode );

	switch( fogMode )
	{
		case SHADER_FOGMODE_BLACK:				// Additive decals
			bShouldGammaCorrect = false;
			break;
		case SHADER_FOGMODE_OO_OVERBRIGHT:
		case SHADER_FOGMODE_GREY:				// Mod2x decals
			r = g = b = 128;
			break;
		case SHADER_FOGMODE_WHITE:				// Multiplicative decals
			r = g = b = 255;
			bShouldGammaCorrect = false;
			break;
		case SHADER_FOGMODE_FOGCOLOR:
			GetSceneFogColor( &r, &g, &b );		// Scene fog color
			break;
		default:
			Assert(0);
			unreachable();
	}

	bShouldGammaCorrect &= !bDisableFogGammaCorrection;
	m_DynamicState.m_bFogGammaCorrectionDisabled = !bShouldGammaCorrect;

	D3DCOLOR color;
	if ( bShouldGammaCorrect )
	{
		color = ComputeGammaCorrectedFogColor( r, g, b, bSRGBWritesEnabled );
	}
	else
	{
		color = D3DCOLOR_ARGB( 255, r, g, b );
	}


	constexpr float fColorScale = 1.0f / 255.0f;
	m_DynamicState.m_PixelFogColor[0] = (float)(r) * fColorScale;
	m_DynamicState.m_PixelFogColor[1] = (float)(g) * fColorScale;
	m_DynamicState.m_PixelFogColor[2] = (float)(b) * fColorScale;

	if( g_pMaterialSystemHardwareConfig->SupportsPixelShaders_2_b() )
	{
		UpdatePixelFogColorConstant();
	}

	if ( color != m_DynamicState.m_FogColor )
	{
		if( hdrType != HDR_TYPE_FLOAT )
		{
			m_DynamicState.m_FogColor = color;
			SetRenderState( D3DRS_FOGCOLOR, m_DynamicState.m_FogColor );
		}
	}
}

void CShaderAPIDx11::SceneFogMode( MaterialFogMode_t fogMode )
{
	LOCK_SHADERAPI();
	if( m_SceneFogMode != fogMode )
	{
		FlushBufferedPrimitives();
		m_SceneFogMode = fogMode;

		if ( m_SnapshotTable.CurrentShadowState() )
		{
			// Get the shadow state in sync since it depends on SceneFogMode.
			ApplyFogMode( m_SnapshotTable.CurrentShadowState()->m_FogMode, m_SnapshotTable.CurrentShadowState()->m_SRGBWriteEnable, m_SnapshotTable.CurrentShadowState()->m_bDisableFogGammaCorrection );
		}
	}
}

MaterialFogMode_t CShaderAPIDx11::GetSceneFogMode()
{
	return m_SceneFogMode;
}

MaterialFogMode_t CShaderAPIDx11::GetPixelFogMode()
{
	if( ShouldUsePixelFogForMode( m_SceneFogMode ) )
		return m_SceneFogMode;
	else
		return MATERIAL_FOG_NONE;
}

int CShaderAPIDx11::GetPixelFogCombo( void )
{
	if( ShouldUsePixelFogForMode( m_SceneFogMode ) )
		return m_SceneFogMode - 1; //PIXELFOGTYPE dynamic combos are shifted down one. MATERIAL_FOG_NONE is simulated by range fog with rigged parameters. Gets rid of a dynamic combo across the ps2x set
	else	
		return MATERIAL_FOG_NONE;
}

int CShaderAPIDx11::GetPixelFogCombo1( bool bSupportsRadial )
{
	// dimhotepus: TF2 backport. Support radial fog.
	if( ShouldUsePixelFogForMode( m_SceneFogMode ) && bSupportsRadial )
		return MATERIAL_FOG_LINEAR_BELOW_FOG_Z;  // MATERIAL_FOG_LINEAR_BELOW_FOG_Z is for PIXEL_FOG_TYPE_RANGE_RADIAL
	else	
		// Fallback to previous fog.
		return GetPixelFogCombo();
}

bool CShaderAPIDx11::ShouldUsePixelFogForMode( MaterialFogMode_t fogMode )
{
	// dimhotepus: D3D11 has no fixed function fog to fall back on, so r_pixelfog 0 (prefer
	// hardware fog) turned linear fog off for every shader. Callers pass m_SceneFogMode or
	// MATERIAL_FOG_NONE, so the mode passed decides.
	switch( fogMode )
	{
		case MATERIAL_FOG_LINEAR:
		case MATERIAL_FOG_LINEAR_BELOW_FOG_Z:
			return true;

		default:
			return false;
	}
}

//-----------------------------------------------------------------------------
// Fog methods...
//-----------------------------------------------------------------------------
void CShaderAPIDx11::FogMode( MaterialFogMode_t fogMode )
{
	bool bFogEnable;

	m_DynamicState.m_SceneFog = fogMode;
	switch( fogMode )
	{
	default:
		Assert( 0 );
		// fall through
		[[fallthrough]];

	case MATERIAL_FOG_NONE:
		bFogEnable = false;
		break;

	case MATERIAL_FOG_LINEAR:
		// use vertex fog to achieve linear range fog
		bFogEnable = true;
		break;

	case MATERIAL_FOG_LINEAR_BELOW_FOG_Z:
		// use pixel fog on 9.0 and greater for height fog
		bFogEnable = g_pHardwareConfig->Caps().m_nDXSupportLevel < 90;
		break;
	}

	if( ShouldUsePixelFogForMode( fogMode ) )
	{
		bFogEnable = false; //disable FF fog when doing fog in the pixel shader
	}

	// These two are always set to this, so don't bother setting them.
	// We are always using vertex fog.
//	SetRenderState( D3DRS_FOGTABLEMODE, D3DFOG_NONE );
//	SetRenderState( D3DRS_RANGEFOGENABLE, false );

	// Set fog enable if it's different than before.
	if ( bFogEnable != m_DynamicState.m_FogEnable )
	{
		SetRenderState( D3DRS_FOGENABLE, bFogEnable );
		m_DynamicState.m_FogEnable = bFogEnable;
	}
}

void CShaderAPIDx11::FogStart( float fStart )
{
	LOCK_SHADERAPI();
	if (fStart != m_DynamicState.m_FogStart)
	{
		// need to flush the dynamic buffer
		FlushBufferedPrimitives();

		SetRenderState( D3DRS_FOGSTART, *((DWORD*)(&fStart)));
		m_VertexShaderFogParams[0] = fStart;
		UpdateVertexShaderFogParams();
		m_DynamicState.m_FogStart = fStart;
	}
}

void CShaderAPIDx11::FogEnd( float fEnd )
{
	LOCK_SHADERAPI();
	if (fEnd != m_DynamicState.m_FogEnd)
	{
		// need to flush the dynamic buffer
		FlushBufferedPrimitives();

		SetRenderState( D3DRS_FOGEND, *((DWORD*)(&fEnd)));
		m_VertexShaderFogParams[1] = fEnd;
		UpdateVertexShaderFogParams();
		m_DynamicState.m_FogEnd = fEnd;
	}
}

void CShaderAPIDx11::SetFogZ( float fogZ )
{
	LOCK_SHADERAPI();
	if (fogZ != m_DynamicState.m_FogZ)
	{
		// need to flush the dynamic buffer
		FlushBufferedPrimitives();
		m_DynamicState.m_FogZ = fogZ;
		UpdateVertexShaderFogParams();
	}
}

void CShaderAPIDx11::FogMaxDensity( float flMaxDensity )
{
	LOCK_SHADERAPI();
	if (flMaxDensity != m_DynamicState.m_FogMaxDensity)
	{
		// need to flush the dynamic buffer
		FlushBufferedPrimitives();

//		SetRenderState(D3DRS_FOGDENSITY, *((DWORD*)(&flMaxDensity)));  // ??? do I need to to this ???
		m_flFogMaxDensity = flMaxDensity;
		UpdateVertexShaderFogParams();
		m_DynamicState.m_FogMaxDensity = flMaxDensity;
	}
}

void CShaderAPIDx11::GetFogDistances( float *fStart, float *fEnd, float *fFogZ )
{
	LOCK_SHADERAPI();
	if( fStart )
		*fStart = m_DynamicState.m_FogStart;

	if( fEnd )
		*fEnd = m_DynamicState.m_FogEnd;

	if( fFogZ )
		*fFogZ = m_DynamicState.m_FogZ;
}

void CShaderAPIDx11::SceneFogColor3ub( unsigned char r, unsigned char g, unsigned char b )
{
	LOCK_SHADERAPI();
	if( m_SceneFogColor[0] != r || m_SceneFogColor[1] != g || m_SceneFogColor[2] != b )
	{
		FlushBufferedPrimitives();
		m_SceneFogColor[0] = r;
		m_SceneFogColor[1] = g;
		m_SceneFogColor[2] = b;

		if ( m_SnapshotTable.CurrentShadowState() )
		{
			ApplyFogMode( m_SnapshotTable.CurrentShadowState()->m_FogMode, m_SnapshotTable.CurrentShadowState()->m_SRGBWriteEnable, m_SnapshotTable.CurrentShadowState()->m_bDisableFogGammaCorrection );
		}
	}
}

void CShaderAPIDx11::GetSceneFogColor( unsigned char *rgb )
{
	LOCK_SHADERAPI();
	rgb[0] = m_SceneFogColor[0];
	rgb[1] = m_SceneFogColor[1];
	rgb[2] = m_SceneFogColor[2];
}

void CShaderAPIDx11::GetSceneFogColor( unsigned char *r, unsigned char *g, unsigned char *b )
{
	*r = m_SceneFogColor[0];
	*g = m_SceneFogColor[1];
	*b = m_SceneFogColor[2];
}

//-----------------------------------------------------------------------------
// Gamma correction of fog color, or not...
//-----------------------------------------------------------------------------
D3DCOLOR CShaderAPIDx11::ComputeGammaCorrectedFogColor( unsigned char r, unsigned char g, unsigned char b, bool bSRGBWritesEnabled )
{
#ifndef NDEBUG
	if( g_pHardwareConfig->GetHDRType() == HDR_TYPE_FLOAT && !bSRGBWritesEnabled )
	{
//		Assert( 0 );
	}
#endif
	bool bLinearSpace =   g_pHardwareConfig->Caps().m_bFogColorAlwaysLinearSpace ||
						( bSRGBWritesEnabled && ( g_pHardwareConfig->Caps().m_bFogColorSpecifiedInLinearSpace || g_pHardwareConfig->GetHDRType() == HDR_TYPE_FLOAT ) );

	bool bScaleFogByToneMappingScale = g_pHardwareConfig->GetHDRType() == HDR_TYPE_INTEGER;

	float fr = ( r / 255.0f );
	float fg = ( g / 255.0f );
	float fb = ( b / 255.0f );
	if ( bLinearSpace )
	{
		fr = GammaToLinear( fr ); 
		fg = GammaToLinear( fg ); 
		fb = GammaToLinear( fb ); 
		if ( bScaleFogByToneMappingScale )
		{
			fr *= m_ToneMappingScale.x;		//
			fg *= m_ToneMappingScale.x;		// Linear
			fb *= m_ToneMappingScale.x;		//
		}
	}
	else if ( bScaleFogByToneMappingScale )
	{
		fr *= m_ToneMappingScale.w;			//
		fg *= m_ToneMappingScale.w;			// Gamma
		fb *= m_ToneMappingScale.w;			//
	}

	fr = min( fr, 1.0f );
	fg = min( fg, 1.0f );
	fb = min( fb, 1.0f );
	r = (unsigned char)( fr * 255 );
	g = (unsigned char)( fg * 255 );
	b = (unsigned char)( fb * 255 );
	return D3DCOLOR_ARGB( 255, r, g, b ); 
}

void CShaderAPIDx11::ExecuteCommandBuffer( uint8 *pCmdBuf )
{
	// dimhotepus: Ints and floats are read in place, CFixedCommandStorageBuffer
	// is 8-byte aligned and every field size is a multiple of 4.
	Assert( ( reinterpret_cast<uintp>( pCmdBuf ) & ( kCommandBufferIntSize - 1 ) ) == 0 );

	// dimhotepus: Register file sizes for the constant checks below, constant
	// ranges were checked by Assert only.
	constexpr int nPixelShaderConstants = static_cast<int>( kPSFloatRegisters );
	constexpr int nVertexShaderConstants = static_cast<int>( kVSFloatRegisters );

	// dimhotepus: Constants the register commands write.
	constexpr int kFogParamsConstants = 1;
	constexpr int kEyePosConstants = 1;
	constexpr int kLightingConstants = 6;
	constexpr int kAmbientCubeConstants = 6;
	constexpr int kDepthFeatheringConstants = 1;
	static_assert( std::extent_v<decltype( m_DynamicState.m_AmbientLightCube )> == kAmbientCubeConstants );
	// dimhotepus: The bind checks below guard these arrays.
	static_assert( std::extent_v<decltype( m_StdTextureHandles )> == TEXTURE_MAX_STD_TEXTURES );
	static_assert( std::extent_v<decltype( m_DynamicState.m_SamplerState )> == MAX_SAMPLERS );
	// dimhotepus: Every sampler the bind checks accept is a Sampler_t value.
	static_assert( SHADER_SAMPLER15 + 1 == MAX_SAMPLERS );

	// dimhotepus: Does a register command (nCount constants at nReg) fit?
	// Local, called right away: default capture (nPixelShaderConstants is
	// constexpr in DX11, an explicit capture of it is flagged as unneeded).
	const auto IsPixelShaderRegisterValid = [&]( int nCmd, int nReg, int nCount )
	{
		if ( CheckCommandBufferConstants( nReg, nCount, nPixelShaderConstants ) == CommandBufferConstantsCheck::Valid )
		{
			return true;
		}

		static std::atomic_bool s_bWarned{ false };
		AssertMsg( false, "Command buffer command %d pixel shader constants c%d (%d) are out of range.\n", nCmd, nReg, nCount );
		if ( !s_bWarned.exchange( true ) )
		{
			Warning( "ExecuteCommandBuffer: command %d pixel shader constants c%d, count %d are out of range [0, %d), skipped.\n",
				nCmd, nReg, nCount, nPixelShaderConstants );
		}
		return false;
	};

	// dimhotepus: The command before a bad one, its length is the likely culprit.
	int nPrevCmd = -1;

	for(;;)
	{
		const uint8 *const pCmd = pCmdBuf;
		const int nCmd = GetCommandBufferData<int>( pCmd );
		switch( nCmd )
		{
			case CBCMD_END:
			{
				// dimhotepus: CBCMD_JSR recurses, the unused return stack is gone.
				return;
			}

			case CBCMD_JUMP:
				pCmdBuf = GetCommandBufferData<uint8 *>( pCmd + kCommandBufferIntSize );
				break;

			case CBCMD_JSR:
			{
				ExecuteCommandBuffer( GetCommandBufferData<uint8 *>( pCmd + kCommandBufferIntSize ) );
				pCmdBuf += kCommandBufferIntSize + kCommandBufferPtrSize;
				break;
			}

			case CBCMD_SET_PIXEL_SHADER_FLOAT_CONST:
			{
				const int nStartConst = GetCommandBufferData<int>( pCmd + kCommandBufferIntSize );
				const int nNumConsts = GetCommandBufferData<int>( pCmd + 2 * kCommandBufferIntSize );
				// dimhotepus: Constant range was checked by Assert only.
				const CommandBufferConstantsCheck check = CheckCommandBufferConstants( nStartConst, nNumConsts, nPixelShaderConstants );
				if ( check != CommandBufferConstantsCheck::Stop )
				{
					const float *const pValues = reinterpret_cast<const float *>( pCmd + 3 * kCommandBufferIntSize );
					pCmdBuf += 3 * kCommandBufferIntSize + nNumConsts * kCommandBufferConstantSize;
					if ( check == CommandBufferConstantsCheck::Valid )
					{
						SetPixelShaderConstant( nStartConst, pValues, nNumConsts, false );
						break;
					}

					static std::atomic_bool s_bWarnedRange{ false };
					AssertMsg( false, "Command buffer pixel shader constants c%d (%d) are out of range.\n", nStartConst, nNumConsts );
					if ( !s_bWarnedRange.exchange( true ) )
					{
						Warning( "ExecuteCommandBuffer: pixel shader constants c%d, count %d are out of range [0, %d), skipped.\n",
							nStartConst, nNumConsts, nPixelShaderConstants );
					}
					break;
				}

				static std::atomic_bool s_bWarnedCount{ false };
				AssertMsg( false, "Command buffer pixel shader constant count %d is invalid.\n", nNumConsts );
				if ( !s_bWarnedCount.exchange( true ) )
				{
					Warning( "ExecuteCommandBuffer: pixel shader constant count %d is invalid (after command %d), rest of the command buffer skipped.\n",
						nNumConsts, nPrevCmd );
				}
				return;
			}

			case CBCMD_SETPIXELSHADERFOGPARAMS:
			{
				const int nReg = GetCommandBufferData<int>( pCmd + kCommandBufferIntSize );
				pCmdBuf += 2 * kCommandBufferIntSize;
				if ( IsPixelShaderRegisterValid( nCmd, nReg, kFogParamsConstants ) )
				{
					SetPixelShaderFogParams( nReg );			// !! speed fixme
				}
				break;
			}
			case CBCMD_STORE_EYE_POS_IN_PSCONST:
			{
				const int nReg = GetCommandBufferData<int>( pCmd + kCommandBufferIntSize );
				pCmdBuf += 2 * kCommandBufferIntSize;
				if ( IsPixelShaderRegisterValid( nCmd, nReg, kEyePosConstants ) )
				{
					SetPixelShaderConstant( nReg, m_WorldSpaceCameraPositon.Base(), kEyePosConstants, false );
				}
				break;
			}

			case CBCMD_COMMITPIXELSHADERLIGHTING:
			{
				const int nReg = GetCommandBufferData<int>( pCmd + kCommandBufferIntSize );
				pCmdBuf += 2 * kCommandBufferIntSize;
				if ( IsPixelShaderRegisterValid( nCmd, nReg, kLightingConstants ) )
				{
					CommitPixelShaderLighting( nReg );
				}
				break;
			}

			case CBCMD_SETPIXELSHADERSTATEAMBIENTLIGHTCUBE:
			{
				const int nReg = GetCommandBufferData<int>( pCmd + kCommandBufferIntSize );
				pCmdBuf += 2 * kCommandBufferIntSize;
				if ( IsPixelShaderRegisterValid( nCmd, nReg, kAmbientCubeConstants ) )
				{
					const float *const pCubeBase = m_DynamicState.m_AmbientLightCube[0].Base();
					SetPixelShaderConstant( nReg, pCubeBase, kAmbientCubeConstants, false );
				}
				break;
			}

			case CBCMD_SETAMBIENTCUBEDYNAMICSTATEVERTEXSHADER:
			{
				pCmdBuf += kCommandBufferIntSize;
				SetVertexShaderStateAmbientLightCube();
				break;
			}

			case CBCMD_SET_DEPTH_FEATHERING_CONST:
			{
				const int nConst = GetCommandBufferData<int>( pCmd + kCommandBufferIntSize );
				const float fDepthBlendScale = GetCommandBufferData<float>( pCmd + 2 * kCommandBufferIntSize );
				pCmdBuf += 2 * kCommandBufferIntSize + sizeof( float );
				if ( IsPixelShaderRegisterValid( nCmd, nConst, kDepthFeatheringConstants ) )
				{
					SetDepthFeatheringPixelShaderConstant( nConst, fDepthBlendScale );
				}
				break;
			}

			case CBCMD_SET_VERTEX_SHADER_FLOAT_CONST:
			{
				const int nStartConst = GetCommandBufferData<int>( pCmd + kCommandBufferIntSize );
				const int nNumConsts = GetCommandBufferData<int>( pCmd + 2 * kCommandBufferIntSize );
				// dimhotepus: Constant range was checked by Assert only.
				const CommandBufferConstantsCheck check = CheckCommandBufferConstants( nStartConst, nNumConsts, nVertexShaderConstants );
				if ( check != CommandBufferConstantsCheck::Stop )
				{
					const float *const pValues = reinterpret_cast<const float *>( pCmd + 3 * kCommandBufferIntSize );
					pCmdBuf += 3 * kCommandBufferIntSize + nNumConsts * kCommandBufferConstantSize;
					if ( check == CommandBufferConstantsCheck::Valid )
					{
						SetVertexShaderConstant( nStartConst, pValues, nNumConsts, false );
						break;
					}

					static std::atomic_bool s_bWarnedRange{ false };
					AssertMsg( false, "Command buffer vertex shader constants c%d (%d) are out of range.\n", nStartConst, nNumConsts );
					if ( !s_bWarnedRange.exchange( true ) )
					{
						Warning( "ExecuteCommandBuffer: vertex shader constants c%d, count %d are out of range [0, %d), skipped.\n",
							nStartConst, nNumConsts, nVertexShaderConstants );
					}
					break;
				}

				static std::atomic_bool s_bWarnedCount{ false };
				AssertMsg( false, "Command buffer vertex shader constant count %d is invalid.\n", nNumConsts );
				if ( !s_bWarnedCount.exchange( true ) )
				{
					Warning( "ExecuteCommandBuffer: vertex shader constant count %d is invalid (after command %d), rest of the command buffer skipped.\n",
						nNumConsts, nPrevCmd );
				}
				return;
			}

			case CBCMD_BIND_STANDARD_TEXTURE:
			{
				const int nSampler = GetCommandBufferData<int>( pCmd + kCommandBufferIntSize );
				const int nTextureID = GetCommandBufferData<int>( pCmd + 2 * kCommandBufferIntSize );
				pCmdBuf += 3 * kCommandBufferIntSize;
				// dimhotepus: Texture id indexes m_StdTextureHandles and sampler
				// SamplerState(), both were unchecked.
				if ( IsCommandBufferIndexValid( nTextureID, TEXTURE_MAX_STD_TEXTURES ) &&
					 IsCommandBufferIndexValid( nSampler, MAX_SAMPLERS ) )
				{
					if ( m_StdTextureHandles[nTextureID] != INVALID_SHADERAPI_TEXTURE_HANDLE )
					{
						BindTexture( static_cast<Sampler_t>( nSampler ), m_StdTextureHandles[nTextureID] );
					}
					else
					{
						ShaderUtil()->BindStandardTexture( static_cast<Sampler_t>( nSampler ), static_cast<StandardTextureId_t>( nTextureID ) );
					}
					break;
				}

				static std::atomic_bool s_bWarned{ false };
				AssertMsg( false, "Command buffer standard texture %d / sampler %d is out of range.\n", nTextureID, nSampler );
				if ( !s_bWarned.exchange( true ) )
				{
					Warning( "ExecuteCommandBuffer: standard texture %d [0, %d) / sampler %d [0, %d) is out of range, bind skipped.\n",
						nTextureID, static_cast<int>( TEXTURE_MAX_STD_TEXTURES ), nSampler, static_cast<int>( MAX_SAMPLERS ) );
				}
				break;
			}

			case CBCMD_BIND_SHADERAPI_TEXTURE_HANDLE:
			{
				const int nSampler = GetCommandBufferData<int>( pCmd + kCommandBufferIntSize );
				const ShaderAPITextureHandle_t hTexture = GetCommandBufferData<ShaderAPITextureHandle_t>( pCmd + 2 * kCommandBufferIntSize );
				Assert( hTexture != INVALID_SHADERAPI_TEXTURE_HANDLE );
				pCmdBuf += 2 * kCommandBufferIntSize + kCommandBufferHandleSize;
				// dimhotepus: Sampler indexes SamplerState(), it was unchecked.
				if ( IsCommandBufferIndexValid( nSampler, MAX_SAMPLERS ) )
				{
					BindTexture( static_cast<Sampler_t>( nSampler ), hTexture );
					break;
				}

				static std::atomic_bool s_bWarned{ false };
				AssertMsg( false, "Command buffer sampler %d is out of range.\n", nSampler );
				if ( !s_bWarned.exchange( true ) )
				{
					Warning( "ExecuteCommandBuffer: sampler %d [0, %d) is out of range, bind skipped.\n",
						nSampler, static_cast<int>( MAX_SAMPLERS ) );
				}
				break;
			}

			case CBCMD_SET_PSHINDEX:
			{
				const int nIdx = GetCommandBufferData<int>( pCmd + kCommandBufferIntSize );
				g_pShaderManagerDx11->SetPixelShaderIndex( nIdx );
				pCmdBuf += 2 * kCommandBufferIntSize;
				break;
			}

			case CBCMD_SET_VSHINDEX:
			{
				const int nIdx = GetCommandBufferData<int>( pCmd + kCommandBufferIntSize );
				g_pShaderManagerDx11->SetVertexShaderIndex( nIdx );
				pCmdBuf += 2 * kCommandBufferIntSize;
				break;
			}

			default:
			{
				// dimhotepus: The length of an unknown command is unknown, stop.  It
				// looped forever on the same command before (asserting in debug).
				static std::atomic_bool s_bWarned{ false };
				AssertMsg( false, "Unknown command buffer command %d (after command %d).\n", nCmd, nPrevCmd );
				if ( !s_bWarned.exchange( true ) )
				{
					Warning( "ExecuteCommandBuffer: unknown command %d (after command %d), rest of the command buffer skipped.\n",
						nCmd, nPrevCmd );
				}
				return;
			}
		}

		nPrevCmd = nCmd;
	}
}

void CShaderAPIDx11::InvalidateDelayedShaderConstants( void )
{
	m_DelayedShaderConstants.Invalidate();
}

int CShaderAPIDx11::GetMatrixStack( MaterialMatrixMode_t mode ) const
{
	Assert( mode >= 0 && mode < NUM_MATRIX_MODES );
	return mode;
}

void CShaderAPIDx11::SetAmbientLight( float r, float g, float b )
{
	LOCK_SHADERAPI();
	unsigned int ambient = D3DCOLOR_ARGB( 255, (int)(r * 255), 
		(int)(g * 255), (int)(b * 255) );
	if (ambient != m_DynamicState.m_Ambient)
	{
		m_DynamicState.m_Ambient = ambient;
		SetRenderState( D3DRS_AMBIENT, ambient );
	}
}

void CShaderAPIDx11::SetLightingOrigin( Vector vLightingOrigin )
{
	if ( vLightingOrigin != m_DynamicState.m_vLightingOrigin )
	{
		FlushBufferedPrimitives();
		m_DynamicState.m_vLightingOrigin = vLightingOrigin;
	}
}

//#define NO_LOCAL_LIGHTS
void CShaderAPIDx11::SetLight( int lightNum, const LightDesc_t& desc_ )
{
	LOCK_SHADERAPI();
#ifdef NO_LOCAL_LIGHTS
	LightDesc_t desc = desc_;
	desc.m_Type = MATERIAL_LIGHT_DISABLE;
#else
	LightDesc_t &desc = const_cast<LightDesc_t &>(desc_); // to permit '&'
#endif
	Assert( lightNum < g_pHardwareConfig->Caps().m_MaxNumLights && lightNum >= 0 );

	if( lightNum >= g_pHardwareConfig->Caps().m_MaxNumLights || lightNum < 0 )
		return;
	
	m_DynamicState.m_LightDescs[lightNum] = desc;
	
	FlushBufferedPrimitives();

	if (desc.m_Type == MATERIAL_LIGHT_DISABLE)
	{
		if (m_DynamicState.m_LightEnable[lightNum])
		{
			m_DynamicState.m_LightEnableChanged[lightNum] = STATE_CHANGED;
			m_DynamicState.m_LightEnable[lightNum] = false;
		}
		return;
	}

	if (!m_DynamicState.m_LightEnable[lightNum])
	{
		m_DynamicState.m_LightEnableChanged[lightNum] = STATE_CHANGED;
		m_DynamicState.m_LightEnable[lightNum] = true;
	}

	D3DLIGHT light = {};
	switch( desc.m_Type )
	{
	case MATERIAL_LIGHT_POINT:
		light.Type = D3DLIGHT_POINT;
		light.Range = desc.m_Range;
		break;

	case MATERIAL_LIGHT_DIRECTIONAL:
		light.Type = D3DLIGHT_DIRECTIONAL;
		light.Range = 1e12f;	// This is supposed to be ignored
		break;

	case MATERIAL_LIGHT_SPOT:
		light.Type = D3DLIGHT_SPOT;
		light.Range = desc.m_Range;
		break;

	default:
		m_DynamicState.m_LightEnable[lightNum] = false;
		return;
	}

	// This is a D3D limitation
	Assert( (light.Range >= 0) && (light.Range <= sqrt(FLT_MAX)) );

	memcpy( &light.Diffuse, &desc.m_Color[0], 3*sizeof(float) ); //-V1086
	memcpy( &light.Specular, &desc.m_Color[0], 3*sizeof(float) ); //-V1086
	light.Diffuse.a = 1.0f;
	light.Specular.a = 1.0f;
	light.Ambient.a = light.Ambient.b = light.Ambient.g = light.Ambient.r = 0;
	memcpy( &light.Position, &desc.m_Position[0], 3 * sizeof(float) );
	memcpy( &light.Direction, &desc.m_Direction[0], 3 * sizeof(float) );
	light.Falloff = desc.m_Falloff;
	light.Attenuation0 = desc.m_Attenuation0;
	light.Attenuation1 = desc.m_Attenuation1;
	light.Attenuation2 = desc.m_Attenuation2;

	// normalize light color...
	light.Theta = desc.m_Theta;
	light.Phi = desc.m_Phi;
	if (light.Phi > M_PI_F)
		light.Phi = M_PI_F;

	// This piece of crap line of code is because if theta gets too close to phi,
	// we get no light at all.
	if (light.Theta - light.Phi > -1e-3f)
		light.Theta = light.Phi - 1e-3f;

	m_DynamicState.m_LightChanged[lightNum] = STATE_CHANGED;
	memcpy( &m_DynamicState.m_Lights[lightNum], &light, sizeof(light) );
}

void CShaderAPIDx11::DisableAllLocalLights()
{
	LOCK_SHADERAPI();
	bool bFlushed = false;
	for ( int lightNum = 0; lightNum < MAX_NUM_LIGHTS; lightNum++ )
	{
		if (m_DynamicState.m_LightEnable[lightNum])
		{
			if ( !bFlushed )
			{
				FlushBufferedPrimitives();
				bFlushed = true;
			}
			m_DynamicState.m_LightDescs[lightNum].m_Type = MATERIAL_LIGHT_DISABLE;
			m_DynamicState.m_LightEnableChanged[lightNum] = STATE_CHANGED;
			m_DynamicState.m_LightEnable[lightNum] = false;
		}
	}
}

int CShaderAPIDx11::GetMaxLights( void ) const
{
	return g_pHardwareConfig->Caps().m_MaxNumLights;
}

const LightDesc_t& CShaderAPIDx11::GetLight( int lightNum ) const
{
	Assert( lightNum < g_pHardwareConfig->Caps().m_MaxNumLights && lightNum >= 0 );
	return m_DynamicState.m_LightDescs[lightNum];
}

//#define NO_AMBIENT_CUBE 1
void CShaderAPIDx11::SetAmbientLightCube( Vector4D cube[6] )
{
	LOCK_SHADERAPI();
/*
	int i;
	for( i = 0; i < 6; i++ )
	{
		ColorClamp( cube[i].AsVector3D() );
//		if( i == 0 )
//		{
//			Warning( "%d: %f %f %f\n", i, cube[i][0], cube[i][1], cube[i][2] );
//		}
	}
*/
	if (memcmp(&m_DynamicState.m_AmbientLightCube[0][0], cube, 6 * sizeof(Vector4D)))
	{
		memcpy( &m_DynamicState.m_AmbientLightCube[0][0], cube, 6 * sizeof(Vector4D) );

#ifdef NO_AMBIENT_CUBE
		memset( &m_DynamicState.m_AmbientLightCube[0][0], 0, 6 * sizeof(Vector4D) );
#endif

//#define DEBUG_AMBIENT_CUBE

#ifdef DEBUG_AMBIENT_CUBE
		m_DynamicState.m_AmbientLightCube[0][0] = 1.0f;
		m_DynamicState.m_AmbientLightCube[0][1] = 0.0f;
		m_DynamicState.m_AmbientLightCube[0][2] = 0.0f;

		m_DynamicState.m_AmbientLightCube[1][0] = 0.0f;
		m_DynamicState.m_AmbientLightCube[1][1] = 1.0f;
		m_DynamicState.m_AmbientLightCube[1][2] = 0.0f;

		m_DynamicState.m_AmbientLightCube[2][0] = 0.0f;
		m_DynamicState.m_AmbientLightCube[2][1] = 0.0f;
		m_DynamicState.m_AmbientLightCube[2][2] = 1.0f;

		m_DynamicState.m_AmbientLightCube[3][0] = 1.0f;
		m_DynamicState.m_AmbientLightCube[3][1] = 0.0f;
		m_DynamicState.m_AmbientLightCube[3][2] = 1.0f;

		m_DynamicState.m_AmbientLightCube[4][0] = 1.0f;
		m_DynamicState.m_AmbientLightCube[4][1] = 1.0f;
		m_DynamicState.m_AmbientLightCube[4][2] = 0.0f;

		m_DynamicState.m_AmbientLightCube[5][0] = 0.0f;
		m_DynamicState.m_AmbientLightCube[5][1] = 1.0f;
		m_DynamicState.m_AmbientLightCube[5][2] = 1.0f;
#endif

		m_CachedAmbientLightCube = STATE_CHANGED;
	}
}

void CShaderAPIDx11::SetVertexShaderStateAmbientLightCube()
{
	if (m_CachedAmbientLightCube & STATE_CHANGED_VERTEX_SHADER)
	{
		SetVertexShaderConstant( VERTEX_SHADER_AMBIENT_LIGHT, m_DynamicState.m_AmbientLightCube[0].Base(), 6 );
		m_CachedAmbientLightCube &= ~STATE_CHANGED_VERTEX_SHADER;
	}
}

void CShaderAPIDx11::SetPixelShaderStateAmbientLightCube( int pshReg, bool bForceToBlack )
{
	float *pCubeBase;
	Vector4D tempCube[6];

	if( bForceToBlack )
	{
		for ( int i=0; i<6 ; i++ )
			tempCube[i].Init();
		
		pCubeBase = tempCube[0].Base();
	}
	else
	{
		pCubeBase = m_DynamicState.m_AmbientLightCube[0].Base();
	}

	SetPixelShaderConstant( pshReg, pCubeBase, 6 );
}

float CShaderAPIDx11::GetAmbientLightCubeLuminance( void )
{
	Vector4D vLuminance( 0.3f, 0.59f, 0.11f, 0.0f );
	float fLuminance = 0.0f;

	for (int i=0; i<6; i++)
	{
		fLuminance += vLuminance.Dot( m_DynamicState.m_AmbientLightCube[i] );
	}

	return fLuminance / 6.0f;
}

//-----------------------------------------------------------------------------
// Matrix mode
//-----------------------------------------------------------------------------
void CShaderAPIDx11::MatrixMode( MaterialMatrixMode_t matrixMode )
{
	// NOTE!!!!!!
	// The only time that m_MatrixMode is used is for texture matrices.  Do not use
	// it for anything else unless you change this code!
	if ( matrixMode >= MATERIAL_TEXTURE0 && matrixMode <= MATERIAL_TEXTURE7 )
	{
		m_MatrixMode = ( D3DTRANSFORMSTATETYPE )( matrixMode - MATERIAL_TEXTURE0 + D3DTS_TEXTURE0 );
	}
	else
	{
		m_MatrixMode = (D3DTRANSFORMSTATETYPE)-1;
	}

	m_CurrStack = GetMatrixStack( matrixMode );
}

//-----------------------------------------------------------------------------
// the current camera position in world space.
//-----------------------------------------------------------------------------
void CShaderAPIDx11::GetWorldSpaceCameraPosition( float* pPos ) const
{
	memcpy( pPos, m_WorldSpaceCameraPositon.Base(), sizeof( float[3] ) );
}

void CShaderAPIDx11::CacheWorldSpaceCameraPosition()
{
	const DirectX::XMMATRIX view = GetTransform(MATERIAL_VIEW);

	DirectX::XMVECTOR worldSpaceCameraPosition0 =
		DirectX::XMVectorNegate( DirectX::XMVector3Dot( view.r[3], view.r[0] ) );
	DirectX::XMVECTOR worldSpaceCameraPosition1 =
		DirectX::XMVectorNegate( DirectX::XMVector3Dot( view.r[3], view.r[1] ) );
	DirectX::XMVECTOR worldSpaceCameraPosition2 =
		DirectX::XMVectorNegate( DirectX::XMVector3Dot( view.r[3], view.r[2] ) );

	DirectX::XMVECTOR worldSpaceCameraPosition =
		DirectX::XMVectorPermute
		<
			DirectX::XM_PERMUTE_0X,
			DirectX::XM_PERMUTE_0Y,
			DirectX::XM_PERMUTE_1X,
			DirectX::XM_PERMUTE_1Y
		>
		(
			DirectX::XMVectorPermute
			<
				DirectX::XM_PERMUTE_0X,
				DirectX::XM_PERMUTE_1X,
				DirectX::XM_PERMUTE_1Y,
				DirectX::XM_PERMUTE_1Z
			>(worldSpaceCameraPosition0, worldSpaceCameraPosition1),
			DirectX::XMVectorPermute
			<
				DirectX::XM_PERMUTE_0X,
				DirectX::XM_PERMUTE_1X,
				DirectX::XM_PERMUTE_1Y,
				DirectX::XM_PERMUTE_1Z
			>(worldSpaceCameraPosition2, DirectX::g_XMOne.v)
		);

	DirectX::XMStoreFloat4( m_WorldSpaceCameraPositon.XmBase(), worldSpaceCameraPosition );

	/*m_WorldSpaceCameraPositon[0] = 
		-DirectX::XMVectorGetX( DirectX::XMVector3Dot( view.r[3], view.r[0] ) );
	m_WorldSpaceCameraPositon[1] =
		-DirectX::XMVectorGetX( DirectX::XMVector3Dot( view.r[3], view.r[1] ) );
	m_WorldSpaceCameraPositon[2] = 
		-DirectX::XMVectorGetX( DirectX::XMVector3Dot( view.r[3], view.r[2] ) );

	m_WorldSpaceCameraPositon[3] = 1.0f;*/

	// Protect against zero, as some pixel shaders will divide by this in CalcWaterFogAlpha() in common_ps_fxc.h
	if ( fabs( m_WorldSpaceCameraPositon[2] ) <= 0.00001f )
	{
		m_WorldSpaceCameraPositon[2] = 0.01f;
	}
}

//-----------------------------------------------------------------------------
// Computes a matrix which includes the poly offset given an initial projection matrix
//-----------------------------------------------------------------------------
void XM_CALLCONV CShaderAPIDx11::ComputePolyOffsetMatrix( DirectX::FXMMATRIX matProjection, DirectX::XMMATRIX& matProjectionOffset )
{
	// We never need to do this on hardware that can handle zbias
	if ( g_pHardwareConfig->Caps().m_ZBiasAndSlopeScaledDepthBiasSupported )
		return;

	float offsetVal = 
		-1.0f * (m_DynamicState.m_Viewport.MaxZ - m_DynamicState.m_Viewport.MinZ) /
		16384.0f;

	matProjectionOffset = matProjection * DirectX::XMMatrixTranslation( 0.0f, 0.0f, offsetVal );
}

//-----------------------------------------------------------------------------
// Caches off the poly-offset projection matrix
//-----------------------------------------------------------------------------
void CShaderAPIDx11::CachePolyOffsetProjectionMatrix()
{
	ComputePolyOffsetMatrix( GetTransform(MATERIAL_PROJECTION), m_CachedPolyOffsetProjectionMatrix );
}

//-----------------------------------------------------------------------------
// Performs a flush on the matrix state	if necessary
//-----------------------------------------------------------------------------
bool CShaderAPIDx11::MatrixIsChanging( TransformType_t type )
{
	if ( IsDeactivated() )	
	{
		return false;
	}

	// early out if the transform is already one of our standard types
	if ((type != TRANSFORM_IS_GENERAL) && (type == m_DynamicState.m_TransformType[m_CurrStack]))
		return false;

	// Only flush state if we're changing something other than a texture transform
	int textureMatrix = m_CurrStack - MATERIAL_TEXTURE0;
	if (( textureMatrix < 0 ) || (textureMatrix >= NUM_TEXTURE_TRANSFORMS))
		FlushBufferedPrimitivesInternal();

	return true;
}

void CShaderAPIDx11::SetTextureTransformDimension( TextureStage_t textureMatrix, int dimension, bool projected )
{
	D3DTEXTURETRANSFORMFLAGS textureTransformFlags = ( D3DTEXTURETRANSFORMFLAGS )dimension;
	if( projected )
	{
		Assert( sizeof( int ) == sizeof( D3DTEXTURETRANSFORMFLAGS ) );
		( *( int * )&textureTransformFlags ) |= D3DTTFF_PROJECTED;
	}

	if (TextureStage(textureMatrix).m_TextureTransformFlags != textureTransformFlags )
	{
		SetTextureStageState( textureMatrix, D3DTSS_TEXTURETRANSFORMFLAGS, textureTransformFlags );
		TextureStage(textureMatrix).m_TextureTransformFlags = textureTransformFlags;
	}
}

void CShaderAPIDx11::DisableTextureTransform( TextureStage_t textureMatrix )
{
	if (TextureStage(textureMatrix).m_TextureTransformFlags != D3DTTFF_DISABLE )
	{
		SetTextureStageState( textureMatrix, D3DTSS_TEXTURETRANSFORMFLAGS, D3DTTFF_DISABLE );
		TextureStage(textureMatrix).m_TextureTransformFlags = D3DTTFF_DISABLE;
	}
}

void CShaderAPIDx11::SetBumpEnvMatrix( TextureStage_t textureStage, float m00, float m01, float m10, float m11 )
{	
	TextureStageState_t &textureStageState = TextureStage( textureStage );
	
	if( textureStageState.m_BumpEnvMat00 != m00 ||
		textureStageState.m_BumpEnvMat01 != m01 ||
		textureStageState.m_BumpEnvMat10 != m10 ||
		textureStageState.m_BumpEnvMat11 != m11 )
	{
		SetTextureStageState( textureStage, D3DTSS_BUMPENVMAT00, *( ( LPDWORD ) (&m00) ) );
		SetTextureStageState( textureStage, D3DTSS_BUMPENVMAT01, *( ( LPDWORD ) (&m01) ) );
		SetTextureStageState( textureStage, D3DTSS_BUMPENVMAT10, *( ( LPDWORD ) (&m10) ) );
		SetTextureStageState( textureStage, D3DTSS_BUMPENVMAT11, *( ( LPDWORD ) (&m11) ) );
		textureStageState.m_BumpEnvMat00 = m00;
		textureStageState.m_BumpEnvMat01 = m01;
		textureStageState.m_BumpEnvMat10 = m10;
		textureStageState.m_BumpEnvMat11 = m11;
	}
}

//-----------------------------------------------------------------------------
// Sets the actual matrix state
//-----------------------------------------------------------------------------
void CShaderAPIDx11::UpdateMatrixTransform( TransformType_t type )
{
	const int textureMatrix = m_CurrStack - MATERIAL_TEXTURE0;
	if (( textureMatrix >= 0 ) && (textureMatrix < NUM_TEXTURE_TRANSFORMS))
	{
		// NOTE: Flush shouldn't happen here because we
		// expect that texture transforms will be set within the shader

		// FIXME: We only want to use D3DTTFF_COUNT3 for cubemaps
		// D3DTFF_COUNT2 is used for non-cubemaps. Of course, if there's
		// no performance penalty for COUNT3, we should just use that.
		const D3DTEXTURETRANSFORMFLAGS transformFlags =
			(type == TRANSFORM_IS_IDENTITY) ? D3DTTFF_DISABLE : D3DTTFF_COUNT3;

		if (TextureStage(textureMatrix).m_TextureTransformFlags != transformFlags )
		{
			SetTextureStageState( textureMatrix, D3DTSS_TEXTURETRANSFORMFLAGS, transformFlags );
			TextureStage(textureMatrix).m_TextureTransformFlags = transformFlags;
		}
	}

	MarkMatrixTransformChanged( type );

	// dimhotepus: No fixed function texture transforms in D3D11.
}

//-----------------------------------------------------------------------------
// dimhotepus: The part of UpdateMatrixTransform without device calls: marks the
// current matrix changed for the next commit and updates what depends on it.
//-----------------------------------------------------------------------------
void CShaderAPIDx11::MarkMatrixTransformChanged( TransformType_t type )
{
	m_DynamicState.m_TransformType[m_CurrStack] = size_cast<unsigned char>( type );
	m_DynamicState.m_TransformChanged[m_CurrStack] = STATE_CHANGED;

#ifndef NDEBUG
	// Store off the board state
	static_assert( std::is_trivially_copyable_v<DirectX::XMMATRIX>,
		"memcpy below needs a trivially copyable matrix." );
	const DirectX::XMMATRIX *const pSrc = &GetTransform(m_CurrStack);
	DirectX::XMMATRIX *const pDst = &m_DynamicState.m_Transform[m_CurrStack];
//	Assert( *pSrc != *pDst );
	memcpy( pDst, pSrc, sizeof(DirectX::XMMATRIX) );
#endif

	if ( m_CurrStack == MATERIAL_VIEW )
	{
		CacheWorldSpaceCameraPosition();
	}

	if ( m_CurrStack == MATERIAL_PROJECTION )
	{
		CachePolyOffsetProjectionMatrix();
	}

	// Any time the view or projection matrix changes, the user clip planes need recomputing....
	// Assuming we're not overriding the user clip transform
	if ( ( m_CurrStack == MATERIAL_PROJECTION ) ||
		 ( ( m_CurrStack == MATERIAL_VIEW ) && ( !m_DynamicState.m_bUserClipTransformOverride ) ) )
	{
		MarkAllUserClipPlanesDirty();
	}
}

//--------------------------------------------------------------------------------
// deformations
//--------------------------------------------------------------------------------
void CShaderAPIDx11::PushDeformation( DeformationBase_t const *pDef )
{
	Assert( m_pDeformationStackPtr > m_DeformationStack );
	// dimhotepus: Checked in release too, the stack grows down from its end.
	if ( m_pDeformationStackPtr > m_DeformationStack )
	{
		--m_pDeformationStackPtr;
		m_pDeformationStackPtr->m_nDeformationType = pDef->m_eType;

		switch( pDef->m_eType )
		{
			case DEFORMATION_CLAMP_TO_BOX_IN_WORLDSPACE:
			{
				BoxDeformation_t const *pBox = static_cast< const BoxDeformation_t *>( pDef );
				static_assert( sizeof( m_pDeformationStackPtr->m_flDeformationParameters ) >= 16 * sizeof( float ),
					"Box deformation has 16 parameters." );
				static_assert( sizeof( Vector ) == 3 * sizeof( float ), "Vector is xyz." );
				m_pDeformationStackPtr->m_nNumParameters = 16;
				// dimhotepus: Four float4 rows, member by member.  It copied 16 floats
				// from the struct start, which is m_eType: the parameters were one
				// float off (ApplyDeformation reads the clamp box from rows 2 and 3).
				float *pParams = m_pDeformationStackPtr->m_flDeformationParameters;
				const auto copyRow = [&pParams]( const Vector &xyz, const float &w )
				{
					memcpy( pParams, &xyz, 3 * sizeof( float ) );
					memcpy( pParams + 3, &w, sizeof( float ) );
					pParams += 4;
				};
				copyRow( pBox->m_SourceMins, pBox->m_flPad0 );
				copyRow( pBox->m_SourceMaxes, pBox->m_flPad1 );
				copyRow( pBox->m_ClampMins, pBox->m_flPad2 );
				copyRow( pBox->m_ClampMaxes, pBox->m_flPad3 );
			}
			break;

			default:
				Assert( 0 );
				// dimhotepus: No parameters, was the previous entry's count.
				m_pDeformationStackPtr->m_nNumParameters = 0;
		}
		return;
	}

	static std::atomic_bool s_bWarned{ false };
	if ( !s_bWarned.exchange( true ) )
	{
		Warning( "PushDeformation: more than %d deformations pushed, extra ignored.\n",
			DEFORMATION_STACK_DEPTH );
	}
	++m_nDeformationOverflowCount;
}

void CShaderAPIDx11::PopDeformation( )
{
	// dimhotepus: A push which overflowed pushed nothing, its pop pops nothing.
	// Underflow is checked in release too.
	if ( m_nDeformationOverflowCount == 0 )
	{
		Assert( m_pDeformationStackPtr != m_DeformationStack + DEFORMATION_STACK_DEPTH );
		if ( m_pDeformationStackPtr != m_DeformationStack + DEFORMATION_STACK_DEPTH )
			++m_pDeformationStackPtr;
		return;
	}

	--m_nDeformationOverflowCount;
}

intp CShaderAPIDx11::GetNumActiveDeformations( void ) const
{
	return ( m_DeformationStack + DEFORMATION_STACK_DEPTH ) - m_pDeformationStackPtr;
}

// for shaders to set vertex shader constants. returns a packed state which can be used to set the dynamic combo
int CShaderAPIDx11::GetPackedDeformationInformation( int nMaskOfUnderstoodDeformations,
													 float *pConstantValuesOut,
													 int nBufferSize,
													 int nMaximumDeformations,
													 int *pDefCombosOut ) const
{
	int nCombosFound = 0;
	// dimhotepus: Negative sizes are 0.  pDefCombosOut holds nMaximumDeformations
	// entries: more understood deformations wrote past it.
	const int nMaxCombos = std::max( nMaximumDeformations, 0 );
	memset( pDefCombosOut, 0, sizeof( pDefCombosOut[0] ) * nMaxCombos );
	size_t nRemainingBufferSize = static_cast<size_t>( std::max( nBufferSize, 0 ) );

	for( const Deformation_t *i = m_DeformationStack + DEFORMATION_STACK_DEPTH -1;
		i >= m_pDeformationStackPtr && nCombosFound < nMaxCombos; i-- )
	{
		int nFloatsOut = 4 * ( ( i->m_nNumParameters + 3 )>> 2 );
		if ( 
			( ( 1 << i->m_nDeformationType )  & nMaskOfUnderstoodDeformations ) &&
			( nRemainingBufferSize >= ( nFloatsOut * sizeof( float ) ) ) )
		{
			memcpy( pConstantValuesOut, i->m_flDeformationParameters, nFloatsOut * sizeof( float ) );
			pConstantValuesOut += nFloatsOut;
			nRemainingBufferSize -= nFloatsOut * sizeof( float );
			( *pDefCombosOut++ ) = i->m_nDeformationType;
			nCombosFound++;
		}
	}
	return nCombosFound;
}

void CShaderAPIDx11::PushMatrix()
{
	// NOTE: No matrix transform update needed here.
	m_pMatrixStack[m_CurrStack]->Push();
}

void CShaderAPIDx11::PopMatrix()
{
	// dimhotepus: Pop also while deactivated (MatrixIsChanging is false then,
	// the device isn't touched).  PushMatrix always pushes: every Push / Pop
	// pair while occluded / recovering from a GPU reset left a level (64 bytes,
	// unbounded) and the stack out of step with the material system's.
	const bool bChanging = MatrixIsChanging();	// Flushes first when changing.
	m_pMatrixStack[m_CurrStack]->Pop();
	if ( bChanging )
	{
		UpdateMatrixTransform();
	}
	else
	{
		// Deactivated: no device calls, but the top changed, so the first draw
		// after reactivation must commit it.
		MarkMatrixTransformChanged( TRANSFORM_IS_GENERAL );
	}
}

void CShaderAPIDx11::LoadIdentity( )
{
	if (MatrixIsChanging(TRANSFORM_IS_IDENTITY))
	{
		m_pMatrixStack[m_CurrStack]->LoadIdentity( );
		UpdateMatrixTransform( TRANSFORM_IS_IDENTITY );
	}
}

void CShaderAPIDx11::LoadCameraToWorld( )
{
	if (MatrixIsChanging(TRANSFORM_IS_CAMERA_TO_WORLD))
	{
		// could just use the transpose instead, if we know there's no scale
		DirectX::XMMATRIX inv{ DirectX::XMMatrixInverse( nullptr, GetTransform(MATERIAL_VIEW) ) };

		// Kill translation
		inv.r[3] = DirectX::XMVectorPermute
		<
			DirectX::XM_PERMUTE_1X,
			DirectX::XM_PERMUTE_1Y,
			DirectX::XM_PERMUTE_1Z,
			DirectX::XM_PERMUTE_0W
		>( inv.r[3], Four_Zeros );
		// inv.r[3].m128_f32[0] = inv.r[3].m128_f32[1] = inv.r[3].m128_f32[2] = 0.0F;

		m_pMatrixStack[m_CurrStack]->LoadMatrix( inv );
		UpdateMatrixTransform( TRANSFORM_IS_CAMERA_TO_WORLD );
	}
}

void CShaderAPIDx11::LoadMatrix( float *m )
{
	// Check for identity...
	if ( (fabs(m[0] - 1.0f) < 1e-3) && (fabs(m[5] - 1.0f) < 1e-3) && (fabs(m[10] - 1.0f) < 1e-3) && (fabs(m[15] - 1.0f) < 1e-3) &&
		 (fabs(m[1]) < 1e-3)  && (fabs(m[2]) < 1e-3)  && (fabs(m[3]) < 1e-3) &&
		 (fabs(m[4]) < 1e-3)  && (fabs(m[6]) < 1e-3)  && (fabs(m[7]) < 1e-3) &&
		 (fabs(m[8]) < 1e-3)  && (fabs(m[9]) < 1e-3)  && (fabs(m[11]) < 1e-3) &&
		 (fabs(m[12]) < 1e-3) && (fabs(m[13]) < 1e-3) && (fabs(m[14]) < 1e-3) )
	{
		LoadIdentity();
		return;
	}

	if (MatrixIsChanging())
	{
		m_pMatrixStack[m_CurrStack]->LoadMatrix( DirectX::XMMATRIX{ m } );
		UpdateMatrixTransform();
	}
}

void CShaderAPIDx11::LoadBoneMatrix( int boneIndex, const float *m )
{
	if ( IsDeactivated() )	
		return;

	memcpy( m_boneMatrix[boneIndex].Base(), m, sizeof(float)*12 );
	if ( boneIndex > m_maxBoneLoaded )
	{
		m_maxBoneLoaded = boneIndex;
	}
	if ( boneIndex == 0 )
	{
		MatrixMode( MATERIAL_MODEL );
		VMatrix transposeMatrix;
		transposeMatrix.Init( *(const matrix3x4_t *)m );
		MatrixTranspose( transposeMatrix, transposeMatrix );
		LoadMatrix( (float*)transposeMatrix.m );
	}
}

void CShaderAPIDx11::MultMatrix( float *m )
{
	if (MatrixIsChanging())
	{
		m_pMatrixStack[m_CurrStack]->MultiplyMatrix( DirectX::XMMATRIX{ m } );
		UpdateMatrixTransform();
	}
}

void CShaderAPIDx11::MultMatrixLocal( float *m )
{
	if (MatrixIsChanging())
	{
		m_pMatrixStack[m_CurrStack]->MultiplyMatrixLocal( DirectX::XMMATRIX{ m } );
		UpdateMatrixTransform();
	}
}

void CShaderAPIDx11::Rotate( float angle, float x, float y, float z )
{
	if (MatrixIsChanging())
	{
		DirectX::XMVECTOR axis( DirectX::XMVectorSet( x, y, z, 0.0f ) );
		m_pMatrixStack[m_CurrStack]->RotateAxisLocal( axis, M_PI_F * angle / 180.0f );
		UpdateMatrixTransform();
	}
}

void CShaderAPIDx11::Translate( float x, float y, float z )
{
	if (MatrixIsChanging())
	{
		m_pMatrixStack[m_CurrStack]->TranslateLocal( x, y, z );
		UpdateMatrixTransform();
	}
}

void CShaderAPIDx11::Scale( float x, float y, float z )
{
	if (MatrixIsChanging())
	{
		m_pMatrixStack[m_CurrStack]->ScaleLocal( x, y, z );
		UpdateMatrixTransform();
	}
}

void CShaderAPIDx11::ScaleXY( float x, float y )
{
	if (MatrixIsChanging())
	{
		m_pMatrixStack[m_CurrStack]->ScaleLocal( x, y, 1.0f );
		UpdateMatrixTransform();
	}
}

void CShaderAPIDx11::Ortho( double left, double top, double right, double bottom, double zNear, double zFar )
{
	if (MatrixIsChanging())
	{
		// FIXME: This is being used incorrectly! Should read:
		// matrix = XMMatrixOrthographicOffCenterRH( left, right, bottom, top, zNear, zFar );
		// Which is certainly why we need these extra -1 scales in y. Bleah

		// NOTE: The camera can be imagined as the following diagram:
		//		/z
		//	   /
		//	  /____ x	Z is going into the screen
		//	  |
		//	  |
		//	  |y
		//
		// (0,0,z) represents the upper-left corner of the screen.
		// Our projection transform needs to transform from this space to a LH coordinate
		// system that looks thusly:
		// 
		//	y|  /z
		//	 | /
		//	 |/____ x	Z is going into the screen
		//
		// Where x,y lies between -1 and 1, and z lies from 0 to 1
		// This is because the viewport transformation from projection space to pixels
		// introduces a -1 scale in the y coordinates
//		matrix = XMMatrixOrthographicOffCenterLH( left, right, bottom, top, zNear, zFar );

		DirectX::XMMATRIX matrix = DirectX::XMMatrixOrthographicOffCenterRH( left, right, top, bottom, zNear, zFar );
		m_pMatrixStack[m_CurrStack]->MultiplyMatrixLocal( matrix );
		Assert( m_CurrStack == MATERIAL_PROJECTION );
		UpdateMatrixTransform();
	}
}

void CShaderAPIDx11::PerspectiveX( double fovx, double aspect, double zNear, double zFar )
{
	if (MatrixIsChanging())
	{
		float width = 2 * zNear * tanf( fovx * M_PI_F / 360.0F );
		float height = width / aspect;
		Assert( m_CurrStack == MATERIAL_PROJECTION );
		DirectX::XMMATRIX rh = DirectX::XMMatrixPerspectiveRH( width, height, zNear, zFar );
		m_pMatrixStack[m_CurrStack]->MultiplyMatrixLocal( rh );
		UpdateMatrixTransform();
	}
}

void CShaderAPIDx11::PerspectiveOffCenterX( double fovx, double aspect, double zNear, double zFar, double bottom, double top, double left, double right )
{
	if (MatrixIsChanging())
	{
		float width = 2 * zNear * tanf( fovx * M_PI_F / 360.0F );
		float height = width / aspect;

		// bottom, top, left, right are 0..1 so convert to -1..1
		float flFrontPlaneLeft   = -(width/2.0f)  * (1.0f - left)   + left   * (width/2.0f);
		float flFrontPlaneRight  = -(width/2.0f)  * (1.0f - right)  + right  * (width/2.0f);
		float flFrontPlaneBottom = -(height/2.0f) * (1.0f - bottom) + bottom * (height/2.0f);
		float flFrontPlaneTop    = -(height/2.0f) * (1.0f - top)    + top    * (height/2.0f);

		Assert( m_CurrStack == MATERIAL_PROJECTION );
		DirectX::XMMATRIX rh = DirectX::XMMatrixPerspectiveOffCenterRH( flFrontPlaneLeft, flFrontPlaneRight, flFrontPlaneBottom, flFrontPlaneTop, zNear, zFar );
		m_pMatrixStack[m_CurrStack]->MultiplyMatrixLocal( rh );
		UpdateMatrixTransform();
	}
}

void CShaderAPIDx11::PickMatrix( int x, int y, int width, int height )
{
	if (MatrixIsChanging())
	{
		Assert( m_CurrStack == MATERIAL_PROJECTION );

		// This is going to create a matrix to append to the standard projection.
		// Projection space goes from -1 to 1 in x and y. This matrix we append
		// will transform the pick region to -1 to 1 in projection space
		ShaderViewport_t viewport;
		GetViewports( &viewport, 1 );
		
		int vx = viewport.m_nTopLeftX;
		int vy = viewport.m_nTopLeftX;
		int vwidth = viewport.m_nWidth;
		int vheight = viewport.m_nHeight;

		// Compute the location of the pick region in projection space...
		float px = 2.0f * (float)(x - vx) / (float)vwidth - 1;
		float py = 2.0f * (float)(y - vy)/ (float)vheight - 1;
		float pw = 2.0f * (float)width / (float)vwidth;
		float ph = 2.0f * (float)height / (float)vheight;

		// we need to translate (px, py) to the origin
		// and scale so (pw,ph) -> (2, 2)
		DirectX::XMMATRIX matrix = DirectX::XMMatrixIdentity();
		matrix.r[0] = DirectX::XMVectorSetX( matrix.r[0], 2.0f / pw );
		matrix.r[1] = DirectX::XMVectorSetY( matrix.r[1], 2.0f / ph );
		matrix.r[3] = DirectX::XMVectorSetX( matrix.r[3], -2.0f * px / pw );
		matrix.r[3] = DirectX::XMVectorSetY( matrix.r[3], -2.0f * py / ph );

		m_pMatrixStack[m_CurrStack]->MultiplyMatrixLocal( matrix );
		UpdateMatrixTransform();
	}
}

void CShaderAPIDx11::GetMatrix( MaterialMatrixMode_t matrixMode, float *dst )
{
	memcpy( dst, &GetTransform(matrixMode), sizeof(DirectX::XMMATRIX) );
}

//-----------------------------------------------------------------------------
// Did a transform change?
//-----------------------------------------------------------------------------
inline bool CShaderAPIDx11::VertexShaderTransformChanged( int i )
{
	return (m_DynamicState.m_TransformChanged[i] & STATE_CHANGED_VERTEX_SHADER) != 0;
}

const DirectX::XMMATRIX& CShaderAPIDx11::GetProjectionMatrix( void )
{
	bool bUsingZBiasProjectionMatrix = 
		!g_pHardwareConfig->Caps().m_ZBiasAndSlopeScaledDepthBiasSupported &&
		( m_SnapshotTable.CurrentSnapshot() != -1 ) &&
		m_SnapshotTable.CurrentShadowState() &&
		m_SnapshotTable.CurrentShadowState()->m_ZBias;

	if ( !m_DynamicState.m_FastClipEnabled )
	{
		if ( bUsingZBiasProjectionMatrix )
			return m_CachedPolyOffsetProjectionMatrix;

		return GetTransform( MATERIAL_PROJECTION );
	}
	
	if ( bUsingZBiasProjectionMatrix )
		return m_CachedFastClipPolyOffsetProjectionMatrix;

	return m_CachedFastClipProjectionMatrix;
}

void CShaderAPIDx11::SetVertexShaderViewProj()
{
	//GLM_FUNC;
	//GLMPRINTF(( ">-M- SetVertexShaderViewProj" ));
	
	if (g_pHardwareConfig->Caps().m_SupportsPixelShaders)
	{
		// show work
		DirectX::XMMATRIX matView		= GetTransform(MATERIAL_VIEW);
		DirectX::XMMATRIX matProj		= GetProjectionMatrix();
		DirectX::XMMATRIX transpose	= matView * matProj;
			
		//printmat4x4( "matView", (float*)&matView );
		//printmat4x4( "matProj", (float*)&matProj );
		//printmat4x4( "result (view * proj) pre-transpose", (float*)&transpose );

		transpose = DirectX::XMMatrixTranspose( transpose );

		#if 0	// turned off while we try to do fixup-Y in shader translate
			if (IsPosix())			// flip all shader projection matrices for Y on GL since you can't have an upside-down viewport specification
			{
				// flip Y
				transpose._21 *= -1.0f;
				transpose._22 *= -1.0f;
				transpose._23 *= -1.0f;
				transpose._24 *= -1.0f;
			}
		#endif
			
		//printmat4x4( "result (view * proj) post-transpose", (float*)&transpose );
		
		SetVertexShaderConstant( VERTEX_SHADER_VIEWPROJ, reinterpret_cast<float*>(&transpose.r[0]), 4 );

		// If we're doing FastClip, the above viewproj matrix won't work well for
		// vertex shaders which compute projPos.z, hence we'll compute a more useful
		// viewproj and put the third row of it in another constant
		transpose = GetTransform( MATERIAL_VIEW ) * GetTransform( MATERIAL_PROJECTION ); // Get the non-FastClip projection matrix
		transpose = DirectX::XMMatrixTranspose( transpose );

		SetVertexShaderConstant( VERTEX_SHADER_VIEWPROJ_THIRD_ROW, reinterpret_cast<float*>(&transpose.r[2]), 1 );
	}
	//GLMPRINTF(( "<-M- SetVertexShaderViewProj" ));
}

void CShaderAPIDx11::SetVertexShaderModelViewProjAndModelView( void )
{
	//GLM_FUNC;
	//GLMPRINTF(( ">-M- SetVertexShaderModelViewProjAndModelView" ));
	
	if (g_pHardwareConfig->Caps().m_SupportsPixelShaders)
	{
		// show work
		DirectX::XMMATRIX matModel	= GetTransform(MATERIAL_MODEL);
		DirectX::XMMATRIX matView		= GetTransform(MATERIAL_VIEW);
		DirectX::XMMATRIX matProj		= GetProjectionMatrix();
			
		DirectX::XMMATRIX modelView = matModel * matView;
		DirectX::XMMATRIX transpose = modelView * matProj;
			
		//printmat4x4( "matModel", (float*)&matModel );
		//printmat4x4( "matView", (float*)&matView );
		//printmat4x4( "matProj", (float*)&matProj );
		//printmat4x4( "result (model * view * proj) pre-transpose", (float*)&transpose );

		transpose = DirectX::XMMatrixTranspose( transpose );
		
		#if 0	// turned off while we try to do fixup-Y in shader translate
			if (IsPosix())			// flip all shader projection matrices for Y on GL since you can't have an upside-down viewport specification
			{
				// flip Y
				transpose._21 *= -1.0f;
				transpose._22 *= -1.0f;
				transpose._23 *= -1.0f;
				transpose._24 *= -1.0f;
			}
		#endif
		
		SetVertexShaderConstant( VERTEX_SHADER_MODELVIEWPROJ, reinterpret_cast<float*>(&transpose.r[0]), 4 );

		// If we're doing FastClip, the above modelviewproj matrix won't work well for
		// vertex shaders which compute projPos.z, hence we'll compute a more useful
		// modelviewproj and put the third row of it in another constant
		transpose = modelView * GetTransform( MATERIAL_PROJECTION ); // Get the non-FastClip projection matrix
		transpose = DirectX::XMMatrixTranspose( transpose );

		SetVertexShaderConstant( VERTEX_SHADER_MODELVIEWPROJ_THIRD_ROW, reinterpret_cast<float*>(&transpose.r[2]), 1 );
	}
	
	//GLMPRINTF(( "<-M- SetVertexShaderModelViewProjAndModelView" ));
}

void CShaderAPIDx11::UpdateVertexShaderMatrix( int iMatrix )
{
	//GLM_FUNC;
	if ( iMatrix == 0 )
	{
		int matrix = MATERIAL_MODEL;
		if (VertexShaderTransformChanged(matrix))
		{
			int vertexShaderConstant = VERTEX_SHADER_MODEL + iMatrix * 3;

			// Put the transform into the vertex shader constants...
			DirectX::XMMATRIX transpose = DirectX::XMMatrixTranspose( GetTransform(matrix) );
			SetVertexShaderConstant( vertexShaderConstant, reinterpret_cast<float*>(&transpose.r[0]), 3 );

			// clear the change flag
			m_DynamicState.m_TransformChanged[matrix] &= ~STATE_CHANGED_VERTEX_SHADER;
		}
	}
	else
	{
		SetVertexShaderConstant( VERTEX_SHADER_MODEL + iMatrix, m_boneMatrix[iMatrix].Base(), 3 );
	}
}

void CShaderAPIDx11::SetVertexShaderStateSkinningMatrices()
{
	//GLM_FUNC;
	// casting from 4x3 matrices to a 4x4 DirectX::XMMATRIX, need 4 floats of overflow
	// get the first one from the MATERIAL_MODEL matrix stack
	DirectX::XMMATRIX result = DirectX::XMMatrixTranspose( GetTransform( MATERIAL_MODEL ) );
	memcpy( m_boneMatrix[0].Base(), result.r, 12 * sizeof(float) );

	m_maxBoneLoaded++;
	int matricesLoaded = max( 1, m_maxBoneLoaded );
	m_maxBoneLoaded = 0;

	m_DynamicState.m_TransformChanged[MATERIAL_MODEL] &= ~STATE_CHANGED_VERTEX_SHADER;
	SetVertexShaderConstant( VERTEX_SHADER_MODEL, m_boneMatrix[0].Base(), matricesLoaded * 3, true );

	// ###OSX### punting on OSX for now		
#if defined( DX_TO_GL_ABSTRACTION ) && !defined( OSX )
	Dx9Device()->SetMaxUsedVertexShaderConstantsHint( VERTEX_SHADER_MODEL + ( matricesLoaded * 3 ) );
#endif

}

//-----------------------------------------------------------------------------
// Commits vertex shader transforms that can change on a per pass basis
//-----------------------------------------------------------------------------
void CShaderAPIDx11::CommitPerPassVertexShaderTransforms()
{
	//GLMPRINTF(( ">-M- CommitPerPassVertexShaderTransforms" ));
	Assert( g_pHardwareConfig->Caps().m_SupportsPixelShaders );

	bool projChanged = VertexShaderTransformChanged( MATERIAL_PROJECTION );
	//projChanged = true;	//only for debug
	if ( projChanged )
	{
		//GLMPRINTF(( "-M- projChanged=true in CommitPerPassVertexShaderTransforms" ));
		SetVertexShaderViewProj();
		SetVertexShaderModelViewProjAndModelView();

		// Clear change flags
		m_DynamicState.m_TransformChanged[MATERIAL_PROJECTION] &= ~STATE_CHANGED_VERTEX_SHADER;
	}
	else
	{		
		//GLMPRINTF(( "-M- projChanged=false in CommitPerPassVertexShaderTransforms" ));
	}

	//GLMPRINTF(( "<-M- CommitPerPassVertexShaderTransforms" ));
}

//-----------------------------------------------------------------------------
// Commits vertex shader transforms
//-----------------------------------------------------------------------------
void CShaderAPIDx11::CommitVertexShaderTransforms()
{
	//GLMPRINTF(( ">-M- CommitVertexShaderTransforms" ));

	Assert( g_pHardwareConfig->Caps().m_SupportsPixelShaders );

	bool viewChanged = VertexShaderTransformChanged(MATERIAL_VIEW);
	bool projChanged = VertexShaderTransformChanged(MATERIAL_PROJECTION);
	bool modelChanged = VertexShaderTransformChanged(MATERIAL_MODEL) && (m_DynamicState.m_NumBones < 1);

	//GLMPRINTF(( "-M-     viewChanged=%s  projChanged=%s  modelChanged = %s in CommitVertexShaderTransforms", viewChanged?"Y":"N",projChanged?"Y":"N",modelChanged?"Y":"N" ));
	if (viewChanged)
	{
		//GLMPRINTF(( "-M-       viewChanged --> UpdateVertexShaderFogParams" ));
		UpdateVertexShaderFogParams();
	}

	if( viewChanged || projChanged )
	{
		// NOTE: We have to deal with fast-clip *before* 
		//GLMPRINTF(( "-M-       viewChanged||projChanged --> SetVertexShaderViewProj" ));
		SetVertexShaderViewProj();
	}

	if( viewChanged || modelChanged || projChanged )
	{
		//GLMPRINTF(( "-M-       viewChanged||projChanged||modelChanged --> SetVertexShaderModelViewProjAndModelView" ));
		SetVertexShaderModelViewProjAndModelView();
	}

	if( modelChanged && m_DynamicState.m_NumBones < 1 )
	{
		UpdateVertexShaderMatrix( 0 );
	}

	// Clear change flags
	m_DynamicState.m_TransformChanged[MATERIAL_MODEL]		&= ~STATE_CHANGED_VERTEX_SHADER;
	m_DynamicState.m_TransformChanged[MATERIAL_VIEW]		&= ~STATE_CHANGED_VERTEX_SHADER;
	m_DynamicState.m_TransformChanged[MATERIAL_PROJECTION]	&= ~STATE_CHANGED_VERTEX_SHADER;

	//GLMPRINTF(( "<-M- CommitVertexShaderTransforms" ));
}

void CShaderAPIDx11::SetSkinningMatrices()
{
	LOCK_SHADERAPI();
	Assert( m_pMaterial );

	if ( m_DynamicState.m_NumBones == 0 )
	{
		// ###OSX### punting on OSX for now
#if defined( DX_TO_GL_ABSTRACTION ) && !defined( OSX)
		Dx9Device()->SetMaxUsedVertexShaderConstantsHint( VERTEX_SHADER_BONE_TRANSFORM( 0 ) + 3 );
#endif
		return;
	}
	
	// dimhotepus: D3D11 has no fixed function, always vertex shaders.
	SetVertexShaderStateSkinningMatrices();
}

inline bool CShaderAPIDx11::VertexShaderLightingChanged( int i )
{
	return (m_DynamicState.m_LightChanged[i] & STATE_CHANGED_VERTEX_SHADER) != 0;
}

inline bool CShaderAPIDx11::VertexShaderLightingEnableChanged( int i )
{
	return (m_DynamicState.m_LightEnableChanged[i] & STATE_CHANGED_VERTEX_SHADER) != 0;
}

VertexShaderLightTypes_t CShaderAPIDx11::ComputeLightType( int i ) const
{
	if (!m_DynamicState.m_LightEnable[i])
		return LIGHT_NONE;

	switch( m_DynamicState.m_Lights[i].Type )
	{
	case D3DLIGHT_POINT:
		return LIGHT_POINT;

	case D3DLIGHT_DIRECTIONAL:
		return LIGHT_DIRECTIONAL;

	case D3DLIGHT_SPOT:
		return LIGHT_SPOT;

	default:
		break;
	}

	Assert(0);
	return LIGHT_NONE;
}

void CShaderAPIDx11::SortLights( int* index )
{
	m_DynamicState.m_NumLights = 0;

	for (int i = 0; i < MAX_NUM_LIGHTS; ++i)
	{
		VertexShaderLightTypes_t type = ComputeLightType(i);	// returns LIGHT_NONE if the light is disabled
		int j = m_DynamicState.m_NumLights;
		if (type != LIGHT_NONE)
		{
			while ( --j >= 0 )
			{
				if (m_DynamicState.m_LightType[j] <= type)
					break;

				// shift...
				m_DynamicState.m_LightType[j+1] = m_DynamicState.m_LightType[j];
				index[j+1] = index[j];
			}
			++j;

			m_DynamicState.m_LightType[j] = type;
			index[j] = i;

			++m_DynamicState.m_NumLights;
		}
	}
}

//-----------------------------------------------------------------------------
// Vertex Shader lighting
//-----------------------------------------------------------------------------
void CShaderAPIDx11::CommitVertexShaderLighting()
{
	// If nothing changed, then don't bother. Otherwise, reload...
	int i;
	for ( i = 0; i < MAX_NUM_LIGHTS; ++i )
	{
		if (VertexShaderLightingChanged(i) || VertexShaderLightingEnableChanged(i))
			break;
	}

	// Yeah baby
	if ( i == MAX_NUM_LIGHTS )
		return;

	// First, gotta sort the lights by their type
	int lightIndex[MAX_NUM_LIGHTS];
	memset( lightIndex, 0, sizeof( lightIndex ) );
	SortLights( lightIndex );

	// Clear the lighting enable flags
	for ( i = 0; i < MAX_NUM_LIGHTS; ++i )
	{
		m_DynamicState.m_LightEnableChanged[i] &= ~STATE_CHANGED_VERTEX_SHADER;
		m_DynamicState.m_LightChanged[i] &= ~STATE_CHANGED_VERTEX_SHADER;
	}

	bool bAtLeastDX90 = g_pHardwareConfig->GetDXSupportLevel() >= 90; 

	// Set the lighting state
	for ( i = 0; i < m_DynamicState.m_NumLights; ++i )
	{
		D3DLIGHT& light = m_DynamicState.m_Lights[lightIndex[i]];

		Vector4D lightState[5];

		// The first one is the light color (and light type code on DX9)
		float w = (light.Type == D3DLIGHT_DIRECTIONAL) && bAtLeastDX90 ? 1.0f : 0.0f;
		lightState[0].Init( light.Diffuse.r, light.Diffuse.g, light.Diffuse.b, w);

		// The next constant holds the light direction (and light type code on DX9)
		w = (light.Type == D3DLIGHT_SPOT) && bAtLeastDX90 ? 1.0f : 0.0f;
		lightState[1].Init( light.Direction.x, light.Direction.y, light.Direction.z, w );

		// The next constant holds the light position
		lightState[2].Init( light.Position.x, light.Position.y, light.Position.z, 1.0f );

		// The next constant holds exponent, stopdot, stopdot2, 1 / (stopdot - stopdot2)
		if (light.Type == D3DLIGHT_SPOT)
		{
			float stopdot = cosf( light.Theta * 0.5f );
			float stopdot2 = cosf( light.Phi * 0.5f );
			float oodot = (stopdot > stopdot2) ? 1.0f / (stopdot - stopdot2) : 0.0f;
			lightState[3].Init( light.Falloff, stopdot, stopdot2, oodot );
		}
		else
		{
			lightState[3].Init( 0, 1, 1, 1 );
		}

		// The last constant holds attenuation0, attenuation1, attenuation2
		lightState[4].Init( light.Attenuation0, light.Attenuation1, light.Attenuation2, 0.0f );

		// Set the state
		SetVertexShaderConstant( VERTEX_SHADER_LIGHTS + i * 5, lightState[0].Base(), 5 );
	}

	if ( g_pHardwareConfig->NumIntegerVertexShaderConstants() > 0 && g_pHardwareConfig->NumBooleanVertexShaderConstants() > 0 )
	{
		// Vertex Shader loop counter for number of lights (Only the .x component is used by our shaders) 
		// .x is the iteration count, .y is the initial value and .z is the increment step 
		int nLoopControl[4] = {m_DynamicState.m_NumLights, 0, 1, 0};
		SetIntegerVertexShaderConstant( 0, nLoopControl, 1 );

		// Enable lights using vertex shader static flow control
		int nLightEnable[VERTEX_SHADER_LIGHT_ENABLE_BOOL_CONST_COUNT] = {0, 0, 0, 0};
		for ( i = 0; i < m_DynamicState.m_NumLights; ++i )
		{
			nLightEnable[i] = 1;
		}

		SetBooleanVertexShaderConstant( VERTEX_SHADER_LIGHT_ENABLE_BOOL_CONST, nLightEnable, VERTEX_SHADER_LIGHT_ENABLE_BOOL_CONST_COUNT );
	}
}

//-----------------------------------------------------------------------------
// Set the pixel shader constants for lights
//-----------------------------------------------------------------------------
void CShaderAPIDx11::CommitPixelShaderLighting( int pshReg )
{
#ifndef NDEBUG
	[[maybe_unused]] char const *materialName = m_pMaterial->GetName();
#endif

	// First, gotta sort the lights by their type
	int lightIndex[MAX_NUM_LIGHTS];
	SortLights( lightIndex );

	// Offset to create a point light from directional
	constexpr float fFarAway = 10000.0f;

	// Total pixel shader lighting state for four lights
	Vector4D lightState[6];
	for ( int i = 0; i < 6; i++ )
		lightState[i].Init();

	int nNumLights = m_DynamicState.m_NumLights;
	if ( nNumLights > 0  )
	{
		D3DLIGHT *light = &m_DynamicState.m_Lights[lightIndex[0]];
		lightState[0].Init( light->Diffuse.r, light->Diffuse.g, light->Diffuse.b, 0.0f );

		if ( light->Type == D3DLIGHT_DIRECTIONAL )
		{
			Vector vDir(light->Direction.x, light->Direction.y, light->Direction.z );
			Vector vPos = m_DynamicState.m_vLightingOrigin - vDir * fFarAway;
			lightState[1].Init( vPos.x,  vPos.y,  vPos.z, 0.0f );
		}
		else
		{
			lightState[1].Init( light->Position.x,  light->Position.y,  light->Position.z, 0.0f );
		}

		if ( nNumLights > 1 )															// At least two lights
		{
			light = &m_DynamicState.m_Lights[lightIndex[1]];
			lightState[2].Init( light->Diffuse.r, light->Diffuse.g, light->Diffuse.b, 0.0f );

			if ( light->Type == D3DLIGHT_DIRECTIONAL )
			{
				Vector vDir(light->Direction.x, light->Direction.y, light->Direction.z );
				Vector vPos = m_DynamicState.m_vLightingOrigin - vDir * fFarAway;
				lightState[3].Init( vPos.x,  vPos.y,  vPos.z, 0.0f );
			}
			else
			{
				lightState[3].Init( light->Position.x,  light->Position.y,  light->Position.z, 0.0f );
			}

			if ( nNumLights > 2 )														// At least three lights
			{
				light = &m_DynamicState.m_Lights[lightIndex[2]];
				lightState[4].Init( light->Diffuse.r,   light->Diffuse.g,   light->Diffuse.b, 0.0f );

				if ( light->Type == D3DLIGHT_DIRECTIONAL )
				{
					Vector vDir(light->Direction.x, light->Direction.y, light->Direction.z );
					Vector vPos = m_DynamicState.m_vLightingOrigin - vDir * fFarAway;
					lightState[5].Init( vPos.x,  vPos.y,  vPos.z, 0.0f );
				}
				else
				{
					lightState[5].Init( light->Position.x,  light->Position.y,  light->Position.z, 0.0f );
				}

				if ( nNumLights > 3 )													// At least four lights (our current max)
				{
					light = &m_DynamicState.m_Lights[lightIndex[3]];		// Spread 4th light's constants across w components
					lightState[0].w = light->Diffuse.r;
					lightState[1].w = light->Diffuse.g;
					lightState[2].w = light->Diffuse.b;

					if ( light->Type == D3DLIGHT_DIRECTIONAL )
					{
						Vector vDir(light->Direction.x, light->Direction.y, light->Direction.z );
						Vector vPos = m_DynamicState.m_vLightingOrigin - vDir * fFarAway;
						lightState[3].w = vPos.x;
						lightState[4].w = vPos.y;
						lightState[5].w = vPos.z;
					}
					else
					{
						lightState[3].w = light->Position.x;
						lightState[4].w = light->Position.y;
						lightState[5].w = light->Position.z;
					}
				}
			}
		}
	}
	SetPixelShaderConstant( pshReg, lightState[0].Base(), 6 );
}

//-----------------------------------------------------------------------------
// Commits user clip planes
//-----------------------------------------------------------------------------
DirectX::XMMATRIX XM_CALLCONV CShaderAPIDx11::GetUserClipTransform( )
{
	if ( !m_DynamicState.m_bUserClipTransformOverride )
		return GetTransform(MATERIAL_VIEW);

	return m_DynamicState.m_UserClipTransform;
}

//-----------------------------------------------------------------------------
// Need to handle fog mode on a per-pass basis
//-----------------------------------------------------------------------------
void CShaderAPIDx11::CommitPerPassFogMode( bool bUsingVertexAndPixelShaders )
{
	D3DFOGMODE dxFogMode = D3DFOG_NONE;
	if ( m_DynamicState.m_FogEnable )
	{
		dxFogMode = bUsingVertexAndPixelShaders ? D3DFOG_NONE : D3DFOG_LINEAR;
	}

	// Set fog mode if it's different than before.
	if( m_DynamicState.m_FogMode != dxFogMode )
	{
		SetRenderState( D3DRS_FOGVERTEXMODE, dxFogMode );
		m_DynamicState.m_FogMode = dxFogMode;
	}
}

int CShaderAPIDx11::GetCurrentNumBones( void ) const
{
	return m_DynamicState.m_NumBones;
}

bool CShaderAPIDx11::IsHWMorphingEnabled( ) const
{
	return m_DynamicState.m_bHWMorphingEnabled;
}


void CShaderAPIDx11::GetDX9LightState( LightState_t *state ) const
{
	// hack . . do this a cheaper way.
	if( m_DynamicState.m_AmbientLightCube[0][0] == 0.0f && 
		m_DynamicState.m_AmbientLightCube[0][1] == 0.0f && 
		m_DynamicState.m_AmbientLightCube[0][2] == 0.0f && 
		m_DynamicState.m_AmbientLightCube[1][0] == 0.0f && 
		m_DynamicState.m_AmbientLightCube[1][1] == 0.0f && 
		m_DynamicState.m_AmbientLightCube[1][2] == 0.0f && 
		m_DynamicState.m_AmbientLightCube[2][0] == 0.0f && 
		m_DynamicState.m_AmbientLightCube[2][1] == 0.0f && 
		m_DynamicState.m_AmbientLightCube[2][2] == 0.0f && 
		m_DynamicState.m_AmbientLightCube[3][0] == 0.0f && 
		m_DynamicState.m_AmbientLightCube[3][1] == 0.0f && 
		m_DynamicState.m_AmbientLightCube[3][2] == 0.0f && 
		m_DynamicState.m_AmbientLightCube[4][0] == 0.0f && 
		m_DynamicState.m_AmbientLightCube[4][1] == 0.0f && 
		m_DynamicState.m_AmbientLightCube[4][2] == 0.0f && 
		m_DynamicState.m_AmbientLightCube[5][0] == 0.0f && 
		m_DynamicState.m_AmbientLightCube[5][1] == 0.0f && 
		m_DynamicState.m_AmbientLightCube[5][2] == 0.0f )
	{
		state->m_bAmbientLight = false;
	}
	else
	{
		state->m_bAmbientLight = true;
	}

	Assert( m_pRenderMesh );
	Assert( m_DynamicState.m_NumLights <= 4 );

	if ( g_pHardwareConfig->SupportsPixelShaders_2_b() )
	{
		Assert( m_DynamicState.m_NumLights <= MAX_LIGHTS );		// 2b hardware gets four lights
	}
	else
	{
		Assert( m_DynamicState.m_NumLights <= (MAX_LIGHTS-2) );	// 2.0 hardware gets two less
	}

#ifdef OSX
	state->m_nNumLights = MIN(MAX_NUM_LIGHTS,m_DynamicState.m_NumLights);
#else
	state->m_nNumLights = m_DynamicState.m_NumLights;
#endif	
	
	state->m_nNumLights = m_DynamicState.m_NumLights;
	state->m_bStaticLightVertex = m_pRenderMesh->HasColorMesh();
	state->m_bStaticLightTexel = false; // For now
}

MaterialFogMode_t CShaderAPIDx11::GetCurrentFogType( void ) const
{
	return m_DynamicState.m_SceneFog;
}

void CShaderAPIDx11::SetPixelShaderFogParams( int reg, ShaderFogMode_t fogMode )
{
	m_DelayedShaderConstants.iPixelShaderFogParams = reg; //save it off in case the ShaderFogMode_t disables fog. We only find out later.
	float fogParams[4];

	if( (GetPixelFogMode() != MATERIAL_FOG_NONE) && (fogMode != SHADER_FOGMODE_DISABLED) )
	{
		float ooFogRange = 1.0f;

		float fStart = m_VertexShaderFogParams[0];
		float fEnd = m_VertexShaderFogParams[1];

		// Check for divide by zero
		if ( fEnd != fStart )
		{
			ooFogRange = 1.0f / ( fEnd - fStart );
		}

		fogParams[0] = fStart * ooFogRange;		// fogStart / ( fogEnd - fogStart )
		fogParams[1] = m_DynamicState.m_FogZ;	// water height
		fogParams[2] = clamp( m_flFogMaxDensity, 0.0f, 1.0f ); // Max fog density
		fogParams[3] = ooFogRange;				// 1 / ( fogEnd - fogStart );

		if (GetPixelFogMode() == MATERIAL_FOG_LINEAR_BELOW_FOG_Z)
		{
			// terms are unused for height fog, forcing 1.0 allows unified PS math
			fogParams[0] = 0.0f;
			fogParams[2] = 1.0f;
		}
	}
	else
	{
		//emulating MATERIAL_FOG_NONE by setting the parameters so that CalcRangeFog() always returns 0. Gets rid of a dynamic combo across the ps2x set.
		fogParams[0] = 0.0f;
		fogParams[1] = m_DynamicState.m_FogZ; // water height
		fogParams[2] = 1.0f; // Max fog density
		fogParams[3] = 0.0f;
	}

	// cFogEndOverFogRange, cFogOne, unused, cOOFogRange
	SetPixelShaderConstant( reg, fogParams, 1 );
}

void CShaderAPIDx11::SetPixelShaderFogParams( int reg )
{
	// dimhotepus: No current shadow state after ClearSnapshots, before the first
	// UseSnapshot: was a null dereference.  Fog disabled parameters until the
	// pass applies its shadow state: ApplyFogMode sets them again then
	// (m_DelayedShaderConstants).
	const ShadowState_t *pShadowState = m_SnapshotTable.CurrentShadowState();
	SetPixelShaderFogParams( reg, pShadowState ? pShadowState->m_FogMode : SHADER_FOGMODE_DISABLED );
}

void CShaderAPIDx11::SetToneMappingScaleLinear( const Vector &scale )
{
	if ( g_pHardwareConfig->SupportsPixelShaders_2_0() )
	{
		// Flush buffered primitives before changing the tone map scalar!
		FlushBufferedPrimitives();

		Vector scale_to_use = scale;
		m_ToneMappingScale.AsVector3D() = scale_to_use;
		
		bool mode_uses_srgb=false;

		switch( HardwareConfig()->GetHDRType() )
		{
			case HDR_TYPE_NONE:
				m_ToneMappingScale.x = 1.0;										// output scale
				m_ToneMappingScale.z = 1.0;										// reflection map scale
				break;

			case HDR_TYPE_FLOAT:
				m_ToneMappingScale.x = scale_to_use.x;							// output scale
				m_ToneMappingScale.z = 1.0;										// reflection map scale
				break;

			case HDR_TYPE_INTEGER:
				mode_uses_srgb = true;
				m_ToneMappingScale.x = scale_to_use.x;							// output scale
				m_ToneMappingScale.z = 16.0;									// reflection map scale
				break;
		}

		m_ToneMappingScale.y = GetLightMapScaleFactor();	// light map scale

		// w component gets gamma scale
		m_ToneMappingScale.w = LinearToGammaFullRange( m_ToneMappingScale.x );
		SetPixelShaderConstant( TONE_MAPPING_SCALE_PSH_CONSTANT, m_ToneMappingScale.Base() );

		// We have to change the fog color since we tone map directly in the shaders in integer HDR mode.
		if ( HardwareConfig()->GetHDRType() == HDR_TYPE_INTEGER && m_SnapshotTable.CurrentShadowState() )
		{
			// Get the shadow state in sync since it depends on SetToneMappingScaleLinear.
			ApplyFogMode( m_SnapshotTable.CurrentShadowState()->m_FogMode, mode_uses_srgb, m_SnapshotTable.CurrentShadowState()->m_bDisableFogGammaCorrection );
		}
		else if ( HardwareConfig()->GetHDRType() == HDR_TYPE_FLOAT && g_pHardwareConfig->SupportsPixelShaders_2_b() )
		{
			// dimhotepus: The float HDR pixel fog color carries the exposure
			// as well.  Fixed function fog is off there, only the constant.
			UpdatePixelFogColorConstant();
		}
	}
}

const Vector & CShaderAPIDx11::GetToneMappingScaleLinear( void ) const
{
	return m_ToneMappingScale.AsVector3D();
}

float CShaderAPIDx11::GetLightMapScaleFactor( void ) const
{
	switch( HardwareConfig()->GetHDRType() )
	{
		case HDR_TYPE_FLOAT:
			return 1.0;

		case HDR_TYPE_INTEGER:
			return 16.0;

		case HDR_TYPE_NONE:
		default:
			return GammaToLinearFullRange( 2.0 );	// light map scale
	}
}

void CShaderAPIDx11::SetPSNearAndFarZ( int pshReg )
{
	VMatrix m;
	GetMatrix( MATERIAL_PROJECTION, m.m[0] );

	// m[2][2] =  F/(N-F)   (flip sign if RH)
	// m[3][2] = NF/(N-F)

	float vNearFar[4];

	float N =     m[3][2] / m[2][2];
	float F = (m[3][2]*N) / (N + m[3][2]);

	vNearFar[0] = N;
	vNearFar[1] = F;


	SetPixelShaderConstant( pshReg, vNearFar, 1 );
}

void CShaderAPIDx11::SetFloatRenderingParameter( int parm_number, float value )
{
	LOCK_SHADERAPI();
	if ( parm_number < ssize( FloatRenderingParameters ))
		FloatRenderingParameters[parm_number] = value;
}

void CShaderAPIDx11::SetIntRenderingParameter( int parm_number, int value )
{
	LOCK_SHADERAPI();
	if ( parm_number < ssize( IntRenderingParameters ))
		IntRenderingParameters[parm_number] = value;
}

void CShaderAPIDx11::SetVectorRenderingParameter( int parm_number, Vector const & value )
{
	LOCK_SHADERAPI();
	if ( parm_number < ssize( VectorRenderingParameters ))
		VectorRenderingParameters[parm_number] = value;
}

float CShaderAPIDx11::GetFloatRenderingParameter( int parm_number ) const
{
	LOCK_SHADERAPI();
	if ( parm_number < ssize( FloatRenderingParameters ))
		return FloatRenderingParameters[parm_number];
	else
		return 0.0;
}

int CShaderAPIDx11::GetIntRenderingParameter( int parm_number ) const
{
	LOCK_SHADERAPI();
	if ( parm_number < ssize( IntRenderingParameters ))
		return IntRenderingParameters[parm_number];
	else
		return 0;
}

Vector CShaderAPIDx11::GetVectorRenderingParameter( int parm_number ) const
{
	LOCK_SHADERAPI();
	if ( parm_number < ssize( VectorRenderingParameters ))
		return VectorRenderingParameters[parm_number];
	else
		return Vector( 0, 0, 0 );
}

float CShaderAPIDx11::GammaToLinear_HardwareSpecific( float fGamma ) const
{
		return SrgbGammaToLinear( fGamma );
	}

float CShaderAPIDx11::LinearToGamma_HardwareSpecific( float fLinear ) const
{
		return SrgbLinearToGamma( fLinear );
	}

bool CShaderAPIDx11::ShouldWriteDepthToDestAlpha( void ) const
{
	return g_pHardwareConfig->SupportsPixelShaders_2_b() &&
			(m_SceneFogMode != MATERIAL_FOG_LINEAR_BELOW_FOG_Z) && 
			(GetIntRenderingParameter(INT_RENDERPARM_WRITE_DEPTH_TO_DESTALPHA) != 0);
}

void CShaderAPIDx11::EnableLinearColorSpaceFrameBuffer( bool bEnable )
{
	LOCK_SHADERAPI();
	m_SnapshotTable.EnableLinearColorSpaceFrameBuffer( bEnable );
}
}  // namespace s1::shaderapidx11
