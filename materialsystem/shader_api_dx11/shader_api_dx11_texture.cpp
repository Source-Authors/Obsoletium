// Copyright Valve Corporation, All rights reserved.
//
// CShaderAPIDx11: textures, render targets, clears and copies.  Texture
// handle management is shaderapidx8.cpp code.

#include "shader_api_dx11.h"

#include <iterator>

#include "com_ptr_release_dx11.h"
#include "shader_device_dx11.h"
#include "shader_shadow_dx11.h"

#include "IHardwareConfigInternal.h"
#include "bitmap/imageformat.h"
#include "materialsystem/imaterialsystem.h"
#include "materialsystem/imaterialsystemhardwareconfig.h"
#include "materialsystem/materialsystem_config.h"
#include "materialsystem/itexture.h"
#include "shaderapi/ishaderutil.h"
#include "tier0/vprof.h"
#include "tier1/convar.h"
#include "tier1/KeyValues.h"
#include "tier1/strtools.h"
#include "vtf/vtf.h"
#include "windows/com_error_category.h"

// NOTE: This has to be the last file included!
#include "tier0/memdbgon.h"

namespace s1::shaderapidx11 {

static ConVar mat_texture_limit(
    "mat_texture_limit", "-1", FCVAR_NEVER_AS_STRING,
    "If this value is not -1, the material system will limit the amount of "
    "texture memory it uses in a frame."
    " Useful for identifying performance cliffs. The value is in kilobytes.");

// dimhotepus: The render textures of views (TEXTURE_CREATE_MULTISAMPLE_VIEW:
// water, monitors, portals) are anti-aliased as the scene.  Read when such a
// texture becomes render target 0, so a change applies from the next view
// drawn into it.  The DX9 shader API has the same.
static ConVar mat_antialias_rendertargets(
    "mat_antialias_rendertargets", "1", FCVAR_ARCHIVE,
    "Anti-alias water reflections and refractions, monitors and portal views "
    "as the scene (mat_antialias): 1 = on, 0 = off.");

namespace {

// dimhotepus: Whether a render target of these creation flags is drawn through
// a multisampled copy when the scene is multisampled.
[[nodiscard]] bool IsMultisampleWanted(int creation_flags) {
  return (creation_flags & TEXTURE_CREATE_MULTISAMPLE) != 0 ||
         ((creation_flags & TEXTURE_CREATE_MULTISAMPLE_VIEW) != 0 &&
          mat_antialias_rendertargets.GetBool());
}

}  // namespace

// FIXME!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!
// Could keep a free-list for this instead of linearly searching.  We
// don't create textures all the time, so this is probably fine for now.
// FIXME!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!
ShaderAPITextureHandle_t CShaderAPIDx11::CreateTextureHandle( void )
{
	ShaderAPITextureHandle_t handle;
	CreateTextureHandles( &handle, 1 );
	return handle;
}

void CShaderAPIDx11::CreateTextureHandles( ShaderAPITextureHandle_t *handles, int count )
{
	TM_ZONE_DEFAULT( TELEMETRY_LEVEL0 );

	if ( count <= 0 )
		return;

	MEM_ALLOC_CREDIT();

	int idxCreating = 0;
	ShaderAPITextureHandle_t hTexture;

	{
		tmZone( TELEMETRY_LEVEL0, TMZF_NONE, "%s - Search", __FUNCTION__ );

		for ( hTexture = m_Textures.Head(); hTexture != m_Textures.InvalidIndex(); hTexture = m_Textures.Next( hTexture ) )
		{
			if ( !( m_Textures[hTexture].m_Flags & Texture_t::IS_ALLOCATED ) )
			{
				handles[ idxCreating ++ ] = hTexture;
				if ( idxCreating >= count )
					return;
			}
		}
	}

	tmZone( TELEMETRY_LEVEL0, TMZF_NONE, "%s - Add", __FUNCTION__ );
	while ( idxCreating < count )
		handles[ idxCreating ++ ] = m_Textures.AddToTail();
}

void CShaderAPIDx11::SetupTextureGroup( ShaderAPITextureHandle_t hTexture, const char *pTextureGroupName )
{
	Texture_t *pTexture = &GetTexture( hTexture );

	Assert( !pTexture->m_pTextureGroupCounterGlobal );
	
	// Setup the texture group stuff.
	if ( pTextureGroupName && pTextureGroupName[0] != 0 )
	{
		pTexture->m_TextureGroupName = pTextureGroupName;
	}
	else
	{
		pTexture->m_TextureGroupName = TEXTURE_GROUP_UNACCOUNTED;
	}

	// 360 cannot vprof due to multicore loading until vprof is reentrant and these counters are real.
#if defined( VPROF_ENABLED )
	char counterName[256];
	V_sprintf_safe( counterName, "TexGroup_global_%s", pTexture->m_TextureGroupName.String() );
	pTexture->m_pTextureGroupCounterGlobal = g_VProfCurrentProfile.FindOrCreateCounter( counterName, COUNTER_GROUP_TEXTURE_GLOBAL );

	V_sprintf_safe( counterName, "TexGroup_frame_%s", pTexture->m_TextureGroupName.String() );
	pTexture->m_pTextureGroupCounterFrame = g_VProfCurrentProfile.FindOrCreateCounter( counterName, COUNTER_GROUP_TEXTURE_PER_FRAME );
#else
	pTexture->m_pTextureGroupCounterGlobal = NULL;
	pTexture->m_pTextureGroupCounterFrame  = NULL;
#endif

	if ( pTexture->m_pTextureGroupCounterGlobal )
	{
		[[maybe_unused]] constexpr auto maxCounterValue = std::numeric_limits<
			std::remove_pointer_t<
				decltype(pTexture->m_pTextureGroupCounterGlobal)>
		>::max();

		AssertMsg( maxCounterValue - static_cast<uintp>(pTexture->GetMemUsage()) >=
			*pTexture->m_pTextureGroupCounterGlobal,
			"TexGroup_global_%s counter overflow. %s (total) + %s (texture) > %s bytes (max).",
			pTexture->m_TextureGroupName.String(),
			V_pretifymem( static_cast<double>( *pTexture->m_pTextureGroupCounterGlobal ), 2, true ),
			V_pretifymem( static_cast<double>( pTexture->GetMemUsage() ), 2, true ),
			V_pretifynum( maxCounterValue ) );
		*pTexture->m_pTextureGroupCounterGlobal += pTexture->GetMemUsage();
	}
}

//-----------------------------------------------------------------------------
// Computes stats info for a texture
//-----------------------------------------------------------------------------
void CShaderAPIDx11::ComputeStatsInfo( ShaderAPITextureHandle_t hTexture, bool isCubeMap, bool isVolumeTexture )
{
	Texture_t &textureData = GetTexture( hTexture );

	textureData.m_SizeBytes = 0;
	textureData.m_SizeTexels = 0;
	textureData.m_LastBoundFrame = -1;

	if ( textureData.m_Flags & ( Texture_t::IS_DEPTH_STENCIL | Texture_t::IS_DEPTH_STENCIL_TEXTURE ) )
	{
		textureData.m_SizeTexels = textureData.m_Width * textureData.m_Height;
		textureData.m_SizeBytes = textureData.m_SizeTexels * 4 * textureData.m_nSampleCount;
		return;
	}

	if ( textureData.m_StorageFormat == IMAGE_FORMAT_NV_NULL )
		return;

	const int faces = isCubeMap ? 6 : 1;
	for ( int level = 0; level < textureData.m_NumLevels; ++level )
	{
		const int w = max( 1, textureData.m_Width >> level );
		const int h = max( 1, textureData.m_Height >> level );
		const int d = isVolumeTexture ? max( 1, textureData.m_Depth >> level ) : 1;

		textureData.m_SizeTexels += static_cast<intp>( w ) * h * d * faces;
		textureData.m_SizeBytes += ImageLoader::GetMemRequired( w, h, d, textureData.m_StorageFormat, false ) * faces;
	}

	textureData.m_SizeBytes *= textureData.m_NumCopies;
}

ShaderAPITextureHandle_t CShaderAPIDx11::CreateTexture(
	int			width, 
	int			height, 
	int			depth,
	ImageFormat dstImageFormat, 
	int			numMipLevels, 
	int			numCopies, 
	int			creationFlags,
	const char *pDebugName,
	const char *pTextureGroupName )
{
	ShaderAPITextureHandle_t handle = 0;
	CreateTextures( &handle, 1, width, height, depth, dstImageFormat, numMipLevels, numCopies, creationFlags, pDebugName, pTextureGroupName );
	return handle;
}

void CShaderAPIDx11::CreateTextures(
	ShaderAPITextureHandle_t *pHandles,
	int			count,
	int			width, 
	int			height, 
	int			depth,
	ImageFormat dstImageFormat, 
	int			numMipLevels, 
	int			numCopies, 
	int			creationFlags,
	const char *pDebugName,
	const char *pTextureGroupName )
{
	LOCK_SHADERAPI();

	if ( depth == 0 )
	{
		depth = 1;
	}

	const bool isCubeMap = (creationFlags & TEXTURE_CREATE_CUBEMAP) != 0;
	const bool isRenderTarget = (creationFlags & TEXTURE_CREATE_RENDERTARGET) != 0;

	// D3D11 has no managed pool: every texture keeps its data.
	creationFlags &= ~TEXTURE_CREATE_MANAGED;

	// Create a set of texture handles
	CreateTextureHandles( pHandles, count );

	unsigned short usSetFlags = 0;
	usSetFlags |= ( creationFlags & TEXTURE_CREATE_DYNAMIC ) ? Texture_t::IS_LOCKABLE : 0;
	usSetFlags |= ( creationFlags & TEXTURE_CREATE_VERTEXTEXTURE) ? Texture_t::IS_VERTEX_TEXTURE : 0;
	usSetFlags |= isRenderTarget ? Texture_t::IS_RENDER_TARGET : 0;

	if ( numCopies < 1 )
		numCopies = 1;

	for ( int idxFrame = 0; idxFrame < count; ++ idxFrame )
	{
		Texture_t *pTexture = &GetTexture( pHandles[ idxFrame ] );
		*pTexture = Texture_t();

		pTexture->m_Flags = Texture_t::IS_ALLOCATED;
		pTexture->m_DebugName = pDebugName;
		pTexture->m_Width = size_cast<short>( width );
		pTexture->m_Height = size_cast<short>( height );
		pTexture->m_Depth = size_cast<short>( depth );
		pTexture->m_Count = size_cast<short>( count );
		pTexture->m_CountIndex = size_cast<short>( idxFrame );

		pTexture->m_CreationFlags = creationFlags;
		pTexture->m_Flags |= usSetFlags;

		pTexture->m_NumCopies = size_cast<unsigned char>( numCopies );
		pTexture->m_Copies.SetCount( numCopies );
		const bool bDepthFormat =
			dstImageFormat == IMAGE_FORMAT_NV_DST16 || dstImageFormat == IMAGE_FORMAT_NV_DST24 ||
			dstImageFormat == IMAGE_FORMAT_NV_INTZ || dstImageFormat == IMAGE_FORMAT_NV_RAWZ ||
			dstImageFormat == IMAGE_FORMAT_ATI_DST16 || dstImageFormat == IMAGE_FORMAT_ATI_DST24;
		if ( bDepthFormat )
		{
			// Shadow depth render target: a sampleable depth buffer.
			pTexture->m_Flags |= Texture_t::IS_DEPTH_STENCIL_TEXTURE;
			pTexture->m_NumCopies = 1;
			pTexture->m_Copies.SetCount( 1 );
			if ( !CreateD3DDepthTexture( *pTexture, dstImageFormat, true, 1, 0, pDebugName ) )
			{
				Warning( "Unable to create depth texture %s (%dx%d, %s).\n",
					pDebugName ? pDebugName : "<unnamed>", width, height,
					ImageLoader::GetName( dstImageFormat ) );
			}
		}
		else for ( int k = 0; k < numCopies; ++k )
		{
			if ( !CreateD3DTexture( *pTexture, k, dstImageFormat, numMipLevels, creationFlags, pDebugName ) )
			{
				Warning( "Unable to create %s texture %s (%dx%dx%d, %s).\n",
					isRenderTarget ? "render target" : "",
					pDebugName ? pDebugName : "<unnamed>", width, height, depth,
					ImageLoader::GetName( dstImageFormat ) );
				break;
			}
		}

		pTexture->m_CurrentCopy = 0;
		pTexture->m_ImageFormat = dstImageFormat;
		pTexture->m_UTexWrap = D3DTADDRESS_CLAMP;
		pTexture->m_VTexWrap = D3DTADDRESS_CLAMP;
		pTexture->m_WTexWrap = D3DTADDRESS_CLAMP;

		if ( isRenderTarget )
		{
			if ( ( dstImageFormat == IMAGE_FORMAT_NV_INTZ   ) || ( dstImageFormat == IMAGE_FORMAT_NV_RAWZ   ) || 
				 ( dstImageFormat == IMAGE_FORMAT_ATI_DST16 ) || ( dstImageFormat == IMAGE_FORMAT_ATI_DST24 ) )
			{
				pTexture->m_MinFilter = pTexture->m_MagFilter = D3DTEXF_POINT;
			}
			else
			{
				pTexture->m_MinFilter = pTexture->m_MagFilter = D3DTEXF_LINEAR;
			}

			pTexture->m_MipFilter = (pTexture->m_NumLevels != 1) ? D3DTEXF_LINEAR : D3DTEXF_NONE;
		}
		else
		{
			pTexture->m_MipFilter = (pTexture->m_NumLevels != 1) ? D3DTEXF_LINEAR : D3DTEXF_NONE;
			pTexture->m_MinFilter = pTexture->m_MagFilter = D3DTEXF_LINEAR;
		}

		pTexture->m_SwitchNeeded = false;

		ComputeStatsInfo( pHandles[idxFrame], isCubeMap, (depth > 1) );
		SetupTextureGroup( pHandles[idxFrame], pTextureGroupName );
	}
}

//-----------------------------------------------------------------------------
// Indicates we're modifying a texture
//-----------------------------------------------------------------------------
void CShaderAPIDx11::ModifyTexture( ShaderAPITextureHandle_t textureHandle )
{
	tmZone( TELEMETRY_LEVEL2, TMZF_NONE, "%s", __FUNCTION__ );

	LOCK_SHADERAPI();
	// Can't do this if we're locked!
	Assert( m_ModifyTextureLockedLevel < 0 );

	AssertValidTextureHandle( textureHandle );
	m_ModifyTextureHandle = textureHandle;
	
	// If we're got a multi-copy texture, we need to up the current copy count
	Texture_t& tex = GetTexture( textureHandle );
	if (tex.m_NumCopies > 1)
	{
		// Each time we modify a texture, we'll want to switch texture
		// as soon as a TexImage2D call is made...
		tex.m_SwitchNeeded = true;
	}
}

//-----------------------------------------------------------------------------
// Advances the current copy of a texture...
//-----------------------------------------------------------------------------
void CShaderAPIDx11::AdvanceCurrentCopy( ShaderAPITextureHandle_t hTexture )
{
	// May need to switch textures....
	Texture_t& tex = GetTexture( hTexture );
	if (tex.m_NumCopies > 1)
	{
		if (++tex.m_CurrentCopy >= tex.m_NumCopies)
			tex.m_CurrentCopy = 0;

		// When the current copy changes, we need to make sure this texture
		// isn't bound to any stages any more; thereby guaranteeing the new
		// copy will be re-bound.
		UnbindTexture( hTexture );
	}
}

//-----------------------------------------------------------------------------
// Sets the priority
//-----------------------------------------------------------------------------
void CShaderAPIDx11::TexSetPriority( int )
{
	// D3D11 manages residency itself.
}

void CShaderAPIDx11::TexLodClamp( int finest )
{
	LOCK_SHADERAPI();

	ShaderAPITextureHandle_t hModifyTexture = GetModifyTextureHandle();
	if ( hModifyTexture == INVALID_SHADERAPI_TEXTURE_HANDLE )
		return;

	Texture_t& tex = GetTexture( hModifyTexture );
	tex.m_FinestMipmapLevel = finest;
}

void CShaderAPIDx11::TexLodBias( float bias )
{
	LOCK_SHADERAPI();

	ShaderAPITextureHandle_t hModifyTexture = GetModifyTextureHandle();
	if ( hModifyTexture == INVALID_SHADERAPI_TEXTURE_HANDLE )
		return;

	Texture_t& tex = GetTexture( hModifyTexture );
	tex.m_LodBias = bias;
}

//-----------------------------------------------------------------------------
// Texturemapping state
//-----------------------------------------------------------------------------
void CShaderAPIDx11::TexWrap( ShaderTexCoordComponent_t coord, ShaderTexWrapMode_t wrapMode )
{
	LOCK_SHADERAPI();

	ShaderAPITextureHandle_t hModifyTexture = GetModifyTextureHandle();
	if ( hModifyTexture == INVALID_SHADERAPI_TEXTURE_HANDLE )
		return;

	D3DTEXTUREADDRESS address;
	switch( wrapMode )
	{
	case SHADER_TEXWRAPMODE_CLAMP:
		address = D3DTADDRESS_CLAMP;
		break;
	case SHADER_TEXWRAPMODE_REPEAT:
		address = D3DTADDRESS_WRAP;
		break; 
	case SHADER_TEXWRAPMODE_BORDER:
		address = D3DTADDRESS_BORDER;
		break; 
	default:
		address = D3DTADDRESS_CLAMP;
		Warning( "CShaderAPIDx11::TexWrap: unknown wrapMode\n" );
		break;
	}

	switch( coord )
	{
	case SHADER_TEXCOORD_S:
		GetTexture( hModifyTexture ).m_UTexWrap = address;
		break;
	case SHADER_TEXCOORD_T:
		GetTexture( hModifyTexture ).m_VTexWrap = address;
		break;
	case SHADER_TEXCOORD_U:
		GetTexture( hModifyTexture ).m_WTexWrap = address;
		break;
	default:
		Warning( "CShaderAPIDx11::TexWrap: unknown coord\n" );
		break;
	}
}

void CShaderAPIDx11::TexMinFilter( ShaderTexFilterMode_t texFilterMode )
{
	LOCK_SHADERAPI();

	ShaderAPITextureHandle_t hModifyTexture = GetModifyTextureHandle();
	if ( hModifyTexture == INVALID_SHADERAPI_TEXTURE_HANDLE )
		return;

	switch( texFilterMode )
	{
	case SHADER_TEXFILTERMODE_NEAREST:
		GetTexture( hModifyTexture ).m_MinFilter = D3DTEXF_POINT;
		GetTexture( hModifyTexture ).m_MipFilter = D3DTEXF_NONE;
		break;
	case SHADER_TEXFILTERMODE_LINEAR:
		GetTexture( hModifyTexture ).m_MinFilter = D3DTEXF_LINEAR;
		GetTexture( hModifyTexture ).m_MipFilter = D3DTEXF_NONE;
		break;
	case SHADER_TEXFILTERMODE_NEAREST_MIPMAP_NEAREST:
		GetTexture( hModifyTexture ).m_MinFilter = D3DTEXF_POINT;
		GetTexture( hModifyTexture ).m_MipFilter = 
			GetTexture( hModifyTexture ).m_NumLevels != 1 ? D3DTEXF_POINT : D3DTEXF_NONE;
		break;
	case SHADER_TEXFILTERMODE_LINEAR_MIPMAP_NEAREST:
		GetTexture( hModifyTexture ).m_MinFilter = D3DTEXF_LINEAR;
		GetTexture( hModifyTexture ).m_MipFilter = 
			GetTexture( hModifyTexture ).m_NumLevels != 1 ? D3DTEXF_POINT : D3DTEXF_NONE;
		break;
	case SHADER_TEXFILTERMODE_NEAREST_MIPMAP_LINEAR:
		GetTexture( hModifyTexture ).m_MinFilter = D3DTEXF_POINT;
		GetTexture( hModifyTexture ).m_MipFilter = 
			GetTexture( hModifyTexture ).m_NumLevels != 1 ? D3DTEXF_LINEAR : D3DTEXF_NONE;
		break;
	case SHADER_TEXFILTERMODE_LINEAR_MIPMAP_LINEAR:
		GetTexture( hModifyTexture ).m_MinFilter = D3DTEXF_LINEAR;
		GetTexture( hModifyTexture ).m_MipFilter = 
			GetTexture( hModifyTexture ).m_NumLevels != 1 ? D3DTEXF_LINEAR : D3DTEXF_NONE;
		break;
	case SHADER_TEXFILTERMODE_ANISOTROPIC:
		GetTexture( hModifyTexture ).m_MinFilter = D3DTEXF_ANISOTROPIC;
		GetTexture( hModifyTexture ).m_MipFilter = 
			GetTexture( hModifyTexture ).m_NumLevels != 1 ? D3DTEXF_LINEAR : D3DTEXF_NONE;
		break;
	default:
		Warning( "CShaderAPIDx11::TexMinFilter: Unknown texFilterMode\n" );
		break;
	}
}

void CShaderAPIDx11::TexMagFilter( ShaderTexFilterMode_t texFilterMode )
{
	LOCK_SHADERAPI();

	ShaderAPITextureHandle_t hModifyTexture = GetModifyTextureHandle();
	if ( hModifyTexture == INVALID_SHADERAPI_TEXTURE_HANDLE )
		return;

	switch( texFilterMode )
	{
	case SHADER_TEXFILTERMODE_NEAREST:
		GetTexture( hModifyTexture ).m_MagFilter = D3DTEXF_POINT;
		break;
	case SHADER_TEXFILTERMODE_LINEAR:
		GetTexture( hModifyTexture ).m_MagFilter = D3DTEXF_LINEAR;
		break;
	case SHADER_TEXFILTERMODE_NEAREST_MIPMAP_NEAREST:
		Warning( "CShaderAPIDx11::TexMagFilter: SHADER_TEXFILTERMODE_NEAREST_MIPMAP_NEAREST is invalid\n" );
		break;
	case SHADER_TEXFILTERMODE_LINEAR_MIPMAP_NEAREST:
		Warning( "CShaderAPIDx11::TexMagFilter: SHADER_TEXFILTERMODE_LINEAR_MIPMAP_NEAREST is invalid\n" );
		break;
	case SHADER_TEXFILTERMODE_NEAREST_MIPMAP_LINEAR:
		Warning( "CShaderAPIDx11::TexMagFilter: SHADER_TEXFILTERMODE_NEAREST_MIPMAP_LINEAR is invalid\n" );
		break;
	case SHADER_TEXFILTERMODE_LINEAR_MIPMAP_LINEAR:
		Warning( "CShaderAPIDx11::TexMagFilter: SHADER_TEXFILTERMODE_LINEAR_MIPMAP_LINEAR is invalid\n" );
		break;
	case SHADER_TEXFILTERMODE_ANISOTROPIC:
		GetTexture( hModifyTexture ).m_MagFilter = g_pHardwareConfig->Caps().m_bSupportsMagAnisotropicFiltering ? D3DTEXF_ANISOTROPIC : D3DTEXF_LINEAR;
		break;
	default:
		Warning( "CShaderAPIDx11::TexMAGFilter: Unknown texFilterMode\n" );
		break;
	}
}

//-----------------------------------------------------------------------------
// Is the texture resident?
//-----------------------------------------------------------------------------
bool CShaderAPIDx11::IsTextureResident( ShaderAPITextureHandle_t textureHandle )
{
	return true;
}

//-----------------------------------------------------------------------------
// Inline methods
//-----------------------------------------------------------------------------
inline ShaderAPITextureHandle_t CShaderAPIDx11::GetModifyTextureHandle() const
{
	return m_ModifyTextureHandle;
}

inline ShaderAPITextureHandle_t CShaderAPIDx11::GetBoundTextureBindId( Sampler_t sampler ) const
{
	return SamplerState( sampler ).m_BoundTexture;
}

inline bool CShaderAPIDx11::WouldBeOverTextureLimit( ShaderAPITextureHandle_t hTexture )
{
	if ( IsPC() )
	{
		if ( mat_texture_limit.GetInt() < 0 )
			return false;

		Texture_t &tex = GetTexture( hTexture );
		if ( tex.m_LastBoundFrame == m_CurrentFrame )
			return false;

		return m_nTextureMemoryUsedLastFrame + tex.GetMemUsage() > (mat_texture_limit.GetInt() * static_cast<intp>(1024));
	}
	return false;
}

//-----------------------------------------------------------------------------
// Sets state on the board related to the texture state
//-----------------------------------------------------------------------------
void CShaderAPIDx11::SetTextureState( Sampler_t sampler, ShaderAPITextureHandle_t hTexture, bool force )
{
	// Get the dynamic texture info
	SamplerState_t &samplerState = SamplerState( sampler );

	// Set the texture state, but only if it changes
	if ( ( samplerState.m_BoundTexture == hTexture ) && !force )
		return;

	// Disabling texturing
	if ( hTexture == INVALID_SHADERAPI_TEXTURE_HANDLE || WouldBeOverTextureLimit( hTexture ) )
	{
		samplerState.m_BoundTexture = INVALID_SHADERAPI_TEXTURE_HANDLE;
		return;
	}

	samplerState.m_BoundTexture = hTexture;

	// SRV and sampler are bound at draw, see CommitTextures.
	Texture_t &tex = GetTexture( hTexture );

	if ( tex.m_LastBoundFrame != m_CurrentFrame )
	{
		tex.m_LastBoundFrame = m_CurrentFrame;
		tex.m_nTimesBoundThisFrame = 0;

		if ( tex.m_pTextureGroupCounterFrame )
		{
			// Update the per-frame texture group counter.
			*tex.m_pTextureGroupCounterFrame += tex.GetMemUsage();
		}

		// Track memory usage.
		m_nTextureMemoryUsedLastFrame += tex.GetMemUsage();
	}

	if ( !m_bDebugTexturesRendering )
		++tex.m_nTimesBoundThisFrame;

	tex.m_nTimesBoundMax = MAX( tex.m_nTimesBoundMax, tex.m_nTimesBoundThisFrame );
}

void CShaderAPIDx11::BindTexture( Sampler_t sampler, ShaderAPITextureHandle_t textureHandle )
{
	LOCK_SHADERAPI();
	SetTextureState( sampler, textureHandle );
}

void CShaderAPIDx11::BindVertexTexture( VertexTextureSampler_t nStage, ShaderAPITextureHandle_t textureHandle )
{
	Assert( g_pMaterialSystemHardwareConfig->GetVertexTextureCount() != 0 );
	Assert( nStage >= SHADER_VERTEXTEXTURE_SAMPLER0 && nStage < SHADER_VERTEXTEXTURE_COUNT );

	LOCK_SHADERAPI();

	if ( nStage < SHADER_VERTEXTEXTURE_SAMPLER0 || nStage >= SHADER_VERTEXTEXTURE_COUNT )
		return;

	m_DynamicState.m_VertexTextureState[nStage].m_BoundTexture = textureHandle;
}

//-----------------------------------------------------------------------------
// Unbinds a texture from all texture stages
//-----------------------------------------------------------------------------
void CShaderAPIDx11::UnbindTexture( ShaderAPITextureHandle_t hTexture )
{
	// Make sure no texture units are currently bound to it...
	for ( int unit = 0; unit < g_pHardwareConfig->GetSamplerCount(); ++unit )
	{
		if ( hTexture == SamplerState( unit ).m_BoundTexture )
		{
			// Gotta set this here because INVALID_SHADERAPI_TEXTURE_HANDLE means don't actually
			// set bound texture (it's used for disabling texturemapping)
			SamplerState( unit ).m_BoundTexture = INVALID_SHADERAPI_TEXTURE_HANDLE;
			SetTextureState( (Sampler_t)unit, INVALID_SHADERAPI_TEXTURE_HANDLE );
		}
	}

	int nVertexTextureCount = g_pHardwareConfig->GetVertexTextureCount();
	for ( int nSampler = 0; nSampler < nVertexTextureCount; ++nSampler )
	{
		if ( hTexture == m_DynamicState.m_VertexTextureState[ nSampler ].m_BoundTexture )
		{
			// Gotta set this here because INVALID_SHADERAPI_TEXTURE_HANDLE means don't actually
			// set bound texture (it's used for disabling texturemapping)
			BindVertexTexture( (VertexTextureSampler_t)nSampler, INVALID_SHADERAPI_TEXTURE_HANDLE );
		}
	}
}

//-----------------------------------------------------------------------------
// Deletes a texture...
//-----------------------------------------------------------------------------
void CShaderAPIDx11::DeleteTexture( ShaderAPITextureHandle_t textureHandle )
{
	LOCK_SHADERAPI();
	AssertValidTextureHandle( textureHandle );

	if ( !TextureIsAllocated( textureHandle ) )
	{
		// already deallocated
		return;
	}
	
	// Unbind it!
	UnbindTexture( textureHandle );

	// D3D9 keeps a deleted render target surface alive while it is bound.
	// Handles get reused here: fall back to the default targets instead of
	// rendering into an unrelated texture later.
	for ( int i = 0; i < static_cast<int>( ARRAYSIZE( m_hRenderTargets ) ); ++i )
	{
		if ( m_hRenderTargets[i] == textureHandle )
		{
			m_hRenderTargets[i] = i == 0 ? SHADER_RENDERTARGET_BACKBUFFER : SHADER_RENDERTARGET_NONE;
		}
	}
	if ( m_hDepthTarget == textureHandle )
	{
		m_hDepthTarget = SHADER_RENDERTARGET_DEPTHBUFFER;
	}

	// Delete it baby
	DeleteD3DTexture( textureHandle );

	// Now remove the texture from the list
	// Mark as deallocated so that it can be reused.
	GetTexture( textureHandle ).m_Flags = 0;
}

//-----------------------------------------------------------------------------
// Releases all textures
//-----------------------------------------------------------------------------
void CShaderAPIDx11::ReleaseAllTextures()
{
	ClearStdTextureHandles();
	ShaderAPITextureHandle_t hTexture;
	for ( hTexture = m_Textures.Head(); hTexture != m_Textures.InvalidIndex(); hTexture = m_Textures.Next( hTexture ) )
	{
		if ( TextureIsAllocated( hTexture ) )
		{
			// Delete it baby
			DeleteD3DTexture( hTexture );
		}
	}

	// Make sure all texture units are pointing to nothing
	for (int unit = 0; unit < g_pHardwareConfig->GetSamplerCount(); ++unit )
	{
		SamplerState( unit ).m_BoundTexture = INVALID_SHADERAPI_TEXTURE_HANDLE;
		SetTextureState( (Sampler_t)unit, INVALID_SHADERAPI_TEXTURE_HANDLE );
	}
}

void CShaderAPIDx11::DeleteAllTextures()
{
	ReleaseAllTextures();
	m_Textures.Purge();
}

bool CShaderAPIDx11::IsTexture( ShaderAPITextureHandle_t textureHandle )
{
	LOCK_SHADERAPI();

	if ( !TextureIsAllocated( textureHandle ) )
		return false;

	const Texture_t &tex = GetTexture( textureHandle );
	// Null color render targets have no resource but are valid.
	if ( tex.m_StorageFormat == IMAGE_FORMAT_NV_NULL )
		return true;

	return tex.m_Copies.Count() > 0 && tex.m_Copies[0].IsValid();
}

//-----------------------------------------------------------------------------
// Level of anisotropic filtering
//-----------------------------------------------------------------------------
void CShaderAPIDx11::SetAnisotropicLevel( int nAnisotropyLevel )
{
	LOCK_SHADERAPI();

	// NOTE: This must be called before the rest of the code in this function so
	//       anisotropic can be set per-texture to force it on! This will also avoid
	//       a possible infinite loop that existed before.
	g_pShaderUtil->NoteAnisotropicLevel( nAnisotropyLevel );

	// Never set this to 1. In the case we want it set to 1, we will use this to override
	//   aniso per-texture, so set it to something reasonable
	if ( nAnisotropyLevel > g_pHardwareConfig->Caps().m_nMaxAnisotropy || nAnisotropyLevel <= 1 )
	{
		// Set it to 1/4 the max but between 2-8
		nAnisotropyLevel = max( 2, min( 8, ( g_pHardwareConfig->Caps().m_nMaxAnisotropy / 4 ) ) );
	}

	// Samplers are created at draw from this.
	for ( int i = 0; i < MAX_SAMPLERS; ++i )
	{
		SamplerState(i).m_nAnisotropicLevel = nAnisotropyLevel;
	}
}

bool CShaderAPIDx11::IsDebugTextureListFresh( int numFramesAllowed /* = 1 */ )
{
	return ( m_nDebugDataExportFrame <= m_CurrentFrame ) && ( m_nDebugDataExportFrame >= m_CurrentFrame - numFramesAllowed );
}

bool CShaderAPIDx11::SetDebugTextureRendering( bool bEnable )
{
	bool bVal = m_bDebugTexturesRendering;
	m_bDebugTexturesRendering = bEnable;
	return bVal;
}

void CShaderAPIDx11::EnableDebugTextureList( bool bEnable )
{
	m_bEnableDebugTextureList = bEnable;
}

void CShaderAPIDx11::EnableGetAllTextures( bool bEnable )
{
	m_bDebugGetAllTextures = bEnable;
}

KeyValues* CShaderAPIDx11::GetDebugTextureList()
{
	return m_pDebugTextureList;
}

int CShaderAPIDx11::GetTextureMemoryUsed( TextureMemoryType eTextureMemory )
{
	switch ( eTextureMemory )
	{
	case MEMORY_BOUND_LAST_FRAME:
		return m_nTextureMemoryUsedLastFrame;
	case MEMORY_TOTAL_LOADED:
		return m_nTextureMemoryUsedTotal;
	case MEMORY_ESTIMATE_PICMIP_1:
		return m_nTextureMemoryUsedPicMip1;
	case MEMORY_ESTIMATE_PICMIP_2:
		return m_nTextureMemoryUsedPicMip2;
	default:
		return 0;
	}
}

void CShaderAPIDx11::ExportTextureList()
{
	if ( !m_bEnableDebugTextureList )
		return;

	if ( IsDeactivated() )
		// Device vanished...
		return;

	m_nDebugDataExportFrame = m_CurrentFrame;

	if ( m_pDebugTextureList )
		m_pDebugTextureList->deleteThis();

	m_pDebugTextureList = new KeyValues( "TextureList" );

	m_nTextureMemoryUsedTotal = 0;
	m_nTextureMemoryUsedPicMip1 = 0;
	m_nTextureMemoryUsedPicMip2 = 0;
	for ( ShaderAPITextureHandle_t hTexture = m_Textures.Head() ; hTexture != m_Textures.InvalidIndex(); hTexture = m_Textures.Next( hTexture ) )
	{
		Texture_t &tex = m_Textures[hTexture];
		
		if ( !( tex.m_Flags & Texture_t::IS_ALLOCATED ) )
			continue;

		// Compute total texture memory usage
		m_nTextureMemoryUsedTotal += tex.GetMemUsage();

		// Compute picmip memory usage
		{
			intp numBytes = tex.GetMemUsage();

			if ( tex.m_NumLevels > 1 )
			{
				if ( tex.GetWidth() > 4 || tex.GetHeight() > 4 || tex.GetDepth() > 4 )
				{
					intp topmipsize = ImageLoader::GetMemRequired( tex.GetWidth(), tex.GetHeight(), tex.GetDepth(), tex.GetImageFormat(), false );
					numBytes -= topmipsize;

					m_nTextureMemoryUsedPicMip1 += numBytes;

					if ( tex.GetWidth() > 8 || tex.GetHeight() > 8 || tex.GetDepth() > 8 )
					{
						int othermipsizeRatio = ( ( tex.GetWidth() > 8 ) ? 2 : 1 ) * ( ( tex.GetHeight() > 8 ) ? 2 : 1 ) * ( ( tex.GetDepth() > 8 ) ? 2 : 1 );
						intp othermipsize = topmipsize / othermipsizeRatio;
						numBytes -= othermipsize;
					}

					m_nTextureMemoryUsedPicMip1 += numBytes;
				}
				else
				{
					m_nTextureMemoryUsedPicMip1 += numBytes;
					m_nTextureMemoryUsedPicMip2 += numBytes;
				}
			}
			else
			{
				m_nTextureMemoryUsedPicMip1 += numBytes;
				m_nTextureMemoryUsedPicMip2 += numBytes;
			}
		}

		if ( !m_bDebugGetAllTextures &&
				tex.m_LastBoundFrame != m_CurrentFrame )
			continue;

		if ( tex.m_LastBoundFrame != m_CurrentFrame )
			tex.m_nTimesBoundThisFrame = 0;

		KeyValues *pSubKey = m_pDebugTextureList->CreateNewKey();
		pSubKey->SetString( "Name", tex.m_DebugName.String() );
		pSubKey->SetString( "TexGroup", tex.m_TextureGroupName.String() );
#ifdef PLATFORM_64BITS
		pSubKey->SetUint64( "Size", tex.GetMemUsage() );
#else
		pSubKey->SetInt( "Size", tex.GetMemUsage() );
#endif
		if ( tex.GetCount() > 1 )
			pSubKey->SetInt( "Count", tex.GetCount() );
		pSubKey->SetString( "Format", ImageLoader::GetName( tex.GetImageFormat() ) );
		pSubKey->SetInt( "Width", tex.GetWidth() );
		pSubKey->SetInt( "Height", tex.GetHeight() );

		pSubKey->SetInt( "BindsMax", tex.m_nTimesBoundMax );
		pSubKey->SetInt( "BindsFrame", tex.m_nTimesBoundThisFrame );
	}

	int nWidth = 0, nHeight = 0;
	GetBackBufferDimensions( nWidth, nHeight );
	AddBufferToTextureList( "BACKBUFFER", nWidth, nHeight, IMAGE_FORMAT_BGRA8888 );
	AddBufferToTextureList( "FRONTBUFFER", nWidth, nHeight, IMAGE_FORMAT_BGRA8888 );
	AddBufferToTextureList( "DEPTHBUFFER", nWidth, nHeight, IMAGE_FORMAT_BGRA8888 );
}

void CShaderAPIDx11::AddBufferToTextureList( const char *pName, int width, int height, ImageFormat format )
{
	if ( !m_pDebugTextureList )
		return;

	KeyValues *pSubKey = m_pDebugTextureList->CreateNewKey();
	pSubKey->SetString( "Name", pName );
	pSubKey->SetString( "TexGroup", TEXTURE_GROUP_RENDER_TARGET );
	pSubKey->SetInt( "Size", ImageLoader::GetMemRequired( width, height, 1, format, false ) );
	pSubKey->SetString( "Format", ImageLoader::GetName( format ) );
	pSubKey->SetInt( "Width", width );
	pSubKey->SetInt( "Height", height );
	pSubKey->SetInt( "BindsMax", 1 );
	pSubKey->SetInt( "BindsFrame", 1 );
}

//-----------------------------------------------------------------------------
// Deletes a texture...
//-----------------------------------------------------------------------------
void CShaderAPIDx11::DeleteD3DTexture( ShaderAPITextureHandle_t hTexture )
{
	Texture_t &texture = GetTexture( hTexture );

	// dimhotepus: With its bookkeeping (render target 0, unresolved count).
	ReleaseMultisampleTarget( hTexture );

	for ( auto &copy : texture.m_Copies )
	{
		copy.Release();
	}
	texture.m_Copies.Purge();

	if ( texture.m_pTextureGroupCounterGlobal )
	{
		AssertMsg( *texture.m_pTextureGroupCounterGlobal >= static_cast<uintp>(texture.GetMemUsage()),
			"Texture group %s memory counter %s underflow (%s used by %s).",
			texture.m_TextureGroupName.String(),
			V_pretifymem( *texture.m_pTextureGroupCounterGlobal, 2, true ),
			V_pretifymem( texture.GetMemUsage(), 2, true ),
			texture.m_DebugName.String() );

		*texture.m_pTextureGroupCounterGlobal -= texture.GetMemUsage();
		texture.m_pTextureGroupCounterGlobal = NULL;
	}

	texture.m_SizeBytes = 0;
}

//-----------------------------------------------------------------------------
// Returns true if we're modulating constant color into the vertex color
//-----------------------------------------------------------------------------
bool CShaderAPIDx11::IsModulatingVertexColor() const
{
	// dimhotepus: No current snapshot: was a null dereference.
	const ShadowShaderState_t *pShaderState = m_SnapshotTable.CurrentShadowShaderState();
	return pShaderState && pShaderState->m_ModulateConstantColor;
}

//-----------------------------------------------------------------------------
// Returns the nearest supported format
//-----------------------------------------------------------------------------
ImageFormat CShaderAPIDx11::GetNearestSupportedFormat( ImageFormat fmt, bool bFilteringRequired /* = true */ ) const
{
	return s1::shaderapidx11::FindNearestSupportedFormat( fmt, false, false, bFilteringRequired );
}

ImageFormat CShaderAPIDx11::GetNearestRenderTargetFormat( ImageFormat fmt ) const
{
	return s1::shaderapidx11::FindNearestSupportedFormat( fmt, false, true, false );
}

bool CShaderAPIDx11::DoRenderTargetsNeedSeparateDepthBuffer() const
{
	// dimhotepus: No, with anti-aliasing on too.  D3D11 needs depth buffers
	// matching the render target's size and sample count: CommitRenderTargets
	// gives texture targets the scene depth buffer when it matches, else a
	// pooled one of their size and samples, shared by the targets of that size.
	// An own one each was a depth buffer of the screen's size for each frame
	// buffer copy, and an anti-aliasing change (ReconfigureMode) didn't re-create
	// the textures to add or drop them.
	return false;
}

//-----------------------------------------------------------------------------
// Texture image upload
//-----------------------------------------------------------------------------
void CShaderAPIDx11::TexImage2D( 
	int			level,
	int			cubeFaceID, 
	ImageFormat	dstFormat, 
	int			z, 
	int			width, 
	int			height, 
	ImageFormat srcFormat, 
	bool		bSrcIsTiled,
	void		*pSrcData )
{
	LOCK_SHADERAPI();

	Assert( pSrcData );
	AssertValidTextureHandle( GetModifyTextureHandle() );

	if ( !m_Textures.IsValidIndex( GetModifyTextureHandle() ) )
		return;

	Assert( (width <= g_pHardwareConfig->Caps().m_MaxTextureWidth) && (height <= g_pHardwareConfig->Caps().m_MaxTextureHeight) );

	// This test here just makes sure we don't try to download mipmap levels
	// if we weren't able to create them in the first place
	Texture_t& tex = GetTexture( GetModifyTextureHandle() );
	if ( level >= tex.m_NumLevels )
		return;

	// May need to switch textures....
	if (tex.m_SwitchNeeded)
	{
		AdvanceCurrentCopy( GetModifyTextureHandle() );
		tex.m_SwitchNeeded = false;
	}

	// No FlushBufferedPrimitives here, same as DX9: textures download lazily
	// while a material initializes or binds them, flushing there draws the
	// buffered mesh from inside a shader draw (CShaderSystem re-entrancy).
	// The device context keeps the order, so buffered draws still see the
	// texture as it was when they are flushed, like D3D9.

	LoadTextureImage( tex, tex.m_CurrentCopy, level, cubeFaceID, z, 0, 0,
		width, height, srcFormat, pSrcData, 0 );
}

//-----------------------------------------------------------------------------
// Upload to a sub-piece of a texture
//-----------------------------------------------------------------------------
void CShaderAPIDx11::TexSubImage2D( 
	int			level, 
	int			cubeFaceID,
	int			xOffset,
	int			yOffset, 
	int			zOffset,
	int			width,
	int			height,
	ImageFormat srcFormat,
	int			srcStride,
	bool		bSrcIsTiled,
	void		*pSrcData )
{
	LOCK_SHADERAPI();

	Assert( pSrcData );
	AssertValidTextureHandle( GetModifyTextureHandle() );

	if ( !m_Textures.IsValidIndex( GetModifyTextureHandle() ) )
		return;

	// NOTE: This can only be done with procedural textures if this method is
	// being used to download the entire texture, cause last frame's partial update
	// may be in a completely different texture! Sadly, I don't have all of the
	// information I need, but I can at least check a couple things....
#ifndef NDEBUG
	if ( GetTexture( GetModifyTextureHandle() ).m_NumCopies > 1 )
	{
		Assert( (xOffset == 0) && (yOffset == 0) );
	}
#endif

	// This test here just makes sure we don't try to download mipmap levels
	// if we weren't able to create them in the first place
	Texture_t& tex = GetTexture( GetModifyTextureHandle() );
	if ( level >= tex.m_NumLevels )
		return;

	// May need to switch textures....
	if ( tex.m_SwitchNeeded )
	{
		AdvanceCurrentCopy( GetModifyTextureHandle() );
		tex.m_SwitchNeeded = false;
	}

	// No FlushBufferedPrimitives here, same as DX9: textures download lazily
	// while a material initializes or binds them, flushing there draws the
	// buffered mesh from inside a shader draw (CShaderSystem re-entrancy).
	// The device context keeps the order, so buffered draws still see the
	// texture as it was when they are flushed, like D3D9.

	LoadTextureImage( tex, tex.m_CurrentCopy, level, cubeFaceID, zOffset,
		xOffset, yOffset, width, height, srcFormat, pSrcData, srcStride );
}

//-----------------------------------------------------------------------------
// Volume texture upload
//-----------------------------------------------------------------------------
void CShaderAPIDx11::TexImageFromVTF( IVTFTexture *pVTF, int iVTFFrame )
{
	LOCK_SHADERAPI();

	Assert( pVTF );
	AssertValidTextureHandle( GetModifyTextureHandle() );

	if ( !m_Textures.IsValidIndex( GetModifyTextureHandle() ) )
		return;

	Texture_t& tex = GetTexture( GetModifyTextureHandle() );

	// May need to switch textures....
	if (tex.m_SwitchNeeded)
	{
		AdvanceCurrentCopy( GetModifyTextureHandle() );
		tex.m_SwitchNeeded = false;
	}

	// No FlushBufferedPrimitives here, same as DX9: textures download lazily
	// while a material initializes or binds them, flushing there draws the
	// buffered mesh from inside a shader draw (CShaderSystem re-entrancy).
	// The device context keeps the order, so buffered draws still see the
	// texture as it was when they are flushed, like D3D9.

	LoadTextureFromVTF( tex, tex.m_CurrentCopy, pVTF, iVTFFrame );
}

bool CShaderAPIDx11::TexLock( int level, int cubeFaceID, int xOffset, int yOffset, 
								int width, int height, CPixelWriter& writer )
{
	LOCK_SHADERAPI();

	Assert( m_ModifyTextureLockedLevel < 0 );

	ShaderAPITextureHandle_t hTexture = GetModifyTextureHandle();
	if ( !m_Textures.IsValidIndex( hTexture ) )
		return false;

	// This test here just makes sure we don't try to download mipmap levels
	// if we weren't able to create them in the first place
	Texture_t& tex = GetTexture( hTexture );
	if ( level >= tex.m_NumLevels  )
		return false;

	// May need to switch textures....
	if ( tex.m_SwitchNeeded )
	{
		AdvanceCurrentCopy( hTexture );
		tex.m_SwitchNeeded = false;
	}

	const bool bOK = LockTexture( tex, tex.m_CurrentCopy, level, cubeFaceID,
		xOffset, yOffset, width, height, writer );
	if ( bOK )
	{
		m_ModifyTextureLockedLevel = size_cast<char>( level );
		m_ModifyTextureLockedFace = size_cast<unsigned char>( cubeFaceID );
	}
	return bOK;
}

void CShaderAPIDx11::TexUnlock( )
{
	LOCK_SHADERAPI();

	if ( m_ModifyTextureLockedLevel >= 0 )
	{
		// No FlushBufferedPrimitives, see TexImage2D.

		// dimhotepus: The texture may be gone (deleted / device recovered
		// while locked), Release forgot the lock then.
		const ShaderAPITextureHandle_t hTexture = GetModifyTextureHandle();
		if ( m_Textures.IsValidIndex( hTexture ) )
		{
			Texture_t& tex = GetTexture( hTexture );
			UnlockTexture( tex, tex.m_CurrentCopy, m_ModifyTextureLockedLevel,
				m_ModifyTextureLockedFace );
		}
		m_ModifyTextureLockedLevel = -1;
	}
}

//-----------------------------------------------------------------------------
// Depth textures
//-----------------------------------------------------------------------------
ShaderAPITextureHandle_t CShaderAPIDx11::CreateDepthTexture(
    ImageFormat renderTargetFormat, int width, int height,
    const char *pDebugName, bool bTexture) {
  LOCK_SHADERAPI();

  ShaderAPITextureHandle_t i = CreateTextureHandle();
  Texture_t *pTexture = &GetTexture(i);
  *pTexture = Texture_t();

  pTexture->m_Flags = Texture_t::IS_ALLOCATED;
  pTexture->m_Flags |=
      bTexture ? Texture_t::IS_DEPTH_STENCIL_TEXTURE : Texture_t::IS_DEPTH_STENCIL;

  pTexture->m_DebugName = pDebugName;
  pTexture->m_Width = size_cast<short>(width);
  pTexture->m_Height = size_cast<short>(height);
  pTexture->m_Depth = 1;       // fake
  pTexture->m_Count = 1;       // created single texture
  pTexture->m_CountIndex = 0;  // created single texture
  pTexture->m_CreationFlags = 0;  // fake
  pTexture->m_NumCopies = 1;
  pTexture->m_CurrentCopy = 0;
  pTexture->m_NumLevels = 1;
  pTexture->m_ImageFormat = renderTargetFormat;
  pTexture->m_MinFilter = pTexture->m_MagFilter = D3DTEXF_POINT;
  pTexture->m_MipFilter = D3DTEXF_NONE;
  pTexture->m_Copies.SetCount(1);

  // Depth buffers are single sampled: render targets are, see
  // DoRenderTargetsNeedSeparateDepthBuffer.
  if (!CreateD3DDepthTexture(*pTexture, renderTargetFormat, bTexture, 1, 0,
                             pDebugName)) {
    Warning("Unable to create depth texture %s (%dx%d).\n",
            pDebugName ? pDebugName : "<unnamed>", width, height);
  }

  ComputeStatsInfo(i, false, false);
  SetupTextureGroup(i, TEXTURE_GROUP_RENDER_TARGET);

  return i;
}

//-----------------------------------------------------------------------------
// Render targets
//-----------------------------------------------------------------------------
void CShaderAPIDx11::SetRenderTarget(ShaderAPITextureHandle_t colorTextureHandle,
                                     ShaderAPITextureHandle_t depthTextureHandle) {
  LOCK_SHADERAPI();
  SetRenderTargetEx(0, colorTextureHandle, depthTextureHandle);
}

void CShaderAPIDx11::SetRenderTargetEx(int nRenderTargetID,
                                       ShaderAPITextureHandle_t colorTextureHandle,
                                       ShaderAPITextureHandle_t depthTextureHandle) {
  LOCK_SHADERAPI();

  if (nRenderTargetID < 0 ||
      nRenderTargetID >= static_cast<int>(ARRAYSIZE(m_hRenderTargets)))
    return;

  if (IsDeactivated()) {
    // Remember it anyway, it is applied when the device comes back.
    m_hRenderTargets[nRenderTargetID] = colorTextureHandle;
    if (nRenderTargetID == 0) {
      m_hDepthTarget = depthTextureHandle;
      // dimhotepus: No device to update the multisampled copy with.
      SetRenderTarget0Multisample(colorTextureHandle, false);
    }
    return;
  }

  FlushBufferedPrimitives();

  // GetDepthTarget only applies for the 0th target
  if (nRenderTargetID > 0) {
    depthTextureHandle = SHADER_RENDERTARGET_NONE;
  }

  bool usingTextureTarget = false;

  if (colorTextureHandle != SHADER_RENDERTARGET_BACKBUFFER &&
      colorTextureHandle != SHADER_RENDERTARGET_NONE) {
    if (!TextureIsAllocated(colorTextureHandle)) return;

    UnbindTexture(colorTextureHandle);
    usingTextureTarget = true;
  }

  if (depthTextureHandle != SHADER_RENDERTARGET_DEPTHBUFFER &&
      depthTextureHandle != SHADER_RENDERTARGET_NONE) {
    if (!TextureIsAllocated(depthTextureHandle)) return;

    UnbindTexture(depthTextureHandle);
    usingTextureTarget = true;
  }

  m_hRenderTargets[nRenderTargetID] = colorTextureHandle;
  if (nRenderTargetID == 0) {
    m_hDepthTarget = depthTextureHandle;
    // dimhotepus: Drawn through its multisampled copy (render target 0 only:
    // render targets have the same samples), and what the one before drew
    // waits for a resolve.
    SetRenderTarget0Multisample(colorTextureHandle, true);
    m_UsingTextureRenderTarget = usingTextureTarget;
    m_bUsingBackBuffer = colorTextureHandle == SHADER_RENDERTARGET_BACKBUFFER;
    m_bUsingDefaultDepth = depthTextureHandle == SHADER_RENDERTARGET_DEPTHBUFFER;

    if (m_UsingTextureRenderTarget) {
      ShaderAPITextureHandle_t h =
          depthTextureHandle != SHADER_RENDERTARGET_DEPTHBUFFER &&
                  depthTextureHandle != SHADER_RENDERTARGET_NONE
              ? depthTextureHandle
              : colorTextureHandle;
      if (h == SHADER_RENDERTARGET_BACKBUFFER || h == SHADER_RENDERTARGET_NONE) {
        GetBackBufferDimensions(m_ViewportMaxWidth, m_ViewportMaxHeight);
      } else {
        m_ViewportMaxWidth = GetTexture(h).GetWidth();
        m_ViewportMaxHeight = GetTexture(h).GetHeight();
      }
    }
  }

  // dimhotepus: Keep the viewport.  m_DynamicState is the desired state here
  // (D3D9 m_DesiredState): D3D9 only reset its copy of the device state,
  // because IDirect3DDevice9::SetRenderTarget resets the device viewport, and
  // reapplied the desired viewport at the next draw.  Resetting the desired
  // viewport to the full target lost viewports set before a render target
  // change, e.g. save game thumbnails drew the world full screen instead of
  // into their 180x100 corner.  D3D11 keeps the viewport across
  // OMSetRenderTargets, and CommitViewport resolves a full target viewport
  // (-1) against the target bound at draw time.
}

bool CShaderAPIDx11::GetRenderTargetInfo(int nRenderTargetID,
                                         RenderTargetInfo_t &info) {
  memset(&info, 0, sizeof(info));

  const ShaderAPITextureHandle_t h = m_hRenderTargets[nRenderTargetID];
  if (h == SHADER_RENDERTARGET_BACKBUFFER) {
    if (nRenderTargetID != 0) return false;

    info.m_pResource = g_pShaderDeviceDx11->SceneColorTexture();
    info.m_nWidth = g_pShaderDeviceDx11->SceneWidth();
    info.m_nHeight = g_pShaderDeviceDx11->SceneHeight();
    info.m_nSamples = g_pShaderDeviceDx11->SceneSampleCount();
    info.m_Format = CShaderDeviceDx11::SceneColorFormat();
    info.m_bBackBuffer = true;
    return info.m_pResource != nullptr;
  }

  if (h == SHADER_RENDERTARGET_NONE || !TextureIsAllocated(h)) {
    // Depth only: size of the depth target.
    if (nRenderTargetID == 0 && m_hDepthTarget != SHADER_RENDERTARGET_NONE &&
        m_hDepthTarget != SHADER_RENDERTARGET_DEPTHBUFFER &&
        TextureIsAllocated(m_hDepthTarget)) {
      const Texture_t &depth = GetTexture(m_hDepthTarget);
      info.m_nWidth = depth.GetWidth();
      info.m_nHeight = depth.GetHeight();
      info.m_nSamples = depth.m_nSampleCount;
      return true;
    }
    return false;
  }

  Texture_t &tex = GetTexture(h);
  if (tex.m_Copies.Count() == 0) return false;

  info.m_pResource = tex.Current().m_pResource.GetInterfacePtr();
  info.m_nWidth = tex.GetWidth();
  info.m_nHeight = tex.GetHeight();
  info.m_nSamples = 1;
  info.m_Format = tex.m_DxgiFormat;
  info.m_bBackBuffer = false;
  return info.m_pResource != nullptr || tex.m_StorageFormat == IMAGE_FORMAT_NV_NULL;
}

ID3D11DepthStencilView *CShaderAPIDx11::GetPooledDepthBuffer(UINT width,
                                                             UINT height,
                                                             UINT samples) {
  for (auto &pooled : m_PooledDepthBuffers) {
    if (pooled.m_nWidth == width && pooled.m_nHeight == height &&
        pooled.m_nSamples == samples)
      return pooled.m_pDSV.GetInterfacePtr();
  }

  auto device = g_pShaderDeviceDx11->Device();

  D3D11_TEXTURE2D_DESC desc = {};
  desc.Width = width;
  desc.Height = height;
  desc.MipLevels = 1;
  desc.ArraySize = 1;
  desc.Format = DXGI_FORMAT_D24_UNORM_S8_UINT;
  desc.SampleDesc.Count = samples;
  desc.Usage = D3D11_USAGE_DEFAULT;
  desc.BindFlags = D3D11_BIND_DEPTH_STENCIL;

  PooledDepth_t pooled;
  pooled.m_nWidth = width;
  pooled.m_nHeight = height;
  pooled.m_nSamples = samples;

  HRESULT hr{device->CreateTexture2D(&desc, nullptr, &pooled.m_pTexture)};
  if (SUCCEEDED(hr)) {
    D3D11_DEPTH_STENCIL_VIEW_DESC dsv = {};
    dsv.Format = desc.Format;
    dsv.ViewDimension = samples > 1 ? D3D11_DSV_DIMENSION_TEXTURE2DMS
                                    : D3D11_DSV_DIMENSION_TEXTURE2D;
    hr = device->CreateDepthStencilView(pooled.m_pTexture, &dsv, &pooled.m_pDSV);
  }

  if (FAILED(hr)) {
    Warning("Unable to create %ux%u (%u samples) depth buffer w/e %s.\n", width,
            height, samples, win::com::com_error_category().message(hr).c_str());
    return nullptr;
  }

  SetDebugName(pooled.m_pTexture, "Source Pooled Depth Buffer");
  DevMsg("shaderapidx11: Created %ux%u (%u samples) depth buffer for render "
         "targets.\n",
         width, height, samples);

  m_PooledDepthBuffers.AddToTail(pooled);
  return m_PooledDepthBuffers.Tail().m_pDSV.GetInterfacePtr();
}

//-----------------------------------------------------------------------------
// dimhotepus: Depth buffer of the multisampled copy render target 0 draws
// into: the multisampled one of the texture's own depth buffer
// (MATERIAL_RT_DEPTH_SEPARATE: water views inside portal views draw in turns,
// each into its own pair), else the scene one when it matches, as LDR draws
// the scene with it, else a pooled one.  Null when none can be made.
//-----------------------------------------------------------------------------
ID3D11DepthStencilView *CShaderAPIDx11::GetMultisampleDepthBuffer(
    const DXGI_SAMPLE_DESC &samples, UINT width, UINT height) {
  if (m_hDepthTarget != SHADER_RENDERTARGET_DEPTHBUFFER &&
      m_hDepthTarget != SHADER_RENDERTARGET_NONE &&
      TextureIsAllocated(m_hDepthTarget)) {
    // Of the color target's size, as D3D11 needs (else a pooled one, as for
    // single-sampled targets).
    Texture_t &depth = GetTexture(m_hDepthTarget);
    Texture_t::MultisampleTarget_t &ms = depth.m_Multisample;
    const bool same_size{static_cast<UINT>(depth.GetWidth()) == width &&
                         static_cast<UINT>(depth.GetHeight()) == height};
    if (same_size && ms.IsValid() && ms.m_Samples.Count == samples.Count &&
        ms.m_Samples.Quality == samples.Quality)
      return ms.m_pDSV.GetInterfacePtr();

    // Made once per sample count.
    if (same_size && depth.m_nMultisampleFailedCount != samples.Count) {
      const char *reason{nullptr};
      HRESULT hr{S_OK};
      if (CreateMultisampleDepthTarget(depth, samples, reason, hr)) {
        depth.m_nMultisampleFailedCount = 0;
        return ms.m_pDSV.GetInterfacePtr();
      }

      depth.m_nMultisampleFailedCount = samples.Count;
      Warning("Depth buffer %s (%dx%d) of a multisampled render target is "
              "shared (%u samples, quality %u): %s%s%s.\n",
              depth.m_DebugName.String(), depth.GetWidth(), depth.GetHeight(),
              samples.Count, samples.Quality, reason,
              FAILED(hr) ? " w/e " : "",
              FAILED(hr) ? win::com::com_error_category().message(hr).c_str()
                         : "");
    }
  }

  if (width == g_pShaderDeviceDx11->SceneWidth() &&
      height == g_pShaderDeviceDx11->SceneHeight() &&
      samples.Count == g_pShaderDeviceDx11->SceneSampleCount() &&
      samples.Quality == g_pShaderDeviceDx11->SceneSampleQuality())
    return g_pShaderDeviceDx11->D3D11DepthStencilView();

  // Pooled depth buffers have quality 0, as copies of other sizes
  // (UpdateMultisampleTarget).  A copy with the scene's quality gets none only
  // when the scene changed while it was bound: the next SetRenderTargetEx
  // updates it.
  if (samples.Quality == 0)
    return GetPooledDepthBuffer(width, height, samples.Count);
  return nullptr;
}

//-----------------------------------------------------------------------------
// dimhotepus: Pooled multisampled depth buffers of another sample count than
// the scene's: made for an anti-aliasing setting before.  ReconfigureMode
// keeps the pool (only the device going releases it), so they piled up with
// every anti-aliasing change (16 MiB for the water targets at 4x).
//-----------------------------------------------------------------------------
void CShaderAPIDx11::ReleaseStalePooledDepthBuffers() {
  const UINT scene_samples{g_pShaderDeviceDx11->SceneSampleCount()};
  for (intp i = m_PooledDepthBuffers.Count(); --i >= 0;) {
    const PooledDepth_t &pooled = m_PooledDepthBuffers[i];
    if (pooled.m_nSamples > 1 && pooled.m_nSamples != scene_samples) {
      // Bound again at the next commit (D3D11 keeps a bound view alive).
      if (m_Bound.m_pDSV == pooled.m_pDSV.GetInterfacePtr())
        m_Bound.m_pDSV = nullptr;
      m_PooledDepthBuffers.Remove(i);
    }
  }
}

void CShaderAPIDx11::ReleasePooledDepthBuffers() {
  for (auto &pooled : m_PooledDepthBuffers) {
    SafeRelease(pooled.m_pDSV);
    SafeRelease(pooled.m_pTexture);
  }
  m_PooledDepthBuffers.Purge();
}

//-----------------------------------------------------------------------------
// dimhotepus: Multisampled copies of render target textures
// (TEXTURE_CREATE_MULTISAMPLE, and TEXTURE_CREATE_MULTISAMPLE_VIEW while
// mat_antialias_rendertargets is 1).  Texture render targets are
// single-sampled.  With anti-aliasing on, such a texture gets a multisampled
// copy of the scene's sample count: render target 0 draws into it instead of
// the texture, with a depth buffer of its size and samples (see
// GetMultisampleDepthBuffer), and the texture is resolved from it when it is
// used after drawing (weighted by brightness for float formats, see
// CUtilityShadersDx11::ResolveWeighted and ResolveMultisampleTarget).  Float
// HDR draws the scene into _rt_FullFrameFB, so it gets the anti-aliasing LDR
// gets from drawing into the multisampled scene target; the water, monitor and
// portal views get the anti-aliasing of the scene.  A copy of the scene's size
// has its quality too and shares the scene depth buffer, as LDR's scene does;
// others have quality 0, the quality of pooled depth buffers.
//
// The copy is what was drawn, the texture what was resolved or copied into
// it: as LDR's scene target and its copy textures.  A texture sampled while
// its copy is render target 0 has its last copy (UpdateScreenEffectTexture
// copies it, a resolve then).  Before, float HDR couldn't sample the render
// target it drew into there (CommitTextures left the slot unbound).
//
// The copy is made when the texture becomes render target 0: an anti-aliasing
// change re-creates the scene targets only (ReconfigureMode), not the
// material system's render targets.
//
// When render target 0 becomes the back buffer the copy is resolved right
// away, else when the texture is sampled, copied or read: switching to water,
// skybox and monitor views resolves nothing.
//-----------------------------------------------------------------------------
void CShaderAPIDx11::UpdateMultisampleTarget(ShaderAPITextureHandle_t hTexture) {
  Texture_t &tex = GetTexture(hTexture);
  Texture_t::MultisampleTarget_t &ms = tex.m_Multisample;
  if (!IsMultisampleWanted(tex.m_CreationFlags)) {
    if (ms.IsValid()) {
      // mat_antialias_rendertargets was turned off: what it drew is kept.
      // Buffered primitives went first (SetRenderTargetEx).
      if (tex.m_Flags & Texture_t::IS_MULTISAMPLE_DIRTY)
        ResolveMultisampleTarget(hTexture);
      ReleaseMultisampleTarget(hTexture);
    }
    return;
  }

  // The scene's sample count.  The scene's quality at its size, the scene
  // depth buffer has it; else 0, as pooled depth buffers.
  const UINT scene_count{g_pShaderDeviceDx11->SceneSampleCount()};
  const bool is_scene_size{
      static_cast<UINT>(tex.GetWidth()) == g_pShaderDeviceDx11->SceneWidth() &&
      static_cast<UINT>(tex.GetHeight()) == g_pShaderDeviceDx11->SceneHeight()};
  const DXGI_SAMPLE_DESC samples{
      scene_count,
      is_scene_size ? g_pShaderDeviceDx11->SceneSampleQuality() : 0u};

  if (ms.IsValid()) {
    if (ms.m_Samples.Count == samples.Count &&
        ms.m_Samples.Quality == samples.Quality)
      return;

    // Anti-aliasing or the scene size changed: what it drew is kept.
    if (tex.m_Flags & Texture_t::IS_MULTISAMPLE_DIRTY)
      ResolveMultisampleTarget(hTexture);
    ReleaseMultisampleTarget(hTexture);
    // So do the pooled depth buffers of the old sample count.
    ReleaseStalePooledDepthBuffers();
  }

  if (samples.Count < 2 || tex.m_nMultisampleFailedCount == samples.Count)
    return;

  const char *reason{nullptr};
  HRESULT hr{S_OK};
  if (CreateMultisampleTarget(tex, samples, reason, hr)) {
    tex.m_nMultisampleFailedCount = 0;
    return;
  }

  // Once per sample count: not tried again until it changes.
  tex.m_nMultisampleFailedCount = samples.Count;
  Warning("Render target %s (%dx%d, %s) is drawn without anti-aliasing (%u "
          "samples, quality %u): %s%s%s.\n",
          tex.m_DebugName.String(), tex.GetWidth(), tex.GetHeight(),
          ImageLoader::GetName(tex.m_StorageFormat), samples.Count,
          samples.Quality, reason, FAILED(hr) ? " w/e " : "",
          FAILED(hr) ? win::com::com_error_category().message(hr).c_str()
                     : "");
}

void CShaderAPIDx11::ReleaseMultisampleTarget(ShaderAPITextureHandle_t hTexture) {
  Texture_t &tex = GetTexture(hTexture);

  if (hTexture == m_hMultisampleRenderTarget0) {
    // Drawn into the texture now, D3D11 keeps the bound view alive.
    m_hMultisampleRenderTarget0 = INVALID_SHADERAPI_TEXTURE_HANDLE;
  } else if (tex.m_Flags & Texture_t::IS_MULTISAMPLE_DIRTY) {
    Assert(m_nUnresolvedMultisampleTextures > 0);
    --m_nUnresolvedMultisampleTextures;
  }
  tex.m_Flags = static_cast<unsigned short>(tex.m_Flags &
                                            ~Texture_t::IS_MULTISAMPLE_DIRTY);
  tex.m_Multisample.Release();
}

void CShaderAPIDx11::SetRenderTarget0Multisample(ShaderAPITextureHandle_t hColor,
                                                 bool bUpdate) {
  ShaderAPITextureHandle_t hTexture{INVALID_SHADERAPI_TEXTURE_HANDLE};
  if (hColor != SHADER_RENDERTARGET_BACKBUFFER &&
      hColor != SHADER_RENDERTARGET_NONE && TextureIsAllocated(hColor)) {
    if (bUpdate) UpdateMultisampleTarget(hColor);
    if (GetTexture(hColor).m_Multisample.IsValid()) hTexture = hColor;
  }

  if (hTexture == m_hMultisampleRenderTarget0) return;

  const ShaderAPITextureHandle_t hPrevious{m_hMultisampleRenderTarget0};
  m_hMultisampleRenderTarget0 = hTexture;

  if (hPrevious != INVALID_SHADERAPI_TEXTURE_HANDLE) {
    Texture_t &previous = GetTexture(hPrevious);
    Assert(previous.m_Flags & Texture_t::IS_MULTISAMPLE_DIRTY);

    if (hColor == SHADER_RENDERTARGET_BACKBUFFER && bUpdate) {
      // The back buffer is where its picture is used (float HDR's post,
      // script_intro): resolved now, not inside the first draw that samples
      // it, which can be in an occlusion query (the exposure histogram's).
      // Buffered primitives went first (SetRenderTargetEx).
      ResolveMultisampleTarget(hPrevious);
      previous.m_Flags = static_cast<unsigned short>(
          previous.m_Flags & ~Texture_t::IS_MULTISAMPLE_DIRTY);
    } else {
      // What it drew waits for a resolve: nothing may read it (water, skybox
      // and monitor views draw into other targets in between).  Also without
      // a device (!bUpdate).
      ++m_nUnresolvedMultisampleTextures;
    }
  }

  if (hTexture != INVALID_SHADERAPI_TEXTURE_HANDLE) {
    Texture_t &tex = GetTexture(hTexture);
    if (tex.m_Flags & Texture_t::IS_MULTISAMPLE_DIRTY) {
      // Counted while it was not render target 0.
      Assert(m_nUnresolvedMultisampleTextures > 0);
      --m_nUnresolvedMultisampleTextures;
    } else {
      // Drawn into from now on.
      tex.m_Flags = static_cast<unsigned short>(
          tex.m_Flags | Texture_t::IS_MULTISAMPLE_DIRTY);
    }
  }
}

void CShaderAPIDx11::ResolveMultisampleTarget(ShaderAPITextureHandle_t hTexture) {
  if (IsDeactivated()) return;

  Texture_t &tex = GetTexture(hTexture);
  const Texture_t::MultisampleTarget_t &ms = tex.m_Multisample;
  if (!ms.IsValid() || tex.m_Copies.Count() == 0 ||
      !tex.Current().m_pResource)
    return;

  auto context = g_pShaderDeviceDx11->Context();
  InvalidateLockShadows(tex);

  // The finished picture (not render target 0 any more) gets the weighted
  // resolve.  A texture still drawn into is resolved for a copy (refraction,
  // depth, screen effects): the hardware resolve, cheaper, those copies get
  // distorted or feathered anyway.  So is anything resolved inside an
  // occlusion query: the resolve draw would be counted.
  ID3D11RenderTargetView *const dst{tex.GetRTV(false)};
  if (hTexture != m_hMultisampleRenderTarget0 &&
      m_nOpenOcclusionQueries == 0 && ms.m_pSRV && dst &&
      m_UtilityShaders.CanResolveWeighted()) {
    UnbindShaderResources(context);
    m_UtilityShaders.ResolveWeighted(context, ms.m_pSRV, dst, tex.GetWidth(),
                                     tex.GetHeight());
    // Restore our targets and state.
    ResetDeviceContextState();
    m_ConstantBuffers.Rebind(context);
    return;
  }

  context->ResolveSubresource(tex.Current().m_pResource, 0, ms.m_pTexture, 0,
                              ms.m_Format);
}

void CShaderAPIDx11::PrepareMultisampleTextureForSampling(
    ShaderAPITextureHandle_t hTexture) {
  if (hTexture == m_hMultisampleRenderTarget0 || !TextureIsAllocated(hTexture))
    return;

  Texture_t &tex = GetTexture(hTexture);
  if (!(tex.m_Flags & Texture_t::IS_MULTISAMPLE_DIRTY)) return;

  // Not drawn into any more: once.
  ResolveMultisampleTarget(hTexture);
  tex.m_Flags = static_cast<unsigned short>(tex.m_Flags &
                                            ~Texture_t::IS_MULTISAMPLE_DIRTY);
  Assert(m_nUnresolvedMultisampleTextures > 0);
  --m_nUnresolvedMultisampleTextures;
}

void CShaderAPIDx11::PrepareMultisampleTextureForRead(
    ShaderAPITextureHandle_t hTexture) {
  if (hTexture != m_hMultisampleRenderTarget0 ||
      hTexture == INVALID_SHADERAPI_TEXTURE_HANDLE) {
    PrepareMultisampleTextureForSampling(hTexture);
    return;
  }

  // Still drawn into, so it stays dirty: what is batched first.
  FlushBufferedPrimitives();
  ResolveMultisampleTarget(hTexture);
}

void CShaderAPIDx11::PrepareMultisampleTextureForWrite(
    ShaderAPITextureHandle_t hTexture, bool bWhole) {
  // Render target 0 keeps drawing into its copy, the texture gets the copy
  // (a resolve when the copy comes from render target 0).
  if (hTexture == m_hMultisampleRenderTarget0 || !TextureIsAllocated(hTexture))
    return;

  Texture_t &tex = GetTexture(hTexture);
  if (!(tex.m_Flags & Texture_t::IS_MULTISAMPLE_DIRTY)) return;

  // The copy is newer than what was drawn: what it doesn't cover is resolved.
  if (!bWhole) ResolveMultisampleTarget(hTexture);
  tex.m_Flags = static_cast<unsigned short>(tex.m_Flags &
                                            ~Texture_t::IS_MULTISAMPLE_DIRTY);
  Assert(m_nUnresolvedMultisampleTextures > 0);
  --m_nUnresolvedMultisampleTextures;
}

void CShaderAPIDx11::ResolveSampledMultisampleTextures(
    const ShadowState_t &shadow) {
  // The samplers the draw enables, as CommitTextures binds them.
  for (int i = 0; i < MAX_SAMPLERS; ++i) {
    if (m_nUnresolvedMultisampleTextures == 0) return;
    const ShaderAPITextureHandle_t h = m_DynamicState.m_SamplerState[i].m_BoundTexture;
    if (shadow.m_SamplerState[i].m_TextureEnable &&
        h != INVALID_SHADERAPI_TEXTURE_HANDLE)
      PrepareMultisampleTextureForSampling(h);
  }
  for (const auto &state : m_DynamicState.m_VertexTextureState) {
    if (m_nUnresolvedMultisampleTextures == 0) return;
    if (state.m_BoundTexture != INVALID_SHADERAPI_TEXTURE_HANDLE)
      PrepareMultisampleTextureForSampling(state.m_BoundTexture);
  }
}

void CShaderAPIDx11::CommitRenderTargets(const ShadowState_t &shadow) {
  // sRGB write: chosen by the render target view, D3D9 used a render state.
  const bool srgb_write =
      !m_SnapshotTable.CurrentState().m_bLinearColorSpaceFrameBufferEnable &&
      shadow.m_SRGBWriteEnable;

  ID3D11RenderTargetView *rtvs[ARRAYSIZE(m_hRenderTargets)] = {};
  UINT rt_width = 0, rt_height = 0, rt_samples = 0;
  // dimhotepus: Render target 0 is a texture's multisampled copy.
  const Texture_t::MultisampleTarget_t *multisample = nullptr;

  for (UINT i = 0; i < ARRAYSIZE(m_hRenderTargets); ++i) {
    const ShaderAPITextureHandle_t h = m_hRenderTargets[i];
    if (h == SHADER_RENDERTARGET_BACKBUFFER) {
      if (i != 0) continue;
      rtvs[i] = g_pShaderDeviceDx11->D3D11RenderTargetView(srgb_write);
      if (i == 0) {
        rt_width = g_pShaderDeviceDx11->SceneWidth();
        rt_height = g_pShaderDeviceDx11->SceneHeight();
        rt_samples = g_pShaderDeviceDx11->SceneSampleCount();
      }
    } else if (h != SHADER_RENDERTARGET_NONE && TextureIsAllocated(h)) {
      Texture_t &tex = GetTexture(h);
      if (i == 0 && h == m_hMultisampleRenderTarget0 &&
          tex.m_Multisample.IsValid()) {
        multisample = &tex.m_Multisample;
        rtvs[i] = multisample->m_pRTV[srgb_write ? 1 : 0];
        rt_width = tex.GetWidth();
        rt_height = tex.GetHeight();
        rt_samples = multisample->m_Samples.Count;
      } else {
        rtvs[i] = tex.GetRTV(srgb_write);
        if (i == 0) {
          rt_width = tex.GetWidth();
          rt_height = tex.GetHeight();
          rt_samples = 1;
        }
      }
    }
  }

  ID3D11DepthStencilView *dsv = nullptr;
  if (multisample && m_hDepthTarget != SHADER_RENDERTARGET_NONE) {
    // dimhotepus: A depth buffer of its size and samples.
    dsv = GetMultisampleDepthBuffer(multisample->m_Samples, rt_width, rt_height);
  } else if (m_hDepthTarget == SHADER_RENDERTARGET_DEPTHBUFFER) {
    const UINT scene_w = g_pShaderDeviceDx11->SceneWidth();
    const UINT scene_h = g_pShaderDeviceDx11->SceneHeight();
    const UINT scene_samples = g_pShaderDeviceDx11->SceneSampleCount();

    if (!rtvs[0] ||
        (rt_width == scene_w && rt_height == scene_h && rt_samples == scene_samples)) {
      dsv = g_pShaderDeviceDx11->D3D11DepthStencilView();
    } else {
      // D3D11 needs depth and color of the same size and sample count.
      // D3D9 allowed a bigger depth buffer.
      dsv = GetPooledDepthBuffer(rt_width, rt_height, max(rt_samples, 1u));
    }
  } else if (m_hDepthTarget != SHADER_RENDERTARGET_NONE &&
             TextureIsAllocated(m_hDepthTarget)) {
    Texture_t &depth = GetTexture(m_hDepthTarget);
    dsv = depth.GetDSV();

    if (dsv && rtvs[0] &&
        (depth.GetWidth() != static_cast<int>(rt_width) ||
         depth.GetHeight() != static_cast<int>(rt_height) ||
         depth.m_nSampleCount != max(rt_samples, 1u))) {
      // Bigger depth buffer than color target: fine in D3D9, an error in
      // D3D11.
      dsv = GetPooledDepthBuffer(rt_width, rt_height, max(rt_samples, 1u));
    }
  }

  bool changed = m_Bound.m_pDSV != dsv;
  for (UINT i = 0; i < ARRAYSIZE(rtvs); ++i) changed |= m_Bound.m_pRTVs[i] != rtvs[i];

  if (changed) {
    // A texture the last draw sampled may be a render target / depth buffer
    // now: unbind inputs first, D3D11 would warn and force them to NULL.  The
    // next draw binds what it samples, see CommitTextures (which skips the
    // bound render targets).
    UnbindShaderResources(g_pShaderDeviceDx11->Context());

    g_pShaderDeviceDx11->Context()->OMSetRenderTargets(
        ARRAYSIZE(rtvs), rtvs, dsv);
    memcpy(m_Bound.m_pRTVs, rtvs, sizeof(rtvs));
    m_Bound.m_pDSV = dsv;
  }
}

void CShaderAPIDx11::UnbindShaderResources(ID3D11DeviceContext *context) {
  bool bound = false;
  for (auto *srv : m_Bound.m_pPSResources) bound |= srv != nullptr;
  if (bound) {
    ID3D11ShaderResourceView *nulls[ARRAYSIZE(m_Bound.m_pPSResources)] = {};
    context->PSSetShaderResources(0, ARRAYSIZE(nulls), nulls);
    for (auto &srv : m_Bound.m_pPSResources) srv = nullptr;
  }

  bound = false;
  for (auto *srv : m_Bound.m_pVSResources) bound |= srv != nullptr;
  if (bound) {
    ID3D11ShaderResourceView *nulls[ARRAYSIZE(m_Bound.m_pVSResources)] = {};
    context->VSSetShaderResources(0, ARRAYSIZE(nulls), nulls);
    for (auto &srv : m_Bound.m_pVSResources) srv = nullptr;
  }
}

//-----------------------------------------------------------------------------
// Textures and samplers at draw
//-----------------------------------------------------------------------------
// Texture register (t#) each sampler register (s#) samples, kNoTexture when
// the shader doesn't sample s#.  SM4+ compilers assign texture registers of
// D3D9 style "sampler X : register( sN )" on their own, so t# may differ
// from s#: from the shader's sample instructions.  Identity without known
// bindings (shaders created by the engine), and for declared textures no
// sample instruction pairs (Load only).
void CShaderAPIDx11::TextureSlots(const dxbc::ShaderBindings *bindings,
                                  uint8 *slots, UINT count) {
  if (!bindings) {
    for (UINT s = 0; s < count; ++s) slots[s] = static_cast<uint8>(s);
    return;
  }

  uint32 paired = 0;
  for (UINT s = 0; s < count; ++s) {
    slots[s] = s < std::size(bindings->m_SamplerTextures)
                   ? bindings->m_SamplerTextures[s]
                   : dxbc::ShaderBindings::kNoTexture;
    if (slots[s] != dxbc::ShaderBindings::kNoTexture) paired |= 1u << slots[s];
  }
  for (UINT s = 0; s < count; ++s) {
    if (slots[s] == dxbc::ShaderBindings::kNoTexture &&
        s < dxbc::kMaxBindingResources && bindings->m_ResourceDimensions[s] &&
        !(paired & (1u << s))) {
      slots[s] = static_cast<uint8>(s);
    }
  }
}

ID3D11SamplerState *CShaderAPIDx11::GetTextureSampler(Texture_t &tex,
                                                      const SamplerInputs &in) {
  // Textures keep the sampler of their last draw: sampler state changes are
  // rare, so this is mostly a key compare.
  const StateKey key = MakeSamplerKey(in);
  const unsigned generation = m_StateCache.Generation();
  if (tex.m_pSampler && tex.m_nSamplerGeneration == generation &&
      tex.m_SamplerKey == key) {
    ++m_StateStats.m_nTextureSamplerHits;
    if (m_bValidateState) {
      ID3D11SamplerState *expected =
          m_StateCache.GetSamplerState(BuildSamplerDesc(in));
      if (expected != tex.m_pSampler) {
        ReportStateMismatch("sampler", key, tex.m_pSampler, expected);
      }
    }
    return tex.m_pSampler;
  }

  ++m_StateStats.m_nTextureSamplerMisses;
  tex.m_pSampler = m_StateCache.GetSamplerState(BuildSamplerDesc(in));
  tex.m_SamplerKey = key;
  tex.m_nSamplerGeneration = generation;
  return tex.m_pSampler;
}

void CShaderAPIDx11::CommitTextures(const ShadowState_t &shadow) {
  ID3D11DeviceContext4 *context = g_pShaderDeviceDx11->Context();
  const MaterialSystem_Config_t &config = ShaderUtil()->GetConfig();

  SyncStateMemos();

  // Indexed by texture register (t#), see TextureSlots.
  ID3D11ShaderResourceView *srvs[MAX_SAMPLERS] = {};
  ID3D11SamplerState *samplers[MAX_SAMPLERS];
  UINT first_srv = MAX_SAMPLERS, last_srv = 0;
  UINT first_sampler = MAX_SAMPLERS, last_sampler = 0;
  uint16 comparison_samplers = 0;

  uint8 texture_slots[MAX_SAMPLERS];
  TextureSlots(m_bPSBindingsKnown ? &m_PSBindings : nullptr, texture_slots,
               MAX_SAMPLERS);

  for (UINT i = 0; i < MAX_SAMPLERS; ++i) {
    const auto bit = static_cast<uint16>(1u << i);
    // Texture register the shader samples sampler i with.
    const UINT t = texture_slots[i];
    ID3D11ShaderResourceView *srv = nullptr;
    // Keep the bound sampler for unused slots (fewer state changes).
    samplers[i] = m_Bound.m_pPSSamplers[i] == kUnknownBinding<ID3D11SamplerState>()
                      ? nullptr
                      : m_Bound.m_pPSSamplers[i];
    bool sampler_comparison =
        samplers[i] != nullptr && (m_PSComparisonSamplers & bit) != 0;
    bool sampler_from_texture = false;

    const SamplerState_t &state = m_DynamicState.m_SamplerState[i];
    const ShaderAPITextureHandle_t h = state.m_BoundTexture;
    if (t < MAX_SAMPLERS && shadow.m_SamplerState[i].m_TextureEnable &&
        h != INVALID_SHADERAPI_TEXTURE_HANDLE && TextureIsAllocated(h)) {
      Texture_t &tex = GetTexture(h);
      srv = tex.GetSRV(shadow.m_SamplerState[i].m_SRGBReadEnable);

      if (srv) {
        // Don't sample a texture bound as render target or depth buffer:
        // D3D11 would unbind the input anyway.
        if (m_Bound.m_pDSV && m_Bound.m_pDSV == tex.GetDSV()) {
          srv = nullptr;
        } else {
          for (auto *rtv : m_Bound.m_pRTVs) {
            if (rtv && (rtv == tex.GetRTV(false) || rtv == tex.GetRTV(true))) {
              srv = nullptr;
              break;
            }
          }
        }
      }

      // D3D9 samples a texture of another type than the shader declares
      // (undefined result), D3D11 fails the draw.  Leave the slot unbound
      // (reads 0) and report it once.
      const unsigned char declared =
          m_bPSBindingsKnown ? m_PSBindings.m_ResourceDimensions[t] : 0;
      if (srv && declared && declared != tex.ResourceDimension()) {
        const uint64 key = (static_cast<uint64>(h) << 16) |
                           (static_cast<uint64>(i) << 8) | declared;
        if (m_ReportedDimensionMismatches.insert(key).second) {
          const auto name = [](unsigned char d) {
            switch (d) {
              case 3: return "2D";
              case 4: return "2D MSAA";
              case 5: return "3D";
              case 6: return "cube";
              default: return "other";
            }
          };
          DevWarning("Texture '%s' is %s, but the pixel shader samples it as %s "
                  "(s%u, t%u).  Not bound.\n",
                  tex.m_DebugName.String(), name(tex.ResourceDimension()),
                  name(declared), i, t);
        }
        srv = nullptr;
      }

      // SampleCmp where the shader declares a comparison sampler.  Without
      // known declarations, depth textures are taken as shadow maps (the
      // only depth textures D3D9 shaders sampled).
      const bool is_depth = (tex.m_Flags & Texture_t::IS_DEPTH_STENCIL_TEXTURE) != 0;
      const bool comparison =
          m_bPSBindingsKnown ? (m_PSBindings.m_ComparisonSamplers & bit) != 0
                             : is_depth;
      if (srv && comparison && !is_depth) {
        // SampleCmp of a color texture (no shadow depth texture bound) is
        // undefined in D3D11, D3D9 hardware PCF returned the texture color.
        // Unbound, SampleCmp returns 0 (in shadow).  Report it once.
        const uint64 key = (static_cast<uint64>(h) << 16) |
                           (static_cast<uint64>(i) << 8) | 0xFFu;
        if (m_ReportedDimensionMismatches.insert(key).second) {
          DevWarning("Texture '%s' is not a depth texture, but the pixel "
                     "shader compares depth with it (s%u).  Not bound.\n",
                     tex.m_DebugName.String(), i);
        }
        srv = nullptr;
      }

      if (srv) {
        SamplerInputs in;
        in.m_MinFilter = tex.m_MinFilter;
        in.m_MagFilter = tex.m_MagFilter;
        in.m_MipFilter = tex.m_MipFilter;
        in.m_UTexWrap = tex.m_UTexWrap;
        in.m_VTexWrap = tex.m_VTexWrap;
        in.m_WTexWrap = tex.m_WTexWrap;
        in.m_LodBias = tex.m_LodBias;
        in.m_FinestMipmapLevel = tex.m_FinestMipmapLevel;
        in.m_bMipmapped = tex.m_NumLevels > 1;
        in.m_nAnisotropy = state.m_nAnisotropicLevel;
        in.m_bComparison = comparison;
        in.m_bConfigMipMapTextures = config.bMipMapTextures != 0;
        in.m_bConfigFilterTextures = config.bFilterTextures != 0;

        samplers[i] = GetTextureSampler(tex, in);
        sampler_comparison = comparison;
        sampler_from_texture = true;
      }
    }

    // A declared sampler without a texture still needs a sampler of the
    // declared mode (a null sampler is a non comparison one).
    if (!sampler_from_texture && m_bPSBindingsKnown &&
        (m_PSBindings.m_Samplers & bit)) {
      const bool want = (m_PSBindings.m_ComparisonSamplers & bit) != 0;
      if (sampler_comparison != want) {
        if (want && !m_pDefaultComparisonSampler) {
          m_pDefaultComparisonSampler =
              m_StateCache.GetSamplerState(BuildDefaultSamplerDesc(true));
        }
        samplers[i] = want ? m_pDefaultComparisonSampler : nullptr;
        sampler_comparison = want && samplers[i] != nullptr;
      }
    }
    if (sampler_comparison) comparison_samplers |= bit;

    if (srv) srvs[t] = srv;

    if (samplers[i] != m_Bound.m_pPSSamplers[i]) {
      first_sampler = min(first_sampler, i);
      last_sampler = max(last_sampler, i);
    }
  }

  for (UINT t = 0; t < MAX_SAMPLERS; ++t) {
    if (srvs[t] != m_Bound.m_pPSResources[t]) {
      first_srv = min(first_srv, t);
      last_srv = max(last_srv, t);
    }
  }

  if (first_srv <= last_srv) {
    context->PSSetShaderResources(first_srv, last_srv - first_srv + 1,
                                  &srvs[first_srv]);
    for (UINT t = first_srv; t <= last_srv; ++t) m_Bound.m_pPSResources[t] = srvs[t];
  }
  if (first_sampler <= last_sampler) {
    context->PSSetSamplers(first_sampler, last_sampler - first_sampler + 1,
                           &samplers[first_sampler]);
    ++m_StateStats.m_nSamplerBinds;
    for (UINT i = first_sampler; i <= last_sampler; ++i)
      m_Bound.m_pPSSamplers[i] = samplers[i];
  }
  m_PSComparisonSamplers = comparison_samplers;

  // Vertex textures (SM3 vertex texture fetch).  Resources by texture
  // register like the pixel shader ones.
  ID3D11ShaderResourceView *vs_srvs[SHADER_VERTEXTEXTURE_COUNT] = {};
  uint8 vs_texture_slots[SHADER_VERTEXTEXTURE_COUNT];
  TextureSlots(m_bVSBindingsKnown ? &m_VSBindings : nullptr, vs_texture_slots,
               SHADER_VERTEXTEXTURE_COUNT);

  for (UINT i = 0; i < SHADER_VERTEXTEXTURE_COUNT; ++i) {
    // Vertex textures sit in t0..t3 in practice: farther ones aren't bound.
    const UINT t = vs_texture_slots[i];
    ID3D11ShaderResourceView *srv = nullptr;
    ID3D11SamplerState *sampler =
        m_Bound.m_pVSSamplers[i] == kUnknownBinding<ID3D11SamplerState>()
            ? nullptr
            : m_Bound.m_pVSSamplers[i];

    const VertexTextureState_t &state = m_DynamicState.m_VertexTextureState[i];
    const ShaderAPITextureHandle_t h = state.m_BoundTexture;
    if (t < SHADER_VERTEXTEXTURE_COUNT &&
        h != INVALID_SHADERAPI_TEXTURE_HANDLE && TextureIsAllocated(h)) {
      Texture_t &tex = GetTexture(h);
      srv = tex.GetSRV(false);
      // Not a texture bound as output (morph accumulators are render
      // targets first, vertex textures after): D3D11 would unbind it.
      if (srv && m_Bound.m_pDSV && m_Bound.m_pDSV == tex.GetDSV()) srv = nullptr;
      for (auto *rtv : m_Bound.m_pRTVs) {
        if (srv && rtv && (rtv == tex.GetRTV(false) || rtv == tex.GetRTV(true)))
          srv = nullptr;
      }
      if (srv) {
        VertexSamplerInputs in;
        in.m_MinFilter = state.m_MinFilter;
        in.m_MagFilter = state.m_MagFilter;
        in.m_MipFilter = state.m_MipFilter;
        in.m_UTexWrap = state.m_UTexWrap;
        in.m_VTexWrap = state.m_VTexWrap;

        const StateKey key = MakeVertexSamplerKey(in);
        if (!m_VertexSamplerMemo.Find(key, sampler)) {
          sampler = m_StateCache.GetSamplerState(BuildVertexSamplerDesc(in));
          m_VertexSamplerMemo.Add(key, sampler);
        } else if (m_bValidateState) {
          ID3D11SamplerState *expected =
              m_StateCache.GetSamplerState(BuildVertexSamplerDesc(in));
          if (expected != sampler) {
            ReportStateMismatch("vertex sampler", key, sampler, expected);
          }
        }
      }
    }

    if (srv) vs_srvs[t] = srv;

    if (sampler != m_Bound.m_pVSSamplers[i]) {
      context->VSSetSamplers(i, 1, &sampler);
      ++m_StateStats.m_nSamplerBinds;
      m_Bound.m_pVSSamplers[i] = sampler;
    }
  }

  for (UINT t = 0; t < SHADER_VERTEXTEXTURE_COUNT; ++t) {
    if (vs_srvs[t] != m_Bound.m_pVSResources[t]) {
      context->VSSetShaderResources(t, 1, &vs_srvs[t]);
      m_Bound.m_pVSResources[t] = vs_srvs[t];
    }
  }
}

//-----------------------------------------------------------------------------
// Clears
//-----------------------------------------------------------------------------
void CShaderAPIDx11::ClearBuffers(bool bClearColor, bool bClearDepth,
                                  bool bClearStencil, int renderTargetWidth,
                                  int renderTargetHeight) {
  LOCK_SHADERAPI();

  if (ShaderUtil()->GetConfig().m_bSuppressRendering) return;

  if (IsDeactivated()) return;

  // State changed... need to flush the dynamic buffer
  FlushBufferedPrimitives();

  const ShadowState_t *shadow = m_SnapshotTable.CurrentShadowState();
  if (!shadow) return;

  // Bind the targets the next draw would use.  D3D9 clears with sRGB write
  // disabled: clear through the UNORM view.
  ShadowState_t linear_shadow = *shadow;
  linear_shadow.m_SRGBWriteEnable = false;
  CommitRenderTargets(linear_shadow);

  const float depth = ShaderUtil()->GetConfig().bReverseDepth ? 0.0f : 1.0f;

  // dimhotepus: Exact linear value on float render targets, was 8 bits.
  float color[4];
  GetActualClearColor(m_DynamicState.m_ClearColor, color);

  ID3D11RenderTargetView *rtv = m_Bound.m_pRTVs[0];
  ID3D11DepthStencilView *dsv = m_Bound.m_pDSV;

  if (!rtv) bClearColor = false;
  if (!dsv) bClearDepth = bClearStencil = false;
  if (!bClearColor && !bClearDepth && !bClearStencil) return;

  RenderTargetInfo_t rt;
  if (!GetRenderTargetInfo(0, rt)) {
    // Depth only target of unknown size.
    rt.m_nWidth = rt.m_nHeight = 0;
  }

  const D3DVIEWPORT9 &vp = m_DynamicState.m_Viewport;

  // D3D9 clears the viewport rectangle (cut by the scissor rectangle when
  // scissor test is on), or the whole render target when the caller says the
  // viewport covers it.
  const bool bRenderTargetMatchesViewport =
      (renderTargetWidth == -1 && renderTargetHeight == -1) ||
      (vp.Width == ULONG_MAX && vp.Height == ULONG_MAX) ||
      (renderTargetWidth == (int)vp.Width &&
       renderTargetHeight == (int)vp.Height);

  ID3D11DeviceContext4 *context = g_pShaderDeviceDx11->Context();

  D3D11_RECT rect;
  if (bRenderTargetMatchesViewport || rt.m_nWidth == 0) {
    rect.left = rect.top = 0;
    rect.right = static_cast<LONG>(rt.m_nWidth);
    rect.bottom = static_cast<LONG>(rt.m_nHeight);
  } else {
    rect.left = static_cast<LONG>(vp.X);
    rect.top = static_cast<LONG>(vp.Y);
    rect.right = static_cast<LONG>(
        min(static_cast<UINT>(vp.X + vp.Width), rt.m_nWidth));
    rect.bottom = static_cast<LONG>(
        min(static_cast<UINT>(vp.Y + vp.Height), rt.m_nHeight));
  }

  if (m_DynamicState.m_bScissorEnable && rt.m_nWidth != 0) {
    rect.left = max(rect.left, m_DynamicState.m_ScissorRect.left);
    rect.top = max(rect.top, m_DynamicState.m_ScissorRect.top);
    rect.right = min(rect.right, m_DynamicState.m_ScissorRect.right);
    rect.bottom = min(rect.bottom, m_DynamicState.m_ScissorRect.bottom);
    if (rect.right <= rect.left || rect.bottom <= rect.top) return;
  }

  const bool bFullClear =
      rt.m_nWidth == 0 ||
      (rect.left == 0 && rect.top == 0 &&
       rect.right == static_cast<LONG>(rt.m_nWidth) &&
       rect.bottom == static_cast<LONG>(rt.m_nHeight));

  if (bFullClear) {
    if (bClearColor) context->ClearRenderTargetView(rtv, color);

    UINT flags = 0;
    if (bClearDepth) flags |= D3D11_CLEAR_DEPTH;
    if (bClearStencil) flags |= D3D11_CLEAR_STENCIL;
    if (flags) context->ClearDepthStencilView(dsv, flags, depth, 0);
    return;
  }

  // Partial clear.
  if (bClearColor) {
    context->ClearView(rtv, color, &rect, 1);
  }

  if (bClearDepth || bClearStencil) {
    UnbindShaderResources(context);
    m_UtilityShaders.ClearRect(context, nullptr, dsv, rect, rt.m_nWidth,
                               rt.m_nHeight, false, nullptr, bClearDepth, depth,
                               bClearStencil, 0);
    // Restore our targets and state.
    ResetDeviceContextState();
    m_ConstantBuffers.Rebind(context);
  }
}

void CShaderAPIDx11::ClearStencilBufferRectangle(int xmin, int ymin, int xmax,
                                                 int ymax, int value) {
  LOCK_SHADERAPI();

  if (IsDeactivated()) return;

  FlushBufferedPrimitives();

  const ShadowState_t *shadow = m_SnapshotTable.CurrentShadowState();
  if (!shadow) return;

  CommitRenderTargets(*shadow);
  ID3D11DepthStencilView *dsv = m_Bound.m_pDSV;
  if (!dsv) return;

  RenderTargetInfo_t rt;
  if (!GetRenderTargetInfo(0, rt) || rt.m_nWidth == 0) return;

  D3D11_RECT rect;
  rect.left = max(xmin, 0);
  rect.top = max(ymin, 0);
  rect.right = min(xmax, static_cast<int>(rt.m_nWidth));
  rect.bottom = min(ymax, static_cast<int>(rt.m_nHeight));

  auto context = g_pShaderDeviceDx11->Context();
  UnbindShaderResources(context);
  m_UtilityShaders.ClearRect(context, nullptr, dsv, rect, rt.m_nWidth,
                             rt.m_nHeight, false, nullptr, false, 0.0f, true,
                             static_cast<UINT8>(value));
  ResetDeviceContextState();
  m_ConstantBuffers.Rebind(context);
}

//-----------------------------------------------------------------------------
// Copies (StretchRect)
//-----------------------------------------------------------------------------
namespace {

RECT ToRECT(const Rect_t *pRect, UINT width, UINT height) {
  RECT r;
  if (pRect) {
    r.left = pRect->x;
    r.top = pRect->y;
    r.right = pRect->x + pRect->width;
    r.bottom = pRect->y + pRect->height;
  } else {
    r.left = r.top = 0;
    r.right = static_cast<LONG>(width);
    r.bottom = static_cast<LONG>(height);
  }

  // Clip to the surface.
  r.left = clamp(r.left, 0L, static_cast<LONG>(width));
  r.right = clamp(r.right, 0L, static_cast<LONG>(width));
  r.top = clamp(r.top, 0L, static_cast<LONG>(height));
  r.bottom = clamp(r.bottom, 0L, static_cast<LONG>(height));
  return r;
}

bool IsSameFormatFamily(DXGI_FORMAT a, DXGI_FORMAT b) {
  if (a == b) return true;

  auto family = [](DXGI_FORMAT f) {
    switch (f) {
      case DXGI_FORMAT_B8G8R8A8_TYPELESS:
      case DXGI_FORMAT_B8G8R8A8_UNORM:
      case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB:
        return 1;
      case DXGI_FORMAT_R8G8B8A8_TYPELESS:
      case DXGI_FORMAT_R8G8B8A8_UNORM:
      case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB:
        return 2;
      case DXGI_FORMAT_B8G8R8X8_TYPELESS:
      case DXGI_FORMAT_B8G8R8X8_UNORM:
      case DXGI_FORMAT_B8G8R8X8_UNORM_SRGB:
        return 3;
      default:
        return 100 + static_cast<int>(f);
    }
  };
  return family(a) == family(b);
}

}  // namespace

ID3D11ShaderResourceView *CShaderAPIDx11::GetResolvedBackBufferSRV(UINT &width,
                                                                    UINT &height) {
  width = g_pShaderDeviceDx11->SceneWidth();
  height = g_pShaderDeviceDx11->SceneHeight();

  ID3D11Texture2D *scene = g_pShaderDeviceDx11->SceneColorTexture();
  if (!scene) return nullptr;

  D3D11_TEXTURE2D_DESC desc;
  if (m_pBackBufferCopy) {
    m_pBackBufferCopy->GetDesc(&desc);
    if (desc.Width != width || desc.Height != height) {
      SafeRelease(m_pBackBufferCopySRV);
      SafeRelease(m_pBackBufferCopy);
    }
  }

  auto device = g_pShaderDeviceDx11->Device();
  if (!m_pBackBufferCopy) {
    scene->GetDesc(&desc);
    desc.SampleDesc.Count = 1;
    desc.SampleDesc.Quality = 0;
    desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    desc.MiscFlags = 0;
    desc.CPUAccessFlags = 0;
    desc.Usage = D3D11_USAGE_DEFAULT;

    HRESULT hr{device->CreateTexture2D(&desc, nullptr, &m_pBackBufferCopy)};
    if (SUCCEEDED(hr)) {
      D3D11_SHADER_RESOURCE_VIEW_DESC srv = {};
      srv.Format = CShaderDeviceDx11::SceneColorFormat();
      srv.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
      srv.Texture2D.MipLevels = 1;
      hr = device->CreateShaderResourceView(m_pBackBufferCopy, &srv,
                                            &m_pBackBufferCopySRV);
    }
    if (FAILED(hr)) {
      Warning("Unable to create back buffer copy w/e %s.\n",
              win::com::com_error_category().message(hr).c_str());
      SafeRelease(m_pBackBufferCopySRV);
      SafeRelease(m_pBackBufferCopy);
      return nullptr;
    }
    SetDebugName(m_pBackBufferCopy, "Source Back Buffer Copy");
  }

  auto context = g_pShaderDeviceDx11->Context();
  if (g_pShaderDeviceDx11->SceneSampleCount() > 1) {
    context->ResolveSubresource(m_pBackBufferCopy, 0, scene, 0,
                                CShaderDeviceDx11::SceneColorFormat());
  } else {
    context->CopyResource(m_pBackBufferCopy, scene);
  }

  return m_pBackBufferCopySRV.GetInterfacePtr();
}

void CShaderAPIDx11::StretchRect(
    ID3D11Resource *pSrc, UINT srcSubresource, ID3D11ShaderResourceView *pSrcSRV,
    UINT srcWidth, UINT srcHeight, UINT srcSamples, DXGI_FORMAT srcFormat,
    const RECT &srcRect, ID3D11Resource *pDst, UINT dstSubresource,
    ID3D11RenderTargetView *pDstRTV, UINT dstWidth, UINT dstHeight,
    DXGI_FORMAT dstFormat, const RECT &dstRect, bool bLinearFilter) {
  if (!pSrc || !pDst) return;
  if (srcRect.right <= srcRect.left || srcRect.bottom <= srcRect.top) return;
  if (dstRect.right <= dstRect.left || dstRect.bottom <= dstRect.top) return;

  auto context = g_pShaderDeviceDx11->Context();

  const bool same_size = (srcRect.right - srcRect.left) == (dstRect.right - dstRect.left) &&
                         (srcRect.bottom - srcRect.top) == (dstRect.bottom - dstRect.top);
  const bool same_format = IsSameFormatFamily(srcFormat, dstFormat);

  // The scene target has no shader resource view of its own: scaled or
  // converting copies from it go through a single sampled copy.
  const bool src_is_scene_without_srv =
      !pSrcSRV && pSrc == g_pShaderDeviceDx11->SceneColorTexture();

  if (srcSamples > 1 ||
      (src_is_scene_without_srv && !(same_format && same_size))) {
    // Only full surface resolves are possible directly.
    if (srcSamples > 1 && same_format && same_size && srcRect.left == 0 &&
        srcRect.top == 0 &&
        dstRect.left == 0 && dstRect.top == 0 &&
        static_cast<UINT>(srcRect.right) == srcWidth &&
        static_cast<UINT>(srcRect.bottom) == srcHeight && srcWidth == dstWidth &&
        srcHeight == dstHeight) {
      context->ResolveSubresource(pDst, dstSubresource, pSrc, srcSubresource,
                                  CShaderDeviceDx11::SceneColorFormat());
      return;
    }

    // Resolve the back buffer first, then copy from the resolved copy.
    UINT w, h;
    ID3D11ShaderResourceView *resolved = GetResolvedBackBufferSRV(w, h);
    if (!resolved) return;

    StretchRect(m_pBackBufferCopy, 0, resolved, w, h, 1,
                CShaderDeviceDx11::SceneColorFormat(), srcRect, pDst,
                dstSubresource, pDstRTV, dstWidth, dstHeight, dstFormat, dstRect,
                bLinearFilter);
    return;
  }

  if (same_format && same_size) {
    D3D11_BOX box;
    box.left = srcRect.left;
    box.top = srcRect.top;
    box.front = 0;
    box.right = srcRect.right;
    box.bottom = srcRect.bottom;
    box.back = 1;
    context->CopySubresourceRegion(pDst, dstSubresource, dstRect.left,
                                   dstRect.top, 0, pSrc, srcSubresource, &box);
    return;
  }

  // Scale / convert with a draw.
  if (!pSrcSRV || !pDstRTV) {
    Warning("shaderapidx11: Unsupported StretchRect (format %d -> %d).\n",
            srcFormat, dstFormat);
    return;
  }

  D3D11_RECT src_rect{srcRect.left, srcRect.top, srcRect.right, srcRect.bottom};
  D3D11_RECT dst_rect{dstRect.left, dstRect.top, dstRect.right, dstRect.bottom};
  UnbindShaderResources(context);
  m_UtilityShaders.Blit(context, pSrcSRV, srcWidth, srcHeight, src_rect, pDstRTV,
                        dstWidth, dstHeight, dst_rect, bLinearFilter);

  ResetDeviceContextState();
  m_ConstantBuffers.Rebind(context);
}

void CShaderAPIDx11::CopyRenderTargetToTexture(
    ShaderAPITextureHandle_t textureHandle) {
  CopyRenderTargetToTextureEx(textureHandle, 0, nullptr, nullptr);
}

void CShaderAPIDx11::CopyRenderTargetToTextureEx(
    ShaderAPITextureHandle_t textureHandle, int nRenderTargetID,
    Rect_t *pSrcRect, Rect_t *pDstRect) {
  LOCK_SHADERAPI();
  VPROF_BUDGET("CShaderAPIDx11::CopyRenderTargetToTexture",
               "Refraction overhead");

  if (!TextureIsAllocated(textureHandle) || IsDeactivated()) return;
  if (nRenderTargetID < 0 ||
      nRenderTargetID >= static_cast<int>(ARRAYSIZE(m_hRenderTargets)))
    return;

  FlushBufferedPrimitives();

  RenderTargetInfo_t rt;
  if (!GetRenderTargetInfo(nRenderTargetID, rt) || !rt.m_pResource) return;

  Texture_t &tex = GetTexture(textureHandle);
  if (tex.m_Copies.Count() == 0 || !tex.Current().m_pResource) return;

  // dimhotepus: Render target 0 drawn through a multisampled copy: resolved
  // into its texture (GetRenderTargetInfo), copied from there.
  const ShaderAPITextureHandle_t hMultisampleSource =
      nRenderTargetID == 0 ? m_hMultisampleRenderTarget0
                           : INVALID_SHADERAPI_TEXTURE_HANDLE;
  if (hMultisampleSource != INVALID_SHADERAPI_TEXTURE_HANDLE)
    ResolveMultisampleTarget(hMultisampleSource);

  ID3D11ShaderResourceView *src_srv = nullptr;
  if (!rt.m_bBackBuffer) {
    const ShaderAPITextureHandle_t h = m_hRenderTargets[nRenderTargetID];
    src_srv = GetTexture(h).GetSRV(false);
  }

  const RECT src = ToRECT(pSrcRect, rt.m_nWidth, rt.m_nHeight);
  const RECT dst = ToRECT(pDstRect, tex.GetWidth(), tex.GetHeight());

  // dimhotepus: Into itself (float HDR's UpdateScreenEffectTexture(0)): the
  // resolve was the copy.
  if (hMultisampleSource == textureHandle && src.left == dst.left &&
      src.top == dst.top && src.right == dst.right && src.bottom == dst.bottom)
    return;

  // dimhotepus: Into the texture, not into its multisampled copy.
  if (m_nUnresolvedMultisampleTextures > 0) {
    PrepareMultisampleTextureForWrite(
        textureHandle, dst.left == 0 && dst.top == 0 &&
                           dst.right == static_cast<LONG>(tex.GetWidth()) &&
                           dst.bottom == static_cast<LONG>(tex.GetHeight()));
  }

  InvalidateLockShadows(tex);

  // Copy only into the top mip of face 0, like the D3D9 version.
  StretchRect(rt.m_pResource, 0, src_srv, rt.m_nWidth, rt.m_nHeight,
              rt.m_nSamples, rt.m_Format, src, tex.Current().m_pResource, 0,
              tex.GetRTV(false), tex.GetWidth(), tex.GetHeight(),
              tex.m_DxgiFormat, dst, true);
}

void CShaderAPIDx11::CopyTextureToRenderTargetEx(
    int nRenderTargetID, ShaderAPITextureHandle_t textureHandle,
    Rect_t *pSrcRect, Rect_t *pDstRect) {
  LOCK_SHADERAPI();
  VPROF("CShaderAPIDx11::CopyTextureToRenderTargetEx");

  if (!TextureIsAllocated(textureHandle) || IsDeactivated()) return;
  if (nRenderTargetID < 0 ||
      nRenderTargetID >= static_cast<int>(ARRAYSIZE(m_hRenderTargets)))
    return;

  FlushBufferedPrimitives();

  // dimhotepus: What was drawn through its multisampled copy.
  PrepareMultisampleTextureForRead(textureHandle);

  RenderTargetInfo_t rt;
  if (!GetRenderTargetInfo(nRenderTargetID, rt) || !rt.m_pResource) return;

  Texture_t &tex = GetTexture(textureHandle);
  if (tex.m_Copies.Count() == 0 || !tex.Current().m_pResource) return;

  ID3D11RenderTargetView *dst_rtv = nullptr;
  UINT dst_samples = rt.m_nSamples;
  if (rt.m_bBackBuffer) {
    dst_rtv = g_pShaderDeviceDx11->D3D11RenderTargetView(false);
  } else if (nRenderTargetID == 0 &&
             m_hMultisampleRenderTarget0 != INVALID_SHADERAPI_TEXTURE_HANDLE) {
    // dimhotepus: Into the multisampled copy render target 0 draws into.
    const Texture_t::MultisampleTarget_t &ms =
        GetTexture(m_hMultisampleRenderTarget0).m_Multisample;
    dst_rtv = ms.m_pRTV[0];
    dst_samples = ms.m_Samples.Count;
  } else {
    dst_rtv = GetTexture(m_hRenderTargets[nRenderTargetID]).GetRTV(false);
  }

  const RECT src = ToRECT(pSrcRect, tex.GetWidth(), tex.GetHeight());
  const RECT dst = ToRECT(pDstRect, rt.m_nWidth, rt.m_nHeight);

  if (dst_samples > 1) {
    // Can't copy into a multisampled surface: draw.
    D3D11_RECT src_rect{src.left, src.top, src.right, src.bottom};
    D3D11_RECT dst_rect{dst.left, dst.top, dst.right, dst.bottom};
    auto context = g_pShaderDeviceDx11->Context();
    UnbindShaderResources(context);
    m_UtilityShaders.Blit(context, tex.GetSRV(false), tex.GetWidth(),
                          tex.GetHeight(), src_rect, dst_rtv, rt.m_nWidth,
                          rt.m_nHeight, dst_rect, true);
    ResetDeviceContextState();
    m_ConstantBuffers.Rebind(context);
    return;
  }

  StretchRect(tex.Current().m_pResource, 0, tex.GetSRV(false), tex.GetWidth(),
              tex.GetHeight(), 1, tex.m_DxgiFormat, src, rt.m_pResource, 0,
              dst_rtv, rt.m_nWidth, rt.m_nHeight, rt.m_Format, dst, true);
}

void CShaderAPIDx11::CopyRenderTargetToScratchTexture(
    ShaderAPITextureHandle_t srcRt, ShaderAPITextureHandle_t dstTex,
    Rect_t *, Rect_t *) {
  LOCK_SHADERAPI();

  if (!TextureIsAllocated(srcRt) || !TextureIsAllocated(dstTex) ||
      IsDeactivated())
    return;

  FlushBufferedPrimitives();

  // dimhotepus: What was drawn through its multisampled copy.
  PrepareMultisampleTextureForRead(srcRt);

  Texture_t &src = GetTexture(srcRt);
  Texture_t &dst = GetTexture(dstTex);
  if (src.m_Copies.Count() == 0 || dst.m_Copies.Count() == 0) return;
  if (!src.Current().m_pResource || !dst.Current().m_pResource) return;

  const RECT r = ToRECT(nullptr, min(src.GetWidth(), dst.GetWidth()),
                        min(src.GetHeight(), dst.GetHeight()));
  InvalidateLockShadows(dst);
  StretchRect(src.Current().m_pResource, 0, src.GetSRV(false), src.GetWidth(),
              src.GetHeight(), 1, src.m_DxgiFormat, r, dst.Current().m_pResource,
              0, dst.GetRTV(false), dst.GetWidth(), dst.GetHeight(),
              dst.m_DxgiFormat, r, false);
}

void CShaderAPIDx11::CopyTextureToTexture(ShaderAPITextureHandle_t srcTex,
                                          ShaderAPITextureHandle_t dstTex) {
  LOCK_SHADERAPI();

  if (!TextureIsAllocated(srcTex) || !TextureIsAllocated(dstTex) ||
      IsDeactivated())
    return;

  // No FlushBufferedPrimitives, same as DX9: CTexture streaming migrates
  // textures while downloading them, which can happen inside a shader draw
  // (see TexImage2D).

  Texture_t &src = GetTexture(srcTex);
  Texture_t &dst = GetTexture(dstTex);
  if (src.m_Copies.Count() == 0 || dst.m_Copies.Count() == 0) return;
  if (!src.Current().m_pResource || !dst.Current().m_pResource) return;

  // Find the mips of the same size (FindCommonMipmapRange in D3D9).
  int srcFine = 0, dstFine = 0;
  while (srcFine < src.m_NumLevels &&
         max(1, src.GetWidth() >> srcFine) > max(1, dst.GetWidth()))
    ++srcFine;
  while (dstFine < dst.m_NumLevels &&
         max(1, dst.GetWidth() >> dstFine) > max(1, src.GetWidth()))
    ++dstFine;

  const int count = min(src.m_NumLevels - srcFine, dst.m_NumLevels - dstFine);
  if (count <= 0) return;

  // dimhotepus: Textures drawn through a multisampled copy (render targets
  // have one level): the source resolved, the destination when the copy
  // doesn't replace its top level.  Streamed textures have none.
  PrepareMultisampleTextureForRead(srcTex);
  PrepareMultisampleTextureForWrite(dstTex, dstFine == 0);

  auto context = g_pShaderDeviceDx11->Context();
  const bool same_format = IsSameFormatFamily(src.m_DxgiFormat, dst.m_DxgiFormat);

  InvalidateLockShadows(dst);

  for (int i = 0; i < count; ++i) {
    const int srcMip = srcFine + i, dstMip = dstFine + i;
    const UINT w = max(1, src.GetWidth() >> srcMip);
    const UINT h = max(1, src.GetHeight() >> srcMip);

    if (same_format) {
      context->CopySubresourceRegion(dst.Current().m_pResource,
                                     D3D11CalcSubresource(dstMip, 0, dst.m_NumLevels),
                                     0, 0, 0, src.Current().m_pResource,
                                     D3D11CalcSubresource(srcMip, 0, src.m_NumLevels),
                                     nullptr);
    } else {
      Warning("CopyTextureToTexture: format mismatch (%s -> %s) %ux%u.\n",
              src.m_DebugName.String(), dst.m_DebugName.String(), w, h);
      return;
    }
  }
}

//-----------------------------------------------------------------------------
// Lock rect (scratch textures)
//-----------------------------------------------------------------------------
namespace {

struct LockedRect_t {
  ShaderAPITextureHandle_t m_hTexture;
  int m_nMip;
  bool m_bWrite;
  int m_x, m_y;
  s1::win::com::com_ptr<ID3D11Texture2D> m_pStaging;
};

CUtlVector<LockedRect_t> s_LockedRects;

}  // namespace

void CShaderAPIDx11::LockRect(void **pOutBits, int *pOutPitch,
                              ShaderAPITextureHandle_t texHandle, int mipmap,
                              int x, int y, int w, int h, bool bWrite,
                              bool bRead) {
  LOCK_SHADERAPI();

  *pOutBits = nullptr;
  *pOutPitch = 0;

  if (!TextureIsAllocated(texHandle) || IsDeactivated()) return;
  if (!bRead && !bWrite) return;

  Texture_t &tex = GetTexture(texHandle);
  if (tex.m_Copies.Count() == 0 || !tex.Current().m_pResource) return;
  if (tex.m_Flags & (Texture_t::IS_VOLUME | Texture_t::IS_CUBEMAP)) return;

  // No FlushBufferedPrimitives, see TexImage2D.

  auto device = g_pShaderDeviceDx11->Device();
  auto context = g_pShaderDeviceDx11->Context();

  // dimhotepus: Block compressed textures are copied in whole 4x4 blocks
  // (a 2x2 / 1x1 mip is one block): staging size and copy box are block
  // aligned, within the physical (block padded) mip size.
  const bool bCompressed = ImageLoader::IsCompressed(tex.m_StorageFormat);
  const UINT mip_w = static_cast<UINT>(max(tex.GetWidth() >> mipmap, 1));
  const UINT mip_h = static_cast<UINT>(max(tex.GetHeight() >> mipmap, 1));
  UINT box_right = static_cast<UINT>(x + w), box_bottom = static_cast<UINT>(y + h);
  if (bCompressed) {
    if ((x % 4) || (y % 4)) {
      Warning("LockRect: block compressed texture '%s' locked at %d,%d, not "
              "on a 4x4 block.\n",
              tex.m_DebugName.String(), x, y);
      return;
    }
    box_right = min(AlignValue(mip_w, 4U), AlignValue(box_right, 4U));
    box_bottom = min(AlignValue(mip_h, 4U), AlignValue(box_bottom, 4U));
  }

  D3D11_TEXTURE2D_DESC desc = {};
  desc.Width = box_right - static_cast<UINT>(x);
  desc.Height = box_bottom - static_cast<UINT>(y);
  desc.MipLevels = 1;
  desc.ArraySize = 1;
  desc.Format = tex.m_DxgiFormat;
  desc.SampleDesc.Count = 1;
  desc.Usage = D3D11_USAGE_STAGING;
  desc.CPUAccessFlags = (bRead ? D3D11_CPU_ACCESS_READ : 0) |
                        (bWrite ? D3D11_CPU_ACCESS_WRITE : 0);

  LockedRect_t lock;
  lock.m_hTexture = texHandle;
  lock.m_nMip = mipmap;
  lock.m_bWrite = bWrite;
  lock.m_x = x;
  lock.m_y = y;

  HRESULT hr{device->CreateTexture2D(&desc, nullptr, &lock.m_pStaging)};
  if (FAILED(hr)) {
    Warning("LockRect: unable to create staging texture w/e %s.\n",
            win::com::com_error_category().message(hr).c_str());
    return;
  }

  // Read back current content (also for writes, D3D9 keeps the rest).
  D3D11_BOX box{static_cast<UINT>(x), static_cast<UINT>(y), 0, box_right,
                box_bottom, 1};
  context->CopySubresourceRegion(lock.m_pStaging, 0, 0, 0, 0,
                                 tex.Current().m_pResource,
                                 D3D11CalcSubresource(mipmap, 0, tex.m_NumLevels),
                                 &box);

  D3D11_MAPPED_SUBRESOURCE mapped;
  const D3D11_MAP map_type = bRead && bWrite ? D3D11_MAP_READ_WRITE
                             : bRead         ? D3D11_MAP_READ
                                             : D3D11_MAP_WRITE;
  hr = context->Map(lock.m_pStaging, 0, map_type, 0, &mapped);
  if (FAILED(hr)) {
    Warning("LockRect: map failed w/e %s.\n",
            win::com::com_error_category().message(hr).c_str());
    return;
  }

  *pOutBits = mapped.pData;
  *pOutPitch = static_cast<int>(mapped.RowPitch);
  s_LockedRects.AddToTail(lock);
}

void CShaderAPIDx11::UnlockRect(ShaderAPITextureHandle_t texHandle, int mipmap) {
  LOCK_SHADERAPI();

  for (int i = 0; i < s_LockedRects.Count(); ++i) {
    LockedRect_t &lock = s_LockedRects[i];
    if (lock.m_hTexture != texHandle || lock.m_nMip != mipmap) continue;

    if (!IsDeactivated()) {
      auto context = g_pShaderDeviceDx11->Context();
      context->Unmap(lock.m_pStaging, 0);

      if (lock.m_bWrite && TextureIsAllocated(texHandle)) {
        Texture_t &tex = GetTexture(texHandle);
        if (tex.m_Copies.Count() && tex.Current().m_pResource) {
          InvalidateLockShadows(tex);
          context->CopySubresourceRegion(
              tex.Current().m_pResource,
              D3D11CalcSubresource(mipmap, 0, tex.m_NumLevels), lock.m_x,
              lock.m_y, 0, lock.m_pStaging, 0, nullptr);
        }
      }
    }

    SafeRelease(lock.m_pStaging);
    s_LockedRects.Remove(i);
    return;
  }
}

//-----------------------------------------------------------------------------
// Read pixels (render target 0)
//-----------------------------------------------------------------------------
bool CShaderAPIDx11::ReadRenderTargetPixels(const RECT &srcRect,
                                            unsigned char *pData,
                                            ImageFormat dstFormat,
                                            int nDstStride, int dstWidth,
                                            int dstHeight) {
  if (IsDeactivated()) return false;

  FlushBufferedPrimitives();

  // dimhotepus: Render target 0 drawn through a multisampled copy: resolved
  // into its texture, which is read (GetRenderTargetInfo).
  if (m_hMultisampleRenderTarget0 != INVALID_SHADERAPI_TEXTURE_HANDLE)
    ResolveMultisampleTarget(m_hMultisampleRenderTarget0);

  RenderTargetInfo_t rt;
  if (!GetRenderTargetInfo(0, rt) || !rt.m_pResource) return false;

  const RECT r = ToRECT(nullptr, rt.m_nWidth, rt.m_nHeight);
  RECT s = srcRect;
  s.left = clamp(s.left, r.left, r.right);
  s.right = clamp(s.right, r.left, r.right);
  s.top = clamp(s.top, r.top, r.bottom);
  s.bottom = clamp(s.bottom, r.top, r.bottom);
  UINT w = s.right - s.left, h = s.bottom - s.top;
  if (!w || !h || dstWidth <= 0 || dstHeight <= 0) return false;

  auto device = g_pShaderDeviceDx11->Device();
  auto context = g_pShaderDeviceDx11->Context();

  ID3D11Resource *src = rt.m_pResource;
  win::com::com_ptr<ID3D11Texture2D> scaled;
  // Requested sizes decide: a rectangle partially outside the target is
  // cropped, not stretched.
  if (srcRect.right - srcRect.left != dstWidth ||
      srcRect.bottom - srcRect.top != dstHeight) {
    // Scaled read back (save game thumbnails): D3D9 StretchRects the source
    // rectangle to the destination size with linear filtering first.
    D3D11_TEXTURE2D_DESC desc = {};
    desc.Width = static_cast<UINT>(dstWidth);
    desc.Height = static_cast<UINT>(dstHeight);
    desc.MipLevels = 1;
    desc.ArraySize = 1;
    desc.Format = rt.m_Format;
    desc.SampleDesc.Count = 1;
    desc.Usage = D3D11_USAGE_DEFAULT;
    desc.BindFlags = D3D11_BIND_RENDER_TARGET;

    HRESULT hr{device->CreateTexture2D(&desc, nullptr, &scaled)};
    win::com::com_ptr<ID3D11RenderTargetView> scaled_rtv;
    if (SUCCEEDED(hr)) {
      hr = device->CreateRenderTargetView(scaled, nullptr, &scaled_rtv);
    }
    if (FAILED(hr)) {
      Warning("ReadPixels: unable to create %dx%d scaling target w/e %s.\n",
              dstWidth, dstHeight,
              win::com::com_error_category().message(hr).c_str());
      return false;
    }

    // The back buffer scene target has no view to sample, StretchRect copies
    // it (and resolves it when multisampled) first.
    ID3D11ShaderResourceView *src_srv = nullptr;
    if (!rt.m_bBackBuffer) {
      src_srv = GetTexture(m_hRenderTargets[0]).GetSRV(false);
      if (!src_srv) {
        // Nothing to sample: the scaling target would stay uninitialized.
        Warning("ReadPixels: render target can't be scaled (no shader "
                "resource view).\n");
        return false;
      }
    }

    const RECT dst{0, 0, dstWidth, dstHeight};
    StretchRect(rt.m_pResource, 0, src_srv, rt.m_nWidth, rt.m_nHeight,
                rt.m_nSamples, rt.m_Format, s, scaled, 0, scaled_rtv,
                desc.Width, desc.Height, rt.m_Format, dst, true);

    src = scaled;
    s = dst;
    w = desc.Width;
    h = desc.Height;
  } else if (rt.m_nSamples > 1) {
    UINT resolved_w, resolved_h;
    if (!GetResolvedBackBufferSRV(resolved_w, resolved_h)) return false;
    src = m_pBackBufferCopy;
  }

  D3D11_TEXTURE2D_DESC desc = {};
  desc.Width = w;
  desc.Height = h;
  desc.MipLevels = 1;
  desc.ArraySize = 1;
  desc.Format = rt.m_Format;
  desc.SampleDesc.Count = 1;
  desc.Usage = D3D11_USAGE_STAGING;
  desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;

  win::com::com_ptr<ID3D11Texture2D> staging;
  HRESULT hr{device->CreateTexture2D(&desc, nullptr, &staging)};
  if (FAILED(hr)) {
    Warning("ReadPixels: unable to create staging texture w/e %s.\n",
            win::com::com_error_category().message(hr).c_str());
    return false;
  }

  D3D11_BOX box{static_cast<UINT>(s.left), static_cast<UINT>(s.top), 0,
                static_cast<UINT>(s.right), static_cast<UINT>(s.bottom), 1};
  context->CopySubresourceRegion(staging, 0, 0, 0, 0, src, 0, &box);

  D3D11_MAPPED_SUBRESOURCE mapped;
  hr = context->Map(staging, 0, D3D11_MAP_READ, 0, &mapped);
  if (FAILED(hr)) {
    Warning("ReadPixels: map failed w/e %s.\n",
            win::com::com_error_category().message(hr).c_str());
    return false;
  }

  const ImageFormat srcFormat = ImageLoader::DxgiFormatToImageFormat(rt.m_Format);
  const int copy_w = min(static_cast<int>(w), dstWidth);
  const int copy_h = min(static_cast<int>(h), dstHeight);

  const bool ok = ShaderUtil()->ConvertImageFormat(
      static_cast<unsigned char *>(mapped.pData), srcFormat, pData, dstFormat,
      copy_w, copy_h, static_cast<int>(mapped.RowPitch), nDstStride);

  context->Unmap(staging, 0);
  return ok;
}

void CShaderAPIDx11::ReadPixels(Rect_t *pSrcRect, Rect_t *pDstRect,
                                unsigned char *pData, ImageFormat dstFormat,
                                int nDstStride) {
  LOCK_SHADERAPI();

  RECT src;
  if (pSrcRect) {
    src.left = pSrcRect->x;
    src.top = pSrcRect->y;
    src.right = pSrcRect->x + pSrcRect->width;
    src.bottom = pSrcRect->y + pSrcRect->height;
  } else {
    int w = 0, h = 0;
    GetBackBufferDimensions(w, h);
    src.left = src.top = 0;
    src.right = w;
    src.bottom = h;
  }

  const int dstWidth = pDstRect ? pDstRect->width : src.right - src.left;
  const int dstHeight = pDstRect ? pDstRect->height : src.bottom - src.top;
  ReadRenderTargetPixels(src, pData, dstFormat, nDstStride, dstWidth, dstHeight);
}

void CShaderAPIDx11::ReadPixels(int x, int y, int width, int height,
                                unsigned char *pData, ImageFormat dstFormat) {
  LOCK_SHADERAPI();

  RECT src{x, y, x + width, y + height};
  ReadRenderTargetPixels(src, pData, dstFormat, 0, width, height);
}
}  // namespace s1::shaderapidx11
