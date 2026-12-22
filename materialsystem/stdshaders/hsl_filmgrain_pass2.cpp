//========= Copyright Valve Corporation, All rights reserved. ============//
//
// Purpose: 
//
// $NoKeywords: $
//=============================================================================

#include "BaseVSShader.h"
#include "convar.h"
#ifdef STDSHADER_DX11
#include "filmgrain_vs50.inc"
#else
#include "filmgrain_vs20.inc"
#endif
#include "hsl_filmgrain_pass2_ps20.inc"
#ifdef STDSHADER_DX11
#include "hsl_filmgrain_pass2_ps50.inc"
#else
#include "hsl_filmgrain_pass2_ps20b.inc"
#endif


//
// Second pass merely converts from HSL back to RGB space, noise was already applied in first pass
//

BEGIN_VS_SHADER( hsl_filmgrain_pass2, "Help for Film Grain" )
	BEGIN_SHADER_PARAMS
		SHADER_PARAM( INPUT, SHADER_PARAM_TYPE_TEXTURE, "", "" )

	END_SHADER_PARAMS

	SHADER_INIT
	{
		LoadTexture( INPUT );
	}

	SHADER_FALLBACK
	{
		// Requires DX9 + above
		if (!g_pHardwareConfig->SupportsVertexAndPixelShaders())
		{
			Assert( 0 );
			return "Wireframe";
		}
		return 0;
	}

	SHADER_DRAW
	{
		SHADOW_STATE
		{
			pShaderShadow->EnableDepthWrites( false );
			pShaderShadow->EnableDepthTest( false );
			pShaderShadow->EnableAlphaWrites( false );
			pShaderShadow->EnableBlending( false );
			pShaderShadow->EnableCulling( false );
//			pShaderShadow->PolyMode( SHADER_POLYMODEFACE_FRONT_AND_BACK, SHADER_POLYMODE_LINE );

			pShaderShadow->EnableTexture( SHADER_SAMPLER0, true );
			int fmt = VERTEX_POSITION;
			pShaderShadow->VertexShaderVertexFormat( fmt, 1, 0, 0 );

#ifdef STDSHADER_DX11
			DECLARE_STATIC_VERTEX_SHADER( filmgrain_vs50 );
			SET_STATIC_VERTEX_SHADER( filmgrain_vs50 );
#else
			DECLARE_STATIC_VERTEX_SHADER( filmgrain_vs20 );
			SET_STATIC_VERTEX_SHADER( filmgrain_vs20 );
#endif

			if( g_pHardwareConfig->SupportsPixelShaders_2_b() )
			{
#ifdef STDSHADER_DX11
				DECLARE_STATIC_PIXEL_SHADER( hsl_filmgrain_pass2_ps50 );
				SET_STATIC_PIXEL_SHADER( hsl_filmgrain_pass2_ps50 );
#else
				DECLARE_STATIC_PIXEL_SHADER( hsl_filmgrain_pass2_ps20b );
				SET_STATIC_PIXEL_SHADER( hsl_filmgrain_pass2_ps20b );
#endif
			}
			else
			{
				DECLARE_STATIC_PIXEL_SHADER( hsl_filmgrain_pass2_ps20 );
				SET_STATIC_PIXEL_SHADER( hsl_filmgrain_pass2_ps20 );
			}
		}

		DYNAMIC_STATE
		{
			BindTexture( SHADER_SAMPLER0, INPUT, -1 );

#ifdef STDSHADER_DX11
			DECLARE_DYNAMIC_VERTEX_SHADER( filmgrain_vs50 );
			SET_DYNAMIC_VERTEX_SHADER( filmgrain_vs50 );
#else
			DECLARE_DYNAMIC_VERTEX_SHADER( filmgrain_vs20 );
			SET_DYNAMIC_VERTEX_SHADER( filmgrain_vs20 );
#endif

			if( g_pHardwareConfig->SupportsPixelShaders_2_b() )
			{
#ifdef STDSHADER_DX11
				DECLARE_DYNAMIC_PIXEL_SHADER( hsl_filmgrain_pass2_ps50 );
				SET_DYNAMIC_PIXEL_SHADER( hsl_filmgrain_pass2_ps50 );
#else
				DECLARE_DYNAMIC_PIXEL_SHADER( hsl_filmgrain_pass2_ps20b );
				SET_DYNAMIC_PIXEL_SHADER( hsl_filmgrain_pass2_ps20b );
#endif
			}
			else
			{
				DECLARE_DYNAMIC_PIXEL_SHADER( hsl_filmgrain_pass2_ps20 );
				SET_DYNAMIC_PIXEL_SHADER( hsl_filmgrain_pass2_ps20 );
			}
		}
		Draw();
	}
END_SHADER


