// Copyright Valve Corporation, All rights reserved.
//
// POSIX stand-ins for Windows types, calling conventions, path limits and
// CRT function names, so shared code can keep using the Windows spellings.
//
// dimhotepus: Split out of platform.h / basetypes.h / commonmacros.h,
// which still include this header for compatibility.

#ifndef SE_PUBLIC_TIER0_WIN_COMPAT_H_
#define SE_PUBLIC_TIER0_WIN_COMPAT_H_

#include "os.h"

#include <climits>      // PATH_MAX
#include <cmath>        // std::isfinite (_finite)

// dimhotepus: Headers declaring the targets of the POSIX CRT shims below and of
// wchartypes.h's _tcs* shims, so the shims work without every caller knowing
// which POSIX header to pull in.
#if defined( POSIX )
#if __has_include( <alloca.h> )
#include <alloca.h>  // alloca (_alloca)
#else
#include <cstdlib>
#endif
#include <cstdio>      // snprintf, vsnprintf, tempnam
#include <cwchar>      // wcscasecmp, wcstol, wcstoll, swprintf
#include <dlfcn.h>     // dlsym (GetProcAddress)
#include <strings.h>   // strcasecmp, strncasecmp
#include <sys/stat.h>  // mkdir
#include <sys/types.h>
#include <unistd.h>    // chdir, getcwd, unlink, access
#endif

#if !defined( _WIN32 )
using HWND = void *;
#endif // !_WIN32

// portability / compiler settings
#if defined(_WIN32) && !defined(WINDED)

// dimhotepus: No more "#define __i386__ 1" for MSVC x86: __i386__ is reserved
// for the implementation.  Test PLATFORM_X86_32 (tier0/arch.h) instead.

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
// dimhotepus: Game code uses _MAX_PATH too (from the Windows CRT <stdlib.h>).
#if !defined(_MAX_PATH) && defined(PATH_MAX)
#define _MAX_PATH PATH_MAX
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
#endif

#endif  // !SE_PUBLIC_TIER0_WIN_COMPAT_H_
