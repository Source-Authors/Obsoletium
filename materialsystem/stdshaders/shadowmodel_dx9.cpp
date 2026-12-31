//========= Copyright Valve Corporation, All rights reserved. ============//
//
// Purpose: 
//
// $Header: $
// $NoKeywords: $
//=============================================================================//

//Note: Not upgraded to vs/ps 2.0 fxc's because this shader is unused and there are no test cases to verify against.
// dimhotepus: Used: NPC and player shadows on static props (decals/rendermodelshadow).
#include "BaseVSShader.h"

#if !defined( _X360 )
#ifdef STDSHADER_DX11
#include "shadowmodel_ps50.inc"
#include "shadowmodel_vs50.inc"
#else
// dimhotepus: ps20 -> ps20b, the one stdshader_dx9_20b builds.
#include "shadowmodel_ps20b.inc"
#include "shadowmodel_vs20.inc"
#endif
#endif

// memdbgon must be the last include file in a .cpp file!!!
#include "tier0/memdbgon.h"

DEFINE_FALLBACK_SHADER( ShadowModel, ShadowModel_DX9 )

#if !defined( _X360 )
// dimhotepus: Clip planes as $shadowclipplanes rows ( normal, dist ) that keep every
// position: dist - dot( normal, pos ) = 1.
static VMatrix KeepAllClipPlanes()
{
	return VMatrix( 0.0f, 0.0f, 0.0f, 1.0f,
		0.0f, 0.0f, 0.0f, 1.0f,
		0.0f, 0.0f, 0.0f, 1.0f,
		0.0f, 0.0f, 0.0f, 1.0f );
}
#endif


#if !defined( _X360 ) //not used for anything at time of 360 ship, and we want to avoid storing/loading assembly shaders

//PC version
BEGIN_VS_SHADER_FLAGS( ShadowModel_DX9, "Help for ShadowModel", SHADER_NOT_EDITABLE )

BEGIN_SHADER_PARAMS
SHADER_PARAM( BASETEXTUREOFFSET, SHADER_PARAM_TYPE_VEC2, "[0 0]", "$baseTexture texcoord offset" )
SHADER_PARAM( BASETEXTURESCALE, SHADER_PARAM_TYPE_VEC2, "[1 1]", "$baseTexture texcoord scale" )
SHADER_PARAM( FALLOFFOFFSET, SHADER_PARAM_TYPE_FLOAT, "0", "Distance at which shadow starts to fade" )
SHADER_PARAM( FALLOFFDISTANCE, SHADER_PARAM_TYPE_FLOAT, "100", "Max shadow distance" )
// dimhotepus: 0..255 as the world shadows' falloff amount (the proxy sets 240), was 0..1.
SHADER_PARAM( FALLOFFAMOUNT, SHADER_PARAM_TYPE_FLOAT, "240", "Amount to brighten the shadow at max dist, 0..255" )
// dimhotepus: Set by the client's ShadowModel proxy, as the world shadows get them.
SHADER_PARAM( FALLOFFBIAS, SHADER_PARAM_TYPE_FLOAT, "0", "Amount to brighten the whole shadow, 0..255 (its caster fading out)" )
SHADER_PARAM( SHADOWCOLOR, SHADER_PARAM_TYPE_COLOR, "[0.25098 0.25098 0.25098]", "Shadow color (gamma)" )
// dimhotepus: Set by the client's ShadowModel proxy: the shadow's extra clip planes
// (CClientShadowMgr::ComputeExtraClipPlanes), as the world shadows are clipped.
SHADER_PARAM( SHADOWCLIPPLANES, SHADER_PARAM_TYPE_MATRIX, "", "A row per plane ( normal, dist ): keeps dot( normal, pos ) < dist; 0 0 0 1 keeps all" )
// dimhotepus: Set by studiorender for an alpha tested receiver: its texture cuts the
// shadow where it cuts the model.
SHADER_PARAM( ALPHATESTTEXTURE, SHADER_PARAM_TYPE_TEXTURE, "", "The receiver's $basetexture (undefined: no alpha test)" )
SHADER_PARAM( ALPHATESTFRAME, SHADER_PARAM_TYPE_INTEGER, "0", "The receiver's $frame" )
SHADER_PARAM( ALPHATESTREFERENCE, SHADER_PARAM_TYPE_FLOAT, "0", "The receiver's $alphatestreference (0: 0.7, as its alpha test)" )
SHADER_PARAM( ALPHATESTTRANSFORM, SHADER_PARAM_TYPE_MATRIX, "center .5 .5 scale 1 1 rotate 0 translate 0 0", "The receiver's $basetexturetransform" )
END_SHADER_PARAMS

SHADER_INIT_PARAMS()
{
	if (!params[BASETEXTURESCALE]->IsDefined())
	{
		Vector2D scale(1, 1);
		params[BASETEXTURESCALE]->SetVecValue( scale.Base(), 2 );
	}

	if (!params[FALLOFFDISTANCE]->IsDefined())
		params[FALLOFFDISTANCE]->SetFloatValue( 100.0f );

	if (!params[FALLOFFAMOUNT]->IsDefined())
		params[FALLOFFAMOUNT]->SetFloatValue( 240.0f );

	if (!params[FALLOFFBIAS]->IsDefined())
		params[FALLOFFBIAS]->SetFloatValue( 0.0f );

	if (!params[SHADOWCOLOR]->IsDefined())
	{
		// dimhotepus: The client's default shadow colour, 64 64 64.
		constexpr float flDefaultShadowColor = 64.0f / 255.0f;
		params[SHADOWCOLOR]->SetVecValue( flDefaultShadowColor, flDefaultShadowColor, flDefaultShadowColor );
	}

	if (!params[SHADOWCLIPPLANES]->IsDefined())
	{
		// dimhotepus: No planes (an older client): every row keeps all.
		params[SHADOWCLIPPLANES]->SetMatrixValue( KeepAllClipPlanes() );
	}
}

SHADER_FALLBACK
{
	if ( g_pHardwareConfig->GetDXSupportLevel() < 90 )
		return "ShadowModel_DX8";

	return 0;
}

SHADER_INIT
{
	if (params[BASETEXTURE]->IsDefined())
	{
		LoadTexture( BASETEXTURE );
	}
}

SHADER_DRAW
{
	// dimhotepus: Static props are compressed on DX9 (dxlevel 90+), and
	// without this flag the mesh refused the draw (IsValidVertexFormat).
	constexpr unsigned int fmt = VERTEX_POSITION | VERTEX_NORMAL | VERTEX_FORMAT_COMPRESSED;

#ifndef STDSHADER_DX11
	// dimhotepus: The pixel shader is ps_2_b (see the includes).  ps_2_0 only
	// (-nops2b) draws no shadows on props, as before: the stock ps_2_0 one
	// never drew any.  The caps don't change while the device lives, so the
	// snapshot and the dynamic state agree.
	if ( !g_pHardwareConfig->SupportsPixelShaders_2_b() )
	{
		SHADOW_STATE
		{
			// The mesh checks the format even when nothing is drawn.
			pShaderShadow->VertexShaderVertexFormat( fmt, 1, 0, 0 );
		}
		Draw( false );
		return;
	}
#endif

	SHADOW_STATE
	{
		// Base texture on stage 0
		pShaderShadow->EnableTexture( SHADER_SAMPLER0, true );
		// dimhotepus: The alpha tested receiver's texture (white for the others).
		pShaderShadow->EnableTexture( SHADER_SAMPLER1, true );

		// Multiplicative blending state...
		EnableAlphaBlending( SHADER_BLEND_DST_COLOR, SHADER_BLEND_ZERO );

		pShaderShadow->VertexShaderVertexFormat( fmt, 1, 0, 0 );

#ifdef STDSHADER_DX11
		DECLARE_STATIC_VERTEX_SHADER( shadowmodel_vs50 );
		SET_STATIC_VERTEX_SHADER( shadowmodel_vs50 );
#else
		DECLARE_STATIC_VERTEX_SHADER( shadowmodel_vs20 );
		SET_STATIC_VERTEX_SHADER( shadowmodel_vs20 );
#endif

#ifdef STDSHADER_DX11
		DECLARE_STATIC_PIXEL_SHADER( shadowmodel_ps50 );
		SET_STATIC_PIXEL_SHADER( shadowmodel_ps50 );
#else
		DECLARE_STATIC_PIXEL_SHADER( shadowmodel_ps20b );
		SET_STATIC_PIXEL_SHADER( shadowmodel_ps20b );
#endif

		// dimhotepus: Linear colour and sRGB write as the world shadows (Shadow).
		// The gamma colour without it was the same in LDR, but about 5 times
		// lighter on float HDR targets (DX9 mat_hdr_level 3, DX11 HDR).
		pShaderShadow->EnableSRGBWrite( true );

		// We need to fog to *white* regardless of overbrighting...
		FogToWhite();
	}
	DYNAMIC_STATE
	{
		BindTexture( SHADER_SAMPLER0, BASETEXTURE, FRAME );
		SetVertexShaderMatrix3x4( VERTEX_SHADER_SHADER_SPECIFIC_CONST_0, BASETEXTURETRANSFORM );

		SetVertexShaderConstant( VERTEX_SHADER_SHADER_SPECIFIC_CONST_3, BASETEXTUREOFFSET );
		SetVertexShaderConstant( VERTEX_SHADER_SHADER_SPECIFIC_CONST_4, BASETEXTURESCALE );

		// dimhotepus: The fade of the world shadows (CShadowMgr::ComputeRenderInfo
		// and ComputeDarkness): over max dist - offset, amount and bias 0..255.
		// Was 1 / ( max dist + offset ) and the amount as 0..1.
		const float flFalloffOffset = params[FALLOFFOFFSET]->GetFloatValue();
		const float flFalloffDist = params[FALLOFFDISTANCE]->GetFloatValue() - flFalloffOffset;
		const Vector4D vecFalloff( flFalloffOffset,
			flFalloffDist > 0.0f ? 1.0f / flFalloffDist : 1.0f,
			params[FALLOFFAMOUNT]->GetFloatValue() * ( 1.0f / 255.0f ),
			params[FALLOFFBIAS]->GetFloatValue() * ( 1.0f / 255.0f ) );
		pShaderAPI->SetVertexShaderConstant( VERTEX_SHADER_SHADER_SPECIFIC_CONST_5, vecFalloff.Base(), 1 );

		// dimhotepus: The shadow's extra clip planes, a row each.  Old shaders
		// (no such constants) ignore them.
		IMaterialVar *const pClipPlanesVar = params[SHADOWCLIPPLANES];
		const VMatrix matClipPlanes = pClipPlanesVar->GetType() == MATERIAL_VAR_TYPE_MATRIX
			? pClipPlanesVar->GetMatrixValue() : KeepAllClipPlanes();
		pShaderAPI->SetVertexShaderConstant( VERTEX_SHADER_SHADER_SPECIFIC_CONST_6, matClipPlanes.Base(), 4 );

		// dimhotepus: An alpha tested receiver cuts the shadow with its texture,
		// as its own alpha test does (reference 0: the default 0.7; above 1: 1, as
		// the alpha test state clamps it).  The others read white with a reference
		// below 0: nothing cut.
		const bool bAlphaTest = params[ALPHATESTTEXTURE]->IsTexture();
		if ( bAlphaTest )
		{
			BindTexture( SHADER_SAMPLER1, ALPHATESTTEXTURE, ALPHATESTFRAME );
		}
		else
		{
			pShaderAPI->BindStandardTexture( SHADER_SAMPLER1, TEXTURE_WHITE );
		}
		SetVertexShaderTextureTransform( VERTEX_SHADER_SHADER_SPECIFIC_CONST_10, ALPHATESTTRANSFORM );
		const float flAlphaTestReference = params[ALPHATESTREFERENCE]->GetFloatValue();
		const float flAlphaTestRef = flAlphaTestReference > 0.0f
			? ( flAlphaTestReference < 1.0f ? flAlphaTestReference : 1.0f ) : 0.7f;
		const float vecAlphaTest[4] = { bAlphaTest ? flAlphaTestRef : -1.0f, 0.0f, 0.0f, 0.0f };
		pShaderAPI->SetPixelShaderConstant( 5, vecAlphaTest, 1 );

		// dimhotepus: The shadow colour comes from $shadowcolor: studiorender sets
		// $color of a forced material to the model's colour modulation (white
		// for static props) before every mesh, over the client's colour.
		float vecShadowColor[4];
		IMaterialVar *const pShadowColorVar = params[SHADOWCOLOR];
		if ( pShadowColorVar->GetType() == MATERIAL_VAR_TYPE_VECTOR )
		{
			pShadowColorVar->GetVecValue( vecShadowColor, 3 );
		}
		else
		{
			vecShadowColor[0] = vecShadowColor[1] = vecShadowColor[2] = pShadowColorVar->GetFloatValue();
		}
		for ( int i = 0; i < 3; ++i )
		{
			vecShadowColor[i] = vecShadowColor[i] > 1.0f ? vecShadowColor[i] : GammaToLinear( vecShadowColor[i] );
		}
		// Alpha modulation of the model: a static prop fading out fades its
		// shadow too.
		vecShadowColor[3] = GetAlpha();
		pShaderAPI->SetPixelShaderConstant( 1, vecShadowColor, 1 );

		float eyePos[4];
		pShaderAPI->GetWorldSpaceCameraPosition( eyePos );
		pShaderAPI->SetPixelShaderConstant( 2, eyePos, 1 );
		pShaderAPI->SetPixelShaderFogParams( 3 );

		// dimhotepus: The world shadows' 5 taps, one texel of the shadow texture
		// apart.
		ITexture *const pTexture = params[BASETEXTURE]->GetTextureValue();
		const float flWidth = pTexture ? static_cast<float>( pTexture->GetActualWidth() ) : 16.0f;
		const float flHeight = pTexture ? static_cast<float>( pTexture->GetActualHeight() ) : 16.0f;
		const float vecJitter[4] = { 1.0f / flWidth, 1.0f / flHeight, 1.0f / flWidth, -1.0f / flHeight };
		pShaderAPI->SetPixelShaderConstant( 4, vecJitter, 1 );

#ifdef STDSHADER_DX11
		DECLARE_DYNAMIC_VERTEX_SHADER( shadowmodel_vs50 );
#else
		DECLARE_DYNAMIC_VERTEX_SHADER( shadowmodel_vs20 );
#endif
		SET_DYNAMIC_VERTEX_SHADER_COMBO( DOWATERFOG, pShaderAPI->GetSceneFogMode() == MATERIAL_FOG_LINEAR_BELOW_FOG_Z );
		SET_DYNAMIC_VERTEX_SHADER_COMBO( SKINNING, pShaderAPI->GetCurrentNumBones() > 0 );
		SET_DYNAMIC_VERTEX_SHADER_COMBO( COMPRESSED_VERTS, static_cast<int>( vertexCompression ) );
#ifdef STDSHADER_DX11
		SET_DYNAMIC_VERTEX_SHADER( shadowmodel_vs50 );
#else
		SET_DYNAMIC_VERTEX_SHADER( shadowmodel_vs20 );
#endif

#ifdef STDSHADER_DX11
		DECLARE_DYNAMIC_PIXEL_SHADER( shadowmodel_ps50 );
		SET_DYNAMIC_PIXEL_SHADER_COMBO( PIXELFOGTYPE, pShaderAPI->GetPixelFogCombo() );
		SET_DYNAMIC_PIXEL_SHADER( shadowmodel_ps50 );
#else
		DECLARE_DYNAMIC_PIXEL_SHADER( shadowmodel_ps20b );
		SET_DYNAMIC_PIXEL_SHADER_COMBO( PIXELFOGTYPE, pShaderAPI->GetPixelFogCombo() );
		SET_DYNAMIC_PIXEL_SHADER( shadowmodel_ps20b );
#endif
	}
	Draw( );
}
END_SHADER


#else

//360 version

BEGIN_VS_SHADER_FLAGS( ShadowModel_DX9, "Help for ShadowModel", SHADER_NOT_EDITABLE )

BEGIN_SHADER_PARAMS
SHADER_PARAM( BASETEXTUREOFFSET, SHADER_PARAM_TYPE_VEC2, "[0 0]", "$baseTexture texcoord offset" )
SHADER_PARAM( BASETEXTURESCALE, SHADER_PARAM_TYPE_VEC2, "[1 1]", "$baseTexture texcoord scale" )
SHADER_PARAM( FALLOFFOFFSET, SHADER_PARAM_TYPE_FLOAT, "0", "Distance at which shadow starts to fade" )
SHADER_PARAM( FALLOFFDISTANCE, SHADER_PARAM_TYPE_FLOAT, "100", "Max shadow distance" )
SHADER_PARAM( FALLOFFAMOUNT, SHADER_PARAM_TYPE_FLOAT, "0.9", "Amount to brighten the shadow at max dist" )
END_SHADER_PARAMS

SHADER_INIT_PARAMS()
{
}

SHADER_FALLBACK
{
	return 0;
}

SHADER_INIT
{
}

SHADER_DRAW
{
	Draw( false );
}
END_SHADER

#endif
