//========= Copyright Valve Corporation, All rights reserved. ============//
//
// Purpose: Common pixel shader code specific to flashlights
//
// $NoKeywords: $
//
//=============================================================================//
#ifndef COMMON_FLASHLIGHT_FXC_H_
#define COMMON_FLASHLIGHT_FXC_H_

#include "common_ps_fxc.h"

// Flashlight shadow depth map access.
//
// Direct3D 9 drivers compare depth texture samples with the projected depth
// (tex2Dproj) and filter the results (NVIDIA hardware PCF).  Direct3D 10+
// needs an explicit comparison sampler instead: SM5 shaders get a Texture2D +
// SamplerComparisonState pair (shaderapidx11 binds a comparison sampler for
// depth textures), other shader models keep the Direct3D 9 code.
//
//   SHADOW_DEPTH_SAMPLER_DECLARE( name, n )   global shadow depth sampler sN.
//   SHADOW_DEPTH_SAMPLER_PARAM( name )        function parameter.
//   SHADOW_DEPTH_SAMPLER_ARG( name )          function argument.
//   SHADOW_DEPTH_COMPARE( name, uv, depth )   1 when lit (filtered).
//   SHADOW_DEPTH_FETCH( name, uv )            raw depth texel.
#if defined( SHADER_MODEL_PS_5_0 )

#define SHADOW_DEPTH_SAMPLER_DECLARE( name, n )	Texture2D name##_Depth : register( t##n ); SamplerComparisonState name : register( s##n )
#define SHADOW_DEPTH_SAMPLER_PARAM( name )		Texture2D name##_Depth, SamplerComparisonState name
#define SHADOW_DEPTH_SAMPLER_ARG( name )		name##_Depth, name
#define SHADOW_DEPTH_COMPARE( name, uv, depth )	name##_Depth.SampleCmpLevelZero( name, uv, depth )
#define SHADOW_DEPTH_FETCH( name, uv )			ShadowDepthFetch( name##_Depth, uv )

float4 ShadowDepthFetch( Texture2D tDepth, const float2 vUV )
{
	uint nWidth, nHeight;
	tDepth.GetDimensions( nWidth, nHeight );
	return tDepth.Load( int3( vUV * float2( nWidth, nHeight ), 0 ) );
}

#else

#define SHADOW_DEPTH_SAMPLER_DECLARE( name, n )	sampler name : register( s##n )
#define SHADOW_DEPTH_SAMPLER_PARAM( name )		sampler name
#define SHADOW_DEPTH_SAMPLER_ARG( name )		name
#define SHADOW_DEPTH_COMPARE( name, uv, depth )	tex2Dproj( name, float4( uv, depth, 1 ) ).x
#define SHADOW_DEPTH_FETCH( name, uv )			tex2D( name, uv )

#endif


// JasonM - TODO: remove this simpleton version
float DoShadow( SHADOW_DEPTH_SAMPLER_PARAM( DepthSampler ), float4 texCoord )
{
	const float g_flShadowBias = 0.0005f;
	float2 uoffset = float2( 0.5f/512.f, 0.0f );
	float2 voffset = float2( 0.0f, 0.5f/512.f );
	float3 projTexCoord = texCoord.xyz / texCoord.w;
	// dimhotepus: Fix float3 -> float2 truncation warning.
	float4 flashlightDepth = float4(	SHADOW_DEPTH_FETCH( DepthSampler, projTexCoord.xy + uoffset + voffset ).x,
										SHADOW_DEPTH_FETCH( DepthSampler, projTexCoord.xy + uoffset - voffset ).x,
										SHADOW_DEPTH_FETCH( DepthSampler, projTexCoord.xy - uoffset + voffset ).x,
										SHADOW_DEPTH_FETCH( DepthSampler, projTexCoord.xy - uoffset - voffset ).x	);

	float shadowed = 0.0f;
	float z = texCoord.z/texCoord.w;
	float4 dz = float4(z,z,z,z) - (flashlightDepth + float4( g_flShadowBias, g_flShadowBias, g_flShadowBias, g_flShadowBias));
	float4 shadow = float4(0.25f,0.25f,0.25f,0.25f);

	if( dz.x <= 0.0f )
		shadowed += shadow.x;
	if( dz.y <= 0.0f )
		shadowed += shadow.y;
	if( dz.z <= 0.0f )
		shadowed += shadow.z;
	if( dz.w <= 0.0f )
		shadowed += shadow.w;

	return shadowed;
}


float DoShadowNvidiaRAWZOneTap( SHADOW_DEPTH_SAMPLER_PARAM( DepthSampler ), const float4 shadowMapPos )
{
	float ooW = 1.0f / shadowMapPos.w;								// 1 / w
	float3 shadowMapCenter_objDepth = shadowMapPos.xyz * ooW;		// Do both projections at once

	float2 shadowMapCenter = shadowMapCenter_objDepth.xy;			// Center of shadow filter
	float objDepth = shadowMapCenter_objDepth.z;					// Object depth in shadow space

	float fDepth = dot(SHADOW_DEPTH_FETCH( DepthSampler, shadowMapCenter ).arg, float3(0.996093809371817670572857294849, 0.0038909914428586627756752238080039, 1.5199185323666651467481343000015e-5));

	return fDepth > objDepth;
}


float DoShadowNvidiaRAWZ( SHADOW_DEPTH_SAMPLER_PARAM( DepthSampler ), const float4 shadowMapPos )
{
	float fE = 1.0f / 512.0f;	 // Epsilon

	float ooW = 1.0f / shadowMapPos.w;								// 1 / w
	float3 shadowMapCenter_objDepth = shadowMapPos.xyz * ooW;		// Do both projections at once

	float2 shadowMapCenter = shadowMapCenter_objDepth.xy;			// Center of shadow filter
	float objDepth = shadowMapCenter_objDepth.z;					// Object depth in shadow space

	float4 vDepths;
	vDepths.x = dot(SHADOW_DEPTH_FETCH( DepthSampler, shadowMapCenter + float2(  fE,  fE ) ).arg, float3(0.996093809371817670572857294849, 0.0038909914428586627756752238080039, 1.5199185323666651467481343000015e-5));
	vDepths.y = dot(SHADOW_DEPTH_FETCH( DepthSampler, shadowMapCenter + float2( -fE,  fE ) ).arg, float3(0.996093809371817670572857294849, 0.0038909914428586627756752238080039, 1.5199185323666651467481343000015e-5));
	vDepths.z = dot(SHADOW_DEPTH_FETCH( DepthSampler, shadowMapCenter + float2(  fE, -fE ) ).arg, float3(0.996093809371817670572857294849, 0.0038909914428586627756752238080039, 1.5199185323666651467481343000015e-5));
	vDepths.w = dot(SHADOW_DEPTH_FETCH( DepthSampler, shadowMapCenter + float2( -fE, -fE ) ).arg, float3(0.996093809371817670572857294849, 0.0038909914428586627756752238080039, 1.5199185323666651467481343000015e-5));

	return dot(vDepths > objDepth.xxxx, float4(0.25, 0.25, 0.25, 0.25));
}


float DoShadowNvidiaCheap( SHADOW_DEPTH_SAMPLER_PARAM( DepthSampler ), const float4 shadowMapPos )
{
	float fTexelEpsilon = 1.0f / 1024.0f;

	float ooW = 1.0f / shadowMapPos.w;								// 1 / w
	float3 shadowMapCenter_objDepth = shadowMapPos.xyz * ooW;		// Do both projections at once

	float2 shadowMapCenter = shadowMapCenter_objDepth.xy;			// Center of shadow filter
	float objDepth = shadowMapCenter_objDepth.z;					// Object depth in shadow space

	float4 vTaps;
	vTaps.x = SHADOW_DEPTH_COMPARE( DepthSampler, shadowMapCenter + float2(  fTexelEpsilon,  fTexelEpsilon), objDepth );
	vTaps.y = SHADOW_DEPTH_COMPARE( DepthSampler, shadowMapCenter + float2( -fTexelEpsilon,  fTexelEpsilon), objDepth );
	vTaps.z = SHADOW_DEPTH_COMPARE( DepthSampler, shadowMapCenter + float2(  fTexelEpsilon, -fTexelEpsilon), objDepth );
	vTaps.w = SHADOW_DEPTH_COMPARE( DepthSampler, shadowMapCenter + float2( -fTexelEpsilon, -fTexelEpsilon), objDepth );

	return dot(vTaps, float4(0.25, 0.25, 0.25, 0.25));
}

float DoShadowNvidiaPCF3x3Box( SHADOW_DEPTH_SAMPLER_PARAM( DepthSampler ), const float4 shadowMapPos )
{
	float fTexelEpsilon = 1.0f / 1024.0f;

	float ooW = 1.0f / shadowMapPos.w;								// 1 / w
	float3 shadowMapCenter_objDepth = shadowMapPos.xyz * ooW;		// Do both projections at once

	float2 shadowMapCenter = shadowMapCenter_objDepth.xy;			// Center of shadow filter
	float objDepth = shadowMapCenter_objDepth.z;					// Object depth in shadow space

	float4 vOneTaps;
	vOneTaps.x = SHADOW_DEPTH_COMPARE( DepthSampler, shadowMapCenter + float2(  fTexelEpsilon,  fTexelEpsilon ), objDepth );
	vOneTaps.y = SHADOW_DEPTH_COMPARE( DepthSampler, shadowMapCenter + float2( -fTexelEpsilon,  fTexelEpsilon ), objDepth );
	vOneTaps.z = SHADOW_DEPTH_COMPARE( DepthSampler, shadowMapCenter + float2(  fTexelEpsilon, -fTexelEpsilon ), objDepth );
	vOneTaps.w = SHADOW_DEPTH_COMPARE( DepthSampler, shadowMapCenter + float2( -fTexelEpsilon, -fTexelEpsilon ), objDepth );
	float flOneTaps = dot( vOneTaps, float4(1.0f / 9.0f, 1.0f / 9.0f, 1.0f / 9.0f, 1.0f / 9.0f));

	float4 vTwoTaps;
	vTwoTaps.x = SHADOW_DEPTH_COMPARE( DepthSampler, shadowMapCenter + float2(  fTexelEpsilon,  0 ), objDepth );
	vTwoTaps.y = SHADOW_DEPTH_COMPARE( DepthSampler, shadowMapCenter + float2( -fTexelEpsilon,  0 ), objDepth );
	vTwoTaps.z = SHADOW_DEPTH_COMPARE( DepthSampler, shadowMapCenter + float2(  0, -fTexelEpsilon ), objDepth );
	vTwoTaps.w = SHADOW_DEPTH_COMPARE( DepthSampler, shadowMapCenter + float2(  0, -fTexelEpsilon ), objDepth );
	float flTwoTaps = dot( vTwoTaps, float4(1.0f / 9.0f, 1.0f / 9.0f, 1.0f / 9.0f, 1.0f / 9.0f));

	float flCenterTap = SHADOW_DEPTH_COMPARE( DepthSampler, shadowMapCenter, objDepth ) * (1.0f / 9.0f);

	// Sum all 9 Taps
	return flOneTaps + flTwoTaps + flCenterTap;
}


//
//	1	4	7	4	1
//	4	20	33	20	4
//	7	33	55	33	7
//	4	20	33	20	4
//	1	4	7	4	1
//
float DoShadowNvidiaPCF5x5Gaussian( SHADOW_DEPTH_SAMPLER_PARAM( DepthSampler ), const float4 shadowMapPos )
{
	float fEpsilon    = 1.0f / 512.0f;
	float fTwoEpsilon = 2.0f * fEpsilon;

	float ooW = 1.0f / shadowMapPos.w;								// 1 / w
	float3 shadowMapCenter_objDepth = shadowMapPos.xyz * ooW;		// Do both projections at once

	float2 shadowMapCenter = shadowMapCenter_objDepth.xy;			// Center of shadow filter
	float objDepth = shadowMapCenter_objDepth.z;					// Object depth in shadow space

	float4 vOneTaps;
	vOneTaps.x = SHADOW_DEPTH_COMPARE( DepthSampler, shadowMapCenter + float2(  fTwoEpsilon,  fTwoEpsilon ), objDepth );
	vOneTaps.y = SHADOW_DEPTH_COMPARE( DepthSampler, shadowMapCenter + float2( -fTwoEpsilon,  fTwoEpsilon ), objDepth );
	vOneTaps.z = SHADOW_DEPTH_COMPARE( DepthSampler, shadowMapCenter + float2(  fTwoEpsilon, -fTwoEpsilon ), objDepth );
	vOneTaps.w = SHADOW_DEPTH_COMPARE( DepthSampler, shadowMapCenter + float2( -fTwoEpsilon, -fTwoEpsilon ), objDepth );
	float flOneTaps = dot( vOneTaps, float4(1.0f / 331.0f, 1.0f / 331.0f, 1.0f / 331.0f, 1.0f / 331.0f));

	float4 vSevenTaps;
	vSevenTaps.x = SHADOW_DEPTH_COMPARE( DepthSampler, shadowMapCenter + float2(  fTwoEpsilon,  0 ), objDepth );
	vSevenTaps.y = SHADOW_DEPTH_COMPARE( DepthSampler, shadowMapCenter + float2( -fTwoEpsilon,  0 ), objDepth );
	vSevenTaps.z = SHADOW_DEPTH_COMPARE( DepthSampler, shadowMapCenter + float2(  0, -fTwoEpsilon ), objDepth );
	vSevenTaps.w = SHADOW_DEPTH_COMPARE( DepthSampler, shadowMapCenter + float2(  0, -fTwoEpsilon ), objDepth );
	float flSevenTaps = dot( vSevenTaps, float4( 7.0f / 331.0f, 7.0f / 331.0f, 7.0f / 331.0f, 7.0f / 331.0f ) );

	float4 vFourTapsA, vFourTapsB;
	vFourTapsA.x = SHADOW_DEPTH_COMPARE( DepthSampler, shadowMapCenter + float2(  fTwoEpsilon,  fEpsilon    ), objDepth );
	vFourTapsA.y = SHADOW_DEPTH_COMPARE( DepthSampler, shadowMapCenter + float2(  fEpsilon,     fTwoEpsilon ), objDepth );
	vFourTapsA.z = SHADOW_DEPTH_COMPARE( DepthSampler, shadowMapCenter + float2( -fEpsilon,     fTwoEpsilon ), objDepth );
	vFourTapsA.w = SHADOW_DEPTH_COMPARE( DepthSampler, shadowMapCenter + float2( -fTwoEpsilon,  fEpsilon    ), objDepth );
	vFourTapsB.x = SHADOW_DEPTH_COMPARE( DepthSampler, shadowMapCenter + float2( -fTwoEpsilon, -fEpsilon    ), objDepth );
	vFourTapsB.y = SHADOW_DEPTH_COMPARE( DepthSampler, shadowMapCenter + float2( -fEpsilon,    -fTwoEpsilon ), objDepth );
	vFourTapsB.z = SHADOW_DEPTH_COMPARE( DepthSampler, shadowMapCenter + float2(  fEpsilon,    -fTwoEpsilon ), objDepth );
	vFourTapsB.w = SHADOW_DEPTH_COMPARE( DepthSampler, shadowMapCenter + float2(  fTwoEpsilon, -fEpsilon    ), objDepth );
	float flFourTapsA = dot( vFourTapsA, float4( 4.0f / 331.0f, 4.0f / 331.0f, 4.0f / 331.0f, 4.0f / 331.0f ) );
	float flFourTapsB = dot( vFourTapsB, float4( 4.0f / 331.0f, 4.0f / 331.0f, 4.0f / 331.0f, 4.0f / 331.0f ) );

	float4 v20Taps;
	v20Taps.x = SHADOW_DEPTH_COMPARE( DepthSampler, shadowMapCenter + float2(  fEpsilon,  fEpsilon ), objDepth );
	v20Taps.y = SHADOW_DEPTH_COMPARE( DepthSampler, shadowMapCenter + float2( -fEpsilon,  fEpsilon ), objDepth );
	v20Taps.z = SHADOW_DEPTH_COMPARE( DepthSampler, shadowMapCenter + float2(  fEpsilon, -fEpsilon ), objDepth );
	v20Taps.w = SHADOW_DEPTH_COMPARE( DepthSampler, shadowMapCenter + float2( -fEpsilon, -fEpsilon ), objDepth );
	float fl20Taps = dot( v20Taps, float4(20.0f / 331.0f, 20.0f / 331.0f, 20.0f / 331.0f, 20.0f / 331.0f));

	float4 v33Taps;
	v33Taps.x = SHADOW_DEPTH_COMPARE( DepthSampler, shadowMapCenter + float2(  fEpsilon,  0 ), objDepth );
	v33Taps.y = SHADOW_DEPTH_COMPARE( DepthSampler, shadowMapCenter + float2( -fEpsilon,  0 ), objDepth );
	v33Taps.z = SHADOW_DEPTH_COMPARE( DepthSampler, shadowMapCenter + float2(  0, -fEpsilon ), objDepth );
	v33Taps.w = SHADOW_DEPTH_COMPARE( DepthSampler, shadowMapCenter + float2(  0, -fEpsilon ), objDepth );
	float fl33Taps = dot( v33Taps, float4(33.0f / 331.0f, 33.0f / 331.0f, 33.0f / 331.0f, 33.0f / 331.0f));

	float flCenterTap = SHADOW_DEPTH_COMPARE( DepthSampler, shadowMapCenter, objDepth ) * (55.0f / 331.0f);

	// Sum all 25 Taps
	return flOneTaps + flSevenTaps + +flFourTapsA + flFourTapsB + fl20Taps + fl33Taps + flCenterTap;
}


float DoShadowATICheap( SHADOW_DEPTH_SAMPLER_PARAM( DepthSampler ), const float4 shadowMapPos )
{
    float2 shadowMapCenter = shadowMapPos.xy/shadowMapPos.w;
	float objDepth = shadowMapPos.z / shadowMapPos.w;
	float fSampleDepth = SHADOW_DEPTH_FETCH( DepthSampler, shadowMapCenter ).x;

	objDepth = min( objDepth, 0.99999 ); //HACKHACK: On 360, surfaces at or past the far flashlight plane have an abrupt cutoff. This is temp until a smooth falloff is implemented

	return fSampleDepth > objDepth;
}


// Poisson disc, randomly rotated at different UVs
float DoShadowPoisson16Sample( SHADOW_DEPTH_SAMPLER_PARAM( DepthSampler ), sampler RandomRotationSampler, const float3 vProjCoords, const float2 vScreenPos, const float4 vShadowTweaks, bool bNvidiaHardwarePCF, bool bFetch4 )
{
	float2 vPoissonOffset[8] = { float2(  0.3475f,  0.0042f ),
								 float2(  0.8806f,  0.3430f ),
								 float2( -0.0041f, -0.6197f ),
								 float2(  0.0472f,  0.4964f ),
								 float2( -0.3730f,  0.0874f ),
								 float2( -0.9217f, -0.3177f ),
								 float2( -0.6289f,  0.7388f ),
								 float2(  0.5744f, -0.7741f ) };

	float flScaleOverMapSize = vShadowTweaks.x * 2;		// Tweak parameters to shader
	float2 vNoiseOffset = vShadowTweaks.zw;
	float4 vLightDepths = 0, accum = 0.0f;
	float2 rotOffset = 0;

	float2 shadowMapCenter = vProjCoords.xy;			// Center of shadow filter
	float objDepth = min( vProjCoords.z, 0.99999 );		// Object depth in shadow space

	// 2D Rotation Matrix setup
	float3 RMatTop = 0, RMatBottom = 0;
#if defined(SHADER_MODEL_PS_2_0) || defined(SHADER_MODEL_PS_2_B) || defined(SHADER_MODEL_PS_3_0)
	// dimhotepus: Fix float4 -> float2 truncation warning.
	RMatTop.xy = tex2D( RandomRotationSampler, cFlashlightScreenScale.xy * (vScreenPos * 0.5 + 0.5) + vNoiseOffset).xy * 2.0 - 1.0;
	RMatBottom.xy = float2(-1.0, 1.0) * RMatTop.yx;	// 2x2 rotation matrix in 4-tuple
#endif

	RMatTop *= flScaleOverMapSize;				// Scale up kernel while accounting for texture resolution
	RMatBottom *= flScaleOverMapSize;

	RMatTop.z = shadowMapCenter.x;				// To be added in d2adds generated below
	RMatBottom.z = shadowMapCenter.y;
	
	float fResult = 0.0f;

	if ( bNvidiaHardwarePCF )
	{
		rotOffset.x = dot (RMatTop.xy,    vPoissonOffset[0].xy) + RMatTop.z;
		rotOffset.y = dot (RMatBottom.xy, vPoissonOffset[0].xy) + RMatBottom.z;
		vLightDepths.x += SHADOW_DEPTH_COMPARE( DepthSampler, rotOffset, objDepth );

		rotOffset.x = dot (RMatTop.xy,    vPoissonOffset[1].xy) + RMatTop.z;
		rotOffset.y = dot (RMatBottom.xy, vPoissonOffset[1].xy) + RMatBottom.z;
		vLightDepths.y += SHADOW_DEPTH_COMPARE( DepthSampler, rotOffset, objDepth );

		rotOffset.x = dot (RMatTop.xy,    vPoissonOffset[2].xy) + RMatTop.z;
		rotOffset.y = dot (RMatBottom.xy, vPoissonOffset[2].xy) + RMatBottom.z;
		vLightDepths.z += SHADOW_DEPTH_COMPARE( DepthSampler, rotOffset, objDepth );

		rotOffset.x = dot (RMatTop.xy,    vPoissonOffset[3].xy) + RMatTop.z;
		rotOffset.y = dot (RMatBottom.xy, vPoissonOffset[3].xy) + RMatBottom.z;
		vLightDepths.w += SHADOW_DEPTH_COMPARE( DepthSampler, rotOffset, objDepth );

		rotOffset.x = dot (RMatTop.xy,    vPoissonOffset[4].xy) + RMatTop.z;
		rotOffset.y = dot (RMatBottom.xy, vPoissonOffset[4].xy) + RMatBottom.z;
		vLightDepths.x += SHADOW_DEPTH_COMPARE( DepthSampler, rotOffset, objDepth );

		rotOffset.x = dot (RMatTop.xy,    vPoissonOffset[5].xy) + RMatTop.z;
		rotOffset.y = dot (RMatBottom.xy, vPoissonOffset[5].xy) + RMatBottom.z;
		vLightDepths.y += SHADOW_DEPTH_COMPARE( DepthSampler, rotOffset, objDepth );

		rotOffset.x = dot (RMatTop.xy,    vPoissonOffset[6].xy) + RMatTop.z;
		rotOffset.y = dot (RMatBottom.xy, vPoissonOffset[6].xy) + RMatBottom.z;
		vLightDepths.z += SHADOW_DEPTH_COMPARE( DepthSampler, rotOffset, objDepth );

		rotOffset.x = dot (RMatTop.xy,    vPoissonOffset[7].xy) + RMatTop.z;
		rotOffset.y = dot (RMatBottom.xy, vPoissonOffset[7].xy) + RMatBottom.z;
		vLightDepths.w += SHADOW_DEPTH_COMPARE( DepthSampler, rotOffset, objDepth );

		// dimhotepus: 8 taps, two per component: average with 1/8 as the ATI paths
		// below do. Was 1/4, giving 0..2: soft shadow edges half as wide, and eyes /
		// teeth, which do not saturate the shadow term, twice as bright when lit.
		fResult = dot( vLightDepths, float4( 0.125, 0.125, 0.125, 0.125 ) );
	}
	else if ( bFetch4 )
	{
/*

TODO: Fix this contact hardening stuff

		float flNumCloserSamples = 1;
		float flAccumulatedCloserSamples = objDepth;
		float4 vBlockerDepths;

		// First, search for blockers
		for( int j=0; j<8; j++ )
		{
			rotOffset.x = dot (RMatTop.xy,    vPoissonOffset[j].xy) + RMatTop.z;
			rotOffset.y = dot (RMatBottom.xy, vPoissonOffset[j].xy) + RMatBottom.z;
			vBlockerDepths = SHADOW_DEPTH_FETCH( DepthSampler, rotOffset.xy );

			// Which samples are closer than the pixel we're rendering?
			float4 vCloserSamples = (vBlockerDepths < objDepth.xxxx );				// Binary comparison results
			flNumCloserSamples += dot( vCloserSamples, float4(1, 1, 1, 1) );		// How many samples are closer than receiver?
			flAccumulatedCloserSamples += dot (vCloserSamples, vBlockerDepths );	// Total depths from samples closer than receiver
		}

		float flBlockerDepth = flAccumulatedCloserSamples / flNumCloserSamples;
		float flContactHardeningScale = (objDepth - flBlockerDepth) / flBlockerDepth;

		// Scale the kernel
		RMatTop.xy    *= flContactHardeningScale;
		RMatBottom.xy *= flContactHardeningScale;
*/

		for( int i=0; i<8; i++ )
		{
			rotOffset.x = dot (RMatTop.xy,    vPoissonOffset[i].xy) + RMatTop.z;
			rotOffset.y = dot (RMatBottom.xy, vPoissonOffset[i].xy) + RMatBottom.z;
			vLightDepths = SHADOW_DEPTH_FETCH( DepthSampler, rotOffset.xy );
			accum += (vLightDepths > objDepth.xxxx);
		}

		fResult = dot( accum, float4( 1.0f/32.0f, 1.0f/32.0f, 1.0f/32.0f, 1.0f/32.0f) );
	}
	else	// ATI vanilla hardware shadow mapping
	{
		for( int i=0; i<2; i++ )
		{
			rotOffset.x = dot (RMatTop.xy,    vPoissonOffset[4*i+0].xy) + RMatTop.z;
			rotOffset.y = dot (RMatBottom.xy, vPoissonOffset[4*i+0].xy) + RMatBottom.z;
			vLightDepths.x = SHADOW_DEPTH_FETCH( DepthSampler, rotOffset.xy ).x;

			rotOffset.x = dot (RMatTop.xy,    vPoissonOffset[4*i+1].xy) + RMatTop.z;
			rotOffset.y = dot (RMatBottom.xy, vPoissonOffset[4*i+1].xy) + RMatBottom.z;
			vLightDepths.y = SHADOW_DEPTH_FETCH( DepthSampler, rotOffset.xy ).x;

			rotOffset.x = dot (RMatTop.xy,    vPoissonOffset[4*i+2].xy) + RMatTop.z;
			rotOffset.y = dot (RMatBottom.xy, vPoissonOffset[4*i+2].xy) + RMatBottom.z;
			vLightDepths.z = SHADOW_DEPTH_FETCH( DepthSampler, rotOffset.xy ).x;

			rotOffset.x = dot (RMatTop.xy,    vPoissonOffset[4*i+3].xy) + RMatTop.z;
			rotOffset.y = dot (RMatBottom.xy, vPoissonOffset[4*i+3].xy) + RMatBottom.z;
			vLightDepths.w = SHADOW_DEPTH_FETCH( DepthSampler, rotOffset.xy ).x;

			accum += (vLightDepths > objDepth.xxxx);
		}

		fResult = dot( accum, float4( 0.125, 0.125, 0.125, 0.125) );
	}

	return fResult;
}

float DoFlashlightShadow( SHADOW_DEPTH_SAMPLER_PARAM( DepthSampler ), sampler RandomRotationSampler, float3 vProjCoords, float2 vScreenPos, int nShadowLevel, float4 vShadowTweaks, bool bAllowHighQuality )
{
	float flShadow = 1.0f;

	if( nShadowLevel == NVIDIA_PCF_POISSON )
		flShadow = DoShadowPoisson16Sample( SHADOW_DEPTH_SAMPLER_ARG( DepthSampler ), RandomRotationSampler, vProjCoords, vScreenPos, vShadowTweaks, true, false );
	else if( nShadowLevel == ATI_NOPCF )
		flShadow = DoShadowPoisson16Sample( SHADOW_DEPTH_SAMPLER_ARG( DepthSampler ), RandomRotationSampler, vProjCoords, vScreenPos, vShadowTweaks, false, false );
	else if( nShadowLevel == ATI_NO_PCF_FETCH4 )
		flShadow = DoShadowPoisson16Sample( SHADOW_DEPTH_SAMPLER_ARG( DepthSampler ), RandomRotationSampler, vProjCoords, vScreenPos, vShadowTweaks, false, true );

	return flShadow;
}

float3 SpecularLight( const float3 vWorldNormal, const float3 vLightDir, const float fSpecularExponent,
					  const float3 vEyeDir, const bool bDoSpecularWarp, in sampler specularWarpSampler, float fFresnel )
{
	float3 result = float3(0.0f, 0.0f, 0.0f);

	//float3 vReflect = reflect( -vEyeDir, vWorldNormal );
	float3 vReflect = 2 * vWorldNormal * dot( vWorldNormal , vEyeDir ) - vEyeDir; // Reflect view through normal
	float3 vSpecular = saturate(dot( vReflect, vLightDir ));		// L.R	(use half-angle instead?)
	vSpecular = pow( vSpecular.x, fSpecularExponent );				// Raise to specular power

	// Optionally warp as function of scalar specular and fresnel
	// dimhotepus: Fix float4 -> float3 truncation warning.
	if ( bDoSpecularWarp )
		vSpecular *= tex2D( specularWarpSampler, float2(vSpecular.x, fFresnel) ).xyz; // Sample at { (L.R)^k, fresnel }

	return vSpecular;
}

void DoSpecularFlashlight( float3 flashlightPos, float3 worldPos, float4 flashlightSpacePosition, float3 worldNormal,  
					float3 attenuationFactors, float farZ, sampler FlashlightSampler, SHADOW_DEPTH_SAMPLER_PARAM( FlashlightDepthSampler ), sampler RandomRotationSampler,
					int nShadowLevel, bool bDoShadows, bool bAllowHighQuality, const float2 vScreenPos, const float fSpecularExponent, const float3 vEyeDir,
					const bool bDoSpecularWarp, sampler specularWarpSampler, float fFresnel, float4 vShadowTweaks,

					// Outputs of this shader...separate shadowed diffuse and specular from the flashlight
					out float3 diffuseLighting, out float3 specularLighting )
{
	float3 vProjCoords = flashlightSpacePosition.xyz / flashlightSpacePosition.w;
	// dimhotepus: Fix float3,2 truncation warnings.
	float3 flashlightColor = tex2D( FlashlightSampler, vProjCoords.xy ).xyz;

#if defined(SHADER_MODEL_PS_2_0) || defined(SHADER_MODEL_PS_2_B) || defined(SHADER_MODEL_PS_3_0)
	flashlightColor *= cFlashlightColor.xyz;						// Flashlight color
#endif

	float3 delta = flashlightPos - worldPos;
	float3 L = normalize( delta );
	float distSquared = dot( delta, delta );
	float dist = sqrt( distSquared );

	float endFalloffFactor = RemapValClamped( dist, farZ, 0.6f * farZ, 0.0f, 1.0f );

	// Attenuation for light and to fade out shadow over distance
	float fAtten = saturate( dot( attenuationFactors, float3( 1.0f, 1.0f/dist, 1.0f/distSquared ) ) );

	// Shadowing and coloring terms
#if (defined(SHADER_MODEL_PS_2_B) || defined(SHADER_MODEL_PS_3_0))
	if ( bDoShadows )
	{
		float flShadow = DoFlashlightShadow( SHADOW_DEPTH_SAMPLER_ARG( FlashlightDepthSampler ), RandomRotationSampler, vProjCoords, vScreenPos, nShadowLevel, vShadowTweaks, bAllowHighQuality );
		float flAttenuated = lerp( flShadow, 1.0f, vShadowTweaks.y );	// Blend between fully attenuated and not attenuated
		flShadow = saturate( lerp( flAttenuated, flShadow, fAtten ) );	// Blend between shadow and above, according to light attenuation
		flashlightColor *= flShadow;									// Shadow term
	}
#endif

	diffuseLighting = fAtten;
#if defined(SHADER_MODEL_PS_2_0) || defined(SHADER_MODEL_PS_2_B) || defined(SHADER_MODEL_PS_3_0)
		diffuseLighting *= saturate( dot( L.xyz, worldNormal.xyz ) + flFlashlightNoLambertValue ); // Lambertian term
#else
		diffuseLighting *= saturate( dot( L.xyz, worldNormal.xyz ) ); // Lambertian (not Half-Lambert) term
#endif
	diffuseLighting *= flashlightColor;
	diffuseLighting *= endFalloffFactor;

	// Specular term (masked by diffuse)
	specularLighting = diffuseLighting * SpecularLight ( worldNormal, L, fSpecularExponent, vEyeDir, bDoSpecularWarp, specularWarpSampler, fFresnel );

	// dimhotepus: Behind the light, w <= 0, the projection flips and lit a mirrored
	// spot there. w == 0 divides by 0: select, which drops a NaN, not multiply.
	const bool bInFrontOfLight = flashlightSpacePosition.w > 0.0f;
	diffuseLighting = bInFrontOfLight ? diffuseLighting : float3( 0.0f, 0.0f, 0.0f );
	specularLighting = bInFrontOfLight ? specularLighting : float3( 0.0f, 0.0f, 0.0f );
}

// Diffuse only version
float3 DoFlashlight( float3 flashlightPos, float3 worldPos, float4 flashlightSpacePosition, float3 worldNormal, 
					float3 attenuationFactors, float farZ, sampler FlashlightSampler, SHADOW_DEPTH_SAMPLER_PARAM( FlashlightDepthSampler ),
					sampler RandomRotationSampler, int nShadowLevel, bool bDoShadows, bool bAllowHighQuality,
					const float2 vScreenPos, bool bClip, float4 vShadowTweaks = float4(3/1024.0f, 0.0005f, 0.0f, 0.0f), bool bHasNormal = true )
{
	float3 vProjCoords = flashlightSpacePosition.xyz / flashlightSpacePosition.w;
	// dimhotepus: Fix float3,2 truncation warnings.
	float3 flashlightColor = tex2D( FlashlightSampler, vProjCoords.xy ).xyz;

#if defined(SHADER_MODEL_PS_2_0) || defined(SHADER_MODEL_PS_2_B) || defined(SHADER_MODEL_PS_3_0)
	flashlightColor *= cFlashlightColor.xyz;						// Flashlight color
#endif

	float3 delta = flashlightPos - worldPos;
	float3 L = normalize( delta );
	float distSquared = dot( delta, delta );
	float dist = sqrt( distSquared );

	float endFalloffFactor = RemapValClamped( dist, farZ, 0.6f * farZ, 0.0f, 1.0f );

	// Attenuation for light and to fade out shadow over distance
	float fAtten = saturate( dot( attenuationFactors, float3( 1.0f, 1.0f/dist, 1.0f/distSquared ) ) );

	// Shadowing and coloring terms
#if (defined(SHADER_MODEL_PS_2_B) || defined(SHADER_MODEL_PS_3_0))
	if ( bDoShadows )
	{
		float flShadow = DoFlashlightShadow( SHADOW_DEPTH_SAMPLER_ARG( FlashlightDepthSampler ), RandomRotationSampler, vProjCoords, vScreenPos, nShadowLevel, vShadowTweaks, bAllowHighQuality );
		float flAttenuated = lerp( flShadow, 1.0f, vShadowTweaks.y );	// Blend between fully attenuated and not attenuated
		flShadow = saturate( lerp( flAttenuated, flShadow, fAtten ) );	// Blend between shadow and above, according to light attenuation
		flashlightColor *= flShadow;									// Shadow term
	}
#endif

	float3 diffuseLighting = fAtten;

	float flLDotWorldNormal;
	if ( bHasNormal )
	{
		flLDotWorldNormal = dot( L.xyz, worldNormal.xyz );
	}
	else
	{
		flLDotWorldNormal = 1.0f;
	}

#if defined(SHADER_MODEL_PS_2_0) || defined(SHADER_MODEL_PS_2_B) || defined(SHADER_MODEL_PS_3_0)
	diffuseLighting *= saturate( flLDotWorldNormal + flFlashlightNoLambertValue ); // Lambertian term
#else
	diffuseLighting *= saturate( flLDotWorldNormal ); // Lambertian (not Half-Lambert) term
#endif

	diffuseLighting *= flashlightColor;
	diffuseLighting *= endFalloffFactor;

	// dimhotepus: Unlit behind the light, see DoSpecularFlashlight.
	return flashlightSpacePosition.w > 0.0f ? diffuseLighting : float3( 0.0f, 0.0f, 0.0f );
}

#endif //#ifndef COMMON_FLASHLIGHT_FXC_H_
