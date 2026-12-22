//========= Copyright Valve Corporation, All rights reserved. ============//
//
// Purpose: 
//
// $NoKeywords: $
//=============================================================================//

#include "BaseVSShader.h"
#ifdef STDSHADER_DX11
#include "screenspaceeffect_vs50.inc"
#else
#include "screenspaceeffect_vs20.inc"
#endif
#include "hsv_ps20.inc"
#ifdef STDSHADER_DX11
#include "hsv_ps50.inc"
#else
#include "hsv_ps20b.inc"
#endif

BEGIN_VS_SHADER_FLAGS( HSV, "Help for HSV", SHADER_NOT_EDITABLE )
	BEGIN_SHADER_PARAMS
	END_SHADER_PARAMS

	SHADER_INIT_PARAMS()
	{
		SET_FLAGS2( MATERIAL_VAR2_NEEDS_FULL_FRAME_BUFFER_TEXTURE );
	}

	SHADER_INIT
	{
	}
	
	SHADER_FALLBACK
	{
		// Requires DX9 + above
		if (g_pHardwareConfig->GetDXSupportLevel() < 90)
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
			pShaderShadow->EnableTexture( SHADER_SAMPLER0, true );
			int fmt = VERTEX_POSITION;
			pShaderShadow->VertexShaderVertexFormat( fmt, 1, 0, 0 );

#ifdef STDSHADER_DX11
			DECLARE_STATIC_VERTEX_SHADER( screenspaceeffect_vs50 );
			SET_STATIC_VERTEX_SHADER( screenspaceeffect_vs50 );
#else
			DECLARE_STATIC_VERTEX_SHADER( screenspaceeffect_vs20 );
			SET_STATIC_VERTEX_SHADER( screenspaceeffect_vs20 );
#endif

			if( g_pHardwareConfig->SupportsPixelShaders_2_b() )
			{
#ifdef STDSHADER_DX11
				DECLARE_STATIC_PIXEL_SHADER( hsv_ps50 );
				SET_STATIC_PIXEL_SHADER( hsv_ps50 );
#else
				DECLARE_STATIC_PIXEL_SHADER( hsv_ps20b );
				SET_STATIC_PIXEL_SHADER( hsv_ps20b );
#endif
			}
			else
			{
				DECLARE_STATIC_PIXEL_SHADER( hsv_ps20 );
				SET_STATIC_PIXEL_SHADER( hsv_ps20 );
			}
		}
		DYNAMIC_STATE
		{
			pShaderAPI->BindStandardTexture( SHADER_SAMPLER0, TEXTURE_FRAME_BUFFER_FULL_TEXTURE_0 );
#ifdef STDSHADER_DX11
			DECLARE_DYNAMIC_VERTEX_SHADER( screenspaceeffect_vs50 );
			SET_DYNAMIC_VERTEX_SHADER( screenspaceeffect_vs50 );
#else
			DECLARE_DYNAMIC_VERTEX_SHADER( screenspaceeffect_vs20 );
			SET_DYNAMIC_VERTEX_SHADER( screenspaceeffect_vs20 );
#endif
		}
		Draw();
	}
END_SHADER
