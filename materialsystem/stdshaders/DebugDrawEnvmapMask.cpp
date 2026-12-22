//========= Copyright Valve Corporation, All rights reserved. ============//
//
// Purpose: 
//
//===========================================================================//

#include "BaseVSShader.h"
#ifdef STDSHADER_DX11
#include "debugdrawenvmapmask_vs50.inc"
#else
#include "debugdrawenvmapmask_vs20.inc"
#endif
#include "debugdrawenvmapmask_ps20.inc"
#ifdef STDSHADER_DX11
#include "debugdrawenvmapmask_ps50.inc"
#else
#include "debugdrawenvmapmask_ps20b.inc"
#endif

// memdbgon must be the last include file in a .cpp file!!!
#include "tier0/memdbgon.h"

BEGIN_VS_SHADER_FLAGS( DebugDrawEnvmapMask, "Help for DebugDrawEnvmapMask", SHADER_NOT_EDITABLE )
			  
	BEGIN_SHADER_PARAMS
		SHADER_PARAM( SHOWALPHA, SHADER_PARAM_TYPE_INTEGER, "0", "" )
	END_SHADER_PARAMS

	SHADER_INIT_PARAMS()
	{
		SET_FLAGS2( MATERIAL_VAR2_SUPPORTS_HW_SKINNING );
	}

	SHADER_INIT
	{
	}

	SHADER_FALLBACK
	{
		if( g_pHardwareConfig->GetDXSupportLevel() < 90 )
		{
//			Assert( 0 );
			return "Wireframe";
		}
		return 0;
	}

	SHADER_DRAW
	{
		SHADOW_STATE
		{
			pShaderShadow->EnableTexture( SHADER_SAMPLER0, true );

			// Set stream format (note that this shader supports compression)
			unsigned int flags = VERTEX_POSITION | VERTEX_FORMAT_COMPRESSED;
			int nTexCoordCount = 1;
			int userDataSize = 0;
			pShaderShadow->VertexShaderVertexFormat( flags, nTexCoordCount, NULL, userDataSize );

#ifdef STDSHADER_DX11
			DECLARE_STATIC_VERTEX_SHADER( debugdrawenvmapmask_vs50 );
			SET_STATIC_VERTEX_SHADER( debugdrawenvmapmask_vs50 );
#else
			DECLARE_STATIC_VERTEX_SHADER( debugdrawenvmapmask_vs20 );
			SET_STATIC_VERTEX_SHADER( debugdrawenvmapmask_vs20 );
#endif

			if( g_pHardwareConfig->SupportsPixelShaders_2_b() )
			{
#ifdef STDSHADER_DX11
				DECLARE_STATIC_PIXEL_SHADER( debugdrawenvmapmask_ps50 );
				SET_STATIC_PIXEL_SHADER( debugdrawenvmapmask_ps50 );
#else
				DECLARE_STATIC_PIXEL_SHADER( debugdrawenvmapmask_ps20b );
				SET_STATIC_PIXEL_SHADER( debugdrawenvmapmask_ps20b );
#endif
			}
			else
			{
				DECLARE_STATIC_PIXEL_SHADER( debugdrawenvmapmask_ps20 );
				SET_STATIC_PIXEL_SHADER( debugdrawenvmapmask_ps20 );
			}
		}
		DYNAMIC_STATE
		{
			int numBones	= s_pShaderAPI->GetCurrentNumBones();

#ifdef STDSHADER_DX11
			DECLARE_DYNAMIC_VERTEX_SHADER( debugdrawenvmapmask_vs50 );
#else
			DECLARE_DYNAMIC_VERTEX_SHADER( debugdrawenvmapmask_vs20 );
#endif
			SET_DYNAMIC_VERTEX_SHADER_COMBO( SKINNING,  numBones > 0 );
			SET_DYNAMIC_VERTEX_SHADER_COMBO( COMPRESSED_VERTS, (int)vertexCompression );
#ifdef STDSHADER_DX11
			SET_DYNAMIC_VERTEX_SHADER( debugdrawenvmapmask_vs50 );
#else
			SET_DYNAMIC_VERTEX_SHADER( debugdrawenvmapmask_vs20 );
#endif

			bool bShowAlpha = params[SHOWALPHA]->GetIntValue() ? true : false;
			if( g_pHardwareConfig->SupportsPixelShaders_2_b() )
			{
#ifdef STDSHADER_DX11
				DECLARE_DYNAMIC_PIXEL_SHADER( debugdrawenvmapmask_ps50 );
#else
				DECLARE_DYNAMIC_PIXEL_SHADER( debugdrawenvmapmask_ps20b );
#endif
				SET_DYNAMIC_PIXEL_SHADER_COMBO( SHOWALPHA,  bShowAlpha );
#ifdef STDSHADER_DX11
				SET_DYNAMIC_PIXEL_SHADER( debugdrawenvmapmask_ps50 );
#else
				SET_DYNAMIC_PIXEL_SHADER( debugdrawenvmapmask_ps20b );
#endif
			}
			else
			{
				DECLARE_DYNAMIC_PIXEL_SHADER( debugdrawenvmapmask_ps20 );
				SET_DYNAMIC_PIXEL_SHADER_COMBO( SHOWALPHA,  bShowAlpha );
				SET_DYNAMIC_PIXEL_SHADER( debugdrawenvmapmask_ps20 );
			}

			BindTexture( SHADER_SAMPLER0, BASETEXTURE, FRAME );
			SetVertexShaderTextureTransform( VERTEX_SHADER_SHADER_SPECIFIC_CONST_0, BASETEXTURETRANSFORM );
		}
		Draw();
	}
END_SHADER
