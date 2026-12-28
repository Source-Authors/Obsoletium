//========= Copyright Valve Corporation, All rights reserved. ============//
//
// dimhotepus: Fog for the passes drawn over VertexLitGeneric and EyeRefract: emissive scroll,
// flesh interior and weapon sheen drew without fog, so their layers stayed unfogged over a
// fogged model. Same math as vertexlit_and_unlit_generic_ps2x.fxc (its CalcPixelFogFactorConst
// and BlendPixelFogConst): range or height (water) fog picked by a constant, so no new combo,
// and g_LinearFogColor from the pass's fog mode (black for the additive pass).
// blended_pass_fog_helper.h sets these registers.
//
//=============================================================================//
#ifndef BLENDED_PASS_FOG_FXC_H
#define BLENDED_PASS_FOG_FXC_H

#include "common_ps_fxc.h"
#include "shader_constant_register_map.h"

const float4 g_vBlendedPassFogParams		: register( PSREG_FOG_PARAMS );
// xyz: eye position, w: 1 height (water) fog, 0 range fog (or no fog, rigged parameters).
const float4 g_vBlendedPassEyePos_FogType	: register( PSREG_EYEPOS_SPEC_EXPONENT );

// Range and height fog in one: the shader APIs set x = 0 and z = 1 for height fog
// (SetPixelShaderFogParams), and no fog is range fog with w = 0.
float BlendedPassFogFactor( const float flWorldPosZ, const float flProjPosZ )
{
	const float4 vFogParams = g_vBlendedPassFogParams;
	const float flFogType = g_vBlendedPassEyePos_FogType.w;
	const float flDepthBelowWater = flFogType * vFogParams.y - flWorldPosZ;	// above water: negative
	const float flDepthBelowEye = flFogType * g_vBlendedPassEyePos_FogType.z - flWorldPosZ;	// above eye: negative
	// Range fog: both depths are -flWorldPosZ, so the fraction is 1.
	const float flFrac = ( flDepthBelowEye == 0 ) ? 1 : saturate( flDepthBelowWater / flDepthBelowEye );
	return saturate( min( vFogParams.z, flProjPosZ * vFogParams.w * flFrac - vFogParams.x ) );
}

// vColor is tone mapped already, as FinalOutput fogs after the tone map scale.
float3 BlendedPassFog( const float3 vColor, const float flFogFactor )
{
	// Range fog squares the factor, closer to hardware fog in the middle range.
	const float flFog = lerp( flFogFactor * flFogFactor, flFogFactor, g_vBlendedPassEyePos_FogType.w );
	return lerp( vColor, g_LinearFogColor.rgb, flFog );
}

#endif // BLENDED_PASS_FOG_FXC_H
