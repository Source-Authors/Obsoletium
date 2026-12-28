//========= Copyright Valve Corporation, All rights reserved. ============//
//
// Purpose: Lightmap only shader
//
// $Header: $
// $NoKeywords: $
//=============================================================================

#include "lightmappedgeneric_dx9_helper.h"
#include "BaseVSShader.h"
#include "commandbuilder.h"
#include "convar.h"
#include <limits>
#include "lightmappedgeneric_ps20.inc"
#ifdef STDSHADER_DX11
#include "lightmappedgeneric_vs50.inc"
#include "lightmappedgeneric_ps50.inc"
#else
#include "lightmappedgeneric_vs20.inc"
#include "lightmappedgeneric_ps20b.inc"
#endif

#include "tier0/memdbgon.h"

ConVar mat_disable_lightwarp( "mat_disable_lightwarp", "0" );
ConVar mat_disable_fancy_blending( "mat_disable_fancy_blending", "0" );
ConVar mat_fullbright( "mat_fullbright","0", FCVAR_CHEAT );
ConVar my_mat_fullbright( "mat_fullbright","0", FCVAR_CHEAT );
// dimhotepus: $alpha, with the render alpha of brush entities in it, was applied
// twice on most paths (renderamt 128 drew at 0.25), models apply it once.
static ConVar mat_brush_alpha_once( "mat_brush_alpha_once", "1", FCVAR_ARCHIVE,
	"LightmappedGeneric / WorldVertexTransition: 1 applies $alpha and brush entity render "
	"alpha once, as models do. 0 applies them twice, as Valve's shader did." );

extern ConVar r_flashlight_version2;

class CLightmappedGeneric_DX9_Context : public CBasePerMaterialContextData
{
public:
	uint8 *m_pStaticCmds;
	CCommandBufferBuilder< CFixedCommandStorageBuffer< 1000 > > m_SemiStaticCmdsOut;

	bool m_bVertexShaderFastPath;
	bool m_bPixelShaderFastPath;
	bool m_bPixelShaderForceFastPathBecauseOutline;
	bool m_bFullyOpaque;
	bool m_bFullyOpaqueWithoutAlphaTest;
	// dimhotepus: mat_brush_alpha_once the semi-static commands were built with.
	bool m_bAlphaOnce;

	void ResetStaticCmds( void )
	{
		if ( m_pStaticCmds )
		{
			delete[] m_pStaticCmds;
			m_pStaticCmds = NULL;
		}
	}

	CLightmappedGeneric_DX9_Context( void )
	{
		m_pStaticCmds = NULL;
		m_bAlphaOnce = false;
	}

	~CLightmappedGeneric_DX9_Context( void )
	{
		ResetStaticCmds();
	}

};


//-----------------------------------------------------------------------------
// dimhotepus: Material features as the LightmappedGeneric shader combos see
// them.
//-----------------------------------------------------------------------------
struct LightmappedGenericFeatures_t
{
	bool m_bBaseTexture2;
	bool m_bBump;
	bool m_bSSBump;
	bool m_bBump2;
	bool m_bBumpMask;
	bool m_bDetail;
	int m_nDetailBlendMode;
	bool m_bEnvmap;
	bool m_bEnvmapMask;
	bool m_bBaseAlphaEnvmapMask;
	bool m_bNormalMapAlphaEnvmapMask;
	bool m_bSelfIllum;
	bool m_bBaseTextureNoEnvmap;
	bool m_bBaseTexture2NoEnvmap;
	bool m_bLightWarp;
	bool m_bBlendModulate;
	bool m_bMaskedBlending;
	bool m_bSeamless;
	bool m_bOutline;
	bool m_bSoftEdges;
};

// dimhotepus: $detailblendmode values, TCOMBINE_* in common_ps_fxc.h.
constexpr int kDetailBlendModeMod2x = 0;
constexpr int kDetailBlendModeAdditive = 1;
constexpr int kDetailBlendModeSSBumpBump = 10;
constexpr int kDetailBlendModeSSBumpNoBump = 11;

// dimhotepus: Two float4 registers of a texcoord transform that keeps the
// texcoords, what the vertex shader fast path (FASTPATH 1) does.
constexpr float kIdentityTexCoordTransform[] = { 1.0f, 0.0f, 0.0f, 0.0f,
												 0.0f, 1.0f, 0.0f, 0.0f };
static_assert( std::size( kIdentityTexCoordTransform ) == 2 * 4,
	"A texcoord transform is two float4 registers." );

// Features ResolveLightmappedGenericFeatures drops, one bit each.
enum LightmappedGenericDrop_t : unsigned
{
	LMG_DROP_BASETEXTURENOENVMAP = 1u << 0,
	LMG_DROP_BASETEXTURE2NOENVMAP = 1u << 1,
	LMG_DROP_DETAIL_BLENDMODE = 1u << 2,
	LMG_DROP_DETAIL_BLENDMODE_RANGE = 1u << 3,
	LMG_DROP_DETAIL_SEAMLESS = 1u << 4,
	LMG_DROP_MASKEDBLENDING = 1u << 5,
	LMG_DROP_LIGHTWARP = 1u << 6,
	LMG_DROP_ENVMAPMASK = 1u << 7,
	LMG_DROP_BASEALPHAENVMAPMASK = 1u << 8,
	LMG_DROP_NORMALMAPALPHAENVMAPMASK = 1u << 9,
	LMG_DROP_BUMPMASK = 1u << 10,
	LMG_DROP_OUTLINE_SOFTEDGES = 1u << 11,
	LMG_DROP_DETAIL_SSBUMP_NOBUMP = 1u << 12,
	LMG_DROP_DETAIL_SSBUMP_ALBEDO_BUMP = 1u << 13,

	LMG_DROP_COUNT = 14
};

//-----------------------------------------------------------------------------
// dimhotepus: Drops features whose combination lightmappedgeneric_ps2_3_x.h,
// lightmappedgeneric_ps2x.fxc and lightmappedgeneric_vs20.fxc SKIP: rules
// remove: such draws asked for a shader combo missing from the .vcs (DX9 drew
// with no pixel shader, DX11 skipped them). Keeps $detailblendmode in the combo
// range 0..11, outside it picked an unrelated combo. Returns LMG_DROP_* bits.
//-----------------------------------------------------------------------------
[[nodiscard]] static unsigned ResolveLightmappedGenericFeatures( LightmappedGenericFeatures_t &f )
{
	unsigned dropped = 0;

	// SKIP: $BASETEXTURENOENVMAP && ( !$BASETEXTURE2 || !$CUBEMAP ), same for 2.
	if ( f.m_bBaseTextureNoEnvmap && !( f.m_bBaseTexture2 && f.m_bEnvmap ) )
	{
		f.m_bBaseTextureNoEnvmap = false;
		dropped |= LMG_DROP_BASETEXTURENOENVMAP;
	}
	if ( f.m_bBaseTexture2NoEnvmap && !( f.m_bBaseTexture2 && f.m_bEnvmap ) )
	{
		f.m_bBaseTexture2NoEnvmap = false;
		dropped |= LMG_DROP_BASETEXTURE2NOENVMAP;
	}

	// SKIP: $DETAIL_BLEND_MODE 2..9.
	if ( f.m_bDetail )
	{
		if ( f.m_nDetailBlendMode >= 2 && f.m_nDetailBlendMode <= 9 )
		{
			f.m_bDetail = false;
			dropped |= LMG_DROP_DETAIL_BLENDMODE;
		}
		else if ( f.m_nDetailBlendMode < 0 || f.m_nDetailBlendMode > 11 )
		{
			f.m_nDetailBlendMode = 0;
			dropped |= LMG_DROP_DETAIL_BLENDMODE_RANGE;
		}
	}

	// SKIP: $SEAMLESS && $DETAILTEXTURE, $SEAMLESS && $MASKEDBLENDING.
	if ( f.m_bSeamless && f.m_bDetail )
	{
		f.m_bDetail = false;
		dropped |= LMG_DROP_DETAIL_SEAMLESS;
	}
	if ( f.m_bSeamless && f.m_bMaskedBlending )
	{
		f.m_bMaskedBlending = false;
		dropped |= LMG_DROP_MASKEDBLENDING;
	}

	// SKIP: ( $DETAIL_BLEND_MODE == 10 ) && ( $BUMPMAP == 0 ): mode 10 only
	// weights the bumped lightmaps, without $bumpmap the detail did nothing.
	// SKIP: ( $DETAIL_BLEND_MODE == 11 ) && ( $BUMPMAP != 0 ): draw it as 10,
	// the mode an ssbump $detail gets with $bumpmap.
	if ( f.m_bDetail )
	{
		if ( f.m_nDetailBlendMode == kDetailBlendModeSSBumpBump && !f.m_bBump )
		{
			f.m_bDetail = false;
			dropped |= LMG_DROP_DETAIL_SSBUMP_NOBUMP;
		}
		else if ( f.m_nDetailBlendMode == kDetailBlendModeSSBumpNoBump && f.m_bBump )
		{
			f.m_nDetailBlendMode = kDetailBlendModeSSBumpBump;
			dropped |= LMG_DROP_DETAIL_SSBUMP_ALBEDO_BUMP;
		}
	}

	// SKIP: $WARPLIGHTING && $DETAILTEXTURE, $BUMPMAP2 && $WARPLIGHTING.
	if ( f.m_bLightWarp && ( f.m_bDetail || f.m_bBump2 ) )
	{
		f.m_bLightWarp = false;
		dropped |= LMG_DROP_LIGHTWARP;
	}

	// SKIP: $ENVMAPMASK && $BUMPMAP ( $BUMPMAP2 needs $BUMPMAP ).
	if ( f.m_bEnvmapMask && f.m_bBump )
	{
		f.m_bEnvmapMask = false;
		dropped |= LMG_DROP_ENVMAPMASK;
	}

	// SKIP: $BASEALPHAENVMAPMASK && ( $BUMPMAP, $ENVMAPMASK or $SELFILLUM ).
	if ( f.m_bBaseAlphaEnvmapMask && ( f.m_bBump || f.m_bEnvmapMask || f.m_bSelfIllum ) )
	{
		f.m_bBaseAlphaEnvmapMask = false;
		dropped |= LMG_DROP_BASEALPHAENVMAPMASK;
	}

	// SKIP: $NORMALMAPALPHAENVMAPMASK && ( $BASEALPHAENVMAPMASK or $ENVMAPMASK ).
	if ( f.m_bNormalMapAlphaEnvmapMask && ( f.m_bBaseAlphaEnvmapMask || f.m_bEnvmapMask ) )
	{
		f.m_bNormalMapAlphaEnvmapMask = false;
		dropped |= LMG_DROP_NORMALMAPALPHAENVMAPMASK;
	}

	// SKIP: $BUMPMASK && ( $SEAMLESS || $DETAILTEXTURE || $SELFILLUM ||
	// $BASETEXTURENOENVMAP || $BASETEXTURE2 ).
	if ( f.m_bBumpMask && ( f.m_bSeamless || f.m_bDetail || f.m_bSelfIllum ||
		f.m_bBaseTextureNoEnvmap || f.m_bBaseTexture2 ) )
	{
		f.m_bBumpMask = false;
		dropped |= LMG_DROP_BUMPMASK;
	}

	// SKIP: ( $OUTLINE || $SOFTEDGES ) with $SEAMLESS, $BASETEXTURE2, $BUMPMAP
	// ( $BUMPMAP2 and $DETAILTEXTURE && $BUMPMAP need it ), $SELFILLUM,
	// $MASKEDBLENDING, $FANCY_BLENDING or $WARPLIGHTING.
	if ( ( f.m_bOutline || f.m_bSoftEdges ) && ( f.m_bSeamless || f.m_bBaseTexture2 ||
		f.m_bBump || f.m_bSelfIllum || f.m_bMaskedBlending || f.m_bBlendModulate || f.m_bLightWarp ) )
	{
		f.m_bOutline = false;
		f.m_bSoftEdges = false;
		dropped |= LMG_DROP_OUTLINE_SOFTEDGES;
	}

	// SKIP: !$DETAILTEXTURE && ( $DETAIL_BLEND_MODE != 0 ).
	if ( !f.m_bDetail )
	{
		f.m_nDetailBlendMode = 0;
	}

	return dropped;
}
// dimhotepus: end of ResolveLightmappedGenericFeatures.

//-----------------------------------------------------------------------------
// dimhotepus: Reads the material features from its params, before
// ResolveLightmappedGenericFeatures.
//-----------------------------------------------------------------------------
[[nodiscard]] static LightmappedGenericFeatures_t GetLightmappedGenericFeatures( IMaterialVar **params, const LightmappedGeneric_DX9_Vars_t &info )
{
	LightmappedGenericFeatures_t f{};

	const bool hasBaseTexture = params[info.m_nBaseTexture]->IsTexture();
	f.m_bBump = params[info.m_nBumpmap]->IsTexture() && !g_pHardwareConfig->PreferReducedFillrate();
	f.m_bSSBump = f.m_bBump && ( info.m_nSelfShadowedBumpFlag != -1 ) &&
		( params[info.m_nSelfShadowedBumpFlag]->GetIntValue() != 0 );
	f.m_bBaseTexture2 = hasBaseTexture && params[info.m_nBaseTexture2]->IsTexture();
	f.m_bBump2 = f.m_bBump && params[info.m_nBumpmap2]->IsTexture();
	f.m_bBumpMask = f.m_bBump2 && params[info.m_nBumpMask]->IsTexture();

	f.m_bDetail = params[info.m_nDetail]->IsTexture();
	f.m_nDetailBlendMode = 0;
	if ( f.m_bDetail )
	{
		f.m_nDetailBlendMode = GetIntParam( info.m_nDetailTextureCombineMode, params );
		const ITexture *pDetailTexture = params[info.m_nDetail]->GetTextureValue();
		if ( pDetailTexture->GetFlags() & TEXTUREFLAGS_SSBUMP )
		{
			// ssbump with a bump map, ssbump_nobump without.
			f.m_nDetailBlendMode = f.m_bBump ? 10 : 11;
		}
	}

	f.m_bEnvmap = params[info.m_nEnvmap]->IsTexture();
	f.m_bEnvmapMask = params[info.m_nEnvmapMask]->IsTexture();
	f.m_bBaseAlphaEnvmapMask = IS_FLAG_SET( MATERIAL_VAR_BASEALPHAENVMAPMASK );
	f.m_bNormalMapAlphaEnvmapMask = IS_FLAG_SET( MATERIAL_VAR_NORMALMAPALPHAENVMAPMASK );
	f.m_bSelfIllum = IS_FLAG_SET( MATERIAL_VAR_SELFILLUM );
	// dimhotepus: Any value but 0 is on, other values made a combo out of range.
	f.m_bBaseTextureNoEnvmap = ( info.m_nBaseTextureNoEnvmap != -1 ) &&
		( params[info.m_nBaseTextureNoEnvmap]->GetIntValue() != 0 );
	f.m_bBaseTexture2NoEnvmap = ( info.m_nBaseTexture2NoEnvmap != -1 ) &&
		( params[info.m_nBaseTexture2NoEnvmap]->GetIntValue() != 0 );
	f.m_bLightWarp = params[info.m_nLightWarpTexture]->IsTexture();
	f.m_bBlendModulate = ( info.m_nBlendModulateTexture != -1 ) &&
		params[info.m_nBlendModulateTexture]->IsTexture();
	f.m_bMaskedBlending = ( info.m_nMaskedBlending != -1 ) &&
		( params[info.m_nMaskedBlending]->GetIntValue() != 0 );
	f.m_bSeamless = ( info.m_nSeamlessMappingScale != -1 ) &&
		( params[info.m_nSeamlessMappingScale]->GetFloatValue() != 0.0f );
	f.m_bOutline = IsBoolSet( info.m_nOutline, params );
	f.m_bSoftEdges = IsBoolSet( info.m_nSoftEdges, params );

	return f;
}

//-----------------------------------------------------------------------------
// dimhotepus: Names the features DrawLightmappedGeneric_DX9 drops, once per
// material load.
//-----------------------------------------------------------------------------
static void WarnDroppedLightmappedGenericFeatures( const char *pMaterialName, unsigned dropped )
{
	constexpr const char *kDropMessages[] =
	{
		"$basetexturenoenvmap ignored, it needs $basetexture2 and $envmap",
		"$basetexture2noenvmap ignored, it needs $basetexture2 and $envmap",
		"$detail ignored, $detailblendmode 2..9 is not supported",
		"$detailblendmode outside 0..11, 0 used",
		"$detail ignored with $seamless_scale",
		"$maskedblending ignored with $seamless_scale",
		"$lightwarptexture ignored with $detail or $bumpmap2",
		"$envmapmask ignored with $bumpmap",
		"$basealphaenvmapmask ignored with $bumpmap, $envmapmask or $selfillum",
		"$normalmapalphaenvmapmask ignored with $basealphaenvmapmask or $envmapmask",
		"$bumpmask ignored with $seamless_scale, $detail, $selfillum, $basetexture2 or $basetexturenoenvmap",
		"$outline / $softedges ignored with $seamless_scale, $basetexture2, $bumpmap, "
			"$selfillum, $maskedblending, $blendmodulatetexture or $lightwarptexture",
		"$detail ignored, $detailblendmode 10 needs $bumpmap",
		"$detailblendmode 11 drawn as 10 with $bumpmap",
	};
	static_assert( std::size( kDropMessages ) == LMG_DROP_COUNT,
		"One message per LMG_DROP_* bit." );

	for ( unsigned i = 0; i < LMG_DROP_COUNT; ++i )
	{
		if ( dropped & ( 1u << i ) )
		{
			DevWarning( "Material %s: %s.\n", pMaterialName ? pMaterialName : "(unnamed)", kDropMessages[i] );
		}
	}
}

//-----------------------------------------------------------------------------
// dimhotepus: $envmapcontrast lerps the envmap color to its square, 0 keeps
// the color and 1 squares it. Values outside extrapolate, and negative
// specular darkens the base texture. NaN becomes 0, the default.
//-----------------------------------------------------------------------------
[[nodiscard]] static constexpr float ClampEnvmapContrast( float flContrast )
{
	return flContrast > 0.0f ? ( flContrast < 1.0f ? flContrast : 1.0f ) : 0.0f;
}
static_assert( ClampEnvmapContrast( -0.5f ) == 0.0f && ClampEnvmapContrast( 0.0f ) == 0.0f &&
	ClampEnvmapContrast( 0.25f ) == 0.25f && ClampEnvmapContrast( 1.0f ) == 1.0f &&
	ClampEnvmapContrast( 2.0f ) == 1.0f, "Envmap contrast is clamped to 0..1." );
static_assert( ClampEnvmapContrast( std::numeric_limits<float>::quiet_NaN() ) == 0.0f &&
	ClampEnvmapContrast( std::numeric_limits<float>::infinity() ) == 1.0f,
	"NaN envmap contrast is 0, infinity is 1." );

//-----------------------------------------------------------------------------
// dimhotepus: The texcoord transforms $bumpmap and $bumpmap2 are drawn with.
// $bumpmap followed $basetexturetransform, $bumpmap2 followed $bumptransform
// and $bumptransform2 did nothing. Now each one follows its own transform when
// that moves the texcoords, else the base texture texcoords as $basetexture and
// $basetexture2 do. Not IsDefined(): before the first draw the material system
// sets every matrix param the material leaves undefined to identity, and a
// proxy can move a transform the material never sets.
// With $detail in the base pass both bump maps are on the base texture
// texcoords ($detail has the slot), and the flashlight keeps them there also
// where it leaves $detail out. $bumpmask always used both transforms,
// identity when unset, and keeps that.
//-----------------------------------------------------------------------------
struct BumpTransformVars_t
{
	int m_nBumpTransformVar;
	int m_nBump2TransformVar;
};

[[nodiscard]] static int BumpOrBaseTextureTransformVar( IMaterialVar **params,
	int nBumpTransformVar, int nBaseTextureTransformVar )
{
	return params[nBumpTransformVar]->MatrixIsIdentity() ?
		nBaseTextureTransformVar : nBumpTransformVar;
}

// bDetail: the base pass draws $detail (after ResolveLightmappedGenericFeatures).
[[nodiscard]] static BumpTransformVars_t GetBumpTransformVars( IMaterialVar **params,
	const LightmappedGeneric_DX9_Vars_t &info, bool bBumpMask, bool bDetail )
{
	if ( !bBumpMask )
	{
		if ( !bDetail )
		{
			return {
				BumpOrBaseTextureTransformVar( params, info.m_nBumpTransform, info.m_nBaseTextureTransform ),
				BumpOrBaseTextureTransformVar( params, info.m_nBumpTransform2, info.m_nBaseTextureTransform ) };
		}

		return { info.m_nBaseTextureTransform, info.m_nBaseTextureTransform };
	}

	return { info.m_nBumpTransform, info.m_nBumpTransform2 };
}

void InitParamsLightmappedGeneric_DX9( CBaseVSShader *pShader, IMaterialVar** params, const char *pMaterialName, const LightmappedGeneric_DX9_Vars_t &info )
{
	if ( g_pHardwareConfig->SupportsBorderColor() )
	{
		params[FLASHLIGHTTEXTURE]->SetStringValue( "effects/flashlight_border" );
	}
	else
	{
		params[FLASHLIGHTTEXTURE]->SetStringValue( "effects/flashlight001" );
	}

	// Write over $basetexture with $albedo if we are going to be using diffuse normal mapping.
	if( g_pConfig->UseBumpmapping() && params[info.m_nBumpmap]->IsDefined() && params[info.m_nAlbedo]->IsDefined() &&
		params[info.m_nBaseTexture]->IsDefined() && 
		!( params[info.m_nNoDiffuseBumpLighting]->IsDefined() && params[info.m_nNoDiffuseBumpLighting]->GetIntValue() ) )
	{
		params[info.m_nBaseTexture]->SetStringValue( params[info.m_nAlbedo]->GetStringValue() );
	}

	if( pShader->IsUsingGraphics() && params[info.m_nEnvmap]->IsDefined() && !pShader->CanUseEditorMaterials() )
	{
		if( stricmp( params[info.m_nEnvmap]->GetStringValue(), "env_cubemap" ) == 0 )
		{
			Warning( "env_cubemap used on world geometry without rebuilding map. . ignoring: %s\n", pMaterialName );
			params[info.m_nEnvmap]->SetUndefined();
		}
	}
	
	if ( (mat_disable_lightwarp.GetBool() ) &&
		 (info.m_nLightWarpTexture != -1) )
	{
		params[info.m_nLightWarpTexture]->SetUndefined();
	}
	if ( (mat_disable_fancy_blending.GetBool() ) &&
		 (info.m_nBlendModulateTexture != -1) )
	{
		params[info.m_nBlendModulateTexture]->SetUndefined();
	}

	if( !params[info.m_nEnvmapTint]->IsDefined() )
		params[info.m_nEnvmapTint]->SetVecValue( 1.0f, 1.0f, 1.0f );

	if( !params[info.m_nNoDiffuseBumpLighting]->IsDefined() )
		params[info.m_nNoDiffuseBumpLighting]->SetIntValue( 0 );

	if( !params[info.m_nSelfIllumTint]->IsDefined() )
		params[info.m_nSelfIllumTint]->SetVecValue( 1.0f, 1.0f, 1.0f );

	if( !params[info.m_nDetailScale]->IsDefined() )
		params[info.m_nDetailScale]->SetFloatValue( 4.0f );

	if ( !params[info.m_nDetailTint]->IsDefined() )
		params[info.m_nDetailTint]->SetVecValue( 1.0f, 1.0f, 1.0f, 1.0f );

	InitFloatParam( info.m_nDetailTextureBlendFactor, params, 1.0 );
	InitIntParam( info.m_nDetailTextureCombineMode, params, 0 );

	if( !params[info.m_nFresnelReflection]->IsDefined() )
		params[info.m_nFresnelReflection]->SetFloatValue( 1.0f );

	if( !params[info.m_nEnvmapMaskFrame]->IsDefined() )
		params[info.m_nEnvmapMaskFrame]->SetIntValue( 0 );
	
	if( !params[info.m_nEnvmapFrame]->IsDefined() )
		params[info.m_nEnvmapFrame]->SetIntValue( 0 );

	if( !params[info.m_nBumpFrame]->IsDefined() )
		params[info.m_nBumpFrame]->SetIntValue( 0 );

	if( !params[info.m_nDetailFrame]->IsDefined() )
		params[info.m_nDetailFrame]->SetIntValue( 0 );

	if( !params[info.m_nEnvmapContrast]->IsDefined() )
		params[info.m_nEnvmapContrast]->SetFloatValue( 0.0f );
	
	if( !params[info.m_nEnvmapSaturation]->IsDefined() )
		params[info.m_nEnvmapSaturation]->SetFloatValue( 1.0f );
	
	InitFloatParam( info.m_nAlphaTestReference, params, 0.0f );

	// No texture means no self-illum or env mask in base alpha
	if ( !params[info.m_nBaseTexture]->IsDefined() )
	{
		CLEAR_FLAGS( MATERIAL_VAR_SELFILLUM );
		CLEAR_FLAGS( MATERIAL_VAR_BASEALPHAENVMAPMASK );
	}

	if( params[info.m_nBumpmap]->IsDefined() )
	{
		params[info.m_nEnvmapMask]->SetUndefined();
	}
	
	// If in decal mode, no debug override...
	if (IS_FLAG_SET(MATERIAL_VAR_DECAL))
	{
		SET_FLAGS( MATERIAL_VAR_NO_DEBUG_OVERRIDE );
	}

	SET_FLAGS2( MATERIAL_VAR2_LIGHTING_LIGHTMAP );
	if( g_pConfig->UseBumpmapping() && params[info.m_nBumpmap]->IsDefined() && (params[info.m_nNoDiffuseBumpLighting]->GetIntValue() == 0) )
	{
		SET_FLAGS2( MATERIAL_VAR2_LIGHTING_BUMPED_LIGHTMAP );
	}

	// If mat_specular 0, then get rid of envmap
	if( !g_pConfig->UseSpecular() && params[info.m_nEnvmap]->IsDefined() && params[info.m_nBaseTexture]->IsDefined() )
	{
		params[info.m_nEnvmap]->SetUndefined();
	}

	if( !params[info.m_nBaseTextureNoEnvmap]->IsDefined() )
	{
		params[info.m_nBaseTextureNoEnvmap]->SetIntValue( 0 );
	}
	if( !params[info.m_nBaseTexture2NoEnvmap]->IsDefined() )
	{
		params[info.m_nBaseTexture2NoEnvmap]->SetIntValue( 0 );
	}

	if( ( info.m_nSelfShadowedBumpFlag != -1 ) &&
		( !params[info.m_nSelfShadowedBumpFlag]->IsDefined() )
		)
	{
		params[info.m_nSelfShadowedBumpFlag]->SetIntValue( 0 );
	}
	// handle line art parms
	InitFloatParam( info.m_nEdgeSoftnessStart, params, 0.5 );
	InitFloatParam( info.m_nEdgeSoftnessEnd, params, 0.5 );
	InitFloatParam( info.m_nOutlineAlpha, params, 1.0 );
}

void InitLightmappedGeneric_DX9( CBaseVSShader *pShader, IMaterialVar** params, const LightmappedGeneric_DX9_Vars_t &info, const char *pMaterialName )
{
	if ( g_pConfig->UseBumpmapping() && params[info.m_nBumpmap]->IsDefined() )
	{
		pShader->LoadBumpMap( info.m_nBumpmap );
	}

	if ( g_pConfig->UseBumpmapping() && params[info.m_nBumpmap2]->IsDefined() )
	{
		pShader->LoadBumpMap( info.m_nBumpmap2 );
	}

	if ( g_pConfig->UseBumpmapping() && params[info.m_nBumpMask]->IsDefined() )
	{
		pShader->LoadBumpMap( info.m_nBumpMask );
	}

	if (params[info.m_nBaseTexture]->IsDefined())
	{
		pShader->LoadTexture( info.m_nBaseTexture, TEXTUREFLAGS_SRGB );

		if (!params[info.m_nBaseTexture]->GetTextureValue()->IsTranslucent())
		{
			CLEAR_FLAGS( MATERIAL_VAR_SELFILLUM );
			CLEAR_FLAGS( MATERIAL_VAR_BASEALPHAENVMAPMASK );
		}
	}

	if (params[info.m_nBaseTexture2]->IsDefined() )
	{
		pShader->LoadTexture( info.m_nBaseTexture2, TEXTUREFLAGS_SRGB );
	}

	if (params[info.m_nLightWarpTexture]->IsDefined() )
	{
		pShader->LoadTexture( info.m_nLightWarpTexture );
	}

	if ((info.m_nBlendModulateTexture != -1) &&
		(params[info.m_nBlendModulateTexture]->IsDefined()) )
	{
		pShader->LoadTexture( info.m_nBlendModulateTexture );
	}

	if (params[info.m_nDetail]->IsDefined())
	{
		int nDetailBlendMode = ( info.m_nDetailTextureCombineMode == -1 ) ? 0 : params[info.m_nDetailTextureCombineMode]->GetIntValue();
		nDetailBlendMode = nDetailBlendMode > 1 ? 1 : nDetailBlendMode;
		
		pShader->LoadTexture( info.m_nDetail, nDetailBlendMode != 0 ? TEXTUREFLAGS_SRGB : 0 );
	}

	pShader->LoadTexture( info.m_nFlashlightTexture, TEXTUREFLAGS_SRGB );
	
	// Don't alpha test if the alpha channel is used for other purposes
	if (IS_FLAG_SET(MATERIAL_VAR_SELFILLUM) || IS_FLAG_SET(MATERIAL_VAR_BASEALPHAENVMAPMASK) )
	{
		CLEAR_FLAGS( MATERIAL_VAR_ALPHATEST );
	}
		
	if (params[info.m_nEnvmap]->IsDefined())
	{
		if ( !IS_FLAG_SET(MATERIAL_VAR_ENVMAPSPHERE) )
		{
			pShader->LoadCubeMap( info.m_nEnvmap, g_pHardwareConfig->GetHDRType() == HDR_TYPE_NONE ? TEXTUREFLAGS_SRGB : 0 );
		}
		else
		{
			pShader->LoadTexture( info.m_nEnvmap );
		}

		if ( !g_pHardwareConfig->SupportsCubeMaps() )
		{
			SET_FLAGS( MATERIAL_VAR_ENVMAPSPHERE );
		}

		if ( params[info.m_nEnvmapMask]->IsDefined() )
		{
			pShader->LoadTexture( info.m_nEnvmapMask );
		}
	}
	else
	{
		params[info.m_nEnvmapMask]->SetUndefined();
	}

	// We always need this because of the flashlight.
	SET_FLAGS2( MATERIAL_VAR2_NEEDS_TANGENT_SPACES );

	// dimhotepus: Textures are loaded now, name what drawing will drop.
	LightmappedGenericFeatures_t features = GetLightmappedGenericFeatures( params, info );
	const unsigned dropped = ResolveLightmappedGenericFeatures( features );
	if ( dropped != 0 )
	{
		WarnDroppedLightmappedGenericFeatures( pMaterialName, dropped );
	}
}

void DrawLightmappedGeneric_DX9_Internal(CBaseVSShader *pShader, IMaterialVar** params, bool hasFlashlight, 
								 IShaderDynamicAPI *pShaderAPI, IShaderShadow* pShaderShadow, 
								 const LightmappedGeneric_DX9_Vars_t &info,
								 CBasePerMaterialContextData **pContextDataPtr
								 )
{
	CLightmappedGeneric_DX9_Context *pContextData = reinterpret_cast< CLightmappedGeneric_DX9_Context *> ( *pContextDataPtr );
	// dimhotepus: Read once per draw: the semi-static commands are built with it
	// and rebuilt when it changes, also with no material var change.
	const bool bAlphaOnce = mat_brush_alpha_once.GetBool();
	if ( pContextData && ( pContextData->m_bAlphaOnce != bAlphaOnce ) )
	{
		pContextData->m_bMaterialVarsChanged = true;
	}
	if ( pShaderShadow || ( ! pContextData ) || pContextData->m_bMaterialVarsChanged  || hasFlashlight )
	{
		bool hasBaseTexture = params[info.m_nBaseTexture]->IsTexture();
		int nAlphaChannelTextureVar = hasBaseTexture ? (int)info.m_nBaseTexture : (int)info.m_nEnvmapMask;
		BlendType_t nBlendType = pShader->EvaluateBlendRequirements( nAlphaChannelTextureVar, hasBaseTexture );
		bool bIsAlphaTested = IS_FLAG_SET( MATERIAL_VAR_ALPHATEST ) != 0;
		bool bFullyOpaqueWithoutAlphaTest = (nBlendType != BT_BLENDADD) && (nBlendType != BT_BLEND) && (!hasFlashlight || IsX360()); //dest alpha is free for special use
		bool bFullyOpaque = bFullyOpaqueWithoutAlphaTest && !bIsAlphaTested;
		bool bNeedRegenStaticCmds = (! pContextData ) || pShaderShadow;

		if ( ! pContextData )								// make sure allocated
		{
			pContextData = new CLightmappedGeneric_DX9_Context;
			*pContextDataPtr = pContextData;
		}

		// dimhotepus: The flashlight draws what the material sets, the rest after
		// ResolveLightmappedGenericFeatures below.
		LightmappedGenericFeatures_t features = GetLightmappedGenericFeatures( params, info );
		const bool hasBump = features.m_bBump;
		const bool hasSSBump = features.m_bSSBump;
		const bool hasBaseTexture2 = features.m_bBaseTexture2;
		const bool hasBump2 = features.m_bBump2;
		const bool hasSelfIllum = features.m_bSelfIllum;
		const bool bHasBlendModulateTexture = features.m_bBlendModulate;

		if ( hasFlashlight && !IsX360() )				
		{
			// dimhotepus: The bump maps go where the base pass puts them, and it
			// has $bumpmask and $detail only after ResolveLightmappedGenericFeatures.
			LightmappedGenericFeatures_t resolvedFeatures = features;
			(void)ResolveLightmappedGenericFeatures( resolvedFeatures );
			const BumpTransformVars_t bumpTransforms = GetBumpTransformVars( params, info,
				resolvedFeatures.m_bBumpMask, resolvedFeatures.m_bDetail );
			// dimhotepus: $detail too: the flashlight drew it when set, also where the
			// base pass drops it (modes 2..9, $seamless_scale), and its pixel shader
			// drew all modes above 1 additive. It has only mod2x and additive, so it
			// leaves out the ssbump modes 10 and 11 instead of adding their colours.
			const bool bFlashlightDetail = resolvedFeatures.m_bDetail &&
				( resolvedFeatures.m_nDetailBlendMode == kDetailBlendModeMod2x ||
				  resolvedFeatures.m_nDetailBlendMode == kDetailBlendModeAdditive );

			// dimhotepus: $nodiffusebumplighting keeps the bump map for the envmap
			// only, the base pass lights flat (non-bumped lightmap). The flashlight is
			// diffuse light too: it lit the bumps on surfaces that look flat otherwise.
			const bool bFlashlightBump = hasBump &&
				( params[info.m_nNoDiffuseBumpLighting]->GetIntValue() == 0 );

			// !!speed!! do this in the caller so we don't build struct every time
			CBaseVSShader::DrawFlashlight_dx90_Vars_t vars;
			vars.m_bBump = bFlashlightBump;
			vars.m_nBumpmapVar = info.m_nBumpmap;
			vars.m_nBumpmapFrame = info.m_nBumpFrame;
			vars.m_nBumpTransform = bumpTransforms.m_nBumpTransformVar;
			vars.m_nFlashlightTextureVar = info.m_nFlashlightTexture;
			vars.m_nFlashlightTextureFrameVar = info.m_nFlashlightTextureFrame;
			vars.m_bLightmappedGeneric = true;
			vars.m_bWorldVertexTransition = hasBaseTexture2;
			vars.m_nBaseTexture2Var = info.m_nBaseTexture2;
			vars.m_nBaseTexture2FrameVar = info.m_nBaseTexture2Frame;
			vars.m_nBumpmap2Var = info.m_nBumpmap2;
			vars.m_nBumpmap2Frame = info.m_nBumpFrame2;
			vars.m_nBump2Transform = bumpTransforms.m_nBump2TransformVar;
			vars.m_nAlphaTestReference = info.m_nAlphaTestReference;
			vars.m_bSSBump = hasSSBump;
			vars.m_nDetailVar = bFlashlightDetail ? info.m_nDetail : -1;
			vars.m_nDetailFrame = info.m_nDetailFrame;
			vars.m_nDetailScale = info.m_nDetailScale;
			vars.m_nDetailTextureCombineMode = info.m_nDetailTextureCombineMode;
			vars.m_nDetailBlendMode = bFlashlightDetail ? resolvedFeatures.m_nDetailBlendMode : -1;
			vars.m_nDetailTextureBlendFactor = info.m_nDetailTextureBlendFactor;
			vars.m_nDetailTint = info.m_nDetailTint;

			if ( ( info.m_nSeamlessMappingScale != -1 ) )
				vars.m_fSeamlessScale = params[info.m_nSeamlessMappingScale]->GetFloatValue();
			else
				vars.m_fSeamlessScale = 0.0;
			pShader->DrawFlashlight_dx90( params, pShaderAPI, pShaderShadow, vars );
			return;
		}

		pContextData->m_bFullyOpaque = bFullyOpaque;
		pContextData->m_bFullyOpaqueWithoutAlphaTest = bFullyOpaqueWithoutAlphaTest;

		// dimhotepus: Drop features the shader combos cannot do together, the
		// draw asked for a combo missing from the .vcs. InitLightmappedGeneric_DX9
		// names them.
		(void)ResolveLightmappedGenericFeatures( features );
		const bool hasLightWarpTexture = features.m_bLightWarp;
		const bool hasDetailTexture = features.m_bDetail;
		const bool hasBumpMask = features.m_bBumpMask;
		const bool hasNormalMapAlphaEnvmapMask = features.m_bNormalMapAlphaEnvmapMask;

		const bool bHasOutline = features.m_bOutline;
		const bool bHasSoftEdges = features.m_bSoftEdges;
		// dimhotepus: The pixel shader has $softedges, as $outline, only on its
		// fast path.
		pContextData->m_bPixelShaderForceFastPathBecauseOutline = bHasOutline || bHasSoftEdges;
		const bool hasEnvmapMask = features.m_bEnvmapMask;
		
		
		float fDetailBlendFactor = GetFloatParam( info.m_nDetailTextureBlendFactor, params, 1.0 );

		if ( pShaderShadow || bNeedRegenStaticCmds )
		{
			bool hasVertexColor = IS_FLAG_SET( MATERIAL_VAR_VERTEXCOLOR );
			bool hasDiffuseBumpmap = hasBump && (params[info.m_nNoDiffuseBumpLighting]->GetIntValue() == 0);

			const bool hasEnvmap = features.m_bEnvmap;

			const bool bSeamlessMapping = features.m_bSeamless;
			
			if ( bNeedRegenStaticCmds )
			{
				pContextData->ResetStaticCmds();
				CCommandBufferBuilder< CFixedCommandStorageBuffer< 5000 > > staticCmdsBuf;


				if( !hasBaseTexture )
				{
					if( hasEnvmap )
					{
						// if we only have an envmap (no basetexture), then we want the albedo to be black.
						staticCmdsBuf.BindStandardTexture( SHADER_SAMPLER0, TEXTURE_BLACK );
					}
					else
					{
						staticCmdsBuf.BindStandardTexture( SHADER_SAMPLER0, TEXTURE_WHITE );
					}
				}
				staticCmdsBuf.BindStandardTexture( SHADER_SAMPLER1, TEXTURE_LIGHTMAP );

				if ( bSeamlessMapping )
				{
					staticCmdsBuf.SetVertexShaderConstant4(
						VERTEX_SHADER_SHADER_SPECIFIC_CONST_0,
						params[info.m_nSeamlessMappingScale]->GetFloatValue(),0,0,0 );
				}
				staticCmdsBuf.StoreEyePosInPixelShaderConstant( 10 );
				staticCmdsBuf.SetPixelShaderFogParams( 11 );
				staticCmdsBuf.End();
				// now, copy buf
				pContextData->m_pStaticCmds = new uint8[staticCmdsBuf.Size()];
				memcpy( pContextData->m_pStaticCmds, staticCmdsBuf.Base(), staticCmdsBuf.Size() );
			}
			if ( pShaderShadow )
			{

				// Alpha test: FIXME: shouldn't this be handled in Shader_t::SetInitialShadowState
				pShaderShadow->EnableAlphaTest( bIsAlphaTested );
				if ( info.m_nAlphaTestReference != -1 && params[info.m_nAlphaTestReference]->GetFloatValue() > 0.0f )
				{
					pShaderShadow->AlphaFunc( SHADER_ALPHAFUNC_GEQUAL, params[info.m_nAlphaTestReference]->GetFloatValue() );
				}

				// dimhotepus: $allowalphatocoverage turns the alpha-tested edges into MSAA sample
				// coverage. Unblended base pass only: DX9 (vendor A2C) keeps it only with alpha
				// test and no blending, so DX11 matches. The flashlight (DrawFlashlight_dx90)
				// needs none: its depth EQUAL test touches only the covered samples.
				if ( bIsAlphaTested && ( nBlendType == BT_NONE ) && IS_FLAG_SET( MATERIAL_VAR_ALLOWALPHATOCOVERAGE ) )
				{
					pShaderShadow->EnableAlphaToCoverage( true );
				}

				pShader->SetDefaultBlendingShadowState( nAlphaChannelTextureVar, hasBaseTexture );

				unsigned int flags = VERTEX_POSITION;

				// base texture
				pShaderShadow->EnableTexture( SHADER_SAMPLER0, true );
				pShaderShadow->EnableSRGBRead( SHADER_SAMPLER0, true );

				if ( hasLightWarpTexture )
				{
					pShaderShadow->EnableTexture( SHADER_SAMPLER6, true );
					pShaderShadow->EnableSRGBRead( SHADER_SAMPLER6, false );
				}
				if ( bHasBlendModulateTexture )
				{
					pShaderShadow->EnableTexture( SHADER_SAMPLER3, true );
					pShaderShadow->EnableSRGBRead( SHADER_SAMPLER3, false );
				}

				if ( hasBaseTexture2 )
				{
					pShaderShadow->EnableTexture( SHADER_SAMPLER7, true );
					pShaderShadow->EnableSRGBRead( SHADER_SAMPLER7, true );
				}
//		if( hasLightmap )
				pShaderShadow->EnableTexture( SHADER_SAMPLER1, true );
				if( g_pHardwareConfig->GetHDRType() == HDR_TYPE_NONE )
				{
					pShaderShadow->EnableSRGBRead( SHADER_SAMPLER1, true );
				}
				else
				{
					pShaderShadow->EnableSRGBRead( SHADER_SAMPLER1, false );
				}

				if( hasEnvmap || ( IsX360() && hasFlashlight ) )
				{
					if( hasEnvmap )
					{
						pShaderShadow->EnableTexture( SHADER_SAMPLER2, true );
						if( g_pHardwareConfig->GetHDRType() == HDR_TYPE_NONE )
						{
							pShaderShadow->EnableSRGBRead( SHADER_SAMPLER2, true );
						}
					}
					flags |= VERTEX_TANGENT_S | VERTEX_TANGENT_T | VERTEX_NORMAL;
				}

				const int nDetailBlendMode = features.m_nDetailBlendMode;

				if( hasDetailTexture )
				{
					pShaderShadow->EnableTexture( SHADER_SAMPLER12, true );
					bool bSRGBState = ( nDetailBlendMode == 1 );
					pShaderShadow->EnableSRGBRead( SHADER_SAMPLER12, bSRGBState );
				}

				if( hasBump || hasNormalMapAlphaEnvmapMask )
				{
					pShaderShadow->EnableTexture( SHADER_SAMPLER4, true );
				}
				if( hasBump2 )
				{
					pShaderShadow->EnableTexture( SHADER_SAMPLER5, true );
				}
				if( hasBumpMask )
				{
					pShaderShadow->EnableTexture( SHADER_SAMPLER8, true );
				}
				if( hasEnvmapMask )
				{
					pShaderShadow->EnableTexture( SHADER_SAMPLER5, true );
				}

				if( hasFlashlight && IsX360() )
				{
					pShaderShadow->EnableTexture( SHADER_SAMPLER13, true );
					pShaderShadow->EnableTexture( SHADER_SAMPLER14, true );
					pShaderShadow->SetShadowDepthFiltering( SHADER_SAMPLER14 );
					pShaderShadow->EnableTexture( SHADER_SAMPLER15, true );
				}

				if( hasVertexColor || hasBaseTexture2 || hasBump2 )
				{
					flags |= VERTEX_COLOR;
				}

				// texcoord0 : base texcoord
				// texcoord1 : lightmap texcoord
				// texcoord2 : lightmap texcoord offset
				int numTexCoords = 2;
				if( hasBump )
				{
					numTexCoords = 3;
				}
		
				pShaderShadow->VertexShaderVertexFormat( flags, numTexCoords, 0, 0 );

				// Pre-cache pixel shaders
				const bool hasBaseAlphaEnvmapMask = features.m_bBaseAlphaEnvmapMask;

				int bumpmap_variant=(hasSSBump) ? 2 : hasBump;
				const bool bMaskedBlending = features.m_bMaskedBlending;

#ifdef STDSHADER_DX11
				DECLARE_STATIC_VERTEX_SHADER( lightmappedgeneric_vs50 );
#else
				DECLARE_STATIC_VERTEX_SHADER( lightmappedgeneric_vs20 );
#endif
				// dimhotepus: ENVMAP_MASK also writes the $bumpmap2 texcoords, they share
				// a slot as $envmapmask is dropped with $bumpmap. The pixel shader has
				// them, BUMPMAP_OWN_TEXCOORDS, unless $bumpmask writes its own there or
				// $detail or $seamless_scale keep both bump maps on the base texcoords.
				const bool bBump2TexCoords = hasBump2 && !hasBumpMask && !hasDetailTexture && !bSeamlessMapping;
				SET_STATIC_VERTEX_SHADER_COMBO( ENVMAP_MASK,  hasEnvmapMask || bBump2TexCoords );
				SET_STATIC_VERTEX_SHADER_COMBO( TANGENTSPACE,  params[info.m_nEnvmap]->IsTexture() );
				SET_STATIC_VERTEX_SHADER_COMBO( BUMPMAP,  hasBump );
				SET_STATIC_VERTEX_SHADER_COMBO( DIFFUSEBUMPMAP, hasDiffuseBumpmap );
				SET_STATIC_VERTEX_SHADER_COMBO( VERTEXCOLOR, IS_FLAG_SET( MATERIAL_VAR_VERTEXCOLOR ) );
				SET_STATIC_VERTEX_SHADER_COMBO( VERTEXALPHATEXBLENDFACTOR, hasBaseTexture2 || hasBump2 );
				SET_STATIC_VERTEX_SHADER_COMBO( BUMPMASK, hasBumpMask );

				bool bReliefMapping = false; //( bumpmap_variant == 2 ) && ( ! bSeamlessMapping );
				SET_STATIC_VERTEX_SHADER_COMBO( RELIEF_MAPPING, false );//bReliefMapping );
				SET_STATIC_VERTEX_SHADER_COMBO( SEAMLESS, bSeamlessMapping );
#ifdef _X360
				SET_STATIC_VERTEX_SHADER_COMBO( FLASHLIGHT, hasFlashlight);
#endif
#ifdef STDSHADER_DX11
				SET_STATIC_VERTEX_SHADER( lightmappedgeneric_vs50 );
#else
				SET_STATIC_VERTEX_SHADER( lightmappedgeneric_vs20 );
#endif

				if ( g_pHardwareConfig->SupportsPixelShaders_2_b() )
				{
#ifdef STDSHADER_DX11
					DECLARE_STATIC_PIXEL_SHADER( lightmappedgeneric_ps50 );
#else
					DECLARE_STATIC_PIXEL_SHADER( lightmappedgeneric_ps20b );
#endif
					SET_STATIC_PIXEL_SHADER_COMBO( BASETEXTURE2, hasBaseTexture2 );
					SET_STATIC_PIXEL_SHADER_COMBO( DETAILTEXTURE, hasDetailTexture );
					SET_STATIC_PIXEL_SHADER_COMBO( BUMPMAP,  bumpmap_variant );
					SET_STATIC_PIXEL_SHADER_COMBO( BUMPMAP2, hasBump2 );
					SET_STATIC_PIXEL_SHADER_COMBO( BUMPMASK, hasBumpMask );
					SET_STATIC_PIXEL_SHADER_COMBO( DIFFUSEBUMPMAP,  hasDiffuseBumpmap );
					SET_STATIC_PIXEL_SHADER_COMBO( CUBEMAP,  hasEnvmap );
					SET_STATIC_PIXEL_SHADER_COMBO( ENVMAPMASK,  hasEnvmapMask );
					SET_STATIC_PIXEL_SHADER_COMBO( BASEALPHAENVMAPMASK,  hasBaseAlphaEnvmapMask );
					SET_STATIC_PIXEL_SHADER_COMBO( SELFILLUM,  hasSelfIllum );
					SET_STATIC_PIXEL_SHADER_COMBO( NORMALMAPALPHAENVMAPMASK,  hasNormalMapAlphaEnvmapMask );
					SET_STATIC_PIXEL_SHADER_COMBO( BASETEXTURENOENVMAP,  features.m_bBaseTextureNoEnvmap );
					SET_STATIC_PIXEL_SHADER_COMBO( BASETEXTURE2NOENVMAP, features.m_bBaseTexture2NoEnvmap );
					SET_STATIC_PIXEL_SHADER_COMBO( WARPLIGHTING, hasLightWarpTexture );
					SET_STATIC_PIXEL_SHADER_COMBO( FANCY_BLENDING, bHasBlendModulateTexture );
					SET_STATIC_PIXEL_SHADER_COMBO( MASKEDBLENDING, bMaskedBlending);
					SET_STATIC_PIXEL_SHADER_COMBO( RELIEF_MAPPING, bReliefMapping );
					SET_STATIC_PIXEL_SHADER_COMBO( SEAMLESS, bSeamlessMapping );
					SET_STATIC_PIXEL_SHADER_COMBO( OUTLINE, bHasOutline );
					SET_STATIC_PIXEL_SHADER_COMBO( SOFTEDGES, bHasSoftEdges );
					SET_STATIC_PIXEL_SHADER_COMBO( DETAIL_BLEND_MODE, nDetailBlendMode );
					SET_STATIC_PIXEL_SHADER_COMBO( NORMAL_DECODE_MODE, (int)  NORMAL_DECODE_NONE );
					SET_STATIC_PIXEL_SHADER_COMBO( NORMALMASK_DECODE_MODE, (int) NORMAL_DECODE_NONE );
#ifdef _X360
					SET_STATIC_PIXEL_SHADER_COMBO( FLASHLIGHT, hasFlashlight);
#endif
#ifdef STDSHADER_DX11
					SET_STATIC_PIXEL_SHADER( lightmappedgeneric_ps50 );
#else
					SET_STATIC_PIXEL_SHADER( lightmappedgeneric_ps20b );
#endif
				}
				else
				{
					DECLARE_STATIC_PIXEL_SHADER( lightmappedgeneric_ps20 );
					SET_STATIC_PIXEL_SHADER_COMBO( BASETEXTURE2, hasBaseTexture2 );
					SET_STATIC_PIXEL_SHADER_COMBO( DETAILTEXTURE, hasDetailTexture );
					SET_STATIC_PIXEL_SHADER_COMBO( BUMPMAP,  bumpmap_variant );
					SET_STATIC_PIXEL_SHADER_COMBO( BUMPMAP2, hasBump2 );
					SET_STATIC_PIXEL_SHADER_COMBO( BUMPMASK, hasBumpMask );
					SET_STATIC_PIXEL_SHADER_COMBO( DIFFUSEBUMPMAP,  hasDiffuseBumpmap );
					SET_STATIC_PIXEL_SHADER_COMBO( CUBEMAP,  hasEnvmap );
					SET_STATIC_PIXEL_SHADER_COMBO( ENVMAPMASK,  hasEnvmapMask );
					SET_STATIC_PIXEL_SHADER_COMBO( BASEALPHAENVMAPMASK,  hasBaseAlphaEnvmapMask );
					SET_STATIC_PIXEL_SHADER_COMBO( SELFILLUM,  hasSelfIllum );
					SET_STATIC_PIXEL_SHADER_COMBO( NORMALMAPALPHAENVMAPMASK,  hasNormalMapAlphaEnvmapMask );
					SET_STATIC_PIXEL_SHADER_COMBO( BASETEXTURENOENVMAP,  features.m_bBaseTextureNoEnvmap );
					SET_STATIC_PIXEL_SHADER_COMBO( BASETEXTURE2NOENVMAP, features.m_bBaseTexture2NoEnvmap );
					SET_STATIC_PIXEL_SHADER_COMBO( WARPLIGHTING, hasLightWarpTexture );
					SET_STATIC_PIXEL_SHADER_COMBO( FANCY_BLENDING, bHasBlendModulateTexture );
					SET_STATIC_PIXEL_SHADER_COMBO( MASKEDBLENDING, bMaskedBlending);
					SET_STATIC_PIXEL_SHADER_COMBO( SEAMLESS, bSeamlessMapping );
					SET_STATIC_PIXEL_SHADER_COMBO( OUTLINE, bHasOutline );
					SET_STATIC_PIXEL_SHADER_COMBO( SOFTEDGES, bHasSoftEdges );
					SET_STATIC_PIXEL_SHADER_COMBO( DETAIL_BLEND_MODE, nDetailBlendMode );
					SET_STATIC_PIXEL_SHADER_COMBO( NORMAL_DECODE_MODE, 0 );					// No normal compression with ps_2_0	(yikes!)
					SET_STATIC_PIXEL_SHADER_COMBO( NORMALMASK_DECODE_MODE, 0 );				// No normal compression with ps_2_0
					SET_STATIC_PIXEL_SHADER( lightmappedgeneric_ps20 );
				}
				// HACK HACK HACK - enable alpha writes all the time so that we have them for
				// underwater stuff and writing depth to dest alpha
				// But only do it if we're not using the alpha already for translucency
				pShaderShadow->EnableAlphaWrites( bFullyOpaque );

				pShaderShadow->EnableSRGBWrite( true );

				pShader->DefaultFog();


			} // end shadow state
		} // end shadow || regen display list
		if ( pShaderAPI && pContextData->m_bMaterialVarsChanged )
		{
			// need to regenerate the semistatic cmds
			pContextData->m_SemiStaticCmdsOut.Reset();
			pContextData->m_bMaterialVarsChanged = false;

			// dimhotepus: $blendmasktransform applies whenever it is set and there
			// is a $blendmodulatetexture to use it. Tested $bumptransform instead and
			// needed $maskedblending.
			const bool bHasBlendMaskTransform =
				bHasBlendModulateTexture &&
				( info.m_nBlendMaskTransform != -1 ) &&
				!params[info.m_nBlendMaskTransform]->MatrixIsIdentity();
			
			// If we don't have a texture transform, we don't have
			// to set vertex shader constants or run vertex shader instructions
			// for the texture transform.
			bool bHasTextureTransform = 
				!( params[info.m_nBaseTextureTransform]->MatrixIsIdentity() &&
				   params[info.m_nBumpTransform]->MatrixIsIdentity() &&
				   params[info.m_nBumpTransform2]->MatrixIsIdentity() &&
				   params[info.m_nEnvmapMaskTransform]->MatrixIsIdentity() );
			
			bHasTextureTransform |= bHasBlendMaskTransform;
			
			pContextData->m_bVertexShaderFastPath = !bHasTextureTransform;

			if( hasDetailTexture )
			{
				pContextData->m_bVertexShaderFastPath = false;
			}
			// dimhotepus: The vertex shader slow path (FASTPATH 0) always reads
			// cBlendMaskTexCoordTransform from c14..c15. It was set only together with
			// a blend mask transform, so other slow path draws read what eyes, sprite
			// cards or morphing left there. Set it on every draw.
			if ( !bHasBlendMaskTransform )
			{
				pContextData->m_SemiStaticCmdsOut.SetVertexShaderConstant(
					VERTEX_SHADER_SHADER_SPECIFIC_CONST_10, kIdentityTexCoordTransform, 2 );
			}
			else
			{
				pContextData->m_SemiStaticCmdsOut.SetVertexShaderTextureTransform( 
					VERTEX_SHADER_SHADER_SPECIFIC_CONST_10, info.m_nBlendMaskTransform );
			}

			if ( ! pContextData->m_bVertexShaderFastPath )
			{
				bool bSeamlessMapping = ( ( info.m_nSeamlessMappingScale != -1 ) && 
										  ( params[info.m_nSeamlessMappingScale]->GetFloatValue() != 0.0 ) );
				// dimhotepus: Same value as hasEnvmapMask above, which this shadowed (C4456).
				if (!bSeamlessMapping )
					pContextData->m_SemiStaticCmdsOut.SetVertexShaderTextureTransform( VERTEX_SHADER_SHADER_SPECIFIC_CONST_0, info.m_nBaseTextureTransform );
				const BumpTransformVars_t bumpTransforms =
					GetBumpTransformVars( params, info, hasBumpMask, hasDetailTexture );
				// If we have a detail texture, then the bump texcoords are the same as the base texcoords.
				if( hasBump && !hasDetailTexture )
				{
					pContextData->m_SemiStaticCmdsOut.SetVertexShaderTextureTransform( VERTEX_SHADER_SHADER_SPECIFIC_CONST_2, bumpTransforms.m_nBumpTransformVar );
				}
				if( hasEnvmapMask )
				{
					pContextData->m_SemiStaticCmdsOut.SetVertexShaderTextureTransform( VERTEX_SHADER_SHADER_SPECIFIC_CONST_4, info.m_nEnvmapMaskTransform );
				}
				else if ( hasBump2 )
				{
					pContextData->m_SemiStaticCmdsOut.SetVertexShaderTextureTransform( VERTEX_SHADER_SHADER_SPECIFIC_CONST_4, bumpTransforms.m_nBump2TransformVar );
				}
			}
			pContextData->m_SemiStaticCmdsOut.SetEnvMapTintPixelShaderDynamicState( 0, info.m_nEnvmapTint );

			// handle mat_fullbright 2
			const bool bLightingOnly = mat_fullbright.GetInt() == 2 && !IS_FLAG_SET( MATERIAL_VAR_NO_DEBUG_OVERRIDE );
			// dimhotepus: mat_fullbright 2 swaps $detail for a texture that leaves the
			// albedo as is, except the ssbump of mode 10, which shapes the lighting.
			const bool bNeutralDetail = bLightingOnly && hasDetailTexture &&
				features.m_nDetailBlendMode != kDetailBlendModeSSBumpBump;

			// set up shader modulation color
			float color[4] = { 1.0, 1.0, 1.0, 1.0 };
			// dimhotepus: mat_fullbright 2 draws grey without $color and $alpha. It set
			// the vertex shader modulation to 0, which this shader reads only as
			// alpha, so alpha tested and translucent brushes disappeared.
			if ( !bLightingOnly )
			{
				pShader->ComputeModulationColor( color );
			}
			float flLScale = pShaderAPI->GetLightMapScaleFactor();
			color[0] *= flLScale;
			color[1] *= flLScale;
			color[2] *= flLScale;

			// dimhotepus: The vertex shader reads only the alpha of it, $alpha, and
			// multiplies it into the vertex colour alpha, the pixel shader multiplies
			// $alpha in again from c12.w. 1 here leaves $alpha to the pixel shader. The
			// $vertexcolor fast path never read it and applied $alpha once already.
			const float vertexShaderModulation[4] =
				{ color[0], color[1], color[2], bAlphaOnce ? 1.0f : color[3] };
			pContextData->m_SemiStaticCmdsOut.SetVertexShaderConstant( VERTEX_SHADER_MODULATION_COLOR, vertexShaderModulation );
			pContextData->m_bAlphaOnce = bAlphaOnce;

			color[3] *= ( !bLightingOnly && IS_PARAM_DEFINED( info.m_nAlpha2 ) && params[ info.m_nAlpha2 ]->GetFloatValue() > 0.0f ) ? params[ info.m_nAlpha2 ]->GetFloatValue() : 1.0f;
			pContextData->m_SemiStaticCmdsOut.SetPixelShaderConstant( 12, color );
			
			if ( hasDetailTexture )
			{
				float detailTintAndBlend[4] = {1, 1, 1, 1};
				
				if ( !bNeutralDetail && info.m_nDetailTint != -1 )
				{
					params[info.m_nDetailTint]->GetVecValue( detailTintAndBlend, 3 );
				}
				
				detailTintAndBlend[3] = fDetailBlendFactor;
				pContextData->m_SemiStaticCmdsOut.SetPixelShaderConstant( 8, detailTintAndBlend );
			}
			
			float envmapTintVal[4];
			float selfIllumTintVal[4];
			params[info.m_nEnvmapTint]->GetVecValue( envmapTintVal, 3 );
			params[info.m_nSelfIllumTint]->GetVecValue( selfIllumTintVal, 3 );
			const float *pEnvmapContrast = params[info.m_nEnvmapContrast]->GetVecValue();
			const float *pEnvmapSaturation = params[info.m_nEnvmapSaturation]->GetVecValue();
			float fresnelReflection = params[info.m_nFresnelReflection]->GetFloatValue();
			bool hasEnvmap = params[info.m_nEnvmap]->IsTexture();

			pContextData->m_bPixelShaderFastPath = true;
			// dimhotepus: The fast path has envmap contrast 0 or 1 in every channel and
			// saturation 1. The slow path was taken only when contrast was neither and
			// saturation was not 1 too, so either one alone was ignored. All rgb
			// channels are checked, $envmapsaturation "[1 .5 .5]" was ignored too.
			const bool bFastPathEnvmapContrast =
				pEnvmapContrast[0] == pEnvmapContrast[1] && pEnvmapContrast[0] == pEnvmapContrast[2] &&
				( pEnvmapContrast[0] == 0.0f || pEnvmapContrast[0] == 1.0f );
			const bool bFastPathEnvmapSaturation =
				pEnvmapSaturation[0] == 1.0f && pEnvmapSaturation[1] == 1.0f && pEnvmapSaturation[2] == 1.0f;
			const bool bUsingContrastOrSaturation = hasEnvmap && ( !bFastPathEnvmapContrast || !bFastPathEnvmapSaturation );
			bool bUsingFresnel = hasEnvmap && (fresnelReflection != 1.0f);
			bool bUsingSelfIllumTint = IS_FLAG_SET(MATERIAL_VAR_SELFILLUM) && (selfIllumTintVal[0] != 1.0f || selfIllumTintVal[1] != 1.0f || selfIllumTintVal[2] != 1.0f); 
			if ( bUsingContrastOrSaturation || bUsingFresnel || bUsingSelfIllumTint || !g_pConfig->bShowSpecular )
			{
				pContextData->m_bPixelShaderFastPath = false;
			}
			// dimhotepus: $outline / $softedges combos exist only on the fast path,
			// which reads their parameters from c2..c4: set those, not the slow path
			// envmap contrast, saturation and fresnel. SEAMLESS pixel shaders always
			// use the fast path constants, the slow path combo only zeroed contrast.
			if ( bHasOutline || bHasSoftEdges || features.m_bSeamless )
			{
				pContextData->m_bPixelShaderFastPath = true;
			}
			if( !pContextData->m_bPixelShaderFastPath )
			{
				const float envmapContrast[4] =
				{
					ClampEnvmapContrast( pEnvmapContrast[0] ),
					ClampEnvmapContrast( pEnvmapContrast[1] ),
					ClampEnvmapContrast( pEnvmapContrast[2] ),
					ClampEnvmapContrast( pEnvmapContrast[3] )
				};
				pContextData->m_SemiStaticCmdsOut.SetPixelShaderConstants( 2, 3 );
				pContextData->m_SemiStaticCmdsOut.OutputConstantData( envmapContrast );
				pContextData->m_SemiStaticCmdsOut.OutputConstantData( pEnvmapSaturation );
				float flFresnel = params[info.m_nFresnelReflection]->GetFloatValue();
				// [ 0, 0, 1-R(0), R(0) ]
				pContextData->m_SemiStaticCmdsOut.OutputConstantData4( 0.f, 0.f, 1.0f - flFresnel, flFresnel );
				
				pContextData->m_SemiStaticCmdsOut.SetPixelShaderConstant( 7, params[info.m_nSelfIllumTint]->GetVecValue() );
			}
			else
			{
				if ( bHasOutline )
				{
					float flOutlineParms[8] = { GetFloatParam( info.m_nOutlineStart0, params ),
												GetFloatParam( info.m_nOutlineStart1, params ),
												GetFloatParam( info.m_nOutlineEnd0, params ),
												GetFloatParam( info.m_nOutlineEnd1, params ),
												0,0,0,
												GetFloatParam( info.m_nOutlineAlpha, params ) };
					if ( info.m_nOutlineColor != -1 )
					{
						params[info.m_nOutlineColor]->GetVecValue( flOutlineParms + 4, 3 );
					}
					pContextData->m_SemiStaticCmdsOut.SetPixelShaderConstant( 2, flOutlineParms, 2 );
				}
				
				if ( bHasSoftEdges )
				{
					pContextData->m_SemiStaticCmdsOut.SetPixelShaderConstant4( 
						4, GetFloatParam( info.m_nEdgeSoftnessStart, params ),
						GetFloatParam( info.m_nEdgeSoftnessEnd, params ),
						0,0 );
				}
			}
			// texture binds
			if( hasBaseTexture )
			{
				pContextData->m_SemiStaticCmdsOut.BindTexture( pShader, SHADER_SAMPLER0, info.m_nBaseTexture, info.m_nBaseTextureFrame );
			}
			if( bLightingOnly )
			{
				// BASE TEXTURE
				if( hasSelfIllum )
				{
					pContextData->m_SemiStaticCmdsOut.BindStandardTexture( SHADER_SAMPLER0, TEXTURE_GREY_ALPHA_ZERO );
				}
				else
				{
					pContextData->m_SemiStaticCmdsOut.BindStandardTexture( SHADER_SAMPLER0, TEXTURE_GREY );
				}
				
				// BASE TEXTURE 2	
				if( hasBaseTexture2 )
				{
					pContextData->m_SemiStaticCmdsOut.BindStandardTexture( SHADER_SAMPLER7, TEXTURE_GREY );
				}

				// DETAIL TEXTURE
				// dimhotepus: Grey keeps the albedo for $detailblendmode 0 and 11, black
				// for additive 1. Grey added half of it.
				if( bNeutralDetail )
				{
					pContextData->m_SemiStaticCmdsOut.BindStandardTexture( SHADER_SAMPLER12,
						features.m_nDetailBlendMode == kDetailBlendModeAdditive ? TEXTURE_BLACK : TEXTURE_GREY );
				}

				// turn off environment mapping
				envmapTintVal[0] = 0.0f;
				envmapTintVal[1] = 0.0f;
				envmapTintVal[2] = 0.0f;
			}

			// always set the transform for detail textures since I'm assuming that you'll
			// always have a detailscale.
			if( hasDetailTexture )
			{
				pContextData->m_SemiStaticCmdsOut.SetVertexShaderTextureScaledTransform( VERTEX_SHADER_SHADER_SPECIFIC_CONST_2, info.m_nBaseTextureTransform, info.m_nDetailScale );
			}
			
			// dimhotepus: Not over the mat_fullbright 2 textures above.
			if( hasBaseTexture2 && !bLightingOnly )
			{
				pContextData->m_SemiStaticCmdsOut.BindTexture( pShader, SHADER_SAMPLER7, info.m_nBaseTexture2, info.m_nBaseTexture2Frame );
			}
			if( hasDetailTexture && !bNeutralDetail )
			{
				pContextData->m_SemiStaticCmdsOut.BindTexture( pShader, SHADER_SAMPLER12, info.m_nDetail, info.m_nDetailFrame );
			}

			if( hasBump || hasNormalMapAlphaEnvmapMask )
			{
				if( !g_pConfig->m_bFastNoBump )
				{
					pContextData->m_SemiStaticCmdsOut.BindTexture( pShader, SHADER_SAMPLER4, info.m_nBumpmap, info.m_nBumpFrame );
				}
				else
				{
					pContextData->m_SemiStaticCmdsOut.BindStandardTexture( SHADER_SAMPLER4, TEXTURE_NORMALMAP_FLAT );
				}
			}
			if( hasBump2 )
			{
				if( !g_pConfig->m_bFastNoBump )
				{
					pContextData->m_SemiStaticCmdsOut.BindTexture( pShader, SHADER_SAMPLER5, info.m_nBumpmap2, info.m_nBumpFrame2 );
				}
				else
				{
					pContextData->m_SemiStaticCmdsOut.BindStandardTexture( SHADER_SAMPLER5, TEXTURE_NORMALMAP_FLAT );
				}
			}
			if( hasBumpMask )
			{
				if( !g_pConfig->m_bFastNoBump )
				{
					pContextData->m_SemiStaticCmdsOut.BindTexture( pShader, SHADER_SAMPLER8, info.m_nBumpMask, -1 );
				}
				else
				{
					pContextData->m_SemiStaticCmdsOut.BindStandardTexture( SHADER_SAMPLER8, TEXTURE_NORMALMAP_FLAT );
				}
			}
			
			if( hasEnvmapMask )
			{
				pContextData->m_SemiStaticCmdsOut.BindTexture( pShader, SHADER_SAMPLER5, info.m_nEnvmapMask, info.m_nEnvmapMaskFrame );
			}
			
			if ( hasLightWarpTexture )
			{
				pContextData->m_SemiStaticCmdsOut.BindTexture( pShader, SHADER_SAMPLER6, info.m_nLightWarpTexture, -1 );
			}
			
			if ( bHasBlendModulateTexture )
			{
				pContextData->m_SemiStaticCmdsOut.BindTexture( pShader, SHADER_SAMPLER3, info.m_nBlendModulateTexture, -1 );
			}

			pContextData->m_SemiStaticCmdsOut.End();
		}
	}
	DYNAMIC_STATE
	{
		CCommandBufferBuilder< CFixedCommandStorageBuffer< 1000 > > DynamicCmdsOut;
		DynamicCmdsOut.Call( pContextData->m_pStaticCmds );
		DynamicCmdsOut.Call( pContextData->m_SemiStaticCmdsOut.Base() );

		bool hasEnvmap = params[info.m_nEnvmap]->IsTexture();

		if( hasEnvmap )
		{
			DynamicCmdsOut.BindTexture( pShader, SHADER_SAMPLER2, info.m_nEnvmap, info.m_nEnvmapFrame );
		}
		int nFixedLightingMode = pShaderAPI->GetIntRenderingParameter( INT_RENDERPARM_ENABLE_FIXED_LIGHTING );

		bool bVertexShaderFastPath = pContextData->m_bVertexShaderFastPath;

		if( nFixedLightingMode != 0 )
		{
			if ( pContextData->m_bPixelShaderForceFastPathBecauseOutline )
				nFixedLightingMode = 0;
			else
			{
				// dimhotepus: The lighting preview takes the vertex shader slow path,
				// which reads the texcoord transforms. The semi-static commands set
				// them only for the slow path, on the fast path they are identity.
				// With $seamless_scale CONST_0 has the scale.
				if ( bVertexShaderFastPath )
				{
					const bool bSeamless = ( info.m_nSeamlessMappingScale != -1 ) &&
						( params[info.m_nSeamlessMappingScale]->GetFloatValue() != 0.0f );
					if ( !bSeamless )
					{
						DynamicCmdsOut.SetVertexShaderConstant( VERTEX_SHADER_SHADER_SPECIFIC_CONST_0, kIdentityTexCoordTransform, 2 );
					}
					DynamicCmdsOut.SetVertexShaderConstant( VERTEX_SHADER_SHADER_SPECIFIC_CONST_2, kIdentityTexCoordTransform, 2 );
					DynamicCmdsOut.SetVertexShaderConstant( VERTEX_SHADER_SHADER_SPECIFIC_CONST_4, kIdentityTexCoordTransform, 2 );
				}
				bVertexShaderFastPath = false;
			}
		}

		MaterialFogMode_t fogType = pShaderAPI->GetSceneFogMode();
#ifdef STDSHADER_DX11
		DECLARE_DYNAMIC_VERTEX_SHADER( lightmappedgeneric_vs50 );
#else
		DECLARE_DYNAMIC_VERTEX_SHADER( lightmappedgeneric_vs20 );
#endif
		SET_DYNAMIC_VERTEX_SHADER_COMBO( DOWATERFOG,  fogType == MATERIAL_FOG_LINEAR_BELOW_FOG_Z );
		SET_DYNAMIC_VERTEX_SHADER_COMBO( FASTPATH,  bVertexShaderFastPath );
		SET_DYNAMIC_VERTEX_SHADER_COMBO( 
			LIGHTING_PREVIEW, 
			(nFixedLightingMode)?1:0
			);
#ifdef STDSHADER_DX11
		SET_DYNAMIC_VERTEX_SHADER_CMD( DynamicCmdsOut, lightmappedgeneric_vs50 );
#else
		SET_DYNAMIC_VERTEX_SHADER_CMD( DynamicCmdsOut, lightmappedgeneric_vs20 );
#endif

		bool bPixelShaderFastPath = pContextData->m_bPixelShaderFastPath;
		if( nFixedLightingMode !=0 )
		{
			bPixelShaderFastPath = false;
		}

		const int nPixelFogCombo = pShaderAPI->GetPixelFogCombo();
		// PIXELFOGTYPE combos are MaterialFogMode_t - 1 (PIXEL_FOG_TYPE_HEIGHT).
		constexpr int kPixelFogTypeHeight = MATERIAL_FOG_LINEAR_BELOW_FOG_Z - 1;
		static_assert( kPixelFogTypeHeight == 1, "PIXEL_FOG_TYPE_HEIGHT is 1 in common_ps_fxc.h." );

		bool bWriteDepthToAlpha;
		bool bWriteWaterFogToAlpha;
		if(  pContextData->m_bFullyOpaque ) 
		{
			bWriteDepthToAlpha = pShaderAPI->ShouldWriteDepthToDestAlpha();
			// dimhotepus: The shader writes water fog to dest alpha only with height
			// pixel fog, the combo without it (r_pixelfog 0) is skipped.
			bWriteWaterFogToAlpha = (fogType == MATERIAL_FOG_LINEAR_BELOW_FOG_Z) && nPixelFogCombo == kPixelFogTypeHeight;
			AssertMsg( !(bWriteDepthToAlpha && bWriteWaterFogToAlpha), "Can't write two values to alpha at the same time." );
		}
		else
		{
			//can't write a special value to dest alpha if we're actually using as-intended alpha
			bWriteDepthToAlpha = false;
			bWriteWaterFogToAlpha = false;
		}

		float envmapContrast = params[info.m_nEnvmapContrast]->GetFloatValue();
		if ( g_pHardwareConfig->SupportsPixelShaders_2_b() )
		{
#ifdef STDSHADER_DX11
			DECLARE_DYNAMIC_PIXEL_SHADER( lightmappedgeneric_ps50 );
#else
			DECLARE_DYNAMIC_PIXEL_SHADER( lightmappedgeneric_ps20b );
#endif
			SET_DYNAMIC_PIXEL_SHADER_COMBO( FASTPATH,  bPixelShaderFastPath || pContextData->m_bPixelShaderForceFastPathBecauseOutline );
 			SET_DYNAMIC_PIXEL_SHADER_COMBO( FASTPATHENVMAPCONTRAST,  bPixelShaderFastPath && envmapContrast == 1.0f );
			SET_DYNAMIC_PIXEL_SHADER_COMBO( PIXELFOGTYPE, nPixelFogCombo );
			
			// Don't write fog to alpha if we're using translucency
			SET_DYNAMIC_PIXEL_SHADER_COMBO( WRITE_DEPTH_TO_DESTALPHA, bWriteDepthToAlpha );
			SET_DYNAMIC_PIXEL_SHADER_COMBO( WRITEWATERFOGTODESTALPHA, bWriteWaterFogToAlpha );
			SET_DYNAMIC_PIXEL_SHADER_COMBO( LIGHTING_PREVIEW, nFixedLightingMode );
			
#ifdef STDSHADER_DX11
			SET_DYNAMIC_PIXEL_SHADER_CMD( DynamicCmdsOut, lightmappedgeneric_ps50 );
#else
			SET_DYNAMIC_PIXEL_SHADER_CMD( DynamicCmdsOut, lightmappedgeneric_ps20b );
#endif
		}
		else
		{
			DECLARE_DYNAMIC_PIXEL_SHADER( lightmappedgeneric_ps20 );
			SET_DYNAMIC_PIXEL_SHADER_COMBO( FASTPATH,  bPixelShaderFastPath );
 			SET_DYNAMIC_PIXEL_SHADER_COMBO( FASTPATHENVMAPCONTRAST,  bPixelShaderFastPath && envmapContrast == 1.0f );
			SET_DYNAMIC_PIXEL_SHADER_COMBO( PIXELFOGTYPE, nPixelFogCombo );
			
			// Don't write fog to alpha if we're using translucency
			SET_DYNAMIC_PIXEL_SHADER_COMBO( WRITEWATERFOGTODESTALPHA, bWriteWaterFogToAlpha );
			SET_DYNAMIC_PIXEL_SHADER_COMBO(	LIGHTING_PREVIEW, nFixedLightingMode );
			
			SET_DYNAMIC_PIXEL_SHADER_CMD( DynamicCmdsOut, lightmappedgeneric_ps20 );
		}

		if( hasFlashlight && IsX360() )
		{
			VMatrix worldToTexture;
			ITexture *pFlashlightDepthTexture;
			FlashlightState_t flashlightState = pShaderAPI->GetFlashlightStateEx( worldToTexture, &pFlashlightDepthTexture );

			DynamicCmdsOut.SetVertexShaderConstant( VERTEX_SHADER_SHADER_SPECIFIC_CONST_6, worldToTexture.Base(), 4 );

			SetFlashLightColorFromState( flashlightState, pShaderAPI );

			float atten[4], pos[4];
			atten[0] = flashlightState.m_fConstantAtten;		// Set the flashlight attenuation factors
			atten[1] = flashlightState.m_fLinearAtten;
			atten[2] = flashlightState.m_fQuadraticAtten;
			atten[3] = flashlightState.m_FarZ;
			DynamicCmdsOut.SetPixelShaderConstant( 13, atten, 1 );

			pos[0] = flashlightState.m_vecLightOrigin[0];		// Set the flashlight origin
			pos[1] = flashlightState.m_vecLightOrigin[1];
			pos[2] = flashlightState.m_vecLightOrigin[2];
			DynamicCmdsOut.SetPixelShaderConstant( 14, pos, 1 );

			pShader->BindTexture( SHADER_SAMPLER13, flashlightState.m_pSpotlightTexture, flashlightState.m_nSpotlightTextureFrame );

			if( pFlashlightDepthTexture && g_pConfig->ShadowDepthTexture() && flashlightState.m_bEnableShadows )
			{
				pShader->BindTexture( SHADER_SAMPLER14, pFlashlightDepthTexture, 0 );
				DynamicCmdsOut.BindStandardTexture( SHADER_SAMPLER15, TEXTURE_SHADOW_NOISE_2D );

				// Tweaks associated with a given flashlight
				float tweaks[4];
				tweaks[0] = ShadowFilterFromState( flashlightState );
				tweaks[1] = ShadowAttenFromState( flashlightState );
				pShader->HashShadow2DJitter( flashlightState.m_flShadowJitterSeed, &tweaks[2], &tweaks[3] );
				DynamicCmdsOut.SetPixelShaderConstant( 19, tweaks, 1 );

				// Dimensions of screen, used for screen-space noise map sampling
				float vScreenScale[4] = {1280.0f / 32.0f, 720.0f / 32.0f, 0, 0};
				int nWidth, nHeight;
				pShaderAPI->GetBackBufferDimensions( nWidth, nHeight );
				vScreenScale[0] = (float) nWidth  / 32.0f;
				vScreenScale[1] = (float) nHeight / 32.0f;
				DynamicCmdsOut.SetPixelShaderConstant( 31, vScreenScale, 1 );
			}
		}

		DynamicCmdsOut.End();
		pShaderAPI->ExecuteCommandBuffer( DynamicCmdsOut.Base() );
	}
	pShader->Draw();

	if( IsPC() && (IS_FLAG_SET( MATERIAL_VAR_ALPHATEST ) != 0) && pContextData->m_bFullyOpaqueWithoutAlphaTest )
	{
		//Alpha testing makes it so we can't write to dest alpha
		//Writing to depth makes it so later polygons can't write to dest alpha either
		//This leads to situations with garbage in dest alpha.

		//Fix it now by converting depth to dest alpha for any pixels that just wrote.
		pShader->DrawEqualDepthToDestAlpha();
	}
}

void DrawLightmappedGeneric_DX9(CBaseVSShader *pShader, IMaterialVar** params,
										 IShaderDynamicAPI *pShaderAPI, IShaderShadow* pShaderShadow, 
										 const LightmappedGeneric_DX9_Vars_t &info,
										 CBasePerMaterialContextData **pContextDataPtr )
{
	bool hasFlashlight = pShader->UsingFlashlight( params );
	if ( !IsX360() && !r_flashlight_version2.GetInt() )
	{
		DrawLightmappedGeneric_DX9_Internal( pShader, params, hasFlashlight, pShaderAPI, pShaderShadow, info, pContextDataPtr );
		return;
	}
	
	DrawLightmappedGeneric_DX9_Internal( pShader, params, hasFlashlight, pShaderAPI, pShaderShadow, info, pContextDataPtr );
}
