//===== Copyright (c) 1996-2005, Valve Corporation, All rights reserved. ======//
//
// Purpose: 
//
// $Header: $
// $NoKeywords: $
//===========================================================================//

#include "shaderlib/CShader.h"

#ifdef STDSHADER_DX11
#include "debugluxel_ps50.inc"
#else
#include "debugluxel_ps20b.inc"
#endif
#include "debugluxel_ps20.inc"
#ifdef STDSHADER_DX11
#include "debugluxel_vs50.inc"
#else
#include "debugluxel_vs20.inc"
#endif


// memdbgon must be the last include file in a .cpp file!!!
#include "tier0/memdbgon.h"

BEGIN_SHADER_FLAGS( DebugLuxels, "Help for DebugLuxels", SHADER_NOT_EDITABLE )
			  
	BEGIN_SHADER_PARAMS
		SHADER_PARAM( NOSCALE, SHADER_PARAM_TYPE_BOOL, "0", "fixme" )
	END_SHADER_PARAMS

	SHADER_INIT_PARAMS()
	{
		SET_FLAGS( MATERIAL_VAR_NO_DEBUG_OVERRIDE );
		SET_FLAGS2( MATERIAL_VAR2_LIGHTING_LIGHTMAP );

		if( g_pHardwareConfig->GetDXSupportLevel() >= 90 )
		{
			SET_FLAGS2( MATERIAL_VAR2_SUPPORTS_HW_SKINNING );
		}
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

#ifdef STDSHADER_DX11
			DECLARE_STATIC_VERTEX_SHADER( debugluxel_vs50 );
			SET_STATIC_VERTEX_SHADER( debugluxel_vs50 );
#else
			DECLARE_STATIC_VERTEX_SHADER( debugluxel_vs20 );
			SET_STATIC_VERTEX_SHADER( debugluxel_vs20 );
#endif

			if( g_pHardwareConfig->SupportsPixelShaders_2_b() )
			{
#ifdef STDSHADER_DX11
				DECLARE_STATIC_PIXEL_SHADER( debugluxel_ps50 );
				SET_STATIC_PIXEL_SHADER( debugluxel_ps50 );
#else
				DECLARE_STATIC_PIXEL_SHADER( debugluxel_ps20b );
				SET_STATIC_PIXEL_SHADER( debugluxel_ps20b );
#endif
			}
			else
			{
				DECLARE_STATIC_PIXEL_SHADER( debugluxel_ps20 );
				SET_STATIC_PIXEL_SHADER( debugluxel_ps20 );
			}

			SetDefaultBlendingShadowState( BASETEXTURE );
			DisableFog();
			pShaderShadow->VertexShaderVertexFormat( VERTEX_POSITION, 2, NULL, 0 );
		}
		DYNAMIC_STATE
		{
			BindTexture( SHADER_SAMPLER0, BASETEXTURE, FRAME );

			int texCoordScaleX = 1, texCoordScaleY = 1;
			if (!params[NOSCALE]->GetIntValue())
			{
				pShaderAPI->GetLightmapDimensions( &texCoordScaleX, &texCoordScaleY );
			}

#ifdef STDSHADER_DX11
			DECLARE_DYNAMIC_VERTEX_SHADER( debugluxel_vs50 );
			SET_DYNAMIC_VERTEX_SHADER( debugluxel_vs50 );
#else
			DECLARE_DYNAMIC_VERTEX_SHADER( debugluxel_vs20 );
			SET_DYNAMIC_VERTEX_SHADER( debugluxel_vs20 );
#endif

			if( g_pHardwareConfig->SupportsPixelShaders_2_b() )
			{
#ifdef STDSHADER_DX11
				DECLARE_DYNAMIC_PIXEL_SHADER( debugluxel_ps50 );
				SET_DYNAMIC_PIXEL_SHADER( debugluxel_ps50 );
#else
				DECLARE_DYNAMIC_PIXEL_SHADER( debugluxel_ps20b );
				SET_DYNAMIC_PIXEL_SHADER( debugluxel_ps20b );
#endif
			}
			else
			{
				DECLARE_DYNAMIC_PIXEL_SHADER( debugluxel_ps20 );
				SET_DYNAMIC_PIXEL_SHADER( debugluxel_ps20 );
			}

			//texture scale transform
			Vector4D transformation[2];
			transformation[0].Init( texCoordScaleX, 0.0f, 0.0f, 0.0f );
			transformation[1].Init( 0.0f, texCoordScaleY, 0.0f, 0.0f );
			s_pShaderAPI->SetVertexShaderConstant( VERTEX_SHADER_SHADER_SPECIFIC_CONST_0, transformation[0].Base(), 2 ); 
		}
		Draw();
	}
END_SHADER
