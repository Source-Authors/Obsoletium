// Copyright Valve Corporation, All rights reserved.

#ifndef SE_PUBLIC_TIER0_BASETYPES_H_
#define SE_PUBLIC_TIER0_BASETYPES_H_

#include "commonmacros.h"
#include "wchartypes.h"

// wchartypes.h ends by turning Valve defines back on, so turn them off again
// before any standard header can see the malloc/free/char overrides.
#include "valve_off.h"

// Standard headers next, so that any M_PI / endian definitions they provide
// are visible before our fallbacks below.
#include <cmath>        // fabsf, M_PI (when the platform provides it)
#include <cstdint>
#include <cstddef>      // std::ptrdiff_t, std::size_t
#include <cstring>      // memcpy
#include <limits>       // std::numeric_limits
#include <type_traits>  // std::is_pointer_v, std::underlying_type_t
#if __has_include(<version>)
#include <version>      // __cpp_lib_* feature-test macros
#endif
#if defined(__cpp_lib_endian) || defined(__cpp_lib_bit_cast)
#include <bit>          // std::endian, std::bit_cast
#endif

// This is a trick to get the DLL extension off the -D option on the command line.
#define DLLExtTokenPaste(x) #x
#define DLLExtTokenPaste2(x) DLLExtTokenPaste(x)
#define DLL_EXT_STRING DLLExtTokenPaste2( _DLL_EXT )

// dimhotepus: Disable protected things as we include
// header before winlite.h and cause a lot of macro redefine warnings.
// #include "protected_things.h"

// There's a different version of this file in the xbox codeline
// so the PC version built in the xbox branch includes things like 
// tickrate changes.
#include "xbox_codeline_defines.h"

#ifdef IN_XBOX_CODELINE
#define XBOX_CODELINE_ONLY()
#else
#define XBOX_CODELINE_ONLY() Error_Compiling_Code_Only_Valid_in_Xbox_Codeline
#endif

// dimhotepus: Not thread-safe; the counter is a plain static.
#define ExecuteNTimes( nTimes, x )	   \
	{								   \
		static int executeCount__{0};  \
		if ( executeCount__ < (nTimes) ) \
		{							   \
			x;						   \
			++executeCount__;		   \
		}							   \
	}
#define ExecuteOnce( x )			ExecuteNTimes( 1, x )

// Round val up to a multiple of alignment.  Alignment must be a power of two.
template <typename T>
[[nodiscard]] constexpr inline T AlignValue( T val, uintptr_t alignment )
{
	if constexpr (std::is_pointer_v<T>)
	{
		return reinterpret_cast<T>( ( reinterpret_cast<uintptr_t>(val) + alignment - 1 ) & ~( alignment - 1 ) );
	}
	else
	{
		return static_cast<T>( ( static_cast<uintptr_t>(val) + alignment - 1 ) & ~( alignment - 1 ) );
	}
}

// Pad a number so it lies on an N byte boundary.
// So PAD_NUMBER(0,4) is 0 and PAD_NUMBER(1,4) is 4
template<typename T, typename Y>
[[nodiscard]] constexpr inline auto PAD_NUMBER( T number, Y boundary )
{
	return ((number + (boundary - 1)) / boundary) * boundary;
}

// In case this ever changes
#if !defined(M_PI) && !defined(HAVE_M_PI)
constexpr inline double M_PI{3.14159265358979323846};
#endif

#if !defined(M_PI_F) && !defined(HAVE_M_PI_F)
constexpr inline float M_PI_F{3.14159265358979323846f};
#endif

#include "valve_minmax_on.h"

// #define COMPILETIME_MAX and COMPILETIME_MIN for max/min in constant expressions
template <typename T, typename Y>
[[nodiscard]] constexpr inline auto COMPILETIME_MIN( const T& a, const Y& b )
{
	return a < b ? a : b;
}

template <typename T, typename Y>
[[nodiscard]] constexpr inline auto COMPILETIME_MAX( const T& a, const Y& b)
{
	return a > b ? a : b;
}

#ifndef MIN
template<typename T, typename Y>
[[nodiscard]] constexpr inline auto MIN( const T& a, const Y& b )
{
	return a < b ? a : b;
}
#endif

#ifndef MAX
template<typename T, typename Y>
[[nodiscard]] constexpr inline auto MAX( const T& a, const Y& b )
{
	return a > b ? a : b;
}
#endif

// This is the preferred clamp operator. Using the clamp macro can lead to
// unexpected side-effects or more expensive code. Even the clamp (all
// lower-case) function can generate more expensive code because of the
// mixed types involved.
template< typename T >
[[nodiscard]] constexpr inline T Clamp( T const &val, T const &minVal, T const &maxVal )
{
	if( val < minVal )
		return minVal;
	if( val > maxVal )
		return maxVal;
	
	return val;
}

// This is the preferred Min operator.
template< typename T >
[[nodiscard]] constexpr inline T Min( T const &val1, T const &val2 )
{
	return val1 < val2 ? val1 : val2;
}

// This is the preferred Max operator.
template< typename T >
[[nodiscard]] constexpr inline T Max( T const &val1, T const &val2 )
{
	return val1 > val2 ? val1 : val2;
}

#ifndef FALSE
#define FALSE 0
#define TRUE (!FALSE)
#endif

using int8 = int8_t;
using uint8 = uint8_t;

using int16 = int16_t;
using uint16 = uint16_t;

using int32 = int32_t;
using uint32 = uint32_t;

using int64 = int64_t;
using uint64 = uint64_t;

// intp is an integer that can accommodate a pointer
// (ie, sizeof(intp) >= sizeof(int) && sizeof(intp) >= sizeof(void *)
using intp = std::ptrdiff_t;
// uintp is an unsigned integer that can accommodate a pointer
// (ie, sizeof(uintp) >= sizeof(unsigned int) && sizeof(uintp) >= sizeof(void *)
using uintp = std::size_t;

#ifndef DONT_DEFINE_BOOL // Needed for Cocoa stuff to compile.
using BOOL = int;
#endif

using qboolean = int;
#ifdef _WIN32
using ULONG = unsigned long;
#else
// dimhotepus: ULONG is a Win32 type and is 32-bit there. On LP64 POSIX
// "unsigned long" is 64-bit, which both breaks Win32 semantics and clashes with
// 7-Zip SDK's 7zTypes.h (typedef UInt32 ULONG) used by tier1 lzmaDecoder.
using ULONG = uint32;
#endif
using byte = unsigned char;
using word = unsigned short;

#ifdef _WIN32
using dword = unsigned long;
#else
using dword = unsigned int;
#endif

#ifdef _WIN32
using ucs2 = wchar_t; // under windows wchar_t is ucs2
#else
using ucs2 = unsigned short;
#endif

enum ThreeState_t
{
	TRS_FALSE,
	TRS_TRUE,
	TRS_NONE,
};

#ifndef __cpp_lib_endian
enum class endian {
#if defined(_MSC_VER) && !defined(__clang__)
  little = 0,
  big = 1,
  native = little
#else
  little = __ORDER_LITTLE_ENDIAN__,
  big = __ORDER_BIG_ENDIAN__,
  native = __BYTE_ORDER__
#endif
};
#else
using std::endian;
#endif

using vec_t = float;

#if defined(__GNUC__)
#define fpmin __builtin_fminf
#define fpmax __builtin_fmaxf
#elif !defined(_X360)
#define fpmin min
#define fpmax max
#endif

// dimhotepus: IEEE 754 float bit helpers (FloatBits, IsNaN, ...) are in float_bits.h.
#include "float_bits.h"

#ifndef NOTE_UNUSED
#define NOTE_UNUSED(x)	(void)(x)	// for pesky compiler / lint warnings
#endif

struct vrect_t
{
	int				x,y,width,height;
	vrect_t			*pnext;
};

//-----------------------------------------------------------------------------
// Rect_t struct - used for DrawDebugText
//-----------------------------------------------------------------------------
struct Rect_t
{
	int x, y;
	int width, height;
};

//-----------------------------------------------------------------------------
// Interval, used by soundemittersystem + the game
//-----------------------------------------------------------------------------
struct interval_t
{
	float start;
	float range;
};

// dimhotepus: Type-safe integer handles (CIntHandle16 / 32, DECLARE_*_HANDLE) are
// in int_handle.h.
#include "int_handle.h"

// @TODO: Find a better home for this
#if !defined(_STATIC_LINKED) && !defined(PUBLISH_DLL_SUBSYSTEM)
// for platforms built with dynamic linking, the dll interface does not need spoofing
#define PUBLISH_DLL_SUBSYSTEM()
#endif

#define UID_PREFIX generated_id_
#define UID_CAT1(a,c) a ## c
#define UID_CAT2(a,c) UID_CAT1(a,c)
#define EXPAND_CONCAT(a,c) UID_CAT1(a,c)
#ifdef __COUNTER__  // MSVC, GCC and Clang all provide it.
#define UNIQUE_ID UID_CAT2(UID_PREFIX,__COUNTER__)
#else
#define UNIQUE_ID UID_CAT2(UID_PREFIX,__LINE__)
#endif

// this allows enumerations to be used as flags, and still remain type-safe!
#define DEFINE_ENUM_BITWISE_OPERATORS( Type ) \
	inline Type  operator|  ( Type  a, Type b ) { return static_cast<Type>( to_underlying( a ) | to_underlying( b ) ); } \
	inline Type  operator&  ( Type  a, Type b ) { return static_cast<Type>( to_underlying( a ) & to_underlying( b ) ); } \
	inline Type  operator^  ( Type  a, Type b ) { return static_cast<Type>( to_underlying( a ) ^ to_underlying( b ) ); } \
	inline Type  operator<< ( Type  a, int  b ) { return static_cast<Type>( to_underlying( a ) << b ); } \
	inline Type  operator>> ( Type  a, int  b ) { return static_cast<Type>( to_underlying( a ) >> b ); } \
	inline Type &operator|= ( Type &a, Type b ) { return a = static_cast<Type>( to_underlying( a ) |  to_underlying( b ) ); } \
	inline Type &operator&= ( Type &a, Type b ) { return a = static_cast<Type>( to_underlying( a ) &  to_underlying( b ) ); } \
	inline Type &operator^= ( Type &a, Type b ) { return a = static_cast<Type>( to_underlying( a ) ^  to_underlying( b ) ); } \
	inline Type &operator<<=( Type &a, int  b ) { return a = static_cast<Type>( to_underlying( a ) << b ); } \
	inline Type &operator>>=( Type &a, int  b ) { return a = static_cast<Type>( to_underlying( a ) >> b ); } \
	inline Type  operator~( Type a ) { return static_cast<Type>( ~to_underlying( a ) ); }

// defines increment/decrement operators for enums for easy iteration
#define DEFINE_ENUM_INCREMENT_OPERATORS( Type ) \
	inline Type &operator++( Type &a      ) { return a = static_cast<Type>( to_underlying( a ) + 1 ); } \
	inline Type &operator--( Type &a      ) { return a = static_cast<Type>( to_underlying( a ) - 1 ); } \
	inline Type  operator++( Type &a, int ) { Type t{a}; ++a; return t; } \
	inline Type  operator--( Type &a, int ) { Type t{a}; --a; return t; }

#include "valve_on.h"

#endif  // !SE_PUBLIC_TIER0_BASETYPES_H_