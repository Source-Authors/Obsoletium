//========= Copyright Valve Corporation, All rights reserved. ============//
//
// Run procedural glint generation inner loop in pixel shader
//
// $Header: $
// $NoKeywords: $
//===========================================================================//

#include "BaseVSShader.h"
#include "shaderlib/cshader.h"

#ifdef STDSHADER_DX11
#include "eyeglint_vs50.inc"
#else
#include "eyeglint_vs20.inc"
#endif
#include "eyeglint_ps20.inc"
#ifdef STDSHADER_DX11
#include "eyeglint_ps50.inc"
#else
#include "eyeglint_ps20b.inc"
#endif

DEFINE_FALLBACK_SHADER( EyeGlint, EyeGlint_dx9 )
BEGIN_VS_SHADER( EyeGlint_dx9, "Help for EyeGlint" )

BEGIN_SHADER_PARAMS
END_SHADER_PARAMS

SHADER_INIT
{
}

SHADER_FALLBACK
{
	if ( g_pHardwareConfig->GetDXSupportLevel() < 90 )
	{
		return "Wireframe";
	}
	return 0;
}

SHADER_DRAW
{
	SHADOW_STATE
	{
		pShaderShadow->EnableDepthWrites( false );

		pShaderShadow->EnableBlending( true );
		pShaderShadow->BlendFunc( SHADER_BLEND_ONE, SHADER_BLEND_ONE );		// Additive blending

		int pTexCoords[3] = { 2, 2, 3 };
		pShaderShadow->VertexShaderVertexFormat( VERTEX_POSITION, 3, pTexCoords, 0 );

		pShaderShadow->EnableCulling( false );

		pShaderShadow->EnableSRGBWrite( false ); // linear texture

#ifdef STDSHADER_DX11
		DECLARE_STATIC_VERTEX_SHADER( eyeglint_vs50 );
		SET_STATIC_VERTEX_SHADER( eyeglint_vs50 );
#else
		DECLARE_STATIC_VERTEX_SHADER( eyeglint_vs20 );
		SET_STATIC_VERTEX_SHADER( eyeglint_vs20 );
#endif

		SET_STATIC_PS2X_PIXEL_SHADER_NO_COMBOS( eyeglint );
	}

	DYNAMIC_STATE
	{
#ifdef STDSHADER_DX11
		DECLARE_DYNAMIC_VERTEX_SHADER( eyeglint_vs50 );
		SET_DYNAMIC_VERTEX_SHADER( eyeglint_vs50 );
#else
		DECLARE_DYNAMIC_VERTEX_SHADER( eyeglint_vs20 );
		SET_DYNAMIC_VERTEX_SHADER( eyeglint_vs20 );
#endif

		SET_DYNAMIC_PS2X_PIXEL_SHADER_NO_COMBOS( eyeglint );
	}
	Draw();
}
END_SHADER
