//========= Copyright Valve Corporation, All rights reserved. ============//
//
// Purpose: 
//
//=============================================================================//

#include "BaseVSShader.h"
#include "cpp_shader_constant_register_map.h"
#include "eyes_dx8_dx9_helper.h"

#include <atomic>

#ifdef STDSHADER_DX11
#include "teeth_vs50.inc"
#include "teeth_flashlight_vs50.inc"
#include "teeth_bump_vs50.inc"
#else
#include "teeth_vs20.inc"
#include "teeth_flashlight_vs20.inc"
#include "teeth_bump_vs20.inc"
#endif
#include "teeth_ps20.inc"
#ifdef STDSHADER_DX11
#include "teeth_ps50.inc"
#else
#include "teeth_ps20b.inc"
#endif
#include "teeth_flashlight_ps20.inc"
#ifdef STDSHADER_DX11
#include "teeth_flashlight_ps50.inc"
#else
#include "teeth_flashlight_ps20b.inc"
#endif
#include "teeth_bump_ps20.inc"
#ifdef STDSHADER_DX11
#include "teeth_bump_ps50.inc"
#else
#include "teeth_bump_ps20b.inc"
#endif

#ifndef _X360
#include "teeth_vs30.inc"
#include "teeth_ps30.inc"
#include "teeth_bump_vs30.inc"
#include "teeth_bump_ps30.inc"
#include "teeth_flashlight_vs30.inc"
#include "teeth_flashlight_ps30.inc"
#endif

// memdbgon must be the last include file in a .cpp file!!!
#include "tier0/memdbgon.h"

DEFINE_FALLBACK_SHADER( Teeth, Teeth_DX9 )

extern ConVar r_flashlight_version2;

// dimhotepus: mat_teeth_flashlight_fog for the thread that takes snapshots: the console sets
// the convar on the main thread, its plain int is not safe to read from another thread.
static std::atomic_bool s_bTeethFlashlightFog{ true };
static_assert( std::atomic_bool::is_always_lock_free, "Read when materials take snapshots." );

static void OnTeethFlashlightFogChanged( IConVar *pVar, [[maybe_unused]] const char *pOldValue, [[maybe_unused]] float flOldValue )
{
	const ConVarRef var( pVar );
	s_bTeethFlashlightFog.store( var.GetBool(), std::memory_order_relaxed );
}

// dimhotepus: mat_teeth_flashlight_scale for the render thread, as mat_teeth_flashlight_fog.
static std::atomic<float> s_flTeethFlashlightScale{ 0.35f };
static_assert( std::atomic<float>::is_always_lock_free, "Read on the render thread every draw." );

static void OnTeethFlashlightScaleChanged( IConVar *pVar, [[maybe_unused]] const char *pOldValue, [[maybe_unused]] float flOldValue )
{
	const ConVarRef var( pVar );
	s_flTeethFlashlightScale.store( var.GetFloat(), std::memory_order_relaxed );
}

// dimhotepus: mat_teeth_halflambert for the render thread, as mat_teeth_flashlight_fog.
static std::atomic_bool s_bTeethHalfLambert{ true };

static void OnTeethHalfLambertChanged( IConVar *pVar, [[maybe_unused]] const char *pOldValue, [[maybe_unused]] float flOldValue )
{
	const ConVarRef var( pVar );
	s_bTeethHalfLambert.store( var.GetBool(), std::memory_order_relaxed );
}

static ConVar mat_teeth_halflambert( "mat_teeth_halflambert", "1", FCVAR_NONE,
	"Teeth: 1 lights them with half-Lambert when the material sets $halflambert, as DirectX 8 "
	"Teeth and VertexLitGeneric do; 0 as before (teeth without $bumpmap always Lambert, with "
	"$bumpmap always half-Lambert). Needs the new shaders.",
	OnTeethHalfLambertChanged );

static ConVar mat_teeth_flashlight_scale( "mat_teeth_flashlight_scale", "0.35", FCVAR_NONE,
	"Teeth: brightness of the flashlight on them (0.35 as before, 1 as on other surfaces). "
	"Needs the new shaders.",
	true, 0.0f, true, 4.0f, OnTeethFlashlightScaleChanged );

static ConVar mat_teeth_flashlight_fog( "mat_teeth_flashlight_fog", "1", FCVAR_NONE,
	"Teeth: 1 fogs the additive flashlight pass to black, as other flashlight passes do; 0 fogs "
	"it to the fog color as before (the base pass is fogged already, so fogged teeth got the "
	"fog color a second time). Applies as materials load (mat_reloadallmaterials).",
	OnTeethFlashlightFogChanged );
BEGIN_VS_SHADER( Teeth_DX9, "Help for Teeth_DX9" )

	BEGIN_SHADER_PARAMS
		SHADER_PARAM( ILLUMFACTOR, SHADER_PARAM_TYPE_FLOAT, "1", "Amount to darken or brighten the teeth" )
		SHADER_PARAM( FORWARD, SHADER_PARAM_TYPE_VEC3, "[1 0 0]", "Forward direction vector for teeth lighting" )
		SHADER_PARAM( BUMPMAP, SHADER_PARAM_TYPE_TEXTURE, "models/shadertest/shader1_normal", "bump map" )
		SHADER_PARAM( PHONGEXPONENT, SHADER_PARAM_TYPE_FLOAT, "100", "phong exponent" )
		SHADER_PARAM( INTRO, SHADER_PARAM_TYPE_BOOL, "0", "is teeth in the ep1 intro" )
 	    SHADER_PARAM( ENTITYORIGIN, SHADER_PARAM_TYPE_VEC3,"0.0","center if the model in world space" )
 	    SHADER_PARAM( WARPPARAM, SHADER_PARAM_TYPE_FLOAT,"0.0","animation param between 0 and 1" )
	END_SHADER_PARAMS

	SHADER_INIT_PARAMS()
	{
		if ( g_pHardwareConfig->SupportsBorderColor() )
		{
			params[FLASHLIGHTTEXTURE]->SetStringValue( "effects/flashlight_border" );
		}
		else
		{
			params[FLASHLIGHTTEXTURE]->SetStringValue( "effects/flashlight001" );
		}

		SET_FLAGS2( MATERIAL_VAR2_SUPPORTS_HW_SKINNING );

		if( !params[INTRO]->IsDefined() )
		{
			params[INTRO]->SetIntValue( 0 );
		}
	}

	SHADER_FALLBACK
	{
		if( g_pHardwareConfig->GetDXSupportLevel() < 90 || g_pConfig->bSoftwareLighting )
		{
			return "Teeth_dx8";
		}
		return 0;
	}

	SHADER_INIT
	{
		LoadTexture( FLASHLIGHTTEXTURE, TEXTUREFLAGS_SRGB );
		LoadTexture( BASETEXTURE, TEXTUREFLAGS_SRGB );

		if( params[BUMPMAP]->IsDefined() )
		{
			LoadTexture( BUMPMAP );
		}
	}

	void DrawUsingVertexShader( IMaterialVar** params, IShaderDynamicAPI *pShaderAPI, IShaderShadow* pShaderShadow, VertexCompressionType_t vertexCompression )
	{
		bool hasBump = params[BUMPMAP]->IsTexture();

		BlendType_t nBlendType = EvaluateBlendRequirements( BASETEXTURE, true );
		bool bFullyOpaque = (nBlendType != BT_BLENDADD) && (nBlendType != BT_BLEND) && !IS_FLAG_SET(MATERIAL_VAR_ALPHATEST); //dest alpha is free for special use
		
		SHADOW_STATE
		{
			pShaderShadow->EnableTexture( SHADER_SAMPLER0, true );		// Base map

			int flags = VERTEX_POSITION | VERTEX_NORMAL;
			int nTexCoordCount = 1;
			int userDataSize = 0;

			if ( hasBump )
			{
				pShaderShadow->EnableTexture( SHADER_SAMPLER1, true );	// Bump map
				pShaderShadow->EnableSRGBRead( SHADER_SAMPLER1, false );
				pShaderShadow->EnableTexture( SHADER_SAMPLER2, true );	// Normalization sampler for per-pixel lighting
				pShaderShadow->EnableSRGBRead( SHADER_SAMPLER2, false );
				userDataSize = 4;										// tangent S
			}

			// This shader supports compressed vertices, so OR in that flag:
			flags |= VERTEX_FORMAT_COMPRESSED;
			pShaderShadow->VertexShaderVertexFormat( flags, nTexCoordCount, NULL, userDataSize );

			if ( hasBump )
			{
#ifndef _X360
				if ( !g_pHardwareConfig->HasFastVertexTextures() )
#endif
				{
					bool bUseStaticControlFlow = g_pHardwareConfig->SupportsStaticControlFlow();

#ifdef STDSHADER_DX11
					DECLARE_STATIC_VERTEX_SHADER( teeth_bump_vs50 );
#else
					DECLARE_STATIC_VERTEX_SHADER( teeth_bump_vs20 );
#endif
					SET_STATIC_VERTEX_SHADER_COMBO( INTRO, params[INTRO]->GetIntValue() ? 1 : 0 );
					SET_STATIC_VERTEX_SHADER_COMBO( USE_STATIC_CONTROL_FLOW, bUseStaticControlFlow );
#ifdef STDSHADER_DX11
					SET_STATIC_VERTEX_SHADER( teeth_bump_vs50 );
#else
					SET_STATIC_VERTEX_SHADER( teeth_bump_vs20 );
#endif

					// ps_2_b version which does phong
					if ( g_pHardwareConfig->SupportsPixelShaders_2_b() )
					{
#ifdef STDSHADER_DX11
						DECLARE_STATIC_PIXEL_SHADER( teeth_bump_ps50 );
						SET_STATIC_PIXEL_SHADER( teeth_bump_ps50 );
#else
						DECLARE_STATIC_PIXEL_SHADER( teeth_bump_ps20b );
						SET_STATIC_PIXEL_SHADER( teeth_bump_ps20b );
#endif
					}
					else
					{
						DECLARE_STATIC_PIXEL_SHADER( teeth_bump_ps20 );
						SET_STATIC_PIXEL_SHADER( teeth_bump_ps20 );
					}
				}
#ifndef _X360
				else
				{
					// The vertex shader uses the vertex id stream
					SET_FLAGS2( MATERIAL_VAR2_USES_VERTEXID );

					DECLARE_STATIC_VERTEX_SHADER( teeth_bump_vs30 );
					SET_STATIC_VERTEX_SHADER_COMBO( INTRO, params[INTRO]->GetIntValue() ? 1 : 0 );
					SET_STATIC_VERTEX_SHADER( teeth_bump_vs30 );

					DECLARE_STATIC_PIXEL_SHADER( teeth_bump_ps30 );
					SET_STATIC_PIXEL_SHADER( teeth_bump_ps30 );
				}
#endif
			}
			else
			{
#ifndef _X360
				if ( !g_pHardwareConfig->HasFastVertexTextures() )
#endif
				{
					bool bUseStaticControlFlow = g_pHardwareConfig->SupportsStaticControlFlow();

#ifdef STDSHADER_DX11
					DECLARE_STATIC_VERTEX_SHADER( teeth_vs50 );
#else
					DECLARE_STATIC_VERTEX_SHADER( teeth_vs20 );
#endif
					SET_STATIC_VERTEX_SHADER_COMBO( INTRO, params[INTRO]->GetIntValue() ? 1 : 0 );
					SET_STATIC_VERTEX_SHADER_COMBO( USE_STATIC_CONTROL_FLOW, bUseStaticControlFlow );
#ifdef STDSHADER_DX11
					SET_STATIC_VERTEX_SHADER( teeth_vs50 );
#else
					SET_STATIC_VERTEX_SHADER( teeth_vs20 );
#endif

					if( g_pHardwareConfig->SupportsPixelShaders_2_b() )
					{
#ifdef STDSHADER_DX11
						DECLARE_STATIC_PIXEL_SHADER( teeth_ps50 );
						SET_STATIC_PIXEL_SHADER( teeth_ps50 );
#else
						DECLARE_STATIC_PIXEL_SHADER( teeth_ps20b );
						SET_STATIC_PIXEL_SHADER( teeth_ps20b );
#endif
					}
					else
					{
						DECLARE_STATIC_PIXEL_SHADER( teeth_ps20 );
						SET_STATIC_PIXEL_SHADER( teeth_ps20 );
					}
				}
#ifndef _X360
				else
				{
					// The vertex shader uses the vertex id stream
					SET_FLAGS2( MATERIAL_VAR2_USES_VERTEXID );

					DECLARE_STATIC_VERTEX_SHADER( teeth_vs30 );
					SET_STATIC_VERTEX_SHADER_COMBO( INTRO, params[INTRO]->GetIntValue() ? 1 : 0 );
					SET_STATIC_VERTEX_SHADER( teeth_vs30 );

					DECLARE_STATIC_PIXEL_SHADER( teeth_ps30 );
					SET_STATIC_PIXEL_SHADER( teeth_ps30 );
				}
#endif
			}

			// On DX9, do sRGB
			pShaderShadow->EnableSRGBRead( SHADER_SAMPLER0, true );
			pShaderShadow->EnableSRGBWrite( true );

			FogToFogColor();

			pShaderShadow->EnableAlphaWrites( bFullyOpaque );
		}
		DYNAMIC_STATE
		{
			BindTexture( SHADER_SAMPLER0, BASETEXTURE, FRAME );
			if ( hasBump )
			{
				BindTexture( SHADER_SAMPLER1, BUMPMAP );
			}
			pShaderAPI->BindStandardTexture( SHADER_SAMPLER2, TEXTURE_NORMALIZATION_CUBEMAP_SIGNED );
			pShaderAPI->SetPixelShaderStateAmbientLightCube( PSREG_AMBIENT_CUBE );
			pShaderAPI->CommitPixelShaderLighting( PSREG_LIGHT_INFO_ARRAY );

			Vector4D lighting;
			params[FORWARD]->GetVecValue( lighting.Base(), 3 );
			lighting[3] = params[ILLUMFACTOR]->GetFloatValue();
			pShaderAPI->SetVertexShaderConstant( VERTEX_SHADER_SHADER_SPECIFIC_CONST_0, lighting.Base() );

			// dimhotepus: x: 1 for half-Lambert. Teeth without $bumpmap light in teeth_vs20.fxc
			// (CONST_2), with $bumpmap in teeth_bump_ps2x.fxc (c0). With mat_teeth_halflambert 0
			// each keeps its old fixed choice. PS c0.y: 1 writes the water fog factor to dest
			// alpha under water (mat_eyes_teeth_waterfog), in both pixel shaders, for opaque
			// teeth only: blending and alpha test use the alpha. Old shaders read none of these
			// registers.
			static_assert( VERTEX_SHADER_SHADER_SPECIFIC_CONST_2 != VERTEX_SHADER_SHADER_SPECIFIC_CONST_0 &&
				VERTEX_SHADER_SHADER_SPECIFIC_CONST_2 != VERTEX_SHADER_SHADER_SPECIFIC_CONST_1 &&
				VERTEX_SHADER_SHADER_SPECIFIC_CONST_2 != VERTEX_SHADER_SHADER_SPECIFIC_CONST_6 &&
				VERTEX_SHADER_SHADER_SPECIFIC_CONST_2 != VERTEX_SHADER_SHADER_SPECIFIC_CONST_7,
				"CONST_2 must not alias teeth_vs20.fxc's lighting, intro or morph constants." );
			static_assert( PSREG_CONSTANT_00 < PSREG_AMBIENT_CUBE && PSREG_CONSTANT_00 < PSREG_EYEPOS_SPEC_EXPONENT &&
				PSREG_CONSTANT_00 < PSREG_FOG_PARAMS && PSREG_CONSTANT_00 < PSREG_LIGHT_INFO_ARRAY,
				"c0 must not alias teeth_bump_ps2x.fxc's or teeth_ps2x.fxc's other constants." );
			const bool bHalfLambert = s_bTeethHalfLambert.load( std::memory_order_relaxed ) ?
				IS_FLAG_SET( MATERIAL_VAR_HALFLAMBERT ) : hasBump;
			const float vHalfLambert[4] = { bHalfLambert ? 1.0f : 0.0f, 0.0f, 0.0f, 0.0f };
			if ( !hasBump )
			{
				pShaderAPI->SetVertexShaderConstant( VERTEX_SHADER_SHADER_SPECIFIC_CONST_2, vHalfLambert, 1 );
			}
			const float vTeethControls[4] = { vHalfLambert[0],
				( bFullyOpaque && EyesTeethWriteWaterFogToDestAlpha( pShaderAPI ) ) ? 1.0f : 0.0f, 0.0f, 0.0f };
			pShaderAPI->SetPixelShaderConstant( PSREG_CONSTANT_00, vTeethControls, 1 );

			LightState_t lightState;
			pShaderAPI->GetDX9LightState( &lightState );

			pShaderAPI->SetPixelShaderFogParams( PSREG_FOG_PARAMS );

			float vEyePos_SpecExponent[4];
			pShaderAPI->GetWorldSpaceCameraPosition( vEyePos_SpecExponent );
			vEyePos_SpecExponent[3] = 0.0f;
			pShaderAPI->SetPixelShaderConstant( PSREG_EYEPOS_SPEC_EXPONENT, vEyePos_SpecExponent, 1 );

			if ( hasBump )
			{	
#ifndef _X360
				if ( !g_pHardwareConfig->HasFastVertexTextures() )
#endif
				{
					bool bUseStaticControlFlow = g_pHardwareConfig->SupportsStaticControlFlow();

#ifdef STDSHADER_DX11
					DECLARE_DYNAMIC_VERTEX_SHADER( teeth_bump_vs50 );
#else
					DECLARE_DYNAMIC_VERTEX_SHADER( teeth_bump_vs20 );
#endif
					SET_DYNAMIC_VERTEX_SHADER_COMBO( DOWATERFOG, pShaderAPI->GetSceneFogMode() == MATERIAL_FOG_LINEAR_BELOW_FOG_Z );
					SET_DYNAMIC_VERTEX_SHADER_COMBO( SKINNING, pShaderAPI->GetCurrentNumBones() > 0 );
					SET_DYNAMIC_VERTEX_SHADER_COMBO( STATIC_LIGHT,  lightState.m_bStaticLightVertex  ? 1 : 0 );
					SET_DYNAMIC_VERTEX_SHADER_COMBO( COMPRESSED_VERTS, (int)vertexCompression );
					SET_DYNAMIC_VERTEX_SHADER_COMBO( NUM_LIGHTS, bUseStaticControlFlow ? 0 : lightState.m_nNumLights );
#ifdef STDSHADER_DX11
					SET_DYNAMIC_VERTEX_SHADER( teeth_bump_vs50 );
#else
					SET_DYNAMIC_VERTEX_SHADER( teeth_bump_vs20 );
#endif
		
					// ps_2_b version which does Phong
					if ( g_pHardwareConfig->SupportsPixelShaders_2_b() )
					{
						// dimhotepus: Fix too glowing teeth.
						vEyePos_SpecExponent[3] = params[PHONGEXPONENT]->GetFloatValue();

						pShaderAPI->SetPixelShaderConstant( PSREG_EYEPOS_SPEC_EXPONENT, vEyePos_SpecExponent, 1 );

#ifdef STDSHADER_DX11
						DECLARE_DYNAMIC_PIXEL_SHADER( teeth_bump_ps50 );
#else
						DECLARE_DYNAMIC_PIXEL_SHADER( teeth_bump_ps20b );
#endif
						SET_DYNAMIC_PIXEL_SHADER_COMBO( PIXELFOGTYPE, pShaderAPI->GetPixelFogCombo() );
						SET_DYNAMIC_PIXEL_SHADER_COMBO( NUM_LIGHTS,  lightState.m_nNumLights );
						SET_DYNAMIC_PIXEL_SHADER_COMBO( AMBIENT_LIGHT, lightState.m_bAmbientLight ? 1 : 0 );
						SET_DYNAMIC_PIXEL_SHADER_COMBO( WRITE_DEPTH_TO_DESTALPHA, bFullyOpaque && pShaderAPI->ShouldWriteDepthToDestAlpha() );
#ifdef STDSHADER_DX11
						SET_DYNAMIC_PIXEL_SHADER( teeth_bump_ps50 );
#else
						SET_DYNAMIC_PIXEL_SHADER( teeth_bump_ps20b );
#endif
					}
					else
					{
						DECLARE_DYNAMIC_PIXEL_SHADER( teeth_bump_ps20 );
						SET_DYNAMIC_PIXEL_SHADER_COMBO( PIXELFOGTYPE, pShaderAPI->GetPixelFogCombo() );
						SET_DYNAMIC_PIXEL_SHADER_COMBO( NUM_LIGHTS, lightState.m_nNumLights );
						SET_DYNAMIC_PIXEL_SHADER_COMBO( AMBIENT_LIGHT, lightState.m_bAmbientLight ? 1 : 0 );
						SET_DYNAMIC_PIXEL_SHADER( teeth_bump_ps20 );
					}
				}
#ifndef _X360
				else
				{
					SetHWMorphVertexShaderState( VERTEX_SHADER_SHADER_SPECIFIC_CONST_6, VERTEX_SHADER_SHADER_SPECIFIC_CONST_7, SHADER_VERTEXTEXTURE_SAMPLER0 );

					DECLARE_DYNAMIC_VERTEX_SHADER( teeth_bump_vs30 );
					SET_DYNAMIC_VERTEX_SHADER_COMBO( DOWATERFOG, pShaderAPI->GetSceneFogMode() == MATERIAL_FOG_LINEAR_BELOW_FOG_Z );
					SET_DYNAMIC_VERTEX_SHADER_COMBO( SKINNING, pShaderAPI->GetCurrentNumBones() > 0 );
					SET_DYNAMIC_VERTEX_SHADER_COMBO( STATIC_LIGHT,  lightState.m_bStaticLightVertex  ? 1 : 0 );
					SET_DYNAMIC_VERTEX_SHADER_COMBO( MORPHING,  pShaderAPI->IsHWMorphingEnabled() );
					SET_DYNAMIC_VERTEX_SHADER_COMBO( COMPRESSED_VERTS, (int)vertexCompression );
					SET_DYNAMIC_VERTEX_SHADER( teeth_bump_vs30 );

					// dimhotepus: Fix too glowing teeth. Keep the camera position in xyz: the fog
					// reads its height, a fresh Vector4D left it uninitialized.
					vEyePos_SpecExponent[3] = params[PHONGEXPONENT]->GetFloatValue();
					pShaderAPI->SetPixelShaderConstant( PSREG_EYEPOS_SPEC_EXPONENT, vEyePos_SpecExponent, 1 );

					DECLARE_DYNAMIC_PIXEL_SHADER( teeth_bump_ps30 );
					SET_DYNAMIC_PIXEL_SHADER_COMBO( PIXELFOGTYPE, pShaderAPI->GetPixelFogCombo() );
					SET_DYNAMIC_PIXEL_SHADER_COMBO( NUM_LIGHTS,  lightState.m_nNumLights );
					SET_DYNAMIC_PIXEL_SHADER_COMBO( AMBIENT_LIGHT, lightState.m_bAmbientLight ? 1 : 0 );
					SET_DYNAMIC_PIXEL_SHADER_COMBO( WRITE_DEPTH_TO_DESTALPHA, bFullyOpaque && pShaderAPI->ShouldWriteDepthToDestAlpha() );
					SET_DYNAMIC_PIXEL_SHADER( teeth_bump_ps30 );
				}
#endif
			}
			else
			{
				// For non-bumped case, ambient cube is computed in the vertex shader
				SetAmbientCubeDynamicStateVertexShader();

#ifndef _X360
				if ( !g_pHardwareConfig->HasFastVertexTextures() )
#endif
				{
					bool bUseStaticControlFlow = g_pHardwareConfig->SupportsStaticControlFlow();

#ifdef STDSHADER_DX11
					DECLARE_DYNAMIC_VERTEX_SHADER( teeth_vs50 );
#else
					DECLARE_DYNAMIC_VERTEX_SHADER( teeth_vs20 );
#endif
					SET_DYNAMIC_VERTEX_SHADER_COMBO( DOWATERFOG, pShaderAPI->GetSceneFogMode() == MATERIAL_FOG_LINEAR_BELOW_FOG_Z );
					SET_DYNAMIC_VERTEX_SHADER_COMBO( SKINNING, pShaderAPI->GetCurrentNumBones() > 0 );
					SET_DYNAMIC_VERTEX_SHADER_COMBO( DYNAMIC_LIGHT, lightState.HasDynamicLight() );
					SET_DYNAMIC_VERTEX_SHADER_COMBO( STATIC_LIGHT,  lightState.m_bStaticLightVertex  ? 1 : 0 );
					SET_DYNAMIC_VERTEX_SHADER_COMBO( COMPRESSED_VERTS, (int)vertexCompression );
					SET_DYNAMIC_VERTEX_SHADER_COMBO( NUM_LIGHTS, bUseStaticControlFlow ? 0 : lightState.m_nNumLights );
#ifdef STDSHADER_DX11
					SET_DYNAMIC_VERTEX_SHADER( teeth_vs50 );
#else
					SET_DYNAMIC_VERTEX_SHADER( teeth_vs20 );
#endif

					if( g_pHardwareConfig->SupportsPixelShaders_2_b() )
					{
#ifdef STDSHADER_DX11
						DECLARE_DYNAMIC_PIXEL_SHADER( teeth_ps50 );
#else
						DECLARE_DYNAMIC_PIXEL_SHADER( teeth_ps20b );
#endif
						SET_DYNAMIC_PIXEL_SHADER_COMBO( PIXELFOGTYPE, pShaderAPI->GetPixelFogCombo() );
						SET_DYNAMIC_PIXEL_SHADER_COMBO( WRITE_DEPTH_TO_DESTALPHA, bFullyOpaque && pShaderAPI->ShouldWriteDepthToDestAlpha() );
#ifdef STDSHADER_DX11
						SET_DYNAMIC_PIXEL_SHADER( teeth_ps50 );
#else
						SET_DYNAMIC_PIXEL_SHADER( teeth_ps20b );
#endif
					}
					else
					{
						DECLARE_DYNAMIC_PIXEL_SHADER( teeth_ps20 );
						SET_DYNAMIC_PIXEL_SHADER_COMBO( PIXELFOGTYPE, pShaderAPI->GetPixelFogCombo() );
						SET_DYNAMIC_PIXEL_SHADER( teeth_ps20 );
					}
				}
#ifndef _X360
				else
				{
					SetHWMorphVertexShaderState( VERTEX_SHADER_SHADER_SPECIFIC_CONST_6, VERTEX_SHADER_SHADER_SPECIFIC_CONST_7, SHADER_VERTEXTEXTURE_SAMPLER0 );

					DECLARE_DYNAMIC_VERTEX_SHADER( teeth_vs30 );
					SET_DYNAMIC_VERTEX_SHADER_COMBO( DOWATERFOG, pShaderAPI->GetSceneFogMode() == MATERIAL_FOG_LINEAR_BELOW_FOG_Z );
					SET_DYNAMIC_VERTEX_SHADER_COMBO( SKINNING, pShaderAPI->GetCurrentNumBones() > 0 );
					SET_DYNAMIC_VERTEX_SHADER_COMBO( DYNAMIC_LIGHT, lightState.HasDynamicLight() );
					SET_DYNAMIC_VERTEX_SHADER_COMBO( STATIC_LIGHT,  lightState.m_bStaticLightVertex  ? 1 : 0 );
					SET_DYNAMIC_VERTEX_SHADER_COMBO( MORPHING,  pShaderAPI->IsHWMorphingEnabled() );
					SET_DYNAMIC_VERTEX_SHADER_COMBO( COMPRESSED_VERTS, (int)vertexCompression );
					SET_DYNAMIC_VERTEX_SHADER( teeth_vs30 );

					DECLARE_DYNAMIC_PIXEL_SHADER( teeth_ps30 );
					SET_DYNAMIC_PIXEL_SHADER_COMBO( PIXELFOGTYPE, pShaderAPI->GetPixelFogCombo() );
					SET_DYNAMIC_PIXEL_SHADER_COMBO( WRITE_DEPTH_TO_DESTALPHA, bFullyOpaque && pShaderAPI->ShouldWriteDepthToDestAlpha() );
					SET_DYNAMIC_PIXEL_SHADER( teeth_ps30 );
				}
#endif
			}

			if( params[INTRO]->GetIntValue() )
			{
				float curTime = params[WARPPARAM]->GetFloatValue();
				float timeVec[4] = { 0.0f, 0.0f, 0.0f, curTime };
				Assert( params[ENTITYORIGIN]->IsDefined() );
				params[ENTITYORIGIN]->GetVecValue( timeVec, 3 );
				pShaderAPI->SetVertexShaderConstant( VERTEX_SHADER_SHADER_SPECIFIC_CONST_1, timeVec, 1 );
			}
		}
		Draw();
	}

	void DrawFlashlight( IMaterialVar** params, IShaderDynamicAPI *pShaderAPI, IShaderShadow* pShaderShadow, VertexCompressionType_t vertexCompression )
	{
		SHADOW_STATE
		{
			// Be sure not to write to dest alpha
			pShaderShadow->EnableAlphaWrites( false );

			pShaderShadow->EnableTexture( SHADER_SAMPLER0, true );		// Base map
			pShaderShadow->EnableSRGBRead( SHADER_SAMPLER0, true );
			pShaderShadow->EnableTexture( SHADER_SAMPLER1, true );		// Flashlight spot
			pShaderShadow->EnableSRGBRead( SHADER_SAMPLER1, true );

			// Additive blend the teeth, lit by the flashlight
			s_pShaderShadow->EnableAlphaTest( false );
			s_pShaderShadow->BlendFunc( SHADER_BLEND_ONE, SHADER_BLEND_ONE );
			s_pShaderShadow->EnableBlending( true );

			// Set stream format (note that this shader supports compression)
			int flags = VERTEX_POSITION | VERTEX_NORMAL | VERTEX_FORMAT_COMPRESSED;
			int nTexCoordCount = 1;
			int userDataSize = 0;
			pShaderShadow->VertexShaderVertexFormat( flags, nTexCoordCount, NULL, userDataSize );

			int nShadowFilterMode = 0;
			if( g_pHardwareConfig->SupportsPixelShaders_2_b() )
			{
				pShaderShadow->EnableTexture( SHADER_SAMPLER2, true );		// shadow depth map
				pShaderShadow->SetShadowDepthFiltering( SHADER_SAMPLER2 );
				pShaderShadow->EnableTexture( SHADER_SAMPLER3, true );		// shadow noise

				nShadowFilterMode = g_pHardwareConfig->GetShadowFilterMode();	// Based upon vendor and device dependent formats
			}

#ifndef _X360
			if ( !g_pHardwareConfig->HasFastVertexTextures() )
#endif
			{
#ifdef STDSHADER_DX11
				DECLARE_STATIC_VERTEX_SHADER( teeth_flashlight_vs50 );
#else
				DECLARE_STATIC_VERTEX_SHADER( teeth_flashlight_vs20 );
#endif
				SET_STATIC_VERTEX_SHADER_COMBO( INTRO, params[INTRO]->GetIntValue() ? 1 : 0 );
#ifdef STDSHADER_DX11
				SET_STATIC_VERTEX_SHADER( teeth_flashlight_vs50 );
#else
				SET_STATIC_VERTEX_SHADER( teeth_flashlight_vs20 );
#endif

				if( g_pHardwareConfig->SupportsPixelShaders_2_b() )
				{
#ifdef STDSHADER_DX11
					DECLARE_STATIC_PIXEL_SHADER( teeth_flashlight_ps50 );
#else
					DECLARE_STATIC_PIXEL_SHADER( teeth_flashlight_ps20b );
#endif
					SET_STATIC_PIXEL_SHADER_COMBO( FLASHLIGHTDEPTHFILTERMODE, nShadowFilterMode );
#ifdef STDSHADER_DX11
					SET_STATIC_PIXEL_SHADER( teeth_flashlight_ps50 );
#else
					SET_STATIC_PIXEL_SHADER( teeth_flashlight_ps20b );
#endif
				}
				else
				{
					DECLARE_STATIC_PIXEL_SHADER( teeth_flashlight_ps20 );
					SET_STATIC_PIXEL_SHADER( teeth_flashlight_ps20 );
				}
			}
#ifndef _X360
			else
			{
				// The vertex shader uses the vertex id stream
				SET_FLAGS2( MATERIAL_VAR2_USES_VERTEXID );

				DECLARE_STATIC_VERTEX_SHADER( teeth_flashlight_vs30 );
				SET_STATIC_VERTEX_SHADER_COMBO( INTRO, params[INTRO]->GetIntValue() ? 1 : 0 );
				SET_STATIC_VERTEX_SHADER( teeth_flashlight_vs30 );

				DECLARE_STATIC_PIXEL_SHADER( teeth_flashlight_ps30 );
				SET_STATIC_PIXEL_SHADER_COMBO( FLASHLIGHTDEPTHFILTERMODE, nShadowFilterMode );
				SET_STATIC_PIXEL_SHADER( teeth_flashlight_ps30 );
			}
#endif
			// On DX9, do sRGB
			pShaderShadow->EnableSRGBRead( SHADER_SAMPLER0, true );
			pShaderShadow->EnableSRGBWrite( true );

			// dimhotepus: The pass adds light to the fogged base pass, so it fogs to black.
			if ( s_bTeethFlashlightFog.load( std::memory_order_relaxed ) )
			{
				FogToBlack();
			}
			else
			{
				FogToFogColor();
			}
		}
		DYNAMIC_STATE
		{
			BindTexture( SHADER_SAMPLER0, BASETEXTURE, FRAME );

			// State for spotlight projection, attenuation etc
			SetFlashlightVertexShaderConstants( false, -1, false, -1, true );

			VMatrix worldToTexture;
			// dimhotepus: nullptr, the empty shader API does not set it.
			ITexture *pFlashlightDepthTexture = nullptr;
			FlashlightState_t state = pShaderAPI->GetFlashlightStateEx( worldToTexture, &pFlashlightDepthTexture );
			SetFlashLightColorFromState( state, pShaderAPI, PSREG_FLASHLIGHT_COLOR );

			bool bFlashlightShadows = g_pHardwareConfig->SupportsPixelShaders_2_b() ? state.m_bEnableShadows && ( pFlashlightDepthTexture != NULL ) : false;
			if( pFlashlightDepthTexture && g_pConfig->ShadowDepthTexture() && state.m_bEnableShadows )
			{
				BindTexture( SHADER_SAMPLER2, pFlashlightDepthTexture, 0 );
				pShaderAPI->BindStandardTexture( SHADER_SAMPLER3, TEXTURE_SHADOW_NOISE_2D );
			}

			Vector4D lighting;
			params[FORWARD]->GetVecValue( lighting.Base(), 3 );
			lighting[3] = params[ILLUMFACTOR]->GetFloatValue();
			pShaderAPI->SetVertexShaderConstant( VERTEX_SHADER_SHADER_SPECIFIC_CONST_8, lighting.Base() );

			// dimhotepus: x: 1 clamps the attenuation (mat_eyes_flashlight_atten), y: the light's
			// scale relative to the 0.35 teeth_flashlight_ps2x.fxc applies. Old shaders do not
			// read this register; vs30 morphing uses CONST_6 and CONST_7.
			constexpr float kPixelShaderScale = 0.35f;
			static_assert( VERTEX_SHADER_SHADER_SPECIFIC_CONST_10 < VERTEX_SHADER_SHADER_SPECIFIC_CONST_0 ||
				VERTEX_SHADER_SHADER_SPECIFIC_CONST_10 > VERTEX_SHADER_SHADER_SPECIFIC_CONST_9,
				"CONST_10 must not alias the flashlight's CONST_0..9 of teeth_flashlight_vs20.fxc." );
			const float vTeethFlashlight[4] = { EyesFlashlightAttenClamp() ? 1.0f : 0.0f,
				s_flTeethFlashlightScale.load( std::memory_order_relaxed ) / kPixelShaderScale, 0.0f, 0.0f };
			pShaderAPI->SetVertexShaderConstant( VERTEX_SHADER_SHADER_SPECIFIC_CONST_10, vTeethFlashlight, 1 );

			float atten[4], pos[4], tweaks[4];

			const FlashlightState_t &flashlightState = pShaderAPI->GetFlashlightState( worldToTexture );
			SetFlashLightColorFromState( flashlightState, pShaderAPI, PSREG_FLASHLIGHT_COLOR );

			BindTexture( SHADER_SAMPLER1, flashlightState.m_pSpotlightTexture, flashlightState.m_nSpotlightTextureFrame );

			atten[0] = flashlightState.m_fConstantAtten;		// Set the flashlight attenuation factors
			atten[1] = flashlightState.m_fLinearAtten;
			atten[2] = flashlightState.m_fQuadraticAtten;
			atten[3] = flashlightState.m_FarZ;
			pShaderAPI->SetPixelShaderConstant( PSREG_FLASHLIGHT_ATTENUATION, atten, 1 );

			pos[0] = flashlightState.m_vecLightOrigin[0];		// Set the flashlight origin
			pos[1] = flashlightState.m_vecLightOrigin[1];
			pos[2] = flashlightState.m_vecLightOrigin[2];
			pShaderAPI->SetPixelShaderConstant( PSREG_FLASHLIGHT_POSITION_RIM_BOOST, pos, 1 );	// steps on rim boost

			pShaderAPI->SetPixelShaderConstant( PSREG_FLASHLIGHT_TO_WORLD_TEXTURE, worldToTexture.Base(), 4 );

			// Tweaks associated with a given flashlight
			tweaks[0] = ShadowFilterFromState( flashlightState );
			tweaks[1] = ShadowAttenFromState( flashlightState );
			HashShadow2DJitter( flashlightState.m_flShadowJitterSeed, &tweaks[2], &tweaks[3] );
			pShaderAPI->SetPixelShaderConstant( PSREG_ENVMAP_TINT__SHADOW_TWEAKS, tweaks, 1 );

			// Dimensions of screen, used for screen-space noise map sampling
			float vScreenScale[4] = {1280.0f / 32.0f, 720.0f / 32.0f, 0, 0};
			int nWidth, nHeight;
			pShaderAPI->GetBackBufferDimensions( nWidth, nHeight );
			vScreenScale[0] = (float) nWidth  / 32.0f;
			vScreenScale[1] = (float) nHeight / 32.0f;
			pShaderAPI->SetPixelShaderConstant( PSREG_FLASHLIGHT_SCREEN_SCALE, vScreenScale, 1 );

			// dimhotepus: The camera position goes to c11, where teeth_flashlight_ps2x.fxc reads its
			// height for water fog. It went to c14 over the flashlight position, so the fog read c11
			// as the previous draw left it.
			float vEyePos_SpecExponent[4];
			pShaderAPI->GetWorldSpaceCameraPosition( vEyePos_SpecExponent );
			vEyePos_SpecExponent[3] = 0.0f;
			pShaderAPI->SetPixelShaderConstant( PSREG_EYEPOS_SPEC_EXPONENT, vEyePos_SpecExponent, 1 );

			if ( IsX360() )
			{
				pShaderAPI->SetBooleanPixelShaderConstant( 0, &flashlightState.m_nShadowQuality, 1 );
			}

#ifndef _X360
			if ( !g_pHardwareConfig->HasFastVertexTextures() )
#endif
			{
#ifdef STDSHADER_DX11
				DECLARE_DYNAMIC_VERTEX_SHADER( teeth_flashlight_vs50 );
#else
				DECLARE_DYNAMIC_VERTEX_SHADER( teeth_flashlight_vs20 );
#endif
				SET_DYNAMIC_VERTEX_SHADER_COMBO( DOWATERFOG, pShaderAPI->GetSceneFogMode() == MATERIAL_FOG_LINEAR_BELOW_FOG_Z );
				SET_DYNAMIC_VERTEX_SHADER_COMBO( SKINNING, pShaderAPI->GetCurrentNumBones() > 0 );
				SET_DYNAMIC_VERTEX_SHADER_COMBO( COMPRESSED_VERTS, (int)vertexCompression );
#ifdef STDSHADER_DX11
				SET_DYNAMIC_VERTEX_SHADER( teeth_flashlight_vs50 );
#else
				SET_DYNAMIC_VERTEX_SHADER( teeth_flashlight_vs20 );
#endif

				if( g_pHardwareConfig->SupportsPixelShaders_2_b() )
				{
#ifdef STDSHADER_DX11
					DECLARE_DYNAMIC_PIXEL_SHADER( teeth_flashlight_ps50 );
#else
					DECLARE_DYNAMIC_PIXEL_SHADER( teeth_flashlight_ps20b );
#endif
					SET_DYNAMIC_PIXEL_SHADER_COMBO( PIXELFOGTYPE, pShaderAPI->GetPixelFogCombo() );
					SET_DYNAMIC_PIXEL_SHADER_COMBO( FLASHLIGHTSHADOWS, bFlashlightShadows );
#ifdef STDSHADER_DX11
					SET_DYNAMIC_PIXEL_SHADER( teeth_flashlight_ps50 );
#else
					SET_DYNAMIC_PIXEL_SHADER( teeth_flashlight_ps20b );
#endif
				}
				else
				{
					DECLARE_DYNAMIC_PIXEL_SHADER( teeth_flashlight_ps20 );
					SET_DYNAMIC_PIXEL_SHADER_COMBO( PIXELFOGTYPE, pShaderAPI->GetPixelFogCombo() );
					SET_DYNAMIC_PIXEL_SHADER( teeth_flashlight_ps20 );
				}
			}
#ifndef _X360
			else
			{
				SetHWMorphVertexShaderState( VERTEX_SHADER_SHADER_SPECIFIC_CONST_6, VERTEX_SHADER_SHADER_SPECIFIC_CONST_7, SHADER_VERTEXTEXTURE_SAMPLER0 );

				DECLARE_DYNAMIC_VERTEX_SHADER( teeth_flashlight_vs30 );
				SET_DYNAMIC_VERTEX_SHADER_COMBO( DOWATERFOG, pShaderAPI->GetSceneFogMode() == MATERIAL_FOG_LINEAR_BELOW_FOG_Z );
				SET_DYNAMIC_VERTEX_SHADER_COMBO( SKINNING, pShaderAPI->GetCurrentNumBones() > 0 );
				SET_DYNAMIC_VERTEX_SHADER_COMBO( MORPHING,  pShaderAPI->IsHWMorphingEnabled() );
				SET_DYNAMIC_VERTEX_SHADER_COMBO( COMPRESSED_VERTS, (int)vertexCompression );
				SET_DYNAMIC_VERTEX_SHADER( teeth_flashlight_vs30 );

				DECLARE_DYNAMIC_PIXEL_SHADER( teeth_flashlight_ps30 );
				SET_DYNAMIC_PIXEL_SHADER_COMBO( PIXELFOGTYPE, pShaderAPI->GetPixelFogCombo() );
				SET_DYNAMIC_PIXEL_SHADER_COMBO( FLASHLIGHTSHADOWS, bFlashlightShadows );
				SET_DYNAMIC_PIXEL_SHADER( teeth_flashlight_ps30 );
			}
#endif

			if( params[INTRO]->GetIntValue() )
			{
				float curTime = params[WARPPARAM]->GetFloatValue();
				float timeVec[4] = { 0.0f, 0.0f, 0.0f, curTime };
				Assert( params[ENTITYORIGIN]->IsDefined() );
				params[ENTITYORIGIN]->GetVecValue( timeVec, 3 );
				pShaderAPI->SetVertexShaderConstant( VERTEX_SHADER_SHADER_SPECIFIC_CONST_9, timeVec, 1 );
			}
		}
		Draw();
	}

	SHADER_DRAW
	{
		SHADOW_STATE
		{
			SET_FLAGS2( MATERIAL_VAR2_LIGHTING_VERTEX_LIT );
		}
		bool hasFlashlight = UsingFlashlight( params );
		if ( !hasFlashlight || ( IsX360() || r_flashlight_version2.GetInt() ) )
		{
			DrawUsingVertexShader( params, pShaderAPI, pShaderShadow, vertexCompression );
			SHADOW_STATE
			{
				SetInitialShadowState();
			}
		}
		if( hasFlashlight )
		{
			DrawFlashlight( params, pShaderAPI, pShaderShadow, vertexCompression );
		}
	}
END_SHADER
