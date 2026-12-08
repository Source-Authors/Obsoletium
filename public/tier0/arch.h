// Copyright Valve Corporation, All rights reserved.
//
// CPU architecture detection: PLATFORM_INTEL / PLATFORM_X86, PLATFORM_ARM*,
// PLATFORM_RISCV*, PLATFORM_64BITS, SIMD intrinsics availability, byte order.
//
// dimhotepus: Split out of platform.h / basetypes.h / commonmacros.h,
// which still include this header for compatibility.

#ifndef SE_PUBLIC_TIER0_ARCH_H_
#define SE_PUBLIC_TIER0_ARCH_H_

// dimhotepus: Backport from TF2. Detect the architecture we are running on
#if defined(__aarch64__) || defined(_M_ARM64)
#define PLATFORM_ARM 1
// dimhotepus: ARM64 detection.
#define PLATFORM_ARM_64 1
// dimhotepus: Define when 64 bits are used.
#define PLATFORM_64BITS 1
#elif defined(__arm__) || defined(_M_ARM)
#define PLATFORM_ARM 1
// dimhotepus: ARM detection.
#define PLATFORM_ARM_32 1
#elif defined(_M_X64) || defined(__x86_64__)
#define PLATFORM_INTEL
#define PLATFORM_X86 64

/**
 * @brief Defined when x86-64 CPU architecture used.
 */
#define PLATFORM_64BITS 1
#elif defined(_M_IX86) || defined(__i386__)
#define PLATFORM_INTEL
#define PLATFORM_X86 32
// dimhotepus: RISC-V detection (was #error).
#elif defined(__riscv)
#define PLATFORM_RISCV 1
#if defined(__riscv_xlen) && __riscv_xlen == 64
#define PLATFORM_RISCV_64 1
#define PLATFORM_64BITS 1
#else
#define PLATFORM_RISCV_32 1
#endif
#else
#error "Please define your processor architecture."
#endif

// dimhotepus: Boolean x86 width macros, so code doesn't need the compiler's
// reserved __i386__ / __x86_64__ (or a fake __i386__ on MSVC) to test for it.
#if defined(PLATFORM_X86) && PLATFORM_X86 == 64
#define PLATFORM_X86_64 1
#elif defined(PLATFORM_X86) && PLATFORM_X86 == 32
#define PLATFORM_X86_32 1
#endif

#if (defined(_M_IX86) || defined(_M_X64) || defined(__i386__) || \
     defined(__x86_64__)) &&                                     \
    !defined(_M_HYBRID_X86_ARM64) && !defined(_M_ARM64EC)
#define PLATFORM_SSE_INTRINSICS
#elif defined(_M_ARM) || defined(_M_ARM64) || defined(_M_HYBRID_X86_ARM64) || \
    defined(_M_ARM64EC) || defined(__arm__) || defined(__aarch64__)
#define PLATFORM_ARM_NEON_INTRINSICS
#endif

#ifdef PLATFORM_64BITS
	#define IsPlatform64Bits()	true
#else
	#define IsPlatform64Bits()	false
#endif

// dimhotepus: PLATFORM_X86_32 instead of __i386__: the latter only reached
// MSVC x86 through a fake "#define __i386__" (reserved name, now removed).
#if defined( PLATFORM_X86_32 ) && !defined( __linux__ )
	#define id386	1
#else
	#define id386	0
#endif  // PLATFORM_X86_32

// dimhotepus: Detect byte order on every target.
#if !defined( VALVE_LITTLE_ENDIAN ) && !defined( VALVE_BIG_ENDIAN )
#if defined( _WIN32 ) || ( defined( __BYTE_ORDER__ ) && __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__ )
#define VALVE_LITTLE_ENDIAN 1
#elif defined( __BYTE_ORDER__ ) && __BYTE_ORDER__ == __ORDER_BIG_ENDIAN__
#define VALVE_BIG_ENDIAN 1
#else
#error "Please define VALVE_LITTLE_ENDIAN or VALVE_BIG_ENDIAN for your platform"
#endif
#endif

#if defined( VALVE_LITTLE_ENDIAN ) && defined( VALVE_BIG_ENDIAN )
#error "VALVE_LITTLE_ENDIAN and VALVE_BIG_ENDIAN are both defined"
#endif

#endif  // !SE_PUBLIC_TIER0_ARCH_H_
