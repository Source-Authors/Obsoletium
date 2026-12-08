// Copyright Valve Corporation, All rights reserved.
//
// 16-byte aligned stack allocation (stackalloc / stackallocT) and mallocsize.
//
// dimhotepus: Split out of platform.h / basetypes.h / commonmacros.h,
// which still include this header for compatibility.

#ifndef SE_PUBLIC_TIER0_STACKALLOC_H_
#define SE_PUBLIC_TIER0_STACKALLOC_H_

#include "basetypes.h"  // AlignValue, uintp
#include "os.h"         // PLATFORM_APPLE, PLATFORM_FREEBSD, LINUX

// dimhotepus: <malloc.h> doesn't exist on macOS and is an #error on FreeBSD.
#if defined(_WIN32)
#include <malloc.h>  // _alloca, _msize
#elif defined(PLATFORM_APPLE)
#include <malloc/malloc.h>  // malloc_size
#elif defined(PLATFORM_FREEBSD)
#include <malloc_np.h>  // malloc_usable_size
#else
#include <malloc.h>  // malloc_usable_size
#endif

//-----------------------------------------------------------------------------
// Stack-based allocation related helpers
//-----------------------------------------------------------------------------
// dimhotepus: Align at 16 bytes boundary for performance and SIMD.
// The block is over-allocated by 15 bytes and the pointer shifted up to the
// next 16-byte boundary, so the result is 16-byte aligned on every compiler and
// CPU and [result, result + _size) always lies inside the allocation.
#if defined( _MSC_VER )
	#define SE_STACKALLOC_RAW( _bytes )		_alloca( _bytes )
#elif defined( __GNUC__ ) || defined( __clang__ )
	#define SE_STACKALLOC_RAW( _bytes )		__builtin_alloca( _bytes )
#else
	#error "Please define stackalloc for your compiler"
#endif

#define stackalloc( _size ) \
	reinterpret_cast<void *>( \
		( reinterpret_cast<uintp>( SE_STACKALLOC_RAW( AlignValue( static_cast<uintp>( _size ), 16 ) + 15 ) ) + 15 ) \
		& ~static_cast<uintp>( 15 ) )

#if defined( _WIN32 )
	#define mallocsize( _p )		( _msize( _p ) )
#elif defined( PLATFORM_APPLE )
	#define mallocsize( _p )		( malloc_size( _p ) )
#elif defined( LINUX ) || defined( PLATFORM_FREEBSD )
	#define mallocsize( _p )		( malloc_usable_size( _p ) )
#else
	#error "Please define mallocsize for your platform"
#endif

// dimhotepus: Add type-safe interface.
#define stackallocT( type_, _size )		static_cast<type_*>( stackalloc( sizeof(type_) * (_size) ) )

// dimhotepus: Was "0", a no-effect expression statement (-Wunused-value).
#define  stackfree( _p )			((void)0)

#endif  // !SE_PUBLIC_TIER0_STACKALLOC_H_
