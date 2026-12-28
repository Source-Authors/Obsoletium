//========= Copyright Valve Corporation, All rights reserved. ============//
//
// dimhotepus: Fog for the passes drawn over VertexLitGeneric and EyeRefract: emissive scroll,
// flesh interior and weapon sheen. The snapshot sets the fog mode (FogToBlack for the
// additive pass, FogToFogColor for the blended ones), the dynamic state these constants for
// blended_pass_fog_fxc.h, as VertexLitGeneric fogs its base pass.
//
//=============================================================================//
#ifndef BLENDED_PASS_FOG_HELPER_H
#define BLENDED_PASS_FOG_HELPER_H
#ifdef _WIN32
#pragma once
#endif

#include <atomic>
#include "BaseVSShader.h"
#include "convar.h"
#include "cpp_shader_constant_register_map.h"

// The fog registers blended_pass_fog_fxc.h reads. SpriteCard fogs with them too.
inline void SetConstantFogRegisters( IShaderDynamicAPI *pShaderAPI )
{
	pShaderAPI->SetPixelShaderFogParams( PSREG_FOG_PARAMS );

	float vEyePos_FogType[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
	pShaderAPI->GetWorldSpaceCameraPosition( vEyePos_FogType );
	// 1: height (water) fog, 0: range fog (no fog is range fog with rigged parameters).
	vEyePos_FogType[3] = ( pShaderAPI->GetPixelFogCombo() == 1 ) ? 1.0f : 0.0f;
	pShaderAPI->SetPixelShaderConstant( PSREG_EYEPOS_SPEC_EXPONENT, vEyePos_FogType, 1 );
}

#if !defined( STDSHADER_DX11 )
// DX9 with r_pixelfog 0 fogs with hardware range fog, which takes the FOG output of the vertex
// shader. Shaders built before a fog fix do not write it, so they draw fully fogged. Old and
// new shaders look the same from here: pMessage once per bWarned.
// No hardware fog with float HDR (ApplyFogMode) or $nofog (FogTo* disable fog): no warning.
inline void WarnHardwareFogNeedsNewShaders( IShaderDynamicAPI *pShaderAPI, IMaterialVar **params,
	std::atomic_bool &bWarned, const char *pMessage )
{
	static ConVarRef r_pixelfog( "r_pixelfog", true );
	if ( !IsPosix() && r_pixelfog.IsValid() && !r_pixelfog.GetBool() &&
		( pShaderAPI->GetSceneFogMode() == MATERIAL_FOG_LINEAR ) &&
		( g_pHardwareConfig->GetHDRType() != HDR_TYPE_FLOAT ) &&
		!IS_FLAG_SET( MATERIAL_VAR_NOFOG ) &&
		!bWarned.exchange( true, std::memory_order_relaxed ) )
	{
		Warning( "%s", pMessage );
	}
}
#endif

// params: only DX9 reads it (the warning).
inline void SetBlendedPassFogConstants( IShaderDynamicAPI *pShaderAPI, [[maybe_unused]] IMaterialVar **params )
{
	SetConstantFogRegisters( pShaderAPI );

#if !defined( STDSHADER_DX11 )
	static std::atomic_bool s_bWarned{ false };
	WarnHardwareFogNeedsNewShaders( pShaderAPI, params, s_bWarned,
		"r_pixelfog 0: emissive scroll, flesh interior and sheen layers need shaders built with their fog fix; older shaders draw these layers fully fogged.\n" );
#endif
}

#endif // BLENDED_PASS_FOG_HELPER_H
