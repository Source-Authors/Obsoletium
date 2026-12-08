// Copyright Valve Corporation, All rights reserved.
//
// Compiler detection (COMPILER_GCC / COMPILER_CLANG / COMPILER_MSVC), sanitizer
// detection, class / function attributes and warning control macros.
//
// dimhotepus: Split out of platform.h / basetypes.h / commonmacros.h,
// which still include this header for compatibility.

#ifndef SE_PUBLIC_TIER0_COMPILER_H_
#define SE_PUBLIC_TIER0_COMPILER_H_

#include "os.h"  // POSIX / LINUX (CONSTRUCT_EARLY, RESTRICT)

// dimhotepus: AddressSanitizer support.
#if defined(__SANITIZE_ADDRESS__)
#define PLATFORM_HAS_ASAN 1
#elif defined(__has_feature)
#if __has_feature(address_sanitizer)
#define PLATFORM_HAS_ASAN 1
#endif
#endif

// dimhotepus: Clang also defines __GNUC__ (as 4), so exclude it explicitly.
#if defined(__GNUC__) && !defined(__clang__)
/**
 * @brief Defined when GCC compiler used.
 */
#define COMPILER_GCC 1

// dimhotepus: Require GCC 8+ for C++17 support.
// Only GCC 8 has full C++17 support.
// See https://gcc.gnu.org/projects/cxx-status.html#cxx17
#if __GNUC__ < 8
#error "Please install GCC 8+ to support C++ 17"
#endif
#endif

#ifdef __clang__
/**
 * @brief Defined when clang compiler used.
 */
#define COMPILER_CLANG 1

// dimhotepus: Require Clang 8+ for C++17 support.
// Only Clang 8 has full C++17 support.
// See https://clang.llvm.org/cxx_status.html#cxx17
#if __clang_major__ < 8
#error "Please install Clang 8+ to support C++ 17"
#endif
#endif

#if defined(_MSC_VER)
#if !defined(COMPILER_MSVC)
/**
 * @brief Defined when MSVC compiler used.
 */
#define COMPILER_MSVC 1
#endif

// dimhotepus: Require Visual Studio 2022 version 17.2+ for C++17 support.
// See https://en.cppreference.com/w/cpp/compiler_support/17.html
// See
// https://learn.microsoft.com/en-us/cpp/overview/visual-cpp-language-conformance?view=msvc-170
#if _MSC_VER < 1932
#error "Please install Visual Studio 2022 version 17.2+ to support C++ 17"
#endif
#endif

#ifdef _MSC_VER
#define NO_VTABLE __declspec(novtable)
#else
#define NO_VTABLE
#endif

// This can be used to declare an abstract (interface only) class.
// Classes marked abstract should not be instantiated.  If they are, and access
// violation will occur.
//
// Example of use:
//
// abstract_class CFoo
// {
//      ...
// }
//
// MSDN __declspec(novtable) documentation:
// https://docs.microsoft.com/en-us/cpp/cpp/novtable
//
// This form of __declspec can be applied to any class declaration, but should
// only be applied to pure interface classes, that is, classes that will never
// be instantiated on their own.  The __declspec stops the compiler from
// generating code to initialize the virtual ptr in the constructor(s) and
// destructor of the class.  In many cases, this removes the only references to
// the vtable that are associated with the class and, thus, the linker will
// remove it. Using this form of __declspec can result in a significant
// reduction in code size.
//
// If you attempt to instantiate a class marked with novtable and then access a
// class member, you will receive an access violation(AV).
//
// dimhotepus: Enable for PC to reduce code size.
#define abstract_class class NO_VTABLE

// MSVC specific.
#ifdef COMPILER_MSVC
/*
 * @brief Begins MSVC warning override scope.
 */
#define MSVC_BEGIN_WARNING_OVERRIDE_SCOPE() __pragma(warning(push))

/*
 * @brief Disables MSVC warning.
 */
#define MSVC_DISABLE_WARNING(warning_level) \
  __pragma(warning(disable : warning_level))

/*
 * @brief Ends MSVC warning override scope.
 */
#define MSVC_END_WARNING_OVERRIDE_SCOPE() __pragma(warning(pop))

/*
 * @brief Disable MSVC warning for code.
 */
#define MSVC_SCOPED_DISABLE_WARNING(warning_level, code) \
  MSVC_BEGIN_WARNING_OVERRIDE_SCOPE()                    \
  MSVC_DISABLE_WARNING(warning_level)                    \
  code MSVC_END_WARNING_OVERRIDE_SCOPE()
#else
#define MSVC_BEGIN_WARNING_OVERRIDE_SCOPE()
#define MSVC_DISABLE_WARNING(warning_level)
#define MSVC_END_WARNING_OVERRIDE_SCOPE()
#define MSVC_SCOPED_DISABLE_WARNING(warning_level, code) code
#endif

#if defined(__clang__) || defined(__GNUC__)
/*
 * @brief Begins GCC / Clang warning override scope.  Also silences warnings
 * about warning names this compiler version doesn't know (some below are
 * Clang-only or newer than the minimum supported compiler).
 */
#ifdef __clang__
#define SE_GCC_BEGIN_WARNING_OVERRIDE_SCOPE() \
  _Pragma("GCC diagnostic push")              \
      _Pragma("GCC diagnostic ignored \"-Wunknown-warning-option\"")
#else
// dimhotepus: _Pragma takes a single string literal, GCC rejects the
// previous "..." "..." concatenation, so every GCC user failed to compile.
#define SE_GCC_BEGIN_WARNING_OVERRIDE_SCOPE() \
  _Pragma("GCC diagnostic push")              \
      _Pragma("GCC diagnostic ignored \"-Wpragmas\"")
#endif

/*
 * @brief Disables GCC / Clang cast-function-type-mismatch.
 */
#define SE_GCC_DISABLE_CAST_FUNCTION_TYPE_MISMATCH_WARNING() \
  _Pragma("GCC diagnostic ignored \"-Wcast-function-type-mismatch\"")

/*
 * @brief Disables GCC / Clang cast-function-type-mismatch.
 */
#define SE_GCC_DISABLE_CAST_FUNCTION_TYPE_STRICT_WARNING() \
  _Pragma("GCC diagnostic ignored \"-Wcast-function-type-strict\"")

/*
 * @brief Disables GCC / Clang overloaded-virtual.
 */
#define SE_GCC_DISABLE_OVERLOADED_VIRTUAL_WARNING() \
  _Pragma("GCC diagnostic ignored \"-Woverloaded-virtual\"")

/*
 * @brief Disables GCC / Clang switch warning.
 */
#define SE_GCC_DISABLE_SWITCH_WARNING() \
  _Pragma("GCC diagnostic ignored \"-Wswitch\"")

/*
 * @brief Ends GCC / Clang warning override scope.
 */
#define SE_GCC_END_WARNING_OVERRIDE_SCOPE() _Pragma("GCC diagnostic pop")
#else
/*
 * @brief Do nothing.
 */
#define SE_GCC_BEGIN_WARNING_OVERRIDE_SCOPE()

/*
 * @brief Do nothing.
 */
#define SE_GCC_DISABLE_CAST_FUNCTION_TYPE_MISMATCH_WARNING()

/*
 * @brief Do nothing.
 */
#define SE_GCC_DISABLE_CAST_FUNCTION_TYPE_STRICT_WARNING()

/*
 * @brief Do nothing.
 */
#define SE_GCC_DISABLE_OVERLOADED_VIRTUAL_WARNING()

/*
 * @brief Do nothing.
 */
#define SE_GCC_DISABLE_SWITCH_WARNING()

/*
 * @brief Do nothing.
 */
#define SE_GCC_END_WARNING_OVERRIDE_SCOPE()
#endif

// Avoid redefinition warnings if a previous header defines this.
#undef OVERRIDE
// Use this to specify that a function is an override of a
// virtual function. This lets the compiler catch cases where
// you meant to override a virtual function but you accidentally
// changed the function signature and created an overloaded
// function. Usage in function declarations is like this: int
// GetData() const OVERRIDE;
#define OVERRIDE override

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

// Linux had a few areas where it didn't construct objects in the same order that Windows does.
// So when CVProfile::CVProfile() would access g_pMemAlloc, it would crash because the allocator wasn't initalized yet.
// dimhotepus: init_priority isn't supported by the Mach-O / Darwin toolchain.
#if defined(POSIX) && !defined(PLATFORM_APPLE)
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

#endif  // !SE_PUBLIC_TIER0_COMPILER_H_
