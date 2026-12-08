//========= Copyright Valve Corporation, All rights reserved. ============//
//
// Purpose: 
//
//=============================================================================

#include "tier1/reliabletimer.h"

#if defined(_WIN32) || defined(_PS3)
int64 CReliableTimer::sm_nPerformanceFrequency = 0;
#else
// dimhotepus: Constant-initialized: CLOCK_MONOTONIC ticks are nanoseconds.
// No write from constructors, so concurrent construction does not race.
int64 CReliableTimer::sm_nPerformanceFrequency = 1'000'000'000;
#endif
bool CReliableTimer::sm_bUseQPC = false;

#ifdef _WIN32
#include "winlite.h"
#elif defined(POSIX)
#include <ctime>
#endif

//-----------------------------------------------------------------------------
// Purpose: Constructor
//-----------------------------------------------------------------------------
CReliableTimer::CReliableTimer()
{
	m_nPerformanceCounterStart = 0;
	m_nPerformanceCounterEnd = 0;
	m_nPerformanceCounterLimit = 0;

#ifdef _WIN32
	// calculate performance frequency the first time we use a timer
	if ( 0 == sm_nPerformanceFrequency )
	{
		// Are we on a bad CPU?
		sm_bUseQPC = false; // todo
		const CPUInformation &cpu = *GetCPUInformation();
		sm_bUseQPC = ( ( 0 == Q_stricmp( cpu.m_szProcessorID, "AuthenticAMD" ) )
			&& ( cpu.m_nPhysicalProcessors > 1 )
			&& !cpu.m_bSSE41 );

		if ( sm_bUseQPC )
		{
			LARGE_INTEGER li;
			QueryPerformanceFrequency( &li );
			sm_nPerformanceFrequency = li.QuadPart;
		}
		else
		{
			sm_nPerformanceFrequency = g_ClockSpeed;
		}
	}
#elif defined(_PS3)
	// On PowerPC, the time base register increment frequency is implementation dependent, and doesn't have to be constant.
	// On PS3, measured it to be just shy of 80Mhz on the PPU and doesn't seem to change
	if ( sm_nPerformanceFrequency == 0 )
		sm_nPerformanceFrequency = sys_time_get_timebase_frequency(); 
#else
	// dimhotepus: Was g_ClockSpeed (nominal CPU clock), which is not the TSC
	// rate on modern CPUs and meaningless on ARM / RISC-V. POSIX uses
	// CLOCK_MONOTONIC nanoseconds (see sm_nPerformanceFrequency definition
	// and GetPerformanceCountNow).
#endif
}


//-----------------------------------------------------------------------------
// Purpose: Returns current QueryPerformanceCounter value
//-----------------------------------------------------------------------------
int64 CReliableTimer::GetPerformanceCountNow()
{
	//VPROF_BUDGET( "CReliableTimer::GetPerformanceCountNow", VPROF_BUDGETGROUP_OTHER_UNACCOUNTED );
#ifdef _WIN32
	if ( sm_bUseQPC )
	{
		LARGE_INTEGER li = {};
		QueryPerformanceCounter( &li );
		return li.QuadPart;
	}
	else
	{
		CCycleCount CycleCount;
		CycleCount.Sample();
		return CycleCount.GetLongCycles();
	}
#elif defined( _PS3 )
	// use handy macro to grab tb
	uint64 ulNow;
	SYS_TIMEBASE_GET( ulNow );
	return ulNow;
#else
	// dimhotepus: Was rdtsc with "=A" constraint, which is edx:eax only on
	// 32-bit x86; on x86-64 it reads rax *or* rdx (half the TSC / garbage),
	// and arm64 / RISC-V did not compile. CLOCK_MONOTONIC is steady, never
	// goes backwards and is vDSO-fast on Linux / Android / FreeBSD / Apple.
	timespec ts;
	clock_gettime( CLOCK_MONOTONIC, &ts );
	return static_cast<int64>( ts.tv_sec ) * 1'000'000'000 + ts.tv_nsec;
#endif
}
