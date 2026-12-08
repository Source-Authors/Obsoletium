// Copyright Valve Corporation, All rights reserved.
//
// Symbol visibility: EXPORT, DLL_EXPORT / DLL_IMPORT / DLL_CLASS_* / DLL_GLOBAL_*,
// DLL_LOCAL and tier0's PLATFORM_INTERFACE / PLATFORM_CLASS / PLATFORM_OVERLOAD.
//
// dimhotepus: Split out of platform.h / basetypes.h / commonmacros.h,
// which still include this header for compatibility.

#ifndef SE_PUBLIC_TIER0_DLL_EXPORT_H_
#define SE_PUBLIC_TIER0_DLL_EXPORT_H_

// C functions for external declarations that call the appropriate C++ methods
#ifndef EXPORT
		#ifdef _WIN32
			#define EXPORT	__declspec(dllexport)
		#else
			#define EXPORT	__attribute__ ((visibility("default")))
		#endif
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

#endif  // !SE_PUBLIC_TIER0_DLL_EXPORT_H_
