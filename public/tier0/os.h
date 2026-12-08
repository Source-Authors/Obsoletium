// Copyright Valve Corporation, All rights reserved.
//
// Operating system detection (POSIX / LINUX / OSX derived from compiler macros),
// Is*() platform type macros, PLATFORM_DIR and execinfo availability.
//
// dimhotepus: Split out of platform.h / basetypes.h / commonmacros.h,
// which still include this header for compatibility.

#ifndef SE_PUBLIC_TIER0_OS_H_
#define SE_PUBLIC_TIER0_OS_H_

#include "arch.h"  // PLATFORM_64BITS, PLATFORM_ARM (PLATFORM_DIR)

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

// dimhotepus: One place that maps compiler OS macros onto PLATFORM_* names, so
// tier0 stops testing __FreeBSD__ / __ANDROID__ / __APPLE__ / TARGET_OS_* ad hoc
// in every file.  Linux and macOS keep the existing LINUX / OSX macros (also
// set on Android and iOS respectively); these only add what had no macro yet.
// PLATFORM_LINUX is deliberately NOT defined: threadtools.h keys
// ThreadPriorityEnum_t values on it, defining it would change that ABI.
#if defined(__ANDROID__)
#define PLATFORM_ANDROID 1
#endif
#if defined(__FreeBSD__)
#define PLATFORM_FREEBSD 1
#endif
#if defined(__APPLE__)
#define PLATFORM_APPLE 1
#include <TargetConditionals.h>
#if defined(TARGET_OS_IPHONE) && TARGET_OS_IPHONE
#define PLATFORM_IOS 1  // iOS, iPadOS, tvOS, watchOS, visionOS
#else
#define PLATFORM_MACOS 1
#endif
#endif

// dimhotepus: backtrace() / backtrace_symbols() availability.  S1_ prefix:
// internal macro, must not clash with other projects' PLATFORM_* names.  glibc, macOS,
// iOS and FreeBSD (-lexecinfo) have <execinfo.h>; musl doesn't, and Bionic
// only since Android API 33.  Callers fall back to "no stack" without it.
#if defined( POSIX ) && __has_include( <execinfo.h> ) && \
	!( defined( __ANDROID__ ) && ( !defined( __ANDROID_API__ ) || __ANDROID_API__ < 33 ) )
#define S1_HAS_EXECINFO 1
#endif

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

#define IsGameConsole()	false

#endif  // !SE_PUBLIC_TIER0_OS_H_
