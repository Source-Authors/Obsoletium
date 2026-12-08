//========= Copyright Valve Corporation, All rights reserved. ============//
//
// Purpose: - defines SIMD "structure of arrays" classes and functions.
//
//===========================================================================//
#ifndef SSEQUATMATH_H
#define SSEQUATMATH_H

#include "ssemath.h"

#include <cfloat>  // FLT_MIN

// If you compile assuming the presence of SSE2, the MSVC will abandon
// the traditional x87 FPU operations altogether and make everything use
// the SSE2 registers, which lessens this problem a little.

// dimhotepus: Enable SSE quaternions as we use SSE2+ for all code.
#define ALLOW_SIMD_QUATERNION_MATH 1

//---------------------------------------------------------------------
// Load/store quaternions
//---------------------------------------------------------------------

#if ALLOW_SIMD_QUATERNION_MATH

// Using STDC or SSE
[[nodiscard]] FORCEINLINE fltx4 XM_CALLCONV LoadAlignedSIMD( const QuaternionAligned & pSIMD )
{
	return DirectX::XMLoadFloat4A( pSIMD.XmBase() );
}

[[nodiscard]] FORCEINLINE fltx4 XM_CALLCONV LoadAlignedSIMD( const QuaternionAligned * RESTRICT pSIMD )
{
	return DirectX::XMLoadFloat4A( pSIMD->XmBase() );
}

FORCEINLINE void XM_CALLCONV StoreAlignedSIMD( QuaternionAligned * RESTRICT pSIMD, fltx4 a )
{
	DirectX::XMStoreFloat4A( pSIMD->XmBase(), a );
}

//---------------------------------------------------------------------
// Make sure quaternions are within 180 degrees of one another, if not, reverse q
//---------------------------------------------------------------------
[[nodiscard]] FORCEINLINE fltx4 XM_CALLCONV QuaternionAlignSIMD( fltx4 p, fltx4 q )
{
	// decide if one of the quaternions is backwards
	// dimhotepus: |p-q|^2 > |p+q|^2 is exactly p.q < 0 (difference is -4 p.q), so one dot product
	// instead of sub, add and two dots; flip q by xoring the sign bit under the mask instead of
	// negate + select.
	const fltx4 backwards = CmpLtSIMD( Dot4SIMD( p, q ), Four_Zeros );
	return XorSIMD( q, AndSIMD( backwards, DirectX::g_XMNegativeZero ) );
}

//---------------------------------------------------------------------
// Normalize Quaternion
//---------------------------------------------------------------------
#if USE_STDC_FOR_SIMD

[[nodiscard]] FORCEINLINE fltx4 XM_CALLCONV QuaternionNormalizeSIMD( const fltx4 &q )
{
	fltx4 radius, result;
	radius = Dot4SIMD( q, q );

	if ( SubFloat( radius, 0 ) ) // > FLT_EPSILON && ((radius < 1.0f - 4*FLT_EPSILON) || (radius > 1.0f + 4*FLT_EPSILON))
	{
		float iradius = 1.0f / sqrtf( SubFloat( radius, 0 ) );
		result = ReplicateX4( iradius );
		result = MulSIMD( result, q );
		return result;
	}
	return q;
}

#else

[[nodiscard]] FORCEINLINE fltx4 XM_CALLCONV QuaternionNormalizeSIMD( fltx4 q )
{
	// dimhotepus: Branchless, and no 1/sqrt(0): the squared radius is clamped to at least FLT_MIN
	// (one max) before the reciprocal sqrt, so there is no inf, no inf * 0 = NaN and no divide-by-zero /
	// invalid FP exception (traps under FPExceptionEnabler; the scalar _XM_NO_INTRINSICS_
	// estimate is a real 1/sqrt). Such q are returned unchanged, as before for q == 0. The old
	// early "q == 0" return missed q != 0 whose square underflows (|q| < ~1e-19), which
	// produced inf/NaN.
	const fltx4 radiusSq = DirectX::XMVector4Dot( q, q );
	const fltx4 minRadiusSq = DirectX::XMVectorReplicate( FLT_MIN );
	const fltx4 tinyMask = DirectX::XMVectorLess( radiusSq, minRadiusSq );
	const fltx4 safeRadiusSq = DirectX::XMVectorMax( radiusSq, minRadiusSq );
	const fltx4 result = DirectX::XMVectorMultiply( ReciprocalSqrtSIMD( safeRadiusSq ), q );
	return MaskedAssign( tinyMask, q, result );	// if radius was ~0, just return q
	// dimhotepus: DirectX behavior differs here. Returns infinity quaternion when radius is 0.
	// return DirectX::XMQuaternionNormalize( q );
}

#endif


//---------------------------------------------------------------------
// 0.0 returns p, 1.0 return q.
//---------------------------------------------------------------------
[[nodiscard]] FORCEINLINE fltx4 XM_CALLCONV QuaternionBlendNoAlignSIMD( fltx4 p, fltx4 q, float t )
{
	fltx4 sclq = DirectX::XMVectorReplicate( t ); //-V2002
	fltx4 sclp = DirectX::XMVectorSubtract( Four_Ones, sclq );
	fltx4 result = DirectX::XMVectorMultiply( sclp, p );
	result = DirectX::XMVectorMultiplyAdd( sclq, q, result );
	return QuaternionNormalizeSIMD( result );
}


//---------------------------------------------------------------------
// Blend Quaternions
//---------------------------------------------------------------------
[[nodiscard]] FORCEINLINE fltx4 XM_CALLCONV QuaternionBlendSIMD( fltx4 p, fltx4 q, float t )
{
	// decide if one of the quaternions is backwards
	fltx4 q2 = QuaternionAlignSIMD( p, q );
	fltx4 result = QuaternionBlendNoAlignSIMD( p, q2, t );
	return result;
}


//---------------------------------------------------------------------
// Multiply Quaternions
//---------------------------------------------------------------------

// SSE and STDC
[[nodiscard]] FORCEINLINE fltx4 XM_CALLCONV QuaternionMultSIMD( fltx4 p, fltx4 q )
{
	// decide if one of the quaternions is backwards
	fltx4 q1 = QuaternionAlignSIMD( p, q );

	// Yep, q1, then p.
	return DirectX::XMQuaternionMultiply( q1, p );
}

//---------------------------------------------------------------------
// Quaternion scale
//---------------------------------------------------------------------

// SSE and STDC
[[nodiscard]] FORCEINLINE fltx4 XM_CALLCONV QuaternionScaleSIMD( fltx4 p, float t )
{
	// FIXME: nick, this isn't overly sensitive to accuracy, and it may be faster to 
	// use the cos part (w) of the quaternion (sin(omega)*N,cos(omega)) to figure the new scale.
	//float sinom = sqrtf( SubFloat( p, 0 ) * SubFloat( p, 0 ) + SubFloat( p, 1 ) * SubFloat( p, 1 ) + SubFloat( p, 2 ) * SubFloat( p, 2 ) );
	//sinom = min( sinom, 1.f );

	//float sinsom = sinf( asinf( sinom ) * t );

	//t = sinsom / (sinom + FLT_EPSILON);

	//fltx4 q;
	//SubFloat( q, 0 ) = t * SubFloat( p, 0 );
	//SubFloat( q, 1 ) = t * SubFloat( p, 1 );
	//SubFloat( q, 2 ) = t * SubFloat( p, 2 );

	//// rescale rotation
	//float r = 1.0f - sinsom * sinsom;

	//// Assert( r >= 0 );
	//if (r < 0.0f) 
	//	r = 0.0f;
	//r = sqrtf( r );

	//// keep sign of rotation
	//SubFloat( q, 3 ) = fsel( SubFloat( p, 3 ), r, -r );
	//return q;

	// dimhotepus: More SSE below.

	// FIXME: nick, this isn't overly sensitive to accuracy, and it may be faster to 
	// use the cos part (w) of the quaternion (sin(omega)*N,cos(omega)) to figure the new scale.
	fltx4 sinom = DirectX::XMVectorMin( DirectX::XMVectorSqrt( DirectX::XMVector3Dot( p, p ) ), DirectX::g_XMOne );
	fltx4 sinsom = DirectX::XMVectorSin( DirectX::XMVectorScale( DirectX::XMVectorASin( sinom ), t ) );
	
	fltx4 tvec = DirectX::XMVectorDivide( sinsom, DirectX::XMVectorAdd( sinom, DirectX::g_XMEpsilon ) );
	fltx4 q = DirectX::XMVectorMultiply( tvec, p );
	
	// rescale rotation
	fltx4 rr = DirectX::XMVectorSubtract( DirectX::g_XMOne, DirectX::XMVectorMultiply( sinsom, sinsom ) );
	
	// Assert( rr >= 0 );
	rr = DirectX::XMVectorSqrt
	(
		MaskedAssign
		(
			DirectX::XMVectorLess( rr, DirectX::g_XMZero ),
			DirectX::g_XMZero,
			rr
		)
	);
	
	fltx4 sign = DirectX::XMVectorSwizzle
	<
		DirectX::XM_SWIZZLE_W,
		DirectX::XM_SWIZZLE_W,
		DirectX::XM_SWIZZLE_W,
		DirectX::XM_SWIZZLE_W
	>
	(
		MaskedAssign
		(
			DirectX::XMVectorGreaterOrEqual( p, DirectX::g_XMZero ),
			rr,
			DirectX::XMVectorNegate( rr )
		)
	);
	
	// keep sign of rotation
	q = DirectX::XMVectorPermute
	<
		DirectX::XM_PERMUTE_0X,
		DirectX::XM_PERMUTE_0Y,
		DirectX::XM_PERMUTE_0Z,
		DirectX::XM_PERMUTE_1X
	>( q, sign );
	
	return q;
}


//-----------------------------------------------------------------------------
// Quaternion sphereical linear interpolation
//-----------------------------------------------------------------------------

// SSE and STDC
[[nodiscard]] FORCEINLINE fltx4 XM_CALLCONV QuaternionSlerpNoAlignSIMD( fltx4 p, fltx4 q, float t )
{
	// 0.0 returns p, 1.0 return q.
	// dimhotepus: Dot product stays splatted in a register; only lane X goes to scalar for the branches.
	const fltx4 dot = DirectX::XMVector4Dot( p, q );
	const float cosom = DirectX::XMVectorGetX( dot ); //-V2002

	// dimhotepus: Thresholds were +-0.099999 instead of +-0.999999 (scalar original: 1 +- cosom > 1e-6).
	// Rotations closer than ~84 degrees used plain lerp (not unit length), dots below -0.1 took the
	// "opposite quaternions" branch and returned a wrong rotation. QuaternionSlerp() uses this.
	if ( cosom > -0.999999f )
	{
		if ( 0.999999f > cosom )
		{
#if defined(_XM_NO_INTRINSICS_)
			// dimhotepus: Without SIMD, XMVectorSin/ACos run sinf/acosf per lane (4 + 4 calls), so
			// stay scalar: 1 acosf + 3 sinf.
			const float omega = acosf( cosom );
			const float tom = t * omega;
			const float invSinom = 1.0f / sinf( omega );
			const fltx4 scales = DirectX::XMVectorSet( 0.0f, sinf( omega - tom ) * invSinom, sinf( tom ) * invSinom, 0.0f );
#else
			// dimhotepus: One vector acos + one vector sin (SSE/NEON polynomials) instead of acosf + 3 sinf:
			// angles = omega * ( 1, 1 - t, t, 0 ) -> sines = ( sin(omega), sin(omega - t*omega), sin(t*omega), 0 ),
			// then one divide by splatted sin(omega) yields both scales. Same accuracy as the libm version.
			const fltx4 omega = DirectX::XMVectorACos( dot );
			const fltx4 angles = DirectX::XMVectorMultiply( omega, DirectX::XMVectorSet( 1.0f, 1.0f - t, t, 0.0f ) );
			const fltx4 sines = DirectX::XMVectorSin( angles );
			const fltx4 scales = DirectX::XMVectorDivide( sines, DirectX::XMVectorSplatX( sines ) );
#endif

			return DirectX::XMVectorMultiplyAdd( p, DirectX::XMVectorSplatY( scales ),
				DirectX::XMVectorMultiply( q, DirectX::XMVectorSplatZ( scales ) ) );
		}

		// dimhotepus: Nearly parallel: lerp, p * (1 - t) + q * t in one multiply-add.
		return DirectX::XMVectorMultiplyAdd( p, DirectX::XMVectorReplicate( 1.0f - t ),
			DirectX::XMVectorScale( q, t ) );
	}

	// Nearly opposite: blend p with the perpendicular quaternion ( -q.y, q.x, -q.w, q.z ).
	// dimhotepus: Swizzle + sign flip in registers instead of 3 SubFloat lane writes (store/reload),
	// and sin(pi/2 - tt) == cos(tt), so a single sincos instead of 2 sinf.
	static constexpr DirectX::XMVECTORF32 kPerpSigns = { { { -1.0f, 1.0f, -1.0f, 1.0f } } };
	const fltx4 perp = DirectX::XMVectorMultiply(
		DirectX::XMVectorSwizzle<DirectX::XM_SWIZZLE_Y, DirectX::XM_SWIZZLE_X, DirectX::XM_SWIZZLE_W, DirectX::XM_SWIZZLE_Z>( q ),
		kPerpSigns );

	float sclq, sclp;
	DirectX::XMScalarSinCos( &sclq, &sclp, t * ( 0.5f * M_PI_F ) );

	const fltx4 result = DirectX::XMVectorMultiplyAdd( p, DirectX::XMVectorReplicate( sclp ),
		DirectX::XMVectorScale( perp, sclq ) );

	// w is not blended (Valve original): w = q.z == perp.w.
	return DirectX::XMVectorPermute
	<
		DirectX::XM_PERMUTE_0X,
		DirectX::XM_PERMUTE_0Y,
		DirectX::XM_PERMUTE_0Z,
		DirectX::XM_PERMUTE_1W
	>( result, perp );
}


[[nodiscard]] FORCEINLINE fltx4 XM_CALLCONV QuaternionSlerpSIMD( fltx4 p, fltx4 q, float t )
{
	fltx4 q2 = QuaternionAlignSIMD( p, q );
	fltx4 result = QuaternionSlerpNoAlignSIMD( p, q2, t );
	return result;
}


#endif // ALLOW_SIMD_QUATERNION_MATH

#endif // SSEQUATMATH_H

