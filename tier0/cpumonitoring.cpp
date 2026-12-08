// Copyright (c) Valve Corporation, All rights reserved.
//
// A non-trivial number of Valve customers hit performance problems because their CPUs overheat
// and are thermally throttled. While thermal throttling is better than melting it is still a
// hardware flaw and it leads to a bad user experience. In some cases the CPU frequency drops
// (constantly or occasionally) by 50-75%, leading to equal or greater framerate drops.
//
// This is equivalent to a car that goes into limp-home mode to let it continue running after the
// radiator fails -- it's better than destroying the engine, but clearly it needs to be fixed.
//
// When CPU monitoring is enabled a bunch of background threads are created that wake up at
// the set frequency, spin in a loop to measure the actual usable CPU frequency, then sleep again.
// A delay loop is used to measure the frequency because this is portable (it works for Intel,
// AMD and ARM and handles both frequency throttling and duty-cycle reductions) and it doesn't
// require administrator privileges. This technique has been used in VTrace for a while.
//
// NOTE: the TSC cannot be used for this. On every CPU with an invariant TSC it ticks at a
// constant rate regardless of the actual core clock, so it never shows throttling.
//
// m_percentage is relative to the clock the OS reports:
//   Windows:     CallNtPowerInformation CurrentMhz (usually the nominal clock).
//   Linux:       cpufreq base_frequency, else cpuinfo_max_freq (may include boost).
//   macOS Intel: hw.cpufrequency (nominal clock).
// When the OS reports nothing (Apple Silicon, Linux without cpufreq) it is relative to the
// highest frequency measured since monitoring was enabled.
//
// Everything is standard C++17 except what the standard library cannot express:
//   - thread affinity and priority (Win32 / pthread / QoS), applied by each thread to itself;
//   - the OS-reported clock (CallNtPowerInformation / sysfs / sysctl);
//   - the CPU list (current processor group on Windows, process affinity on Linux);
//   - ThreadSetDebugName and Plat_FloatTime, kept so names and timestamps match the engine.
//
// Platform notes:
//   Windows: one thread per CPU of the current processor group, pinned, high priority.
//   Linux:   one thread per CPU the process may run on, pinned, normal priority
//            (raising priority needs CAP_SYS_NICE).
//   macOS:   one unpinned thread per logical CPU at user-interactive QoS, which steers them
//            to performance cores on Apple Silicon. macOS has no hard thread affinity.
//
// This code doesn't use normal worker threads because of the special purpose nature of this
// work. The threads are started on demand and are never terminated, in order to simplify
// the code.

#include "stdafx.h"
#include "tier0/cpumonitoring.h"

// dimhotepus: Explicit branch per platform from tier0/os.h macros.  The old
// #else (macOS) branch also caught FreeBSD and other POSIX, which have no
// <sys/qos.h> and did not compile; they now get their own / a generic branch.
#if defined(PLATFORM_WINDOWS_PC)
#define S1_CPUMON_WINDOWS 1
#elif defined(LINUX) || defined(_LINUX)  // Android included.
#define S1_CPUMON_LINUX 1
#elif defined(PLATFORM_APPLE)  // macOS and iOS.
#define S1_CPUMON_MAC 1
#elif defined(PLATFORM_FREEBSD)
#define S1_CPUMON_FREEBSD 1
#else
#define S1_CPUMON_GENERIC 1
#endif

// dimhotepus: tier0's own threading (CThreadMutex, CThreadEvent,
// CreateSimpleThread, ThreadSetAffinity, GetCPUInformation) instead of
// std::mutex / std::condition_variable / std::thread.
#include "tier0/threadtools.h"

#include <algorithm>
#include <chrono>
#include <climits>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#if defined(S1_CPUMON_WINDOWS)
#include "winlite.h"
#include <powrprof.h>
#pragma comment(lib, "PowrProf.lib")
#elif defined(S1_CPUMON_LINUX)
#include <fstream>
#include <sched.h>
#elif defined(S1_CPUMON_MAC)
#include <pthread.h>
#include <sys/qos.h>
#include <sys/sysctl.h>
#elif defined(S1_CPUMON_FREEBSD)
#include <sys/types.h>
#include <sys/sysctl.h>
#endif

namespace {

constexpr unsigned kPostMeasureMs = 5;
constexpr unsigned kMinimumDelayMs = 300;

constexpr int kMaxCPUs = 128;

// State shared between the heartbeat thread and callers.
struct SharedState
{
	// This lock protects everything below.
	CThreadMutex lock;
	// Wakes the heartbeat when delayMs changes. Auto-reset; the heartbeat
	// re-reads the state under the lock after every wakeup.
	CThreadEvent settingsChanged;
	CPUFrequencyResults results{};
	// Highest frequency measured since monitoring was (re)enabled. Baseline for
	// m_percentage when the OS does not report a clock.
	double peakHz = 0;
	// Interval between measurements; 0 means disabled.
	unsigned delayMs = 0;
	// Set when monitoring is (re-)enabled: measure without waiting for the interval.
	bool measureNow = false;
};

// Detached threads never terminate and keep using this state during and after
// static destruction, so it is intentionally leaked rather than a static object.
[[nodiscard]] SharedState& Shared()
{
	static SharedState* state = new SharedState;
	return *state;
}

// ---------------------------------------------------------------------------
// Measurement
// ---------------------------------------------------------------------------

// The delay loop: a chain of dependent add/xor pairs. Both instructions have 1-cycle latency
// on every x86 and ARM64 core, so the chain runs at exactly one op per cycle at the current
// core clock, throttled or not. Add and xor are mixed so a compiler cannot fold the chain
// into a closed form (a pure add chain is linear and collapses into multiplies).
//
// The chain must stay in registers. Compiled without optimization, every op goes through
// the stack and costs a store-to-load forward (~5 cycles), under-reporting the clock ~5x.
// So the loop is written in assembly wherever the compiler allows it, and the C++
// fallback is forced to be optimized.
constexpr unsigned kDelayLoops = 50000;
constexpr unsigned kOpsPerLoop = 32;

#if ( defined(__GNUC__) || defined(__clang__) ) && ( defined(__x86_64__) || defined(__i386__) )

#define S1_CPUMON_X2( s ) s s
#define S1_CPUMON_X4( s ) S1_CPUMON_X2( s ) S1_CPUMON_X2( s )
#define S1_CPUMON_X16( s ) S1_CPUMON_X4( S1_CPUMON_X4( s ) )

// GCC / Clang / clang-cl on x86: native-width registers, operand size inferred.
void RunDelayLoop()
{
	std::uintptr_t a = 1, b = 1, n = kDelayLoops;
	// "memory" keeps the loop between the surrounding clock reads.
	__asm__ __volatile__(
		"1:\n\t"
		S1_CPUMON_X16( "add %[b], %[a]\n\t" "xor %[a], %[b]\n\t" )
		"sub $1, %[n]\n\t"
		"jnz 1b"
		: [a] "+r"( a ), [b] "+r"( b ), [n] "+r"( n )
		:
		: "cc", "memory" );
}

#elif ( defined(__GNUC__) || defined(__clang__) ) && defined(__aarch64__)

#define S1_CPUMON_X2( s ) s s
#define S1_CPUMON_X4( s ) S1_CPUMON_X2( s ) S1_CPUMON_X2( s )
#define S1_CPUMON_X16( s ) S1_CPUMON_X4( S1_CPUMON_X4( s ) )

// GCC / Clang on ARM64 (Linux, Apple Silicon).
void RunDelayLoop()
{
	std::uintptr_t a = 1, b = 1, n = kDelayLoops;
	__asm__ __volatile__(
		"1:\n\t"
		S1_CPUMON_X16( "add %[a], %[a], %[b]\n\t" "eor %[b], %[b], %[a]\n\t" )
		"subs %[n], %[n], #1\n\t"
		"b.ne 1b"
		: [a] "+r"( a ), [b] "+r"( b ), [n] "+r"( n )
		:
		: "cc", "memory" );
}

#elif defined(_MSC_VER) && defined(_M_IX86)

#define S1_CPUMON_MSVC_STEP __asm add eax, edx __asm xor edx, eax
#define S1_CPUMON_MSVC_X2   S1_CPUMON_MSVC_STEP S1_CPUMON_MSVC_STEP
#define S1_CPUMON_MSVC_X4   S1_CPUMON_MSVC_X2 S1_CPUMON_MSVC_X2
#define S1_CPUMON_MSVC_X16  S1_CPUMON_MSVC_X4 S1_CPUMON_MSVC_X4 S1_CPUMON_MSVC_X4 S1_CPUMON_MSVC_X4

// MSVC x86 inline assembly.
void RunDelayLoop()
{
	__asm
	{
		mov eax, 1
		mov edx, 1
		mov ecx, kDelayLoops
	cpumon_top:
	}
	S1_CPUMON_MSVC_X16
	__asm
	{
		dec ecx
		jnz cpumon_top
	}
}
#undef S1_CPUMON_MSVC_STEP

#else

#define S1_CPUMON_X2( s ) s s
#define S1_CPUMON_X4( s ) S1_CPUMON_X2( s ) S1_CPUMON_X2( s )
#define S1_CPUMON_X16( s ) S1_CPUMON_X4( S1_CPUMON_X4( s ) )

// MSVC x64 / ARM64 have no inline assembly. Force this function to be optimized even in
// debug builds. If your toolchain ignores this (verify in the disassembly), build this file
// with /O2 and without /RTC.
#if defined(_MSC_VER)
#pragma optimize( "gt", on )
#endif

// Keeps the chain observable so it is not optimized away or moved.
volatile std::uint64_t g_delayLoopSink;

void RunDelayLoop()
{
	std::uint64_t a = g_delayLoopSink | 1U;
	std::uint64_t b = a;

	for ( unsigned i = 0; i < kDelayLoops; ++i )
	{
		S1_CPUMON_X16( a += b; b ^= a; )
		// Off the critical path; pins the loop between the two clock reads.
		g_delayLoopSink = a;
	}

	g_delayLoopSink = a + b;
}

#if defined(_MSC_VER)
#pragma optimize( "", on )
#endif

#endif

#undef S1_CPUMON_X16
#undef S1_CPUMON_X4
#undef S1_CPUMON_X2

// Runs the delay loop once and returns the core clock it ran at, in Hz.
[[nodiscard]] std::int64_t MeasureDelayLoopFrequency()
{
	using Clock = std::chrono::steady_clock;

	const auto start = Clock::now();
	RunDelayLoop();
	const auto end = Clock::now();

	const auto elapsedNs = std::chrono::duration_cast<std::chrono::nanoseconds>( end - start ).count();
	if ( elapsedNs <= 0 )
	{
		return 0;
	}

	constexpr std::uint64_t kCycles = std::uint64_t{ kDelayLoops } * kOpsPerLoop;
	return static_cast<std::int64_t>( kCycles * 1000000000ULL / static_cast<std::uint64_t>( elapsedNs ) );
}

// Measures the CPU frequency until it stops rising, and returns the highest sample.
//
// A core that was idle runs at a low clock and needs time to ramp up after the thread wakes
// (about 1 ms with hardware-managed P-states, tens of ms when the OS manages them), so a fixed
// handful of 0.3 ms samples mostly measures the ramp. Sampling stops once kStableSamples in a
// row fail to beat the best by more than 1%, or after kMaxSampling.
//
// The best sample wins because any given sample might be slowed by interrupts or context
// switches, so the fastest run should indicate the true performance.
[[nodiscard]] std::int64_t GetSampledFrequency()
{
	using Clock = std::chrono::steady_clock;

	// Seven seems like a good number -- it makes it likely that a couple of the
	// samples will not hit any interrupts.
	constexpr int kStableSamples = 7;
	constexpr auto kMaxSampling = std::chrono::milliseconds( 50 );

	const auto deadline = Clock::now() + kMaxSampling;

	std::int64_t best = 0;
	int sinceImprovement = 0;

	while ( sinceImprovement < kStableSamples && Clock::now() < deadline )
	{
		const std::int64_t frequency = MeasureDelayLoopFrequency();

		// More than 1% above the best: still ramping up.
		if ( frequency > best + best / 100 )
		{
			sinceImprovement = 0;
		}
		else
		{
			++sinceImprovement;
		}

		best = std::max( best, frequency );
	}

	return best;
}

// ---------------------------------------------------------------------------
// Platform: thread placement (no standard equivalent)
// ---------------------------------------------------------------------------

// dimhotepus: Pinning goes through tier0's ThreadSetAffinity, whose mask is an
// intp: CPUs past its width are measured unpinned instead.
constexpr int kMaxPinnableCPU = static_cast<int>( sizeof( intp ) * CHAR_BIT );

// Pins the calling thread to cpu (if >= 0) and raises its priority/QoS.
void ConfigureCurrentThread( [[maybe_unused]] int cpu )
{
#if defined(S1_CPUMON_MAC)
	// No hard affinity on Apple platforms. User-interactive QoS is the highest
	// class an app can use and steers threads to performance cores.
	pthread_set_qos_class_self_np( QOS_CLASS_USER_INTERACTIVE, 0 );
#else
	if ( cpu >= 0 && cpu < kMaxPinnableCPU )
	{
		ThreadSetAffinity( ThreadGetCurrentHandle(), static_cast<intp>( uintp{ 1 } << cpu ) );
	}
#if defined(S1_CPUMON_WINDOWS)
	// Elsewhere priority is left alone: raising it needs privileges (CAP_SYS_NICE).
	ThreadSetPriority( ThreadGetCurrentHandle(), TP_PRIORITY_HIGHEST );
#endif
#endif
}

// Returns the logical CPUs to measure (-1 = unpinned).
[[nodiscard]] std::vector<int> EnumerateCpus()
{
	std::vector<int> cpus;

	// dimhotepus: tier0's CPU information instead of std::thread::hardware_concurrency.
	const CPUInformation *cpuInfo = GetCPUInformation();
	const int logicalCpus = std::clamp( cpuInfo ? static_cast<int>( cpuInfo->m_nLogicalProcessors ) : 1, 1, kMaxCPUs );

#if defined(S1_CPUMON_WINDOWS)
	// CPUs of the current processor group: a thread affinity mask cannot address
	// more than that (32 CPUs in a 32-bit process).
	SYSTEM_INFO systemInfo;
	::GetSystemInfo( &systemInfo );

	const int winCpuCount = std::min( { static_cast<int>( systemInfo.dwNumberOfProcessors ),
		kMaxPinnableCPU, kMaxCPUs } );
	for ( int cpu = 0; cpu < winCpuCount; ++cpu )
	{
		cpus.push_back( cpu );
	}
#elif defined(S1_CPUMON_LINUX)
	// Only CPUs this process may run on (respects taskset / cpusets).
	cpu_set_t allowed;
	CPU_ZERO( &allowed );
	if ( sched_getaffinity( 0, sizeof( allowed ), &allowed ) == 0 )
	{
		for ( int cpu = 0; cpu < CPU_SETSIZE && static_cast<int>( cpus.size() ) < kMaxCPUs; ++cpu )
		{
			if ( CPU_ISSET( cpu, &allowed ) )
			{
				cpus.push_back( cpu );
			}
		}
	}
#elif defined(S1_CPUMON_FREEBSD)
	// ThreadSetAffinity pins on FreeBSD; a CPU outside our cpuset just stays unpinned.
	for ( int cpu = 0; cpu < std::min( logicalCpus, kMaxPinnableCPU ); ++cpu )
	{
		cpus.push_back( cpu );
	}
#endif

	if ( cpus.empty() )
	{
		// Apple, other POSIX, or the platform query failed: unpinned threads.
		cpus.assign( static_cast<size_t>( logicalCpus ), -1 );
	}

	return cpus;
}

// ---------------------------------------------------------------------------
// Platform: reported clock (no standard equivalent)
// ---------------------------------------------------------------------------

#if defined(S1_CPUMON_WINDOWS)

/*
Note that this structure definition was accidentally omitted from WinNT.h. This error will be
corrected in the future. In the meantime, to compile your application, include the structure
definition contained in this topic in your source code.

See https://learn.microsoft.com/en-us/windows/win32/power/processor-power-information-str
*/
struct PROCESSOR_POWER_INFORMATION {
	ULONG Number;
	ULONG MaxMhz;
	ULONG CurrentMhz;
	ULONG MhzLimit;
	ULONG MaxIdleState;
	ULONG CurrentIdleState;
};

class ReportedClock
{
public:
	explicit ReportedClock( const std::vector<int>& )
		// CallNtPowerInformation needs room for every processor in the system, or it fails.
		: m_powerInfo( ::GetActiveProcessorCount( ALL_PROCESSOR_GROUPS ) )
	{
	}

	// Highest clock Windows reports across all processors, in Hz, or 0 on failure.
	// Queried every round: it can change with the power plan.
	[[nodiscard]] double QueryHz()
	{
		if ( m_powerInfo.empty() )
		{
			return 0;
		}

		const auto size = static_cast<ULONG>( m_powerInfo.size() * sizeof( m_powerInfo[0] ) );
		if ( ::CallNtPowerInformation( ProcessorInformation, nullptr, 0, m_powerInfo.data(), size ) != 0 )
		{
			return 0;
		}

		ULONG maxMhz = 0;
		for ( const auto& info : m_powerInfo )
		{
			maxMhz = std::max( maxMhz, info.CurrentMhz );
		}
		return static_cast<double>( maxMhz ) * 1e6;
	}

private:
	std::vector<PROCESSOR_POWER_INFORMATION> m_powerInfo;
};

#elif defined(S1_CPUMON_LINUX)

class ReportedClock
{
public:
	// Static on Linux, so it is read once. Highest across measured CPUs: on hybrid
	// CPUs that is a performance core, matching the max-across-threads measurement.
	explicit ReportedClock( const std::vector<int>& cpus )
	{
		std::uint64_t maxKhz = 0;
		for ( const int cpu : cpus )
		{
			if ( cpu < 0 )
			{
				continue;
			}

			// base_frequency (intel_pstate) is the nominal clock; cpuinfo_max_freq
			// is the hardware maximum and may include boost.
			std::uint64_t khz = ReadCpufreqKhz( cpu, "base_frequency" );
			if ( !khz )
			{
				khz = ReadCpufreqKhz( cpu, "cpuinfo_max_freq" );
			}
			maxKhz = std::max( maxKhz, khz );
		}

		m_hz = static_cast<double>( maxKhz ) * 1e3;
	}

	[[nodiscard]] double QueryHz() const { return m_hz; }

private:
	// Reads a cpufreq value (kHz) for one CPU, or 0 if unavailable.
	[[nodiscard]] static std::uint64_t ReadCpufreqKhz( int cpu, const char* file )
	{
		std::ifstream in{ "/sys/devices/system/cpu/cpu" + std::to_string( cpu ) + "/cpufreq/" + file };
		std::uint64_t khz = 0;
		return ( in >> khz ) ? khz : 0;
	}

	double m_hz = 0;
};

#elif defined(S1_CPUMON_MAC)

class ReportedClock
{
public:
	// Intel Macs only. Apple Silicon has no single nominal clock and reports nothing.
	explicit ReportedClock( const std::vector<int>& )
	{
		std::uint64_t hz = 0;
		size_t len = sizeof( hz );
		if ( sysctlbyname( "hw.cpufrequency", &hz, &len, nullptr, 0 ) == 0 )
		{
			m_hz = static_cast<double>( hz );
		}
	}

	[[nodiscard]] double QueryHz() const { return m_hz; }

private:
	double m_hz = 0;
};

#elif defined(S1_CPUMON_FREEBSD)

class ReportedClock
{
public:
	// dimhotepus: FreeBSD reports the nominal clock in MHz as hw.clockrate (x86).
	// Elsewhere it is absent and peakHz is the baseline.
	explicit ReportedClock( const std::vector<int>& )
	{
		int mhz = 0;
		size_t len = sizeof( mhz );
		if ( sysctlbyname( "hw.clockrate", &mhz, &len, nullptr, 0 ) == 0 && mhz > 0 )
		{
			m_hz = static_cast<double>( mhz ) * 1e6;
		}
	}

	[[nodiscard]] double QueryHz() const { return m_hz; }

private:
	double m_hz = 0;
};

#else  // S1_CPUMON_GENERIC

class ReportedClock
{
public:
	// dimhotepus: No portable source: report nothing, peakHz is the baseline.
	explicit ReportedClock( const std::vector<int>& ) {}

	[[nodiscard]] static double QueryHz() { return 0; }
};

#endif

// ---------------------------------------------------------------------------
// Monitor
// ---------------------------------------------------------------------------

class CPUMonitor
{
public:
	// One-time thread setup. Returns false if monitoring cannot run.
	[[nodiscard]] bool Start()
	{
		const std::vector<int> cpus = EnumerateCpus();
		m_reportedClock.emplace( cpus );

		// Fixed size before any thread starts: threads hold pointers into it.
		// dimhotepus: unique_ptr<Slot[]>, CThreadEvent is not movable.
		m_slots = std::make_unique<Slot[]>( cpus.size() );

		int started = 0;
		for ( size_t i = 0; i < cpus.size(); ++i )
		{
			Slot& slot = m_slots[ static_cast<size_t>( started ) ];
			slot.owner = this;
			slot.index = static_cast<int>( i );
			slot.cpu = cpus[i];

			// Only count threads that actually run, so the heartbeat never waits for a
			// completion that cannot come.
			if ( StartDetached( &CPUMonitor::MeasureThreadProc, &slot ) )
			{
				++started;
			}
		}

		{
			AUTO_LOCK( m_syncMutex );
			m_numSlots = started;
		}

		if ( started == 0 )
		{
			return false;
		}

		// Create the thread which tells the measurement threads to wake up periodically.
		return StartDetached( &CPUMonitor::HeartbeatThreadProc, this );
	}

private:
	struct Slot
	{
		CPUMonitor* owner = nullptr;
		CThreadEvent wake;           // Heartbeat -> this thread, auto-reset: one round per Set().
		std::int64_t frequency = 0;  // Guarded by m_syncMutex.
		int index = 0;               // For the thread name.
		int cpu = -1;                // Logical CPU to pin to, or -1 for unpinned.
	};

	// dimhotepus: tier0's CreateSimpleThread + ThreadDetach / ReleaseThreadHandle
	// instead of std::thread(...).detach(): same thread setup (VCR hooks, data
	// breakpoints on Windows) as every other tier0 thread, no exceptions.
	[[nodiscard]] static bool StartDetached( ThreadFunc_t fn, void* param ) noexcept
	{
		ThreadHandle_t thread = CreateSimpleThread( fn, param );
		if ( !thread )
		{
			return false;
		}

		ThreadDetach( thread );
		ReleaseThreadHandle( thread );
		return true;
	}

	static unsigned MeasureThreadProc( void* param )
	{
		Slot* slot = static_cast<Slot*>( param );
		slot->owner->MeasureThread( *slot );
		return 0;
	}

	static unsigned HeartbeatThreadProc( void* param )
	{
		static_cast<CPUMonitor*>( param )->HeartbeatThread();
		return 0;
	}

	// Measurement thread, one per logical CPU.
	[[noreturn]] void MeasureThread( Slot& slot )
	{
		ConfigureCurrentThread( slot.cpu );

		// dimhotepus: Add thread name to aid debugging.
		const std::string threadName = "CPUBurnMon#" + std::to_string( slot.index );
		ThreadSetDebugName( threadName.c_str() );

		for ( ; ; )
		{
			// Wait until the heartbeat says it's time to measure. The per-slot
			// auto-reset event gives exactly one measurement per thread per round.
			slot.wake.Wait();

			const std::int64_t frequency = GetSampledFrequency();

			// Tell the heartbeat thread that one thread has completed.
			AUTO_LOCK( m_syncMutex );
			slot.frequency = frequency;
			if ( --m_pending == 0 )
			{
				m_allDone.Set();
			}
		}
	}

	// Runs one measurement round on every thread; returns the highest frequency in Hz.
	[[nodiscard]] std::int64_t MeasureRound()
	{
		int numSlots;
		{
			AUTO_LOCK( m_syncMutex );
			numSlots = m_numSlots;
			m_pending = numSlots;
		}

		for ( int i = 0; i < numSlots; ++i )
		{
			m_slots[ static_cast<size_t>( i ) ].wake.Set();
		}

		// Avoid having the heartbeat thread fighting for cycles. Not strictly necessary.
		ThreadSleep( kPostMeasureMs );

		// Wait for all of the measurement threads to finish. Auto-reset and only
		// set by the last thread of a round, so it can't carry over a stale signal.
		m_allDone.Wait();

		AUTO_LOCK( m_syncMutex );
		std::int64_t maxActualFreq = 0;
		for ( int i = 0; i < numSlots; ++i )
		{
			maxActualFreq = std::max( maxActualFreq, m_slots[ static_cast<size_t>( i ) ].frequency );
		}
		return maxActualFreq;
	}

	// Master control thread to periodically wake the measurement threads.
	[[noreturn]] void HeartbeatThread()
	{
		// dimhotepus: Add thread name to aid debugging.
		ThreadSetDebugName( "CPUBurnHeartbeat" );

		ReportedClock& reportedClock = *m_reportedClock;
		SharedState& shared = Shared();

		for ( ; ; )
		{
			// While disabled, block until monitoring is enabled again: no periodic
			// wakeups and no load. Measurement threads are already blocked on their events.
			for ( ; ; )
			{
				{
					AUTO_LOCK( shared.lock );
					if ( shared.delayMs != 0 )
					{
						shared.measureNow = false;
						break;
					}
				}
				shared.settingsChanged.Wait();
			}

			const double reportedHz = reportedClock.QueryHz();
			const std::int64_t maxActualFreq = MeasureRound();

			// Read and write all the state that is shared with the main thread while holding the lock.
			{
				AUTO_LOCK( shared.lock );

				// TODO: kFudgeFactor was tuned for the old measurement; recalibrate.
				constexpr double kFudgeFactor = 1.03;	// Make results match reality better
				const double actualHz = static_cast<double>( maxActualFreq ) * kFudgeFactor;

				shared.peakHz = std::max( shared.peakHz, actualHz );
				const double baselineHz = reportedHz > 0 ? reportedHz : shared.peakHz;

				shared.results.m_timeStamp = Plat_FloatTime();
				shared.results.m_GHz = static_cast<float>( actualHz / 1e9 );
				shared.results.m_percentage = baselineHz > 0
					? static_cast<float>( 100.0 * actualHz / baselineHz )
					: 0.0f;

				if ( shared.results.m_percentage > 0 &&
					 ( shared.results.m_lowestPercentage == 0 || shared.results.m_percentage < shared.results.m_lowestPercentage ) )
				{
					shared.results.m_lowestPercentage = shared.results.m_percentage;
				}
			}

			// Wait out the interval, waking early when the settings change:
			//   disabled          -> leave, then block above until re-enabled;
			//   (re-)enabled      -> leave and measure right away (measureNow);
			//   interval changed  -> restart the wait with the new interval.
			for ( ; ; )
			{
				unsigned delayMs;
				{
					AUTO_LOCK( shared.lock );
					if ( shared.delayMs == 0 || shared.measureNow )
					{
						break;
					}
					delayMs = shared.delayMs;
				}

				// Timed out: the interval elapsed, measure again.
				if ( !shared.settingsChanged.Wait( delayMs ) )
				{
					break;
				}
			}
		}
	}

	std::unique_ptr<Slot[]> m_slots;
	std::optional<ReportedClock> m_reportedClock;  // Constructed in Start().

	CThreadMutex m_syncMutex;
	CThreadEvent m_allDone;            // Measurement threads -> heartbeat, auto-reset.
	int m_pending = 0;                 // Threads still measuring this round.
	int m_numSlots = 0;                // Threads that started.
};

// Threads are detached and never terminate, so the monitor must outlive static
// destruction: it is intentionally leaked, like the shared state.
CPUMonitor& GetMonitor()
{
	static CPUMonitor* monitor = new CPUMonitor;
	return *monitor;
}

}  // namespace


PLATFORM_INTERFACE CPUFrequencyResults GetCPUFrequencyResults( bool fGetDisabledResults )
{
	SharedState& shared = Shared();
	AUTO_LOCK( shared.lock );

	// Results of a disabled monitor are stale: only return them when asked to.
	if ( shared.delayMs != 0 || fGetDisabledResults )
	{
		return shared.results;
	}

	// Return zero initialized struct.
	return {};
}

PLATFORM_INTERFACE bool SetCPUMonitoringInterval( unsigned nDelayMilliseconds )
{
	// Clamp the delay to a minimum value to save users from running the
	// measurements too frequently. 0 disables monitoring.
	if ( nDelayMilliseconds && nDelayMilliseconds < kMinimumDelayMs )
		nDelayMilliseconds = kMinimumDelayMs;

	// Threads are only created the first time monitoring is enabled.
	if ( nDelayMilliseconds )
	{
		static const bool s_started = GetMonitor().Start();
		if ( !s_started )
			return false;
	}

	SharedState& shared = Shared();
	{
		AUTO_LOCK( shared.lock );
		if ( nDelayMilliseconds && shared.delayMs == 0 )
		{
			// If we are enabling/re-enabling then reset the stats and measure right away.
			shared.results = {};
			shared.peakHz = 0;
			shared.measureNow = true;
		}
		shared.delayMs = nDelayMilliseconds;
	}
	shared.settingsChanged.Set();

	return true;
}
