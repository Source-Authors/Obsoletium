//========= Copyright Valve Corporation, All rights reserved. ============//
//
// Purpose: 
//
//=====================================================================================//

#ifndef SE_PUBLIC_MATHLIB_MATH_PFNS_H_
#define SE_PUBLIC_MATHLIB_MATH_PFNS_H_

#include <DirectXMath.h>
// dimhotepus: <intrin.h> is MSVC-only. DirectXMath already pulls in the right
// intrinsic headers for the target (SSE/NEON/none), so nothing else is needed.

namespace details
{

// dimhotepus: Previous NEON path used sse2neon helpers (vreinterpretq_m128_f32
// etc.) which are never defined, and the no-intrinsics path used MSVC-only
// __m128::m128_f32. Neither compiled on arm64 / RISC-V. Use DirectXMath's own
// portable primitives instead: they map to _mm_sqrt_ps / _mm_rsqrt_ps on SSE,
// vsqrtq_f32 / vrsqrteq_f32 on NEON and sqrtf on scalar targets.
[[nodiscard]] inline DirectX::XMVECTOR XM_CALLCONV SSE_Sqrt_PS( DirectX::FXMVECTOR in )
{
	return DirectX::XMVectorSqrt( in );
}

// Square root of x lane, y/z/w copied from in.
[[nodiscard]] inline DirectX::XMVECTOR XM_CALLCONV SSE_Sqrt_SS( DirectX::FXMVECTOR in )
{
#if defined(_XM_SSE_INTRINSICS_)
	return _mm_sqrt_ss( in );
#else
	return DirectX::XMVectorSelect( in, DirectX::XMVectorSqrt( in ), DirectX::g_XMSelect1000 );
#endif
}

// Approximate reciprocal square root of all lanes.
[[nodiscard]] inline DirectX::XMVECTOR XM_CALLCONV SSE_RSqrt_PS( DirectX::FXMVECTOR in )
{
	return DirectX::XMVectorReciprocalSqrtEst( in );
}

// Approximate reciprocal square root of x lane, y/z/w copied from in.
[[nodiscard]] inline DirectX::XMVECTOR XM_CALLCONV SSE_RSqrt_SS( DirectX::FXMVECTOR in )
{
#if defined(_XM_SSE_INTRINSICS_)
	return _mm_rsqrt_ss( in );
#else
	return DirectX::XMVectorSelect( in, DirectX::XMVectorReciprocalSqrtEst( in ), DirectX::g_XMSelect1000 );
#endif
}

[[nodiscard]] inline float SSE_Sqrt(float x)
{
	return DirectX::XMVectorGetX( SSE_Sqrt_SS( DirectX::XMLoadFloat( &x ) ) ); //-V2002
}

// dimhotepus: Constant-initialized instead of XMVectorSet() at dynamic-init
// time: no static init order dependency, no per-TU initializer.
inline constexpr DirectX::XMVECTORF32 f3  = { { { 3.0f, 0.0f, 0.0f, 0.0f } } };  // 3 as SSE value
inline constexpr DirectX::XMVECTORF32 f05 = { { { 0.5f, 0.0f, 0.0f, 0.0f } } };  // 0.5 as SSE value

// Intel / Kipps SSE RSqrt.  Significantly faster than above.
[[nodiscard]] inline float SSE_RSqrtAccurate(float a)
{
	DirectX::XMVECTOR xx = DirectX::XMLoadFloat( &a );
	DirectX::XMVECTOR xr = SSE_RSqrt_SS( xx );

	DirectX::XMVECTOR xt = DirectX::XMVectorMultiply( xr, xr );
	xt = DirectX::XMVectorMultiply( xt, xx );
	xt = DirectX::XMVectorSubtract( f3, xt );
	xt = DirectX::XMVectorMultiply( xt, f05 );
	xr = DirectX::XMVectorMultiply( xr, xt );

	return DirectX::XMVectorGetX( xr ); //-V2002
}

// Simple SSE rsqrt.  Usually accurate to around 6 (relative) decimal places 
// or so, so ok for closed transforms.  (ie, computing lighting normals)
[[nodiscard]] inline float SSE_RSqrtFast(float x)
{
	return DirectX::XMVectorGetX( SSE_RSqrt_SS( DirectX::XMLoadFloat( &x ) ) ); //-V2002
}

}  // namespace details

// The following are not declared as macros because they are often used in limiting situations,
// and sometimes the compiler simply refuses to inline them for some reason
#define FastSqrt(x)			details::SSE_Sqrt(x)
#define	FastRSqrt(x)		details::SSE_RSqrtAccurate(x)
#define FastRSqrtFast(x)    details::SSE_RSqrtFast(x)
#define FastSinCos(x, s, c) DirectX::XMScalarSinCos(s, c, x)
#define FastCos(x)			DirectX::XMScalarCos(x)

#endif  // !SE_PUBLIC_MATHLIB_MATH_PFNS_H_
