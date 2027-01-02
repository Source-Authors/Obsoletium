// Copyright Valve Corporation, All rights reserved.

#ifndef SE_PUBLIC_TIER0_PLATFORM_H_
#define SE_PUBLIC_TIER0_PLATFORM_H_

// dimhotepus: OS detection, platform type macros and PLATFORM_DIR are in os.h.
#include "os.h"

// dimhotepus: No __STDC_LIMIT_MACROS (reserved name): C++11 <cstdint> defines
// INT*_MAX etc. unconditionally, the macro only mattered for C99 <stdint.h>.
#include <cstdint>

#include "wchartypes.h"
#include "basetypes.h"
#include "valve_off.h"

#ifndef PLAT_COMPILE_TIME_ASSERT
#define PLAT_COMPILE_TIME_ASSERT( pred )	static_assert(pred);
#endif

// feature enables
#define NEW_SOFTWARE_LIGHTING

#ifdef POSIX
#include <csignal>     // raise, SIGTRAP (DebuggerBreak)
#endif

#include <algorithm>    // std::nth_element
#include <cmath>        // std::isfinite
#include <cstddef>      // offsetof, std::size_t
#include <cstring>      // std::memset, std::memcpy
#include <ctime>        // time_t, struct tm
#include <iterator>     // std::size, std::begin, std::end
#include <new>          // placement new
#include <type_traits>
#include <utility>      // std::forward, std::move

// dimhotepus: __GCC__ doesn't exist, so x86intrin.h was never included.
#if defined(_WIN32)
#include <intrin.h>  // __rdtsc, __rdtscp, _mm_lfence, __debugbreak, _byteswap_*
#elif defined(PLATFORM_INTEL)
#include <x86intrin.h>  // __rdtsc, __rdtscp, _mm_lfence
#endif

#include "valve_minmax_on.h"	// GCC 4.2.2 headers screw up our min/max defs.

// dimhotepus: POSIX stand-ins for Windows types / CRT names are in win_compat.h.
#include "win_compat.h"

//-----------------------------------------------------------------------------
// Set up platform type defines.
//-----------------------------------------------------------------------------

// From steam/steamtypes.h
// RTime32
// We use this 32 bit time representing real world time.
// It offers 1 second resolution beginning on January 1, 1970 (Unix time)
using RTime32 = uint32;

using float32 = float;
using float64 = double;

// for when we don't care about how many bits we use
using uint = unsigned int;

// MSVC CRT uses 0x7fff while gcc uses MAX_INT, leading to mismatches between platforms
// As a result, we pick the least common denominator here.  This should be used anywhere
// you might typically want to use RAND_MAX
#define VALVE_RAND_MAX 0x7fff

// offsetof is provided by <cstddef>.

// dimhotepus: Deprecated, use AlignValue
#define ALIGN_VALUE( val, alignment ) AlignValue(val, alignment) //  need macro for constant expression

// Used to step into the debugger
#if defined( _WIN32 )
#define DebuggerBreak()  __debugbreak()
#elif defined( __clang__ )
		// On OSX, SIGTRAP doesn't really stop the thread cold when debugging.
		// dimhotepus: Use the precise trap instruction for the target CPU
		// (int3 on x86, brk on ARM64).  Without a debugger it raises SIGTRAP
		// just like raise(SIGTRAP).  Old code used x86-only "int $3" asm and
		// an unbraced if/else (dangling-else hazard).
#define DebuggerBreak()  __builtin_debugtrap()
#else
#define DebuggerBreak()  raise(SIGTRAP)
#endif
#define	DebuggerBreakIfDebugging() if ( !Plat_IsInDebugSession() ) ; else DebuggerBreak()

#define	DebuggerBreakIfDebugging_StagingOnly()

// Allows you to specify code that should only execute if we are in a staging build. Otherwise the code noops.
#define STAGING_ONLY_EXEC( _exec ) do { } while (0)

// Pull in the /analyze code annotations.
#include "annotations.h"

//-----------------------------------------------------------------------------
// Convert int<-->pointer, avoiding 32/64-bit compiler warnings:
//-----------------------------------------------------------------------------
template<typename T>
[[nodiscard]] inline std::enable_if_t<std::is_integral_v<T>, void*> INT_TO_POINTER(T i) noexcept {
	if constexpr (std::is_unsigned_v<T>) {
		return reinterpret_cast<void*>(static_cast<uintp>(i));
	} else {
		return reinterpret_cast<void*>(static_cast<intp>(i));
	}
}
// Truncates the pointer to a 32-bit int / uint by design (handles, cookies and
// ids stashed in pointer-sized slots); R only selects signed vs unsigned.
template <typename R, typename T>
[[nodiscard]] inline std::enable_if_t<std::is_pointer_v<T>, R> POINTER_TO_INT(T p) noexcept {
	static_assert(std::is_integral_v<R>, "POINTER_TO_INT result must be integral");
	if constexpr (std::is_unsigned_v<R>) {
		return static_cast<uint>(reinterpret_cast<uintp>(p));
	} else {
		return static_cast<int>(reinterpret_cast<intp>(p));
	}
}

// dimhotepus: stackalloc / mallocsize are in stackalloc.h.
#include "stackalloc.h"

// dimhotepus: DLL_EXPORT / DLL_IMPORT / PLATFORM_INTERFACE are in dll_export.h.
#include "dll_export.h"

// Force a function call site -not- to inlined. (useful for profiling)
// dimhotepus: intp, not int: casting a 64-bit pointer to int is ill-formed.
#define DONT_INLINE(a) (((intp)(a)+1)?(a):(a))

// Marks the codepath from here until the next branch entry point as unreachable,
// and asserts if any attempt is made to execute it.
// dimhotepus: do/while so "if (x) UNREACHABLE(); else ..." compiles.
#define UNREACHABLE() do { Assert(0); unreachable(); } while (0)

// In cases where no default is present or appropriate, this causes MSVC to generate
// as little code as possible, and throw an assertion in debug.
#define NO_DEFAULT default: { Assert(0); unreachable(); }

//-----------------------------------------------------------------------------
// fsel
//-----------------------------------------------------------------------------
[[nodiscard]] static FORCEINLINE float fsel(float fComparand, float fValGE, float fLT)
{
	return fComparand >= 0 ? fValGE : fLT;
}
[[nodiscard]] static FORCEINLINE double fsel(double fComparand, double fValGE, double fLT)
{
	return fComparand >= 0 ? fValGE : fLT;
}

// dimhotepus: SetupFPUControlWord* are in fpu_control.h.
#include "fpu_control.h"

// dimhotepus: Byte swapping / endian helpers are in byteorder.h.
#include "byteorder.h"

//-----------------------------------------------------------------------------
// Portability casting
//-----------------------------------------------------------------------------
// dimhotepus: TF2 & CS:GO backport.
template <typename Tdst, typename Tsrc>
[[nodiscard]] inline
#ifndef DEBUG
    constexpr
#endif
    Tdst
    size_cast(Tsrc val) noexcept {
  static_assert(
      sizeof(Tdst) <= sizeof(uint64) && sizeof(Tsrc) <= sizeof(uint64),
      "Okay in my defense there weren't any types larger than 64-bits when "
      "this code was written.");

  Tdst dst = (Tdst)val;

  if constexpr (sizeof(Tdst) < sizeof(Tsrc)) {
    // If this fails, the source value didn't actually fit in the destination
    // value--you'll need to change the return type's size to match the source
    // type in the calling code.
    if (val != (Tsrc)dst) {
      // Can't use assert here, and if this happens when running on a machine
      // internally we should crash in preference to missing the problem ( so
      // not DebuggerBreakIfDebugging() ).
      DebuggerBreak();
    }
  }

  return dst;
}

// When in benchmark mode, the timer returns a simple incremented value each time you call it.
//
// It should not be changed after startup unless you really know what you're doing. The only place
// that should do this is the benchmark code itself so it can output a legit duration.
PLATFORM_INTERFACE void				Plat_SetBenchmarkMode( bool bBenchmarkMode );	
PLATFORM_INTERFACE MUST_CHECK_RETURN bool				Plat_IsInBenchmarkMode();

PLATFORM_INTERFACE MUST_CHECK_RETURN double		Plat_FloatTime();		// Returns time in seconds since the module was loaded.
PLATFORM_INTERFACE MUST_CHECK_RETURN uint32		Plat_MSTime();			// Time in milliseconds.
PLATFORM_INTERFACE MUST_CHECK_RETURN uint64		Plat_USTime();			// Time in microseconds.
PLATFORM_INTERFACE char *						Plat_ctime( const time_t *timep, char *buf, size_t bufsize );
// dimhotepus: true on success, false on failure.
PLATFORM_INTERFACE MUST_CHECK_RETURN bool	Plat_GetModuleFilename( char *pOut, int nMaxBytes );

// dimhotepus: Abrupts process, no graceful shutdown.  Use with care.
// dimhotepus: Use extern "C" [[noreturn]] PLATFORM_CLASS hack for [[noreturn]] application.
extern "C" [[noreturn]] PLATFORM_CLASS void Plat_ExitProcess(int nCode);

// called to exit the process due to a fatal error. This allows for the application
// to handle providing a hook as well which can be called before exiting
// dimhotepus: Abrupts process, no graceful shutdown.  Use with care.
// dimhotepus: Use extern "C" [[noreturn]] PLATFORM_CLASS hack for [[noreturn]] application.
extern "C" [[noreturn]] PLATFORM_CLASS void Plat_ExitProcessWithError( int nCode, bool bGenerateMinidump = false );

//sets the callback that will be triggered by Plat_ExitProcessWithError. NULL is valid. The return value true indicates that
//the exit has been handled and no further processing should be performed. False will cause a minidump to be generated, and the process
//to be terminated
// dimhotepus: Dropped as not used.
// using ExitProcessWithErrorCBFn = bool (*)(int);
// dimhotepus: Dropped as not used.
// PLATFORM_INTERFACE void				Plat_SetExitProcessWithErrorCB( ExitProcessWithErrorCBFn pfnCB );

PLATFORM_INTERFACE struct tm *		Plat_gmtime( const time_t *timep, struct tm *result );
PLATFORM_INTERFACE time_t			Plat_timegm( struct tm *timeptr );
PLATFORM_INTERFACE struct tm *		Plat_localtime( const time_t *timep, struct tm *result );

// dimhotepus: Plat_Rdtsc / Plat_Rdtscp are in rdtsc.h.
#include "rdtsc.h"

[[nodiscard]] inline uint64_t Plat_MeasureRtscpOverhead()
{
	uint32_t coreIdStart, coreIdEnd;
	uint64_t overheads[64];
	for (size_t i{0}; i < std::size(overheads);)
	{
		uint64_t start = Plat_Rdtscp(coreIdStart);
		uint64_t end = Plat_Rdtscp(coreIdEnd);
		// Usually tsc synced over cores (constant_tsc), but due to UEFI / CPU
		// bugs all is possible.  So expect clock is monotonic only on a single
		// core.
		if (coreIdStart == coreIdEnd)
		{
			 overheads[i++] = end - start;
		}
	}

	// median.
	std::nth_element(std::begin(overheads),
		std::begin(overheads) + std::size(overheads) / 2,
		std::end(overheads));
	uint64_t median = overheads[std::size(overheads) / 2];

	return median;
}

enum class Plat_MessageBoxButton : unsigned
{
	// Function call failed / no button.
	None = 0,
	// Cancel button was selected, or the dialog was dismissed (Esc, Alt-F4,
	// close button).  Dismissal is only possible when Cancel is offered.
	Cancel = 0x1,
	No = 0x2,
	Ok = 0x4,
	Retry = 0x8,
	Yes = 0x10
};

// NOTE: these are exclusive values, not flags.
enum class Plat_MessageBoxIcon : unsigned
{
	None = 0,
	Information = 0x1,
	Warning = 0x2,
	Error = 0x4
};

[[nodiscard]] constexpr Plat_MessageBoxButton operator |(
	Plat_MessageBoxButton left,
	Plat_MessageBoxButton right)
{
	return static_cast<Plat_MessageBoxButton>(
		to_underlying(left) |
		to_underlying(right));
}

[[nodiscard]] constexpr Plat_MessageBoxButton operator &(
    Plat_MessageBoxButton left,
	Plat_MessageBoxButton right) {
	return static_cast<Plat_MessageBoxButton>(
		to_underlying(left) &
		to_underlying(right));
}

// dimhotepus: Crossplatform message box.
PLATFORM_INTERFACE Plat_MessageBoxButton Plat_MessageBox( IN_Z const char* title,
										 IN_Z const char* mainInstruction,
										 IN_Z const char* content,
										 Plat_MessageBoxButton buttons,
										 Plat_MessageBoxIcon icon );

// b/w compatibility
#define Sys_FloatTime Plat_FloatTime

// Protect against bad auto operator=
#define DISALLOW_OPERATOR_EQUAL( _classname )			\
	public:											\
		_classname &operator=( const _classname & ) = delete;

// Define a reasonable operator=
#define IMPLEMENT_OPERATOR_EQUAL( _classname )			\
	public:												\
		_classname &operator=( const _classname &src )	\
		{												\
			if ( this != &src )							\
				memcpy( static_cast< void * >( this ), &src, sizeof( _classname ) ); \
			return *this;								\
		}

// Processor Information:
struct CPUInformation
{
	int	 m_Size;		// Size of this structure, for forward compatability.

	bool m_bRDTSC : 1,	// Is RDTSC supported?
		 m_bCMOV  : 1,  // Is CMOV supported?
		 m_bFCMOV : 1,  // Is FCMOV supported?
		 m_bSSE	  : 1,	// Is SSE supported?
		 m_bSSE2  : 1,	// Is SSE2 Supported?
		 m_b3DNow : 1,	// Is 3DNow! Supported?
		 m_bMMX   : 1,	// Is MMX supported?
		 m_bHT	  : 1;	// Is HyperThreading supported?

	uint8 m_nLogicalProcessors;		// Number op logical processors.
	uint8 m_nPhysicalProcessors;	// Number of physical processors
	
	bool m_bSSE3 : 1,
		 m_bSSSE3 : 1,
		 m_bSSE4a : 1,
		 m_bSSE41 : 1,
		 m_bSSE42 : 1;	

	int64 m_Speed;						// In cycles per second.

	const char* m_szProcessorID;				// Processor vendor Identification.

	uint32 m_nModel;
	uint32 m_nFeatures[3];

	const char *m_szProcessorBrand;

	CPUInformation() { std::memset(static_cast<void *>(this), 0, sizeof(*this)); }
};

// Have to return a pointer, not a reference, because references are not compatible with the
// extern "C" implied by PLATFORM_INTERFACE.
PLATFORM_INTERFACE MUST_CHECK_RETURN const CPUInformation *GetCPUInformation();

#define MEMORY_INFORMATION_VERSION 0

struct MemoryInformation
{
	int m_nStructVersion;

	// Total physical RAM in MiBs.
	uint m_nPhysicalRamMbTotal;
	// Available physical RAM in MiBs.
	uint m_nPhysicalRamMbAvailable;
	
	// Total virtual RAM in MiBs.
	uint m_nVirtualRamMbTotal;
	// Available virtual RAM in MiBs.
	uint m_nVirtualRamMbAvailable;

	inline MemoryInformation()
	{
		std::memset( static_cast<void *>( this ), 0, sizeof( *this ) );
		m_nStructVersion = MEMORY_INFORMATION_VERSION;
	}
};

// Returns true if the passed in MemoryInformation structure was filled out, otherwise false.
PLATFORM_INTERFACE MUST_CHECK_RETURN bool GetMemoryInformation( MemoryInformation *pOutMemoryInfo );

// Return the system-wide CPU usage as a value from 0.0 to 1.0, measured
// between the previous call and this one.
PLATFORM_INTERFACE MUST_CHECK_RETURN float GetCPUUsage();

PLATFORM_INTERFACE void GetCurrentDate( int *pDay, int *pMonth, int *pYear );

// ---------------------------------------------------------------------------------- //
// Performance Monitoring Events - L2 stats etc...
// ---------------------------------------------------------------------------------- //
PLATFORM_INTERFACE void InitPME();
PLATFORM_INTERFACE void ShutdownPME();

//-----------------------------------------------------------------------------
// Thread related functions
//-----------------------------------------------------------------------------

// Sets a hardware data breakpoint on the given address. Currently Win32-only.
// Specify 1, 2, or 4 bytes for nWatchBytes; pass 0 to unregister the address.
PLATFORM_INTERFACE void	Plat_SetHardwareDataBreakpoint( const void *pAddress, int nWatchBytes, bool bBreakOnRead );

// dimhotepus: Backport from TF2. Was unsigned long.
#if defined( _WIN32 )
// On windows thread ids are 4 bytes.
using ThreadId_t = uint32;
#else
// dimhotepus: POSIX pthread_t is pointer, so must be sizeof(void*)
using ThreadId_t = uintp;
#endif

// Apply current hardware data breakpoints to a newly created thread.
PLATFORM_INTERFACE void	Plat_ApplyHardwareDataBreakpointsToNewThread( ThreadId_t dwThreadID );

//-----------------------------------------------------------------------------
// Process related functions
//-----------------------------------------------------------------------------
PLATFORM_INTERFACE MUST_CHECK_RETURN const tchar *Plat_GetCommandLine();
#ifndef _WIN32
// helper function for OS's that don't have a ::GetCommandLine() call
PLATFORM_INTERFACE void Plat_SetCommandLine( const char *cmdLine );
#endif
PLATFORM_INTERFACE MUST_CHECK_RETURN const char *Plat_GetCommandLineA();

// dimhotepus: In console mode message boxes and asserts go to the console, not
// to GUI dialogs.  The dedicated server sets it: for the client -console means
// the developer console, its dialogs must stay.  -textmode turns it on for all.
PLATFORM_INTERFACE void Plat_SetConsoleMode( bool bConsoleMode );
PLATFORM_INTERFACE MUST_CHECK_RETURN bool Plat_IsConsoleMode();

//-----------------------------------------------------------------------------
// Security related functions
//-----------------------------------------------------------------------------
// Ensure that the hardware key's drivers have been installed.
PLATFORM_INTERFACE MUST_CHECK_RETURN bool Plat_VerifyHardwareKeyDriver();

// Ok, so this isn't a very secure way to verify the hardware key for now.  It
// is primarially depending on the fact that all the binaries have been wrapped
// with the secure wrapper provided by the hardware keys vendor.
PLATFORM_INTERFACE MUST_CHECK_RETURN bool Plat_VerifyHardwareKey();

// The same as above, but notifies user with a message box when the key isn't in
// and gives him an opportunity to correct the situation.
PLATFORM_INTERFACE MUST_CHECK_RETURN bool Plat_VerifyHardwareKeyPrompt();

// Can be called in real time, doesn't perform the verify every frame.  Mainly just
// here to allow the game to drop out quickly when the key is removed, rather than
// allowing the wrapper to pop up it's own blocking dialog, which the engine doesn't
// like much.
PLATFORM_INTERFACE MUST_CHECK_RETURN bool Plat_FastVerifyHardwareKey();

// dimhotepus: Fills the buffer with cryptographically secure random bytes from the
// operating system.
PLATFORM_INTERFACE MUST_CHECK_RETURN bool Plat_GetSecureRandomBytes(
	void *pBuffer, std::size_t nBytes );

// dimhotepus: Fills the buffer with cryptographically secure random bytes from the
// operating system.
template< size_t nBytes >
MUST_CHECK_RETURN bool Plat_GetSecureRandomBytes( byte ( &pBuffer )[nBytes] )
{
	return Plat_GetSecureRandomBytes( pBuffer, nBytes );
}

//-----------------------------------------------------------------------------
// Just logs file and line to simple.log
//-----------------------------------------------------------------------------
PLATFORM_INTERFACE void* Plat_SimpleLog( const tchar* file, int line );

#define Plat_FastMemset memset
#define Plat_FastMemcpy memcpy

//-----------------------------------------------------------------------------
// Returns true if debugger attached, false otherwise
//-----------------------------------------------------------------------------
#if defined(_WIN32) || defined(LINUX) || defined(OSX)
PLATFORM_INTERFACE MUST_CHECK_RETURN bool Plat_IsInDebugSession();
PLATFORM_INTERFACE void Plat_DebugString( const char * );
#else
[[nodiscard]] inline bool Plat_IsInDebugSession( [[maybe_unused]] bool bForceRecheck = false ) { return false; }
#define Plat_DebugString(s) ((void)0)
#endif

// dimhotepus: Check user is admin or priviledged one.
PLATFORM_INTERFACE MUST_CHECK_RETURN bool Plat_IsUserAnAdmin();

#ifdef _WIN32
enum class SystemBackdropType
{
	Auto,        // [Default] Let DWM automatically decide the system-drawn backdrop for this window.
	None,        // Do not draw any system backdrop.
	MainWindow,  // Draw the backdrop material effect corresponding to a long-lived window.
	TransientWindow,  // Draw the backdrop material effect corresponding to a transient window.
	TabbedWindow,  // Draw the backdrop material effect corresponding to a window with a tabbed title bar.
};

// dimhotepus: Apply system Mica materials and Dark mode (if enabled) to window.
// See https://learn.microsoft.com/en-us/windows/apps/design/style/mica
PLATFORM_INTERFACE bool Plat_ApplySystemTitleBarTheme( void *window, SystemBackdropType backDropType );
#endif

//-----------------------------------------------------------------------------
// Returns true if running on a 64 bit (windows) OS
//-----------------------------------------------------------------------------
PLATFORM_INTERFACE MUST_CHECK_RETURN bool Is64BitOS();

//-----------------------------------------------------------------------------
// XBOX Components valid in PC compilation space
//-----------------------------------------------------------------------------

#define XBOX_DVD_SECTORSIZE			2048
#define XBOX_DVD_ECC_SIZE			32768 // driver reads in quantum ECC blocks
#define XBOX_HDD_SECTORSIZE			512

// Custom windows messages for Xbox input
#define WM_XREMOTECOMMAND					(WM_USER + 100)
#define WM_XCONTROLLER_KEY					(WM_USER + 101)
#define WM_SYS_UI							(WM_USER + 102)
#define WM_SYS_SIGNINCHANGED				(WM_USER + 103)
#define WM_SYS_STORAGEDEVICESCHANGED		(WM_USER + 104)
#define WM_SYS_PROFILESETTINGCHANGED		(WM_USER + 105)
#define WM_SYS_MUTELISTCHANGED				(WM_USER + 106)
#define WM_SYS_INPUTDEVICESCHANGED			(WM_USER + 107)
#define WM_SYS_INPUTDEVICECONFIGCHANGED		(WM_USER + 108)
#define WM_LIVE_CONNECTIONCHANGED			(WM_USER + 109)
#define WM_LIVE_INVITE_ACCEPTED				(WM_USER + 110)
#define WM_LIVE_LINK_STATE_CHANGED			(WM_USER + 111)
#define WM_LIVE_CONTENT_INSTALLED			(WM_USER + 112)
#define WM_LIVE_MEMBERSHIP_PURCHASED		(WM_USER + 113)
#define WM_LIVE_VOICECHAT_AWAY				(WM_USER + 114)
#define WM_LIVE_PRESENCE_CHANGED			(WM_USER + 115)
#define WM_FRIENDS_PRESENCE_CHANGED			(WM_USER + 116)
#define WM_FRIENDS_FRIEND_ADDED				(WM_USER + 117)
#define WM_FRIENDS_FRIEND_REMOVED			(WM_USER + 118)
#define WM_CUSTOM_GAMEBANNERPRESSED			(WM_USER + 119)
#define WM_CUSTOM_ACTIONPRESSED				(WM_USER + 120)
#define WM_XMP_STATECHANGED					(WM_USER + 121)
#define WM_XMP_PLAYBACKBEHAVIORCHANGED		(WM_USER + 122)
#define WM_XMP_PLAYBACKCONTROLLERCHANGED	(WM_USER + 123)

[[nodiscard]] constexpr const char *GetPlatformExt()
{
	return IsX360() ? ".360" : "";
}

// flat view, 6 hw threads
#define XBOX_PROCESSOR_0			( 1<<0 )
#define XBOX_PROCESSOR_1			( 1<<1 )
#define XBOX_PROCESSOR_2			( 1<<2 )
#define XBOX_PROCESSOR_3			( 1<<3 )
#define XBOX_PROCESSOR_4			( 1<<4 )
#define XBOX_PROCESSOR_5			( 1<<5 )

// core view, 3 cores with 2 hw threads each
#define XBOX_CORE_0_HWTHREAD_0		XBOX_PROCESSOR_0
#define XBOX_CORE_0_HWTHREAD_1		XBOX_PROCESSOR_1
#define XBOX_CORE_1_HWTHREAD_0		XBOX_PROCESSOR_2
#define XBOX_CORE_1_HWTHREAD_1		XBOX_PROCESSOR_3
#define XBOX_CORE_2_HWTHREAD_0		XBOX_PROCESSOR_4
#define XBOX_CORE_2_HWTHREAD_1		XBOX_PROCESSOR_5

//-----------------------------------------------------------------------------
// Include additional dependant header components.
//-----------------------------------------------------------------------------
// dimhotepus: Drop fast timer, it depends on platform itself.
// #include "fasttimer.h"

// dimhotepus: Construct / Destruct helpers are in construct.h.
#include "construct.h"

// dimhotepus: RunCodeAtScopeExit & co. are in scope_guard.h.
#include "scope_guard.h"

//
// GET_OUTER()
//
// A platform-independent way for a contained class to get a pointer to its
// owner. If you know a class is exclusively used in the context of some
// "outer" class, this is a much more space efficient way to get at the outer
// class than having the inner class store a pointer to it.
//
//	class COuter
//	{
//		class CInner // Note: this does not need to be a nested class to work
//		{
//			void PrintAddressOfOuter()
//			{
//				printf( "Outer is at 0x%x\n", GET_OUTER( COuter, m_Inner ) );
//			}
//		};
//
//		CInner m_Inner;
//		friend class CInner;
//	};

#define GET_OUTER( OuterType, OuterMember ) \
   ( ( OuterType * ) ( (uint8 *)this - offsetof( OuterType, OuterMember ) ) )

/*	TEMPLATE_FUNCTION_TABLE()

    (Note added to platform.h so platforms that correctly support templated
	 functions can handle portions as templated functions rather than wrapped
	 functions)

	Helps automate the process of creating an array of function
	templates that are all specialized by a single integer.
	This sort of thing is often useful in optimization work.

	For example, using TEMPLATE_FUNCTION_TABLE, this:

	TEMPLATE_FUNCTION_TABLE(int, Function, ( int blah, int blah ), 10)
	{
		return argument * argument;
	}

	is equivilent to the following:

	(NOTE: the function has to be wrapped in a class due to code
	generation bugs involved with directly specializing a function
	based on a constant.)

	template<int argument>
	class FunctionWrapper
	{
	public:
		int Function( int blah, int blah )
		{
			return argument*argument;
		}
	}

	using FunctionType = int (*)( int blah, int blah );

	class FunctionName
	{
	public:
		enum { count = 10 };
		FunctionType functions[10];
	};

	FunctionType FunctionName::functions[] =
	{
		FunctionWrapper<0>::Function,
		FunctionWrapper<1>::Function,
		FunctionWrapper<2>::Function,
		FunctionWrapper<3>::Function,
		FunctionWrapper<4>::Function,
		FunctionWrapper<5>::Function,
		FunctionWrapper<6>::Function,
		FunctionWrapper<7>::Function,
		FunctionWrapper<8>::Function,
		FunctionWrapper<9>::Function
	};
*/

// Use Intel VTune profiler.
PLATFORM_INTERFACE MUST_CHECK_RETURN bool vtune( bool resume );

#define TEMPLATE_FUNCTION_TABLE(RETURN_TYPE, NAME, ARGS, COUNT)			\
																		\
using __Type_##NAME = RETURN_TYPE (FASTCALL *) ARGS;					\
																		\
template<const int nArgument>											\
struct __Function_##NAME												\
{																		\
	static RETURN_TYPE FASTCALL Run ARGS;								\
};																		\
																		\
template <const int i>													\
struct __MetaLooper_##NAME : __MetaLooper_##NAME<i-1>					\
{																		\
	__Type_##NAME func;													\
	inline __MetaLooper_##NAME() { func = __Function_##NAME<i>::Run; }	\
};																		\
																		\
template<>																\
struct __MetaLooper_##NAME<0>											\
{																		\
	__Type_##NAME func;													\
	inline __MetaLooper_##NAME() { func = __Function_##NAME<0>::Run; }	\
};																		\
																		\
class NAME																\
{																		\
private:																\
    static const __MetaLooper_##NAME<COUNT> m;							\
public:																	\
	enum { count = COUNT };												\
	static const __Type_##NAME* functions;								\
};																		\
const __MetaLooper_##NAME<COUNT> NAME::m;								\
const __Type_##NAME* NAME::functions = (__Type_##NAME*)&m;				\
template<const int nArgument>											\
RETURN_TYPE FASTCALL __Function_##NAME<nArgument>::Run ARGS

// dimhotepus: Deprecated, use inline code.
#define LOOP_INTERCHANGE(BOOLEAN, CODE)\
	if( (BOOLEAN) )\
	{\
		CODE;\
	} else\
	{\
		CODE;\
	}

// Watchdog timer support. Call Plat_BeginWatchdogTimer( nn ) to kick the timer off.  if you don't call
// Plat_EndWatchdogTimer within nn seconds, the program will kick off an exception.  This is for making
// sure that hung dedicated servers abort (and restart) instead of staying hung. Calling
// Plat_EndWatchdogTimer more than once or when there is no active watchdog is fine. Only does anything
// under linux right now. It should be possible to implement this functionality in windows via a
// thread, if desired.
PLATFORM_INTERFACE void Plat_BeginWatchdogTimer( int nSecs );
PLATFORM_INTERFACE void Plat_EndWatchdogTimer();
PLATFORM_INTERFACE MUST_CHECK_RETURN int Plat_GetWatchdogTime();

using Plat_WatchDogHandlerFunction_t = void (*)();
PLATFORM_INTERFACE void Plat_SetWatchdogHandlerFunction( Plat_WatchDogHandlerFunction_t function );

//-----------------------------------------------------------------------------

#if defined(TIER0_DLL_EXPORT)
extern "C" [[nodiscard]] int V_tier0_stricmp( IN_Z const char *s1, IN_Z const char *s2 );
#undef stricmp
#undef strcmpi
#define stricmp(s1,s2) V_tier0_stricmp( s1, s2 )
#define strcmpi(s1,s2) V_tier0_stricmp( s1, s2 )
#endif

// dimhotepus: Turn Valve defines back on only after the last declaration.
// With STEAM + ENFORCE_WCHAR, valve_on.h #defines char (see wchartypes.h), so
// V_tier0_stricmp's "const char *" parameters failed to compile when they
// came after it.
#include "valve_on.h"

#endif  // !SE_PUBLIC_TIER0_PLATFORM_H_