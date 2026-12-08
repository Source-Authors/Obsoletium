// Copyright Valve Corporation, All rights reserved.
//
// Byte swapping (Plat_ByteSwap*, bswap_*) and little / big endian conversion.
//
// dimhotepus: Split out of platform.h / basetypes.h / commonmacros.h,
// which still include this header for compatibility.

#ifndef SE_PUBLIC_TIER0_BYTEORDER_H_
#define SE_PUBLIC_TIER0_BYTEORDER_H_

#include "arch.h"       // VALVE_LITTLE_ENDIAN / VALVE_BIG_ENDIAN
#include "basetypes.h"  // uint16 / uint32 / uint64, endian
#include "compiler.h"   // FORCEINLINE

#include <cstring>      // memcpy
#if defined( _MSC_VER )
#include <cstdlib>  // _byteswap_*
#endif

//-----------------------------------------------------------------------------
// Purpose: Standard functions for handling endian-ness
//-----------------------------------------------------------------------------

//-------------------------------------
// Basic swaps
//-------------------------------------

// dimhotepus: One implementation on top of compiler builtins instead of a
// per-OS header zoo (which also left bswap_* undefined on some BSDs).
#if defined( _MSC_VER ) && !defined( __clang__ )
[[nodiscard]] FORCEINLINE uint16 Plat_ByteSwap16( uint16 v ) { return _byteswap_ushort( v ); }
[[nodiscard]] FORCEINLINE uint32 Plat_ByteSwap32( uint32 v ) { return _byteswap_ulong( v ); }
[[nodiscard]] FORCEINLINE uint64 Plat_ByteSwap64( uint64 v ) { return _byteswap_uint64( v ); }
#else
[[nodiscard]] FORCEINLINE uint16 Plat_ByteSwap16( uint16 v ) { return __builtin_bswap16( v ); }
[[nodiscard]] FORCEINLINE uint32 Plat_ByteSwap32( uint32 v ) { return __builtin_bswap32( v ); }
[[nodiscard]] FORCEINLINE uint64 Plat_ByteSwap64( uint64 v ) { return __builtin_bswap64( v ); }
#endif

// Keep the bswap_* names available for existing callers.
// dimhotepus: Don't #include <byteswap.h>.  The build puts public/tier1 on the
// include path, so <byteswap.h> resolved to Valve's tier1/byteswap.h, which
// dragged datamap.h, mathlib and DirectXMath into every TU via platform.h.
// On glibc define the macros with glibc's exact token sequence, so a later
// #include <byteswap.h> is a benign identical redefinition.
#if defined( __GLIBC__ ) && !defined( bswap_16 )
#include <endian.h>  // __bswap_16 / __bswap_32 / __bswap_64
#define bswap_16(x) __bswap_16 (x)
#define bswap_32(x) __bswap_32 (x)
#define bswap_64(x) __bswap_64 (x)
#else
#ifndef bswap_16
#define bswap_16(x) Plat_ByteSwap16(x)
#endif
#ifndef bswap_32
#define bswap_32(x) Plat_ByteSwap32(x)
#endif
#ifndef bswap_64
#define bswap_64(x) Plat_ByteSwap64(x)
#endif
#endif

// dimhotepus: Swap the object representation.
template <typename T>
[[nodiscard]] inline std::enable_if_t<std::is_scalar_v<T> && sizeof(T) == 2, T> WordSwapC( T w )
{
	uint16 bits;
	std::memcpy( &bits, &w, sizeof(bits) );
	bits = Plat_ByteSwap16( bits );
	std::memcpy( &w, &bits, sizeof(bits) );
	return w;
}

template <typename T>
[[nodiscard]] inline std::enable_if_t<std::is_scalar_v<T> && sizeof(T) == 4, T> DWordSwapC( T dw )
{
	uint32 bits;
	std::memcpy( &bits, &dw, sizeof(bits) );
	bits = Plat_ByteSwap32( bits );
	std::memcpy( &dw, &bits, sizeof(bits) );
	return dw;
}

template <typename T>
[[nodiscard]] inline std::enable_if_t<std::is_scalar_v<T> && sizeof(T) == 8, T> QWordSwapC( T qdw )
{
	uint64 bits;
	std::memcpy( &bits, &qdw, sizeof(bits) );
	bits = Plat_ByteSwap64( bits );
	std::memcpy( &qdw, &bits, sizeof(bits) );
	return qdw;
}

//-------------------------------------
// Fast swaps
//-------------------------------------
// dimhotepus: Use C instead of ASM as it fallback to intrinsic.

#define WordSwap  WordSwapC
#define DWordSwap DWordSwapC
#define QWordSwap QWordSwapC

//-------------------------------------
// The typically used methods.
//-------------------------------------

#ifdef VALVE_LITTLE_ENDIAN
static_assert( endian::native == endian::little, "VALVE_LITTLE_ENDIAN set on a big endian target" );
#else
static_assert( endian::native == endian::big, "VALVE_BIG_ENDIAN set on a little endian target" );
#endif

// If a swapped float passes through the fpu, the bytes may get changed.
// Prevent this by swapping floats as DWORDs.
// dimhotepus: Use safe swap instead of UB on casts. Also return float, not uint swap.
inline float SafeSwapFloat( float *pOut, const float *pIn )
{
	const uint  bits{ DWordSwap( FloatBits( *pIn ) ) };
	const float out{ BitsToFloat( bits ) };
	BitwiseCopy( &out, pOut, 1 );

	return *pOut;
}

// dimhotepus: One implementation for every target.  The old i386-only macro
// path behaved differently from the template path, and the template path:
//  * used `long` for *Long, which is 64-bit on Linux / macOS (LP64), so
//    SwapLong / BigLong / LittleLong failed to compile there;
//  * took uint32 in LittleSize_t, so it could never swap 8 bytes.
// *Long are 32-bit, matching every on-disk / on-wire format that uses them.
template <bool isLittleEndian = endian::native == endian::little>
[[nodiscard]] inline int16 BigShort( int16 val )
{
	if constexpr (isLittleEndian) return WordSwap( val );
	else return val;
}
template <bool isLittleEndian = endian::native == endian::little>
[[nodiscard]] inline uint16 BigWord( uint16 val )
{
	if constexpr (isLittleEndian) return WordSwap( val );
	else return val;
}
template <bool isLittleEndian = endian::native == endian::little>
[[nodiscard]] inline int32 BigLong( int32 val )
{
	if constexpr (isLittleEndian) return DWordSwap( val );
	else return val;
}
template <bool isLittleEndian = endian::native == endian::little>
[[nodiscard]] inline uint32 BigDWord( uint32 val )
{
	if constexpr (isLittleEndian) return DWordSwap( val );
	else return val;
}
template <bool isLittleEndian = endian::native == endian::little>
[[nodiscard]] inline uint64 BigQWord( uint64 val )
{
	if constexpr (isLittleEndian) return QWordSwap( val );
	else return val;
}

[[nodiscard]] inline size_t SwapSize_t( size_t val )
{
	static_assert( sizeof(size_t) == 4 || sizeof(size_t) == 8, "Unsupported size_t width" );
	if constexpr ( sizeof(size_t) == 8 )
		return static_cast<size_t>( QWordSwap( static_cast<uint64>( val ) ) );
	else
		return static_cast<size_t>( DWordSwap( static_cast<uint32>( val ) ) );
}

template <bool isLittleEndian = endian::native == endian::little>
[[nodiscard]] inline size_t BigSize_t( size_t val )
{
	if constexpr (isLittleEndian) return SwapSize_t( val );
	else return val;
}
template <bool isLittleEndian = endian::native == endian::little>
[[nodiscard]] inline int16 LittleShort( int16 val )
{
	if constexpr (isLittleEndian) return val;
	else return WordSwap( val );
}
template <bool isLittleEndian = endian::native == endian::little>
[[nodiscard]] inline uint16 LittleWord( uint16 val )
{
	if constexpr (isLittleEndian) return val;
	else return WordSwap( val );
}
template <bool isLittleEndian = endian::native == endian::little>
[[nodiscard]] inline int32 LittleLong( int32 val )
{
	if constexpr (isLittleEndian) return val;
	else return DWordSwap( val );
}
template <bool isLittleEndian = endian::native == endian::little>
[[nodiscard]] inline uint32 LittleDWord( uint32 val )
{
	if constexpr (isLittleEndian) return val;
	else return DWordSwap( val );
}
template <bool isLittleEndian = endian::native == endian::little>
[[nodiscard]] inline size_t LittleSize_t( size_t val )
{
	if constexpr (isLittleEndian) return val;
	else return SwapSize_t( val );
}
template <bool isLittleEndian = endian::native == endian::little>
[[nodiscard]] inline uint64 LittleQWord( uint64 val )
{
	if constexpr (isLittleEndian) return val;
	else return QWordSwap( val );
}
[[nodiscard]] inline int16 SwapShort( int16 val )		{ return WordSwap( val ); }
[[nodiscard]] inline uint16 SwapWord( uint16 val )		{ return WordSwap( val ); }
[[nodiscard]] inline int32 SwapLong( int32 val )		{ return DWordSwap( val ); }
[[nodiscard]] inline uint32 SwapDWord( uint32 val )		{ return DWordSwap( val ); }
[[nodiscard]] inline uint64 SwapQWord( uint64 val )		{ return QWordSwap( val ); }

// Pass floats by pointer for swapping to avoid truncation in the fpu
template <bool isLittleEndian = endian::native == endian::little>
inline void BigFloat( float *pOut, const float *pIn )
{
	if constexpr (isLittleEndian) SafeSwapFloat( pOut, pIn );
	else *pOut = *pIn;
}
template <bool isLittleEndian = endian::native == endian::little>
inline void LittleFloat( float *pOut, const float *pIn )
{
	if constexpr (isLittleEndian) *pOut = *pIn;
	else SafeSwapFloat( pOut, pIn );
}
inline void SwapFloat( float *pOut, const float *pIn )		{ SafeSwapFloat( pOut, pIn ); }

[[nodiscard]] FORCEINLINE unsigned int LoadLittleDWord( const unsigned int *base, size_t dwordIndex )
{
	return LittleDWord( base[dwordIndex] );
}

FORCEINLINE void StoreLittleDWord( unsigned int *base, size_t dwordIndex, unsigned int dword )
{
	base[dwordIndex] = LittleDWord(dword);
}

#endif  // !SE_PUBLIC_TIER0_BYTEORDER_H_
