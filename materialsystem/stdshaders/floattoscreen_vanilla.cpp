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
#include "floattoscreen_vanilla_ps20.inc"
#ifdef STDSHADER_DX11
#include "floattoscreen_vanilla_ps50.inc"
#else
#include "floattoscreen_vanilla_ps20b.inc"
#endif
#include "floattoscreen_ps20.inc"
#ifdef STDSHADER_DX11
#include "floattoscreen_ps50.inc"
#else
#include "floattoscreen_ps20b.inc"
#endif

BEGIN_VS_SHADER_FLAGS( floattoscreen_vanilla, "Help for floattoscreen_vanilla", SHADER_NOT_EDITABLE )
	BEGIN_SHADER_PARAMS
		SHADER_PARAM( FBTEXTURE, SHADER_PARAM_TYPE_TEXTURE, "", "" )
	END_SHADER_PARAMS

	SHADER_INIT
	{
		if( params[FBTEXTURE]->IsDefined() )
		{
			LoadTexture( FBTEXTURE );
		}
	}
	
	SHADER_FALLBACK
	{
		// Requires DX9 + above
		if ( g_pHardwareConfig->GetDXSupportLevel() < 90 )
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

			pShaderShadow->EnableTexture( SHADER_SAMPLER0, true );
			int fmt = VERTEX_POSITION;
			pShaderShadow->VertexShaderVertexFormat( fmt, 1, 0, 0 );

			// convert from linear to gamma on write.
			pShaderShadow->EnableSRGBWrite( true );

			// Pre-cache shaders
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
				DECLARE_STATIC_PIXEL_SHADER( floattoscreen_ps50 );
				SET_STATIC_PIXEL_SHADER( floattoscreen_ps50 );
#else
				DECLARE_STATIC_PIXEL_SHADER( floattoscreen_ps20b );
				SET_STATIC_PIXEL_SHADER( floattoscreen_ps20b );
#endif
			}
			else
			{
				DECLARE_STATIC_PIXEL_SHADER( floattoscreen_ps20 );
				SET_STATIC_PIXEL_SHADER( floattoscreen_ps20 );
			}
		}

		DYNAMIC_STATE
		{
			BindTexture( SHADER_SAMPLER0, FBTEXTURE, -1 );
#ifdef STDSHADER_DX11
			DECLARE_DYNAMIC_VERTEX_SHADER( screenspaceeffect_vs50 );
			SET_DYNAMIC_VERTEX_SHADER( screenspaceeffect_vs50 );
#else
			DECLARE_DYNAMIC_VERTEX_SHADER( screenspaceeffect_vs20 );
			SET_DYNAMIC_VERTEX_SHADER( screenspaceeffect_vs20 );
#endif

			if( g_pHardwareConfig->SupportsPixelShaders_2_b() )
			{
#ifdef STDSHADER_DX11
				DECLARE_DYNAMIC_PIXEL_SHADER( floattoscreen_vanilla_ps50 );
				SET_DYNAMIC_PIXEL_SHADER( floattoscreen_vanilla_ps50 );
#else
				DECLARE_DYNAMIC_PIXEL_SHADER( floattoscreen_vanilla_ps20b );
				SET_DYNAMIC_PIXEL_SHADER( floattoscreen_vanilla_ps20b );
#endif
			}
			else
			{
				DECLARE_DYNAMIC_PIXEL_SHADER( floattoscreen_vanilla_ps20 );
				SET_DYNAMIC_PIXEL_SHADER( floattoscreen_vanilla_ps20 );
			}
		}
		Draw();
	}
END_SHADER
