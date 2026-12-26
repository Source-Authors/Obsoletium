// Copyright Valve Corporation, All rights reserved.
//
// CPU timestamp counter reads (Plat_Rdtsc / Plat_Rdtscp) for every architecture.
//
// dimhotepus: Split out of platform.h / basetypes.h / commonmacros.h,
// which still include this header for compatibility.

#ifndef SE_PUBLIC_TIER0_RDTSC_H_
#define SE_PUBLIC_TIER0_RDTSC_H_

#include "arch.h"      // PLATFORM_INTEL, PLATFORM_ARM_64
#include "compiler.h"  // FORCEINLINE

#include <cstdint>
#if defined( _WIN32 )
#include <intrin.h>     // __rdtsc, __rdtscp, _mm_lfence
#elif defined( PLATFORM_INTEL )
#include <x86intrin.h>  // __rdtsc, __rdtscp, _mm_lfence
#endif

// dimhotepus: Rely on <intrin.h> / <x86intrin.h> for the declarations.
#if defined( PLATFORM_INTEL )

[[nodiscard]] FORCEINLINE uint64_t Plat_Rdtsc()
{
	// See https://www.felixcloutier.com/x86/rdtsc
	//
	// The RDTSC instruction is not a serializing instruction.  It does not
	// necessarily wait until all previous instructions have been executed
	// before reading the counter.  Similarly, subsequent instructions may begin
	// execution before the read operation is performed.  The following items
	// may guide software seeking to order executions of RDTSC:
	// * If software requires RDTSC to be executed only after all previous
	// instructions have executed and all previous loads are globally visible,
	// it can execute LFENCE immediately before RDTSC.
	// * If software requires RDTSC to be executed only after all previous
	// instructions have executed and all previous loads and stores are globally
	// visible, it can execute the sequence MFENCE;LFENCE immediately before
	// RDTSC.
	// * If software requires RDTSC to be executed prior to execution of any
	// subsequent instruction (including any memory accesses), it can execute
	// the sequence LFENCE immediately after RDTSC.
	//
	// We do not mfence before as for timing only ordering matters, not finished
	// memory stores are ok.
	// Ensure no reordering aka acquire barrier.
	_mm_lfence();
	const uint64_t tsc{__rdtsc()};
	// Ensure no reordering aka acquire barrier.
	_mm_lfence();
	return tsc;
}

[[nodiscard]] FORCEINLINE uint64_t Plat_Rdtscp( uint32_t &coreId )
{
	// See https://www.felixcloutier.com/x86/rdtscp
	//
	// The RDTSCP instruction is not a serializing instruction, but it does wait
	// until all previous instructions have executed and all previous loads are
	// globally visible.  But it does not wait for previous stores to be
	// globally visible, and subsequent instructions may begin execution before
	// the read operation is performed.  The following items may guide software
	// seeking to order executions of RDTSCP:
	// * If software requires RDTSCP to be executed only after all previous
	// stores are globally visible, it can execute MFENCE immediately before
	// RDTSCP.
	// * If software requires RDTSCP to be executed prior to execution of any
	// subsequent instruction (including any memory accesses), it can execute
	// LFENCE immediately after RDTSCP.
	//
	// We do not mfence before as for timing only ordering matters, not finished
	// memory stores are ok.
	const uint64_t tsc{__rdtscp(&coreId)};
	// Ensure no reordering aka acquire barrier.
	_mm_lfence();
	return tsc;
}

#elif defined( PLATFORM_ARM_64 )

// ARM64 has no TSC; the generic timer's virtual count (CNTVCT_EL0) is the
// equivalent constant-rate, user-readable counter.  ISB keeps the read from
// being reordered with surrounding instructions.
[[nodiscard]] FORCEINLINE uint64_t Plat_Rdtsc()
{
#if defined( _MSC_VER ) && !defined( __clang__ )
	// ARM64_SYSREG(3, 3, 14, 0, 2) == CNTVCT_EL0, as ARM64_CNTVCT in winnt.h.
	__isb( _ARM64_BARRIER_SY );
	const uint64_t ticks{ static_cast<uint64_t>( _ReadStatusReg( 0x5F02 ) ) };
	__isb( _ARM64_BARRIER_SY );
#else
	uint64_t ticks;
	__asm__ __volatile__( "isb\n\tmrs %0, cntvct_el0\n\tisb" : "=r"( ticks ) : : "memory" );
#endif
	return ticks;
}

// The counter is system-wide on ARM64, so there's no per-core id to report.
[[nodiscard]] FORCEINLINE uint64_t Plat_Rdtscp( uint32_t &coreId )
{
	coreId = 0;
	return Plat_Rdtsc();
}

#else

// dimhotepus: Include only if needed.
#include <chrono>      // steady_clock (generic fallback)

// Generic fallback (32-bit ARM, others): monotonic clock ticks.
[[nodiscard]] inline uint64_t Plat_Rdtsc()
{
	return static_cast<uint64_t>(
		std::chrono::steady_clock::now().time_since_epoch().count() );
}

[[nodiscard]] inline uint64_t Plat_Rdtscp( uint32_t &coreId )
{
	coreId = 0;
	return Plat_Rdtsc();
}

#endif

#endif  // !SE_PUBLIC_TIER0_RDTSC_H_
