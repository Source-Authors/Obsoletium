// Copyright Valve Corporation, All rights reserved.
//
// IEEE 754 binary32 bit helpers: FloatBits / BitsToFloat, IsNaN / IsFinite,
// sign helpers and NaN constants.  Needs vec_t from basetypes.h.
//
// dimhotepus: Split out of platform.h / basetypes.h / commonmacros.h,
// which still include this header for compatibility.

#ifndef SE_PUBLIC_TIER0_FLOAT_BITS_H_
#define SE_PUBLIC_TIER0_FLOAT_BITS_H_

#include "basetypes.h"  // vec_t, uint16 / uint32 (included first is fine: guarded)

#include <cmath>        // std::fabs
#include <cstring>      // memcpy
#include <limits>       // std::numeric_limits
#if __has_include( <version> )
#include <version>  // __cpp_lib_bit_cast
#endif
#if defined( __cpp_lib_bit_cast )
#include <bit>      // std::bit_cast
#endif

//-----------------------------------------------------------------------------
// look for NANs, infinities, and underflows.
// This assumes the ANSI/IEEE 754-1985 standard
//-----------------------------------------------------------------------------
static_assert(std::numeric_limits<vec_t>::is_iec559, "vec_t must be IEEE 754 binary32");
static_assert(sizeof(vec_t) == sizeof(unsigned), "FloatBits assumes 32-bit unsigned"); //-V112

[[nodiscard]] inline unsigned FloatBits( vec_t f )
{
#ifdef __cpp_lib_bit_cast
	return std::bit_cast<unsigned>( f );
#else
	unsigned r;
	memcpy( &r, &f, sizeof(r) );
	return r;
#endif
}

[[nodiscard]] inline vec_t BitsToFloat( unsigned i )
{
#ifdef __cpp_lib_bit_cast
	return std::bit_cast<vec_t>( i );
#else
	vec_t r;
	memcpy( &r, &i, sizeof(r) );
	return r;
#endif
}

[[nodiscard]] inline bool IsNaN( vec_t f )
{
	// NaN check.
	// std::isnan is slower on MSVC due to call to fpclassify.

	// & 0x7FFFFFFF to ignore sign bit.  The sign bit does not matter for NaN.
	// 0x7F800000 is the mask for the exponent field.

	// > 0x7F800000 because for NaN the exponent is all ones and
	// "The state/value of the remaining bits [...] are not defined by the standard
	// except that they must not be all zero."  (== 0x7F800000 is infinity.)
	return (FloatBits(f) & 0x7FFFFFFFu) > 0x7F800000u; //-V112
}

// dimhotepus: True for normal, subnormal and zero values; false for NaN and +/-Inf.
[[nodiscard]] inline bool IsFinite( vec_t f )
{
	return (FloatBits(f) & 0x7F800000u) != 0x7F800000u; //-V112
}

[[nodiscard]] inline unsigned FloatAbsBits( vec_t f )
{
	return FloatBits(f) & 0x7FFFFFFFu; //-V112
}

// Given today's processors, I cannot think of any circumstance
// where bit tricks would be faster than fabs. henryg 8/16/2011
[[nodiscard]] inline vec_t FloatMakeNegative( vec_t f )
{
	return -std::fabs(f);
}

[[nodiscard]] inline vec_t FloatMakePositive( vec_t f )
{
	return std::fabs(f);
}

[[nodiscard]] inline vec_t FloatNegate( vec_t f )
{
	return -f;
}


constexpr inline unsigned FLOAT32_NAN_BITS{0x7FC00000u};  // not a number!
constexpr inline float FLOAT32_NAN{std::numeric_limits<float>::quiet_NaN()};

constexpr inline vec_t VEC_T_NAN{std::numeric_limits<vec_t>::quiet_NaN()};

#endif  // !SE_PUBLIC_TIER0_FLOAT_BITS_H_
