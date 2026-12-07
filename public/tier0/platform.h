// Copyright Valve Corporation, All rights reserved.

#ifndef SE_PUBLIC_TIER0_PLATFORM_H_
#define SE_PUBLIC_TIER0_PLATFORM_H_

// dimhotepus: Derive Valve platform macros from compiler-defined ones when the
// build system didn't pass them, so the header works with any build setup.
#if !defined(_WIN32)
#if !defined(POSIX) && (defined(__unix__) || defined(__unix) || defined(__APPLE__))
#define POSIX 1
#endif
#if defined(__linux__)
#ifndef LINUX
#define LINUX 1
#endif
#ifndef _LINUX
#define _LINUX 1
#endif
#endif
#if defined(__APPLE__) && !defined(OSX)
#define OSX 1
#endif
#if !defined(GNUC) && (defined(__GNUC__) || defined(__clang__))
#define GNUC 1
#endif
#endif  // !_WIN32

#ifndef __STDC_LIMIT_MACROS
#define __STDC_LIMIT_MACROS
#endif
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
// dimhotepus: Need this for alloca
#if __has_include(<alloca.h>)
#include <alloca.h>
#else
#include <cstdlib>
#endif
#include <climits>     // PATH_MAX
#include <csignal>     // raise, SIGTRAP
// dimhotepus: Headers declaring the targets of the POSIX CRT shims below and of
// wchartypes.h's _tcs* shims (_tcsicmp -> strcasecmp, _stprintf -> sprintf,
// _wcsicmp -> wcscasecmp, GetProcAddress -> dlsym, ...), so the shims work
// without every caller knowing which POSIX header to pull in.
#include <cstdio>      // snprintf, vsnprintf, tempnam
#include <cwchar>      // wcscasecmp, wcstol, wcstoll, swprintf
#include <dlfcn.h>     // dlsym
#include <strings.h>   // strcasecmp, strncasecmp
#include <sys/stat.h>  // mkdir
#include <sys/types.h>
#include <unistd.h>
#endif

// dimhotepus: backtrace() / backtrace_symbols() availability.  S1_ prefix:
// internal macro, must not clash with other projects' PLATFORM_* names.  glibc, macOS,
// iOS and FreeBSD (-lexecinfo) have <execinfo.h>; musl doesn't, and Bionic
// only since Android API 33.  Callers fall back to "no stack" without it.
#if defined( POSIX ) && __has_include( <execinfo.h> ) && \
	!( defined( __ANDROID__ ) && ( !defined( __ANDROID_API__ ) || __ANDROID_API__ < 33 ) )
#define S1_HAS_EXECINFO 1
#endif

// dimhotepus: <malloc.h> doesn't exist on macOS and is an #error on FreeBSD.
#if defined(_WIN32)
#include <malloc.h>  // _alloca, _msize
#elif defined(__APPLE__)
#include <malloc/malloc.h>  // malloc_size
#elif defined(__FreeBSD__)
#include <malloc_np.h>  // malloc_usable_size
#else
#include <malloc.h>  // malloc_usable_size
#endif

#include <algorithm>    // std::nth_element
#include <chrono>       // std::chrono::steady_clock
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

#ifdef _RETAIL
#define IsRetail() true
#else
#define IsRetail() false
#endif

#ifndef NDEBUG
#define IsRelease() false
#define IsDebug() true
#else
#define IsRelease() true
#define IsDebug() false
#endif

// Deprecating, infavor of IsX360() which will revert to IsXbox()
// after confidence of xbox 1 code flush
#define IsXbox()	false

#ifdef _WIN32
	#define IsLinux() false
	#define IsOSX() false
	#define IsPosix() false
	#define PLATFORM_WINDOWS 1 // Windows PC or Xbox 360
		#define IsWindows() true
		#define IsPC() true
		#define IsConsole() false
		#define IsX360() false
		//#define IsPS3() false
		#define IS_WINDOWS_PC
		#define PLATFORM_WINDOWS_PC 1 // Windows PC
		#ifdef _WIN64
			//#define IsPlatformWindowsPC64() true
			//#define IsPlatformWindowsPC32() false
			#define PLATFORM_WINDOWS_PC64 1
		#else
			//#define IsPlatformWindowsPC64() false
			//#define IsPlatformWindowsPC32() true
			#define PLATFORM_WINDOWS_PC32 1
		#endif
	// Adding IsPlatformOpenGL() to help fix a bunch of code that was using IsPosix() to infer if the DX->GL translation layer was being used.
	#if defined( DX_TO_GL_ABSTRACTION )
		#define IsPlatformOpenGL() true
	#else
		#define IsPlatformOpenGL() false
	#endif
#elif defined(POSIX)
	#define IsPC() true
	#define IsWindows() false
	#define IsConsole() false
	#define IsX360() false
	//#define IsPS3() false
	#if defined( LINUX )
		#define IsLinux() true
	#else
		#define IsLinux() false
	#endif
	
	#if defined( OSX )
		#define IsOSX() true
	#else
		#define IsOSX() false
	#endif
	
	#define IsPosix() true
	#define IsPlatformOpenGL() true
#else
	#error "Please define your platform"
#endif

// dimhotepus: TF2 backport.
#if defined(PLATFORM_WINDOWS_PC)

# if defined(PLATFORM_64BITS)
#  define PLATFORM_DIR "\\x64"
# else
#  define PLATFORM_DIR ""
# endif

//#elif PLATFORM_LINUX
#elif defined(LINUX)

# if defined(PLATFORM_64BITS)
#  define PLATFORM_DIR "/linux64"
# else
#  define PLATFORM_DIR ""
# endif

//#elif PLATFORM_OSX
#elif defined(OSX)

#if defined(PLATFORM_ARM)
#  define PLATFORM_DIR "/osxarm64"
#else
# if defined(PLATFORM_64BITS)
#  define PLATFORM_DIR "/osx64"
# else
#  define PLATFORM_DIR ""
# endif
#endif

// dimhotepus: FreeBSD has neither LINUX nor OSX and hit #error.
#elif defined(__FreeBSD__)

# if defined(PLATFORM_64BITS)
#  define PLATFORM_DIR "/freebsd64"
# else
#  define PLATFORM_DIR ""
# endif

#else
# error "Define a platform dir for me!"
#endif

#define PLATFORM_BIN_DIR "bin" PLATFORM_DIR

#if !defined( _WIN32 )
using HWND = void *;
#endif // !_WIN32

// Avoid redefinition warnings if a previous header defines this.
#undef OVERRIDE
// Use this to specify that a function is an override of a
// virtual function. This lets the compiler catch cases where
// you meant to override a virtual function but you accidentally
// changed the function signature and created an overloaded
// function. Usage in function declarations is like this: int
// GetData() const OVERRIDE;
#define OVERRIDE override

//-----------------------------------------------------------------------------
// Set up platform type defines.
//-----------------------------------------------------------------------------
#define IsGameConsole()	false

#ifdef PLATFORM_64BITS
	#define IsPlatform64Bits()	true
#else
	#define IsPlatform64Bits()	false
#endif

// From steam/steamtypes.h
// RTime32
// We use this 32 bit time representing real world time.
// It offers 1 second resolution beginning on January 1, 1970 (Unix time)
using RTime32 = uint32;

using float32 = float;
using float64 = double;

// for when we don't care about how many bits we use
using uint = unsigned int;

// This can be used to ensure the size of pointers to members when declaring
// a pointer type for a class that has only been forward declared
#ifdef _MSC_VER
#define SINGLE_INHERITANCE __single_inheritance
#define MULTIPLE_INHERITANCE __multiple_inheritance
#else
#define SINGLE_INHERITANCE
#define MULTIPLE_INHERITANCE
#endif

// This indicates that a function never returns, which helps with
// generating accurate compiler warnings
#define NORETURN				[[noreturn]]

// MSVC CRT uses 0x7fff while gcc uses MAX_INT, leading to mismatches between platforms
// As a result, we pick the least common denominator here.  This should be used anywhere
// you might typically want to use RAND_MAX
#define VALVE_RAND_MAX 0x7fff

// portability / compiler settings
#if defined(_WIN32) && !defined(WINDED)

#if defined(_M_IX86) && !defined(__i386__)
#define __i386__	1
#endif

#elif defined(POSIX)
#if defined( OSX ) && defined( CARBON_WORKAROUND )
#define DWORD unsigned int
#else
typedef unsigned int DWORD;
#endif
typedef unsigned short WORD;
typedef void * HINSTANCE;
// dimhotepus: PATH_MAX comes from <climits>; don't clobber an existing MAX_PATH.
#if !defined(MAX_PATH) && defined(PATH_MAX)
#define MAX_PATH PATH_MAX
#endif
#ifndef __cdecl
#define __cdecl
#endif
#ifndef __stdcall
#define __stdcall
#endif
// dimhotepus: Must be function-like, otherwise __declspec(x) leaves "(x)" behind.
#ifndef __declspec
#define __declspec(...)
#endif

#endif // defined(_WIN32) && !defined(WINDED)

#define MAX_FILEPATH 512 

// Defines MAX_PATH
#ifndef MAX_PATH
#define MAX_PATH  260
#endif

#ifdef _WIN32
#define MAX_UNICODE_PATH 32767
#else
#define MAX_UNICODE_PATH MAX_PATH
#endif

#define MAX_UNICODE_PATH_IN_UTF8 (MAX_UNICODE_PATH*4)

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

// C functions for external declarations that call the appropriate C++ methods
#ifndef EXPORT
		#ifdef _WIN32
			#define EXPORT	__declspec(dllexport)
		#else
			#define EXPORT	__attribute__ ((visibility("default")))
		#endif
#endif

#if defined __i386__ && !defined __linux__
	#define id386	1
#else
	#define id386	0
#endif  // __i386__

// decls for aligning data
// dimhotepus: Key on the compiler, not the OS (MinGW is _WIN32 but GCC).
#if defined(_MSC_VER)
	#define DECL_ALIGN(x) __declspec(align(x))
#elif defined(__GNUC__) || defined(__clang__)
	#define DECL_ALIGN(x) __attribute__((aligned(x)))
#else
	#define DECL_ALIGN(x) alignas(x)
#endif

#ifdef _MSC_VER
// MSVC has the align at the start of the struct
#define ALIGN4 DECL_ALIGN(4)
#define ALIGN8 DECL_ALIGN(8)
#define ALIGN16 DECL_ALIGN(16)
#define ALIGN32 DECL_ALIGN(32)
#define ALIGN128 DECL_ALIGN(128)

#define ALIGN4_POST
#define ALIGN8_POST
#define ALIGN16_POST
#define ALIGN32_POST
#define ALIGN128_POST
#elif defined(__GNUC__) || defined(__clang__)
// gnuc has the align decoration at the end
#define ALIGN4
#define ALIGN8 
#define ALIGN16
#define ALIGN32
#define ALIGN128

#define ALIGN4_POST DECL_ALIGN(4)
#define ALIGN8_POST DECL_ALIGN(8)
#define ALIGN16_POST DECL_ALIGN(16)
#define ALIGN32_POST DECL_ALIGN(32)
#define ALIGN128_POST DECL_ALIGN(128)
#else
#error "Please define your platform"
#endif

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
#elif defined( __APPLE__ )
	#define mallocsize( _p )		( malloc_size( _p ) )
#elif defined( __linux__ ) || defined( __FreeBSD__ )
	#define mallocsize( _p )		( malloc_usable_size( _p ) )
#else
	#error "Please define mallocsize for your platform"
#endif

// dimhotepus: Add type-safe interface.
#define stackallocT( type_, _size )		static_cast<type_*>( stackalloc( sizeof(type_) * (_size) ) )

#define  stackfree( _p )			0

// Linux had a few areas where it didn't construct objects in the same order that Windows does.
// So when CVProfile::CVProfile() would access g_pMemAlloc, it would crash because the allocator wasn't initalized yet.
// dimhotepus: init_priority isn't supported by the Mach-O / Darwin toolchain.
#if defined(POSIX) && !defined(__APPLE__)
		#define CONSTRUCT_EARLY __attribute__((init_priority(101)))
#else
		#define CONSTRUCT_EARLY
#endif

#if defined(_MSC_VER)
	#define SELECTANY __declspec(selectany)
	#define RESTRICT __restrict
	#define RESTRICT_FUNC __declspec(restrict)
	#define FMTFUNCTION( a, b )

	// dimhotepus: Allow compiler optimize allocated pointer access.
	#define ALLOC_CALL RESTRICT_FUNC __declspec(allocator)
	#define FREE_CALL
#elif defined(__GNUC__) || defined(__clang__)
		#define SELECTANY __attribute__((weak))
	#if defined(LINUX) && !defined(DEDICATED)
		#define RESTRICT
	#else
		#define RESTRICT __restrict
	#endif
	#define RESTRICT_FUNC
	// squirrel.h does a #define printf DevMsg which leads to warnings when we try
	// to use printf as the prototype format function. Using __printf__ instead.
	#define FMTFUNCTION( fmtargnumber, firstvarargnumber ) __attribute__ (( format( __printf__, fmtargnumber, firstvarargnumber )))

	// dimhotepus: Allow compiler optimize allocated pointer access.
	#define ALLOC_CALL
	#define FREE_CALL
#else
	#define SELECTANY static
	#define RESTRICT
	#define RESTRICT_FUNC
	#define FMTFUNCTION( a, b )

	// dimhotepus: Allow compiler optimize allocated pointer access.
	#define ALLOC_CALL
	#define FREE_CALL
#endif

#if defined( _WIN32 )
	// Used for dll exporting and importing
	#define DLL_EXPORT				extern "C" __declspec( dllexport )
	#define DLL_IMPORT				extern "C" __declspec( dllimport )

	// Can't use extern "C" when DLL exporting a class
	#define DLL_CLASS_EXPORT		__declspec( dllexport )
	#define DLL_CLASS_IMPORT		__declspec( dllimport )

	// Can't use extern "C" when DLL exporting a global
	#define DLL_GLOBAL_EXPORT		extern __declspec( dllexport )
	#define DLL_GLOBAL_IMPORT		extern __declspec( dllimport )

	#define DLL_LOCAL
#elif defined(__GNUC__) || defined(__clang__)
	// Used for dll exporting and importing
	#define  DLL_EXPORT   extern "C" __attribute__ ((visibility("default")))
	#define  DLL_IMPORT   extern "C"

	// Can't use extern "C" when DLL exporting a class
	#define  DLL_CLASS_EXPORT __attribute__ ((visibility("default")))
	#define  DLL_CLASS_IMPORT

	// Can't use extern "C" when DLL exporting a global
	#define  DLL_GLOBAL_EXPORT   extern __attribute__ ((visibility("default")))
	#define  DLL_GLOBAL_IMPORT   extern
	#define  DLL_LOCAL __attribute__ ((visibility("hidden")))
#else
	#error "Please define your platform"
#endif

// Used for standard calling conventions
#if defined( _WIN32 )
	#define  STDCALL				__stdcall
	#define  FASTCALL				__fastcall
	#define  FORCEINLINE			__forceinline
	// GCC 3.4.1 has a bug in supporting forced inline of templated functions
	// this macro lets us not force inlining in that case
	#define  FORCEINLINE_TEMPLATE		__forceinline
#else
	// dimhotepus: Calling conventions are meaningless outside Windows, but
	// must still exist (TEMPLATE_FUNCTION_TABLE uses FASTCALL).
	#define  STDCALL
	#define  FASTCALL
	#define  FORCEINLINE inline __attribute__((always_inline))
	// dimhotepus: TF2 backport. Drop workaround for old GCC.
	#define  FORCEINLINE_TEMPLATE		FORCEINLINE
#endif

// dimhotepus: TF2 backport.
#if defined( PLATFORM_HAS_ASAN )
	// dimhotepus: MSVC /fsanitize=address defines __SANITIZE_ADDRESS__ too.
	#if defined( _MSC_VER ) && !defined( __clang__ )
		#define NO_ASAN __declspec(no_sanitize_address)
	#else
		#define NO_ASAN __attribute__((no_sanitize("address")))
	#endif
	#define NO_ASAN_FORCEINLINE NO_ASAN inline
#else
	#define NO_ASAN
	#define NO_ASAN_FORCEINLINE FORCEINLINE
#endif

// Force a function call site -not- to inlined. (useful for profiling)
// dimhotepus: intp, not int: casting a 64-bit pointer to int is ill-formed.
#define DONT_INLINE(a) (((intp)(a)+1)?(a):(a))

// Pass hints to the compiler to prevent it from generating unnessecary / stupid code
// in certain situations.  Several compilers other than MSVC also have an equivilent
// construct.
//
// Essentially the 'Hint' is that the condition specified is assumed to be true at
// that point in the compilation.  If '0' is passed, then the compiler assumes that
// any subsequent code in the same 'basic block' is unreachable, and thus usually
// removed.
#ifdef _MSC_VER
	#define HINT(THE_HINT)	__assume((THE_HINT))
#elif defined(__clang__)
	#define HINT(THE_HINT)	__builtin_assume((THE_HINT))
#else
	// dimhotepus: ((void)0), not 0, so "HINT(x);" isn't an unused-value warning.
	#define HINT(THE_HINT)	((void)0)
#endif

// Marks the codepath from here until the next branch entry point as unreachable,
// and asserts if any attempt is made to execute it.
// dimhotepus: do/while so "if (x) UNREACHABLE(); else ..." compiles.
#define UNREACHABLE() do { Assert(0); unreachable(); } while (0)

// In cases where no default is present or appropriate, this causes MSVC to generate
// as little code as possible, and throw an assertion in debug.
#define NO_DEFAULT default: { Assert(0); unreachable(); }

#if defined( __GNUC__ ) && !defined( __clang__ )
  // based on some Jonathan Wakely macros on the net...
  #define GCC_DIAG_STR(s) #s
  #define GCC_DIAG_JOINSTR(x,y) GCC_DIAG_STR(x ## y)
  #define GCC_DIAG_DO_PRAGMA(x) _Pragma (#x)
  #define GCC_DIAG_PRAGMA(x)	GCC_DIAG_DO_PRAGMA(GCC diagnostic x)

  #define GCC_DIAG_PUSH_OFF(x)	GCC_DIAG_PRAGMA(push) GCC_DIAG_PRAGMA(ignored GCC_DIAG_JOINSTR(-W,x))
  #define GCC_DIAG_POP()		GCC_DIAG_PRAGMA(pop)
#else
  #define GCC_DIAG_PUSH_OFF(x)
  #define GCC_DIAG_POP()
#endif

#ifdef POSIX
#define _stricmp stricmp
#define strcmpi stricmp
#define stricmp strcasecmp
#define _vsnprintf vsnprintf
#define _alloca alloca
#ifdef _snprintf
#undef _snprintf
#endif
#define _snprintf snprintf
#define GetProcAddress dlsym
#define _chdir chdir
#define _strnicmp strnicmp
#define strnicmp strncasecmp
#define _getcwd getcwd
#define _snwprintf swprintf
#define swprintf_s swprintf
// dimhotepus: wcscmp is case-sensitive; wcscasecmp is the POSIX equivalent.
#define wcsicmp wcscasecmp
#define _wcsicmp wcscasecmp
// dimhotepus: finite() is deprecated in glibc and gone from the macOS SDK.
#define _finite(x) std::isfinite(x)
#define _tempnam tempnam
#define _unlink unlink
#define _access access
#define _mkdir(dir) mkdir( dir, S_IRWXU | S_IRWXG | S_IRWXO )
#define _wtoi(arg) static_cast<int>(wcstol(arg, nullptr, 10))
#define _wtoi64(arg) wcstoll(arg, nullptr, 10)

// dimhotepus: dlopen() returns void*; uint32 truncated it on 64-bit.
typedef void *HMODULE;
typedef void *HANDLE;

// dimhotepus: __int64 is MSVC-only and was never defined here, so threadtools.h
// (and every TU including it) failed to compile unless the build passed
// -D__int64=... .  Must be a macro, not a typedef, because "unsigned __int64" is
// used.  long long like MSVC: it must stay distinct from long, which
// threadtools.h overloads separately (long is 64-bit on LP64 POSIX).
#ifndef __int64
#define __int64 long long
#endif
#endif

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

//-----------------------------------------------------------------------------
// FP exception handling
//-----------------------------------------------------------------------------
//#define CHECK_FLOAT_EXCEPTIONS		1

// dimhotepus: x87 control word only exists on x86.
#if defined( _MSC_VER ) && defined( _M_IX86 )

	inline void SetupFPUControlWordForceExceptions()
	{
		// use local to get and store control word
		uint16 tmpCtrlW;
		__asm
		{
			fnclex						/* clear all current exceptions */
			fnstcw word ptr [tmpCtrlW]	/* get current control word */
			and [tmpCtrlW], 0FCC0h		/* Keep infinity control + rounding control */
			or [tmpCtrlW], 0230h		/* set to 53-bit, mask only inexact, underflow */
			fldcw word ptr [tmpCtrlW]	/* put new control word in FPU */
		}
	}

	#ifdef CHECK_FLOAT_EXCEPTIONS

		inline void SetupFPUControlWord()
		{
			SetupFPUControlWordForceExceptions();
		}

	#else

		inline void SetupFPUControlWord()
		{
			// use local to get and store control word
			uint16 tmpCtrlW;
			__asm
			{
				fnstcw word ptr [tmpCtrlW]	/* get current control word */
				and [tmpCtrlW], 0FCC0h		/* Keep infinity control + rounding control */
				or [tmpCtrlW], 023Fh		/* set to 53-bit, mask only inexact, underflow */
				fldcw word ptr [tmpCtrlW]	/* put new control word in FPU */
			}
		}

	#endif

#elif ( defined( __GNUC__ ) || defined( __clang__ ) ) && ( defined( __i386__ ) || defined( __x86_64__ ) )

	inline void SetupFPUControlWord()
	{
		__volatile unsigned short int __cw;
		__asm __volatile ("fnstcw %0" : "=m" (__cw));
		__cw = __cw & 0x0FCC0;	// keep infinity control, keep rounding mode
		__cw = __cw | 0x023F;	// set 53-bit, no exceptions
		__asm __volatile ("fldcw %0" : : "m" (__cw));
	}

#else

	// x64 MSVC, ARM, etc: SSE / NEON float math, nothing to set up.
	inline void SetupFPUControlWord()
	{
	}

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

//-----------------------------------------------------------------------------
// DLL export for platform utilities
//-----------------------------------------------------------------------------
#ifndef STATIC_TIER0

#ifdef TIER0_DLL_EXPORT
#define PLATFORM_INTERFACE	DLL_EXPORT
#define PLATFORM_OVERLOAD	DLL_GLOBAL_EXPORT
#define PLATFORM_CLASS		DLL_CLASS_EXPORT
#else
#define PLATFORM_INTERFACE	DLL_IMPORT
#define PLATFORM_OVERLOAD	DLL_GLOBAL_IMPORT
#define PLATFORM_CLASS		DLL_CLASS_IMPORT
#endif

#else	// BUILD_AS_DLL

#define PLATFORM_INTERFACE	extern
#define PLATFORM_OVERLOAD
#define PLATFORM_CLASS

#endif	// BUILD_AS_DLL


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
			BitwiseCopy( this, &src, sizeof(_classname) );	\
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

//-----------------------------------------------------------------------------
// Methods to invoke the constructor, copy constructor, and destructor
//-----------------------------------------------------------------------------
template <class T>
inline T* Construct( T* pMemory )
{
	HINT( pMemory != nullptr );
	return reinterpret_cast<T*>(::new( pMemory ) T); //-V572
}

template <class T, typename ARG1>
inline T* Construct( T* pMemory, ARG1 a1 )
{
	HINT( pMemory != nullptr );
	return reinterpret_cast<T*>(::new( pMemory ) T( a1 )); //-V572
}

template <class T, typename ARG1, typename ARG2>
inline T* Construct( T* pMemory, ARG1 a1, ARG2 a2 )
{
	HINT( pMemory != nullptr );
	return reinterpret_cast<T*>(::new( pMemory ) T( a1, a2 )); //-V572
}

template <class T, typename ARG1, typename ARG2, typename ARG3>
inline T* Construct( T* pMemory, ARG1 a1, ARG2 a2, ARG3 a3 )
{
	HINT( pMemory != nullptr );
	return reinterpret_cast<T*>(::new( pMemory ) T( a1, a2, a3 )); //-V572
}

template <class T, typename ARG1, typename ARG2, typename ARG3, typename ARG4>
inline T* Construct( T* pMemory, ARG1 a1, ARG2 a2, ARG3 a3, ARG4 a4 )
{
	HINT( pMemory != nullptr );
	return reinterpret_cast<T*>(::new( pMemory ) T( a1, a2, a3, a4 )); //-V572
}

template <class T, typename ARG1, typename ARG2, typename ARG3, typename ARG4, typename ARG5>
inline T* Construct( T* pMemory, ARG1 a1, ARG2 a2, ARG3 a3, ARG4 a4, ARG5 a5 )
{
	HINT( pMemory != nullptr );
	return reinterpret_cast<T*>(::new( pMemory ) T( a1, a2, a3, a4, a5 )); //-V572
}

namespace s1_platform_detail
{
	// Placement-constructs T: uses T(args...) when such a constructor exists
	// (so initializer_list constructors can't hijack copies), otherwise falls
	// back to T{args...} for aggregates.
	template <typename T, typename... Args>
	[[nodiscard]] inline T* ConstructAt( T *pMemory, Args &&... args )
	{
		void *pRaw = const_cast<void *>( static_cast<const volatile void *>( pMemory ) );
		if constexpr ( std::is_constructible_v<T, Args &&...> )
			return ::new ( pRaw ) T( std::forward<Args>( args )... );
		else
			return ::new ( pRaw ) T{ std::forward<Args>( args )... };
	}
}

// dimhotepus: Returns T*.
template <typename T, typename... Args>
inline T* Construct( T *pMemory, Args &&... args )
{
	HINT( pMemory != nullptr );
	return s1_platform_detail::ConstructAt( pMemory, std::forward<Args>( args )... );
}

template <class T, class P>
[[deprecated("Use Construct")]] inline void ConstructOneArg( T* pMemory, P const& arg)
{
	::new( pMemory ) T(arg);
}

template <class T, class P1, class P2 >
[[deprecated("Use Construct")]] inline void ConstructTwoArg( T* pMemory, P1 const& arg1, P2 const& arg2)
{
	::new( pMemory ) T(arg1, arg2);
}

template <class T, class P1, class P2, class P3 >
[[deprecated("Use Construct")]] inline void ConstructThreeArg( T* pMemory, P1 const& arg1, P2 const& arg2, P3 const& arg3)
{
	::new( pMemory ) T(arg1, arg2, arg3);
}

// dimhotepus: Copies use T(src), never T{src}: brace-init prefers an
// initializer_list constructor over the copy constructor.
template <class T>
inline T* CopyConstruct( T* pMemory, T const& src )
{
	HINT( pMemory != nullptr );
	return s1_platform_detail::ConstructAt( pMemory, src );
}

// dimhotepus: Returns T*.
template <class T>
inline T* CopyConstruct( T* pMemory, T&& src )
{
	HINT( pMemory != nullptr );
	return s1_platform_detail::ConstructAt( pMemory, std::move( src ) );
}

// dimhotepus: Returns T*.
template <class T, typename... Args>
inline T* CopyConstruct( T* pMemory, Args&&... src )
{
	HINT( pMemory != nullptr );
	return s1_platform_detail::ConstructAt( pMemory, std::forward<Args>( src )... );
}

template <class T>
inline T* MoveConstruct( T* pMemory, T&& src )
{
	HINT( pMemory != nullptr );
	return s1_platform_detail::ConstructAt( pMemory, std::move( src ) );
}

template <class T>
inline void Destruct( T* pMemory )
{
	HINT( pMemory != nullptr );

	pMemory->~T();

#ifndef NDEBUG
	memset( reinterpret_cast<void*>( pMemory ), 0xDD, sizeof(T) );
#endif
}

// The above will error when binding to a type of: foo(*)[] -- there is no provision in c++ for knowing how many objects
// to destruct without preserving the count and calling the necessary destructors.
template <class T, size_t N>
inline void Destruct( T (*pMemory)[N] )
{
	// dimhotepus: Destruct in reverse order to construct.
	for ( size_t i = N; i-- > 0; )
	{
		(*pMemory)[i].~T();
	}

#ifndef NDEBUG
	memset( reinterpret_cast<void*>( pMemory ), 0xDD, sizeof(*pMemory) );
#endif
}


// dimhotepus: TF2 backport.
// misyl: Shamelessly nicked from Source 2 =)
//
//--------------------------------------------------------------------------------------------------
// RunCodeAtScopeExit
//
// Example:
//	int *x = new int;
//	RunCodeAtScopeExit( delete x )
//--------------------------------------------------------------------------------------------------
template <typename LambdaType>
class CScopeGuardLambdaImpl
{
public:
	explicit CScopeGuardLambdaImpl( LambdaType&& lambda ) : m_lambda( std::move( lambda ) ) { }
	explicit CScopeGuardLambdaImpl( const LambdaType& lambda ) : m_lambda( lambda ) { }
	~CScopeGuardLambdaImpl() { m_lambda(); }

	// dimhotepus: A copy would run the lambda twice.  C++17 guaranteed copy
	// elision means MakeScopeGuardLambda doesn't need these.
	CScopeGuardLambdaImpl( const CScopeGuardLambdaImpl& ) = delete;
	CScopeGuardLambdaImpl& operator=( const CScopeGuardLambdaImpl& ) = delete;
private:
	LambdaType m_lambda;
};

//--------------------------------------------------------------------------------------------------
// RunCodeAtScopeExitOpt
//
// Example:
//	if ( flag ) Lock();
//	RunCodeAtScopeExitOpt( flag, Unlock() )
//--------------------------------------------------------------------------------------------------
template <typename LambdaType>
class CScopeGuardLambdaImplOpt
{
public:
	CScopeGuardLambdaImplOpt( bool do_invoke, LambdaType&& lambda )
		: m_lambda( std::move( lambda ) ), m_do_invoke( do_invoke ) { }
	CScopeGuardLambdaImplOpt( bool do_invoke, const LambdaType& lambda )
		: m_lambda( lambda ), m_do_invoke( do_invoke ) { }
	~CScopeGuardLambdaImplOpt() { if ( m_do_invoke ) { m_lambda(); } }

	// dimhotepus: A copy would run the lambda twice.  C++17 guaranteed copy
	// elision means MakeScopeGuardLambda doesn't need these.
	CScopeGuardLambdaImplOpt( const CScopeGuardLambdaImplOpt& ) = delete;
	CScopeGuardLambdaImplOpt& operator=( const CScopeGuardLambdaImplOpt& ) = delete;
private:
	LambdaType m_lambda;
	const bool m_do_invoke;
};

//--------------------------------------------------------------------------------------------------
template <typename LambdaType>
[[nodiscard]] CScopeGuardLambdaImpl< std::decay_t<LambdaType> > MakeScopeGuardLambda( LambdaType &&lambda )
{
	return CScopeGuardLambdaImpl< std::decay_t<LambdaType> >( std::forward<LambdaType>( lambda ) );
}

template <typename LambdaType>
[[nodiscard]] CScopeGuardLambdaImplOpt< std::decay_t<LambdaType> > MakeScopeGuardLambdaOpt( bool do_invoke, LambdaType &&lambda )
{
	return CScopeGuardLambdaImplOpt< std::decay_t<LambdaType> >( do_invoke, std::forward<LambdaType>( lambda ) );
}

//--------------------------------------------------------------------------------------------------
#define RunLambdaAtScopeExit2( VarName, ... )		[[maybe_unused]] const auto VarName( MakeScopeGuardLambda( __VA_ARGS__ ) )
#define RunLambdaAtScopeExit( ... )					RunLambdaAtScopeExit2( UNIQUE_ID, __VA_ARGS__ )
#define RunCodeAtScopeExit( ... )					RunLambdaAtScopeExit( [&]() { __VA_ARGS__ ; } )

#define RunLambdaAtScopeExit2Opt( VarName, do_invoke, ... )		[[maybe_unused]] const auto VarName( MakeScopeGuardLambdaOpt( do_invoke, __VA_ARGS__ ) )
#define RunLambdaAtScopeExitOpt( do_invoke, ... )		RunLambdaAtScopeExit2Opt( UNIQUE_ID, do_invoke, __VA_ARGS__ )
#define RunCodeAtScopeExitOpt( do_invoke, ... )			RunLambdaAtScopeExitOpt( do_invoke, [&]() { __VA_ARGS__ ; } )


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