//========= Copyright Valve Corporation, All rights reserved. ============//
//
// Purpose: 
//
// $NoKeywords: $
//=============================================================================//

#include <algorithm>
#include <atomic>
#include "BaseVSShader.h"
#include "refract_dx9_helper.h"
#include "convar.h"
#ifdef STDSHADER_DX11
#include "refract_vs50.inc"
#else
#include "Refract_vs20.inc"
#endif
#include "Refract_ps20.inc"
#ifdef STDSHADER_DX11
#include "refract_ps50.inc"
#else
#include "Refract_ps20b.inc"
#endif
#include "cpp_shader_constant_register_map.h"

#define MAXBLUR 1

// dimhotepus: mat_refract_fog_once for the render thread: the console sets the convar on the
// main thread, its plain int is not safe to read from another thread.
static std::atomic_bool s_bRefractFogOnce{ true };
static_assert( std::atomic_bool::is_always_lock_free, "Read on the render thread every draw." );

static void OnRefractFogOnceChanged( IConVar *pVar, [[maybe_unused]] const char *pOldValue, [[maybe_unused]] float flOldValue )
{
	const ConVarRef var( pVar );
	s_bRefractFogOnce.store( var.GetBool(), std::memory_order_relaxed );
}

static ConVar mat_refract_fog_once( "mat_refract_fog_once", "1", FCVAR_NONE,
	"Refract: 1 fogs only the reflection; what is seen through the surface comes from the "
	"frame buffer copy, which is fogged already. 0 fogs that a second time, as before (Valve). "
	"$basetexture sources and $additive keep the full fog. No effect where DX9 fogs in "
	"hardware (r_pixelfog 0) or with shaders built before it.",
	OnRefractFogOnceChanged );

// dimhotepus: mat_refract_screen_fix for the render thread, as mat_refract_fog_once.
static std::atomic_bool s_bRefractScreenFix{ true };

static void OnRefractScreenFixChanged( IConVar *pVar, [[maybe_unused]] const char *pOldValue, [[maybe_unused]] float flOldValue )
{
	const ConVarRef var( pVar );
	s_bRefractScreenFix.store( var.GetBool(), std::memory_order_relaxed );
}

static ConVar mat_refract_screen_fix( "mat_refract_screen_fix", "1", FCVAR_NONE,
	"Refract: 1 stops the $refractamount shift and the $bluramount blur from stretching "
	"sideways on wide screens (their proportions: mat_refract_screen_round) and blurs smoothly "
	"(5 x 5 reads instead of 4 single texels). 0 as before (Valve). Needs the new shaders.",
	OnRefractScreenFixChanged );

// dimhotepus: mat_refract_screen_round for the render thread, as mat_refract_fog_once.
static std::atomic_bool s_bRefractScreenRound{ true };

static void OnRefractScreenRoundChanged( IConVar *pVar, [[maybe_unused]] const char *pOldValue, [[maybe_unused]] float flOldValue )
{
	const ConVarRef var( pVar );
	s_bRefractScreenRound.store( var.GetBool(), std::memory_order_relaxed );
}

static ConVar mat_refract_screen_round( "mat_refract_screen_round", "1", FCVAR_NONE,
	"Refract with mat_refract_screen_fix 1: 1 keeps the $refractamount shift and the "
	"$bluramount blur as wide as tall on every screen (on 4:3 they are 25% narrower sideways "
	"than before). 0 keeps their 4:3 proportions, the look of 4:3 screens (Valve).",
	OnRefractScreenRoundChanged );

// dimhotepus: The shift and blur are in texture coordinates of the frame buffer copy, which
// spans the view: the same value is wider on screen than tall by the view's aspect ratio. x is
// scaled to make them as wide as tall (bRound, 1 / aspect: 0.75 on 4:3, 0.5625 on 16:9) or as
// wide as on 4:3, where the content was made (4/3 / aspect: 1 on 4:3, 0.75 on 16:9).
[[nodiscard]] static float RefractAspectFix( IShaderDynamicAPI *pShaderAPI, bool bRound )
{
	constexpr float kRoundAspect = 1.0f, k43Aspect = 4.0f / 3.0f;
	// Down to 1 / 8: round up to 8:1 views (three 21:9 screens are about 7:1).
	constexpr float kMinFix = 0.125f, kMaxFix = 4.0f;
	static_assert( kMinFix > 0.0f && kMinFix <= 1.0f && kMaxFix >= 1.0f && kMaxFix <= 4.0f,
		"> 0 marks the fix on in c5.w; 1 (no change) must stay reachable; the shader caps at 4." );

	ShaderViewport_t viewport;
	if ( pShaderAPI->GetViewports( &viewport, 1 ) >= 1 && viewport.m_nWidth > 0 && viewport.m_nHeight > 0 )
	{
		const float flAspect = static_cast<float>( viewport.m_nWidth ) / static_cast<float>( viewport.m_nHeight );
		return std::clamp( ( bRound ? kRoundAspect : k43Aspect ) / flAspect, kMinFix, kMaxFix );
	}
	return 1.0f;
}

// FIXME: doesn't support fresnel!
void InitParamsRefract_DX9( [[maybe_unused]] CBaseVSShader *pShader, IMaterialVar** params, const char *pMaterialName, Refract_DX9_Vars_t &info )
{
	SET_FLAGS2( MATERIAL_VAR2_NEEDS_TANGENT_SPACES );
	SET_FLAGS( MATERIAL_VAR_TRANSLUCENT );
	if( !params[info.m_nEnvmapTint]->IsDefined() )
	{
		params[info.m_nEnvmapTint]->SetVecValue( 1.0f, 1.0f, 1.0f );
	}
	if( !params[info.m_nEnvmapContrast]->IsDefined() )
	{
		params[info.m_nEnvmapContrast]->SetFloatValue( 0.0f );
	}
	if( !params[info.m_nEnvmapSaturation]->IsDefined() )
	{
		params[info.m_nEnvmapSaturation]->SetFloatValue( 1.0f );
	}
	if( !params[info.m_nEnvmapFrame]->IsDefined() )
	{
		params[info.m_nEnvmapFrame]->SetIntValue( 0 );
	}
	if( !params[info.m_nFresnelReflection]->IsDefined() )
	{
		params[info.m_nFresnelReflection]->SetFloatValue( 1.0f );
	}
	if( !params[info.m_nMasked]->IsDefined() )
	{
		params[info.m_nMasked]->SetIntValue( 0 );
	}
	if( !params[info.m_nBlurAmount]->IsDefined() )
	{
		params[info.m_nBlurAmount]->SetIntValue( 0 );
	}
	if( !params[info.m_nFadeOutOnSilhouette]->IsDefined() )
	{
		params[info.m_nFadeOutOnSilhouette]->SetIntValue( 0 );
	}
	if( !params[info.m_nForceAlphaWrite]->IsDefined() )
	{
		params[info.m_nForceAlphaWrite]->SetIntValue( 0 );
	}

	const char *pName = pMaterialName ? pMaterialName : "(unnamed)";
	// dimhotepus: The pixel shader has no masked and blurred combo (SKIP: $MASKED && $BLUR),
	// DrawRefract_DX9 drops the blur.
	if ( params[info.m_nMasked]->GetIntValue() != 0 && params[info.m_nBlurAmount]->GetIntValue() > 0 )
	{
		DevWarning( "Material %s: $bluramount ignored with $masked.\n", pName );
	}
	// dimhotepus: Without $normalmap the error texture was bound and its texels shifted the
	// refraction by up to $refractamount. Now a flat normal and no shift.
	if ( !params[info.m_nNormalMap]->IsDefined() )
	{
		DevWarning( "Material %s: no $normalmap, refraction drawn without distortion.\n", pName );
	}

	// dimhotepus: Also with $basetexture, which does not sample the copy: the client uses this
	// flag for more than the copy. It skips such materials in water views (drawn at 1/4 tone
	// map scale in integer HDR) and picks the screen overlay path by it.
	SET_FLAGS2( MATERIAL_VAR2_NEEDS_POWER_OF_TWO_FRAME_BUFFER_TEXTURE );
}

void InitRefract_DX9( CBaseVSShader *pShader, IMaterialVar** params, Refract_DX9_Vars_t &info )
{
	if (params[info.m_nBaseTexture]->IsDefined() )
	{
		pShader->LoadTexture( info.m_nBaseTexture, TEXTUREFLAGS_SRGB );
	}
	if (params[info.m_nNormalMap]->IsDefined() )
	{
		pShader->LoadBumpMap( info.m_nNormalMap );
	}
	if (params[info.m_nNormalMap2]->IsDefined() )
	{
		pShader->LoadBumpMap( info.m_nNormalMap2 );
	}
	// dimhotepus: mat_specular 0 draws no reflection (DrawRefract_DX9), so no cubemap to load.
	// Changing it reloads materials.
	if( params[info.m_nEnvmap]->IsDefined() && g_pConfig->UseSpecular() )
	{
		pShader->LoadCubeMap( info.m_nEnvmap, TEXTUREFLAGS_SRGB  );
	}
	if( params[info.m_nRefractTintTexture]->IsDefined() )
	{
		pShader->LoadTexture( info.m_nRefractTintTexture, TEXTUREFLAGS_SRGB  );
	}
}

void DrawRefract_DX9( CBaseVSShader *pShader, IMaterialVar** params, IShaderDynamicAPI *pShaderAPI,
					 IShaderShadow* pShaderShadow, Refract_DX9_Vars_t &info, VertexCompressionType_t vertexCompression )
{
	bool bIsModel = IS_FLAG_SET( MATERIAL_VAR_MODEL );
	// dimhotepus: mat_specular 0 drops the reflection, as in LightmappedGeneric and
	// VertexLitGeneric. Not $envmap itself: with it the normal map alpha is the reflection
	// amount, not translucency, and the blending must stay as the material asks.
	const bool bEnvmapDefined = params[info.m_nEnvmap]->IsDefined();
	const bool bHasEnvmap = bEnvmapDefined && g_pConfig->UseSpecular() && params[info.m_nEnvmap]->IsTexture();
	bool bRefractTintTexture = params[info.m_nRefractTintTexture]->IsTexture();
	bool bFadeOutOnSilhouette = params[info.m_nFadeOutOnSilhouette]->GetIntValue() != 0;
	int blurAmount = params[info.m_nBlurAmount]->GetIntValue();
	bool bMasked = (params[info.m_nMasked]->GetIntValue() != 0);
	bool bSecondaryNormal = ( ( info.m_nNormalMap2 != -1 ) && ( params[info.m_nNormalMap2]->IsTexture() ) );
	bool bColorModulate = ( ( info.m_nVertexColorModulate != -1 ) && ( params[info.m_nVertexColorModulate]->GetIntValue() ) );
	bool bWriteZ = params[info.m_nNoWriteZ]->GetIntValue() == 0;
	const bool bHasNormalMap = params[info.m_nNormalMap]->IsTexture();
	const bool bHasBaseTexture = params[info.m_nBaseTexture]->IsTexture();

	if( blurAmount < 0 )
	{
		blurAmount = 0;
	}
	else if( blurAmount > MAXBLUR )
	{
		blurAmount = MAXBLUR;
	}
	// dimhotepus: No masked and blurred combo (SKIP: $MASKED && $BLUR): masking wins.
	if ( bMasked )
	{
		blurAmount = 0;
	}

	BlendType_t nBlendType = pShader->EvaluateBlendRequirements( BASETEXTURE, true );
	bool bFullyOpaque = (nBlendType != BT_BLENDADD) && (nBlendType != BT_BLEND) && !IS_FLAG_SET(MATERIAL_VAR_ALPHATEST); //dest alpha is free for special use
	bFullyOpaque &= !bMasked;

	bool bTranslucentNormal = pShader->TextureIsTranslucent( info.m_nNormalMap, false );
	bFullyOpaque &= (! bTranslucentNormal );

	SHADOW_STATE
	{
		pShader->SetInitialShadowState( );

		pShaderShadow->EnableDepthWrites( bWriteZ );

		// Alpha test: FIXME: shouldn't this be handled in Shader_t::SetInitialShadowState
		pShaderShadow->EnableAlphaTest( IS_FLAG_SET(MATERIAL_VAR_ALPHATEST) );

		// If envmap is not specified, the alpha channel is the translucency
		// (If envmap *is* specified, alpha channel is the reflection amount)
		if ( bHasNormalMap && !bEnvmapDefined )
		{
			pShader->SetDefaultBlendingShadowState( info.m_nNormalMap, false );
		}

		// source render target that contains the image that we are warping.
		pShaderShadow->EnableTexture( SHADER_SAMPLER2, true );
		pShaderShadow->EnableSRGBRead( SHADER_SAMPLER2, true );

		// normal map
		pShaderShadow->EnableTexture( SHADER_SAMPLER3, true );
		if ( bSecondaryNormal )
		{
			pShaderShadow->EnableTexture( SHADER_SAMPLER1, true );
		}

		if( bHasEnvmap )
		{
			// envmap
			pShaderShadow->EnableTexture( SHADER_SAMPLER4, true );
			// dimhotepus: HDR envmaps hold linear values: sRGB read only without HDR, as in
			// LightmappedGeneric and VertexLitGeneric.
			pShaderShadow->EnableSRGBRead( SHADER_SAMPLER4, g_pHardwareConfig->GetHDRType() == HDR_TYPE_NONE );
		}
		if( bRefractTintTexture )
		{
			// refract tint texture
			pShaderShadow->EnableTexture( SHADER_SAMPLER5, true );
			pShaderShadow->EnableSRGBRead( SHADER_SAMPLER5, true );
		}

		pShaderShadow->EnableSRGBWrite( true );

		unsigned int flags = VERTEX_POSITION | VERTEX_NORMAL;
		int userDataSize = 0;
		int nTexCoordCount = 1;
		if( bIsModel )
		{
			userDataSize = 4;
		}
		else
		{
			flags |= VERTEX_TANGENT_S | VERTEX_TANGENT_T;
		}

		if ( bColorModulate )
		{
			flags |= VERTEX_COLOR;
		}
		
		// This shader supports compressed vertices, so OR in that flag:
		flags |= VERTEX_FORMAT_COMPRESSED;

		pShaderShadow->VertexShaderVertexFormat( flags, nTexCoordCount, NULL, userDataSize );
		
#ifdef STDSHADER_DX11
		DECLARE_STATIC_VERTEX_SHADER( refract_vs50 );
#else
		DECLARE_STATIC_VERTEX_SHADER( refract_vs20 );
#endif
		SET_STATIC_VERTEX_SHADER_COMBO( MODEL,  bIsModel );
		SET_STATIC_VERTEX_SHADER_COMBO( COLORMODULATE, bColorModulate );
#ifdef STDSHADER_DX11
		SET_STATIC_VERTEX_SHADER( refract_vs50 );
#else
		SET_STATIC_VERTEX_SHADER( refract_vs20 );
#endif

		// We have to do this in the shader on R500 or Leopard
		bool bShaderSRGBConvert = IsOSX() && ( g_pHardwareConfig->FakeSRGBWrite() || !g_pHardwareConfig->CanDoSRGBReadFromRTs() );
		if ( g_pHardwareConfig->SupportsPixelShaders_2_b() || g_pHardwareConfig->ShouldAlwaysUseShaderModel2bShaders() ) // always send OpenGL down the ps2b path
		{
#ifdef STDSHADER_DX11
			DECLARE_STATIC_PIXEL_SHADER( refract_ps50 );
#else
			DECLARE_STATIC_PIXEL_SHADER( refract_ps20b );
#endif
			SET_STATIC_PIXEL_SHADER_COMBO( BLUR,  blurAmount );
			SET_STATIC_PIXEL_SHADER_COMBO( FADEOUTONSILHOUETTE,  bFadeOutOnSilhouette );
			SET_STATIC_PIXEL_SHADER_COMBO( CUBEMAP,  bHasEnvmap );
			SET_STATIC_PIXEL_SHADER_COMBO( REFRACTTINTTEXTURE,  bRefractTintTexture );
			SET_STATIC_PIXEL_SHADER_COMBO( MASKED, bMasked );
			SET_STATIC_PIXEL_SHADER_COMBO( COLORMODULATE, bColorModulate );
			SET_STATIC_PIXEL_SHADER_COMBO( SECONDARY_NORMAL, bSecondaryNormal );
			SET_STATIC_PIXEL_SHADER_COMBO( NORMAL_DECODE_MODE, (int) NORMAL_DECODE_NONE );
			SET_STATIC_PIXEL_SHADER_COMBO( SHADER_SRGB_READ, bShaderSRGBConvert );
#ifdef STDSHADER_DX11
			SET_STATIC_PIXEL_SHADER( refract_ps50 );
#else
			SET_STATIC_PIXEL_SHADER( refract_ps20b );
#endif
		}
		else
		{
			DECLARE_STATIC_PIXEL_SHADER( refract_ps20 );
			SET_STATIC_PIXEL_SHADER_COMBO( BLUR,  blurAmount );
			SET_STATIC_PIXEL_SHADER_COMBO( FADEOUTONSILHOUETTE,  bFadeOutOnSilhouette );
			SET_STATIC_PIXEL_SHADER_COMBO( CUBEMAP,  bHasEnvmap );
			SET_STATIC_PIXEL_SHADER_COMBO( REFRACTTINTTEXTURE,  bRefractTintTexture );
			SET_STATIC_PIXEL_SHADER_COMBO( MASKED, bMasked );
			SET_STATIC_PIXEL_SHADER_COMBO( COLORMODULATE, bColorModulate );
			SET_STATIC_PIXEL_SHADER_COMBO( SECONDARY_NORMAL, bSecondaryNormal );
			SET_STATIC_PIXEL_SHADER_COMBO( NORMAL_DECODE_MODE, (int) NORMAL_DECODE_NONE );
			SET_STATIC_PIXEL_SHADER( refract_ps20 );
		}
		pShader->DefaultFog();
		if( bMasked )
		{
			pShader->EnableAlphaBlending( SHADER_BLEND_ONE_MINUS_SRC_ALPHA, SHADER_BLEND_SRC_ALPHA );
		}

		bool bAlphaWrites = bFullyOpaque || ( params[ info.m_nForceAlphaWrite ]->GetIntValue() != 0 );
		pShaderShadow->EnableAlphaWrites( bAlphaWrites );
	}
	DYNAMIC_STATE
	{
		pShaderAPI->SetDefaultState();

		if ( bHasBaseTexture )
		{
			pShader->BindTexture( SHADER_SAMPLER2, info.m_nBaseTexture, info.m_nFrame );
		}
		else
		{
			pShaderAPI->BindStandardTexture( SHADER_SAMPLER2, TEXTURE_FRAME_BUFFER_FULL_TEXTURE_0 );
		}

		if ( bHasNormalMap )
		{
			pShader->BindTexture( SHADER_SAMPLER3, info.m_nNormalMap, info.m_nBumpFrame );
		}
		else
		{
			pShaderAPI->BindStandardTexture( SHADER_SAMPLER3, TEXTURE_NORMALMAP_FLAT );
		}

		if ( bSecondaryNormal )
		{
			pShader->BindTexture( SHADER_SAMPLER1, info.m_nNormalMap2, info.m_nBumpFrame2 );
		}

		if( bHasEnvmap )
		{
			pShader->BindTexture( SHADER_SAMPLER4, info.m_nEnvmap, info.m_nEnvmapFrame );
		}

		if( bRefractTintTexture )
		{
			pShader->BindTexture( SHADER_SAMPLER5, info.m_nRefractTintTexture, info.m_nRefractTintTextureFrame );
		}

#ifdef STDSHADER_DX11
		DECLARE_DYNAMIC_VERTEX_SHADER( refract_vs50 );
#else
		DECLARE_DYNAMIC_VERTEX_SHADER( refract_vs20 );
#endif
		SET_DYNAMIC_VERTEX_SHADER_COMBO( SKINNING,  pShaderAPI->GetCurrentNumBones() > 0 );
		SET_DYNAMIC_VERTEX_SHADER_COMBO( COMPRESSED_VERTS, (int)vertexCompression );
#ifdef STDSHADER_DX11
		SET_DYNAMIC_VERTEX_SHADER( refract_vs50 );
#else
		SET_DYNAMIC_VERTEX_SHADER( refract_vs20 );
#endif

		if ( g_pHardwareConfig->SupportsPixelShaders_2_b() || g_pHardwareConfig->ShouldAlwaysUseShaderModel2bShaders() ) // always send Posix down the ps2b path
		{
#ifdef STDSHADER_DX11
			DECLARE_DYNAMIC_PIXEL_SHADER( refract_ps50 );
#else
			DECLARE_DYNAMIC_PIXEL_SHADER( refract_ps20b );
#endif
			SET_DYNAMIC_PIXEL_SHADER_COMBO( PIXELFOGTYPE, pShaderAPI->GetPixelFogCombo() );
			SET_DYNAMIC_PIXEL_SHADER_COMBO( WRITE_DEPTH_TO_DESTALPHA, bWriteZ && bFullyOpaque && pShaderAPI->ShouldWriteDepthToDestAlpha() );
#ifdef STDSHADER_DX11
			SET_DYNAMIC_PIXEL_SHADER( refract_ps50 );
#else
			SET_DYNAMIC_PIXEL_SHADER( refract_ps20b );
#endif
		}
		else
		{
			DECLARE_DYNAMIC_PIXEL_SHADER( refract_ps20 );
			SET_DYNAMIC_PIXEL_SHADER_COMBO( PIXELFOGTYPE, pShaderAPI->GetPixelFogCombo() );
			SET_DYNAMIC_PIXEL_SHADER( refract_ps20 );
		}

		pShader->SetVertexShaderTextureTransform( VERTEX_SHADER_SHADER_SPECIFIC_CONST_1, info.m_nBumpTransform );	// 1 & 2
		pShader->SetVertexShaderTextureTransform( VERTEX_SHADER_SHADER_SPECIFIC_CONST_3, info.m_nBumpTransform2 );	// 3 & 4

		pShaderAPI->SetPixelShaderFogParams( PSREG_FOG_PARAMS );

		float vEyePos_SpecExponent[4];
		pShaderAPI->GetWorldSpaceCameraPosition( vEyePos_SpecExponent );
		vEyePos_SpecExponent[3] = 0.0f;
		pShaderAPI->SetPixelShaderConstant( PSREG_EYEPOS_SPEC_EXPONENT, vEyePos_SpecExponent, 1 );

		pShader->SetPixelShaderConstantGammaToLinear( 0, info.m_nEnvmapTint );
		pShader->SetPixelShaderConstantGammaToLinear( 1, info.m_nRefractTint );
		pShader->SetPixelShaderConstant( 2, info.m_nEnvmapContrast );
		pShader->SetPixelShaderConstant( 3, info.m_nEnvmapSaturation );
		// dimhotepus: No shift without $normalmap; the flat stand-in is 127 / 255, not 0.5.
		const float flRefractAmount = bHasNormalMap ? params[info.m_nRefractAmount]->GetFloatValue() : 0.0f;
		// dimhotepus: c5.z 0: fog only the reflection, 1: the refraction too. Only the frame buffer
		// copy is fogged already; a $basetexture source (_rt_Camera) is not, it is fogged here.
		// Additive materials keep 1 too: there the refraction is light added on top, which the
		// fog fades.
		const float flFogRefraction = ( s_bRefractFogOnce.load( std::memory_order_relaxed ) &&
			!bHasBaseTexture && !IS_FLAG_SET( MATERIAL_VAR_ADDITIVE ) ) ? 0.0f : 1.0f;
		// dimhotepus: c5.y is the x $refractamount and c5.w the blur's x step scale for the new
		// shaders (0: as before); c5.x stays the plain amount for shaders built before. c5.w and
		// vertex shader constant 5 held the time, which neither shader read.
		const float flAspectFix = s_bRefractScreenFix.load( std::memory_order_relaxed ) ?
			RefractAspectFix( pShaderAPI, s_bRefractScreenRound.load( std::memory_order_relaxed ) ) : 0.0f;
		const float c5[4] = { flRefractAmount,
			flRefractAmount * ( flAspectFix > 0.0f ? flAspectFix : 1.0f ), flFogRefraction, flAspectFix };
		pShaderAPI->SetPixelShaderConstant( 5, c5, 1 );
	}
	pShader->Draw();
}

