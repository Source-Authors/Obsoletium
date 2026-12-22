//========= Copyright Valve Corporation, All rights reserved. ============//
//
// Purpose: 
//
// $Header: $
// $NoKeywords: $
//===========================================================================//

#include "BaseVSShader.h"

#include "debugmrttexture_ps20.inc"
#ifdef STDSHADER_DX11
#include "debugmrttexture_ps50.inc"
#include "debugmrttexture_vs50.inc"
#else
#include "debugmrttexture_ps20b.inc"
#include "debugmrttexture_vs20.inc"
#endif

BEGIN_VS_SHADER_FLAGS( DebugMRTTexture, "Help for DebugMRTTexture", SHADER_NOT_EDITABLE )

	BEGIN_SHADER_PARAMS
		SHADER_PARAM( MRTINDEX, SHADER_PARAM_TYPE_INTEGER, "", "" )
	END_SHADER_PARAMS

	SHADER_FALLBACK
	{
//		if( g_pHardwareConfig->GetDXSupportLevel() < 90 )
//		{
//			return "UnlitGeneric_DX8";
//		}
		return 0;
	}

	SHADER_INIT_PARAMS()
	{
	}

	SHADER_INIT
	{
		LoadTexture( BASETEXTURE );
	}

	SHADER_DRAW
	{
		SHADOW_STATE
		{
			pShaderShadow->EnableTexture( SHADER_SAMPLER0, true );
			pShaderShadow->EnableTexture( SHADER_SAMPLER1, true );

#ifdef STDSHADER_DX11
			DECLARE_STATIC_VERTEX_SHADER( debugmrttexture_vs50 );
			SET_STATIC_VERTEX_SHADER( debugmrttexture_vs50 );
#else
			DECLARE_STATIC_VERTEX_SHADER( debugmrttexture_vs20 );
			SET_STATIC_VERTEX_SHADER( debugmrttexture_vs20 );
#endif

			if( g_pHardwareConfig->SupportsPixelShaders_2_b() )
			{
#ifdef STDSHADER_DX11
				DECLARE_STATIC_PIXEL_SHADER( debugmrttexture_ps50 );
#else
				DECLARE_STATIC_PIXEL_SHADER( debugmrttexture_ps20b );
#endif
				SET_STATIC_PIXEL_SHADER_COMBO( MRTINDEX,  params[MRTINDEX]->GetIntValue() );
#ifdef STDSHADER_DX11
				SET_STATIC_PIXEL_SHADER( debugmrttexture_ps50 );
#else
				SET_STATIC_PIXEL_SHADER( debugmrttexture_ps20b );
#endif
			}
			else
			{
				DECLARE_STATIC_PIXEL_SHADER( debugmrttexture_ps20 );
				SET_STATIC_PIXEL_SHADER_COMBO( MRTINDEX,  params[MRTINDEX]->GetIntValue() );
				SET_STATIC_PIXEL_SHADER( debugmrttexture_ps20 );
			}

			int numTexCoords = 2;
			pShaderShadow->VertexShaderVertexFormat( VERTEX_POSITION, numTexCoords, 0, 0 );
		}
		DYNAMIC_STATE
		{
			BindTexture( SHADER_SAMPLER0, BASETEXTURE, FRAME );

#ifdef STDSHADER_DX11
			DECLARE_DYNAMIC_VERTEX_SHADER( debugmrttexture_vs50 );
			SET_DYNAMIC_VERTEX_SHADER( debugmrttexture_vs50 );
#else
			DECLARE_DYNAMIC_VERTEX_SHADER( debugmrttexture_vs20 );
			SET_DYNAMIC_VERTEX_SHADER( debugmrttexture_vs20 );
#endif

			if( g_pHardwareConfig->SupportsPixelShaders_2_b() )
			{
#ifdef STDSHADER_DX11
				DECLARE_DYNAMIC_PIXEL_SHADER( debugmrttexture_ps50 );
				SET_DYNAMIC_PIXEL_SHADER( debugmrttexture_ps50 );
#else
				DECLARE_DYNAMIC_PIXEL_SHADER( debugmrttexture_ps20b );
				SET_DYNAMIC_PIXEL_SHADER( debugmrttexture_ps20b );
#endif
			}
			else
			{
				DECLARE_DYNAMIC_PIXEL_SHADER( debugmrttexture_ps20 );
				SET_DYNAMIC_PIXEL_SHADER( debugmrttexture_ps20 );
			}
		}
		Draw();
	}
END_SHADER

