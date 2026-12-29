//========= Copyright Valve Corporation, All rights reserved. ============//
//
// dimhotepus: $dilation of the legacy Eyes shader, for its base and flashlight passes. Valve's
// code for it was commented out (and grew the iris map, so it shrank the pupil). 0: no change,
// 1: the pupil about 1.8 times as wide. Inside the iris the map is read nearer its center; the
// iris edge and what lies outside it stay put. ps_2_b and later, as EyeRefract dilates.
// eyes_dx8_dx9_helper.cpp sets the dilation (mat_eyes_dilation).
//
//=============================================================================//
#ifndef EYES_DILATION_FXC_H
#define EYES_DILATION_FXC_H

float2 EyesDilateIrisTexCoord( const float2 vIrisTexCoord, const float flDilation )
{
	// Valve's iris maps: pupil and iris centered, the iris edge 0.8 from the center in -1..1.
	const float2 vCentered = vIrisTexCoord * 2.0f - 1.0f;
	const float flDilatability = saturate( 0.8f - length( vCentered ) );
	// Back to 0..1. 1 - dilation * dilatability stays above 0.2, so the map stays in order.
	return vCentered * ( 0.5f - 0.5f * saturate( flDilation ) * flDilatability ) + 0.5f;
}

#endif // EYES_DILATION_FXC_H
