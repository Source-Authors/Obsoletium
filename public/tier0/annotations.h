// Copyright Valve Corporation, All rights reserved.

#ifndef SE_PUBLIC_TIER0_ANNOTATIONS_H_
#define SE_PUBLIC_TIER0_ANNOTATIONS_H_

// dimhotepus: All supported MSVC compilers have used SAL annotations.
#ifdef _MSC_VER
//-----------------------------------------------------------------------------
// Upgrading important helpful warnings to errors
//-----------------------------------------------------------------------------
// dimhotepus: clang-cl defines _MSC_VER but doesn't use MSVC warning numbers.
#ifndef __clang__
#pragma warning(error : 4789)  // warning C4789: destination of memory copy is too small
#endif

// Include the annotation header file.
#include <sal.h>

// For temporarily suppressing code analysis warnings -- the warnings are
// suppressed for the next source line only.
#define ANALYZE_SUPPRESS(wnum) __pragma(warning(suppress : wnum))
#define ANALYZE_SUPPRESS2(wnum1, wnum2) \
  __pragma(warning(suppress : wnum1 wnum2))
#define ANALYZE_SUPPRESS3(wnum1, wnum2, wnum3) \
  __pragma(warning(suppress : wnum1 wnum2 wnum3))
#define ANALYZE_SUPPRESS4(wnum1, wnum2, wnum3, wnum4) \
  __pragma(warning(suppress : wnum1 wnum2 wnum3 wnum4))

// Tag all printf style format strings with this
#define PRINTF_FORMAT_STRING _Printf_format_string_
#define SCANF_FORMAT_STRING _Scanf_format_string_
// Various macros for specifying the capacity of the buffer pointed
// to by a function parameter. Variations include in/out/inout,
// CAP (elements) versus BYTECAP (bytes), and null termination or
// not (_Z).
#define IN_P _In_
#define IN_Z _In_z_
#define IN_OPT _In_opt_
#define IN_OPT_Z _In_opt_z_
#define IN_CAP(x) _In_count_(x)
#define IN_CAP_OPT(x) _In_opt_count_(x)
#define IN_Z_CAP(x) _In_z_count_(x)
#define IN_Z_CAP_C(x) _In_z_count_c_(x)
#define IN_BYTECAP(x) _In_bytecount_(x)
// dimhotepus: Add in read bytes annotation.
#define IN_READS_BYTES(x) _In_reads_bytes_(x)
// dimhotepus: Add out annotation.
#define OUT_ARG _Out_
// dimhotepus: Add out opt annotation.
#define OUT_OPT_ARG _Out_opt_
#define OUT_Z_CAP(x) _Out_z_cap_(x)
#define OUT_Z_CAP_OPT(x) _Out_opt_z_cap_(x)
#define OUT_CAP(x) _Out_cap_(x)
#define OUT_CAP_OPT(x) _Out_opt_cap_(x)
// Output buffer with specified *constant* capacity in elements
#define OUT_CAP_C(x) _Out_cap_c_(x)
#define OUT_BYTECAP(x) _Out_bytecap_(x)
#define OUT_BYTECAP_C(x) _Out_bytecap_c_(x)
#define OUT_OPT_BYTECAP(x) _Out_opt_bytecap_(x)
// dimhotepus: Add out writes all bytes annotation.
#define OUT_WRITES_ALL_BYTES(x) _Out_writes_bytes_all_(x)
#define OUT_Z_BYTECAP(x) _Out_z_bytecap_(x)
#define INOUT_BYTECAP(x) _Inout_bytecap_(x)
#define INOUT_Z _Inout_z_
#define INOUT_Z_CAP(x) _Inout_z_cap_(x)
#define INOUT_Z_BYTECAP(x) _Inout_z_bytecap_(x)
// dimhotepus: Add return may be null annotation.
#define RET_MAY_BE_NULL _Ret_maybenull_
// dimhotepus: Element / byte count variants of the SAL 2 buffer annotations,
// result / analysis annotations (DirectXMath uses the SAL spellings).
#define IN_READS(x) _In_reads_(x)
#define OUT_WRITES(x) _Out_writes_(x)
#define OUT_WRITES_BYTES(x) _Out_writes_bytes_(x)
#define SUCCESS_IF(expr) _Success_(expr)
#define USE_DECL_ANNOTATIONS _Use_decl_annotations_
#define ANALYSIS_ASSUME(expr) _Analysis_assume_(expr)
// These macros are used for annotating array reference parameters, typically
// used in functions such as V_strcpy_safe. Because they are array references
// the capacity is already known.
#define IN_Z_ARRAY _Pre_z_
#define OUT_Z_ARRAY _Post_z_
#define INOUT_Z_ARRAY _Prepost_z_
// Used for annotating functions to describe their return types.
#define MUST_CHECK_RETURN _Check_return_
// Use the macros above to annotate string functions that fill buffers as shown
// here, in order to give VS's /analyze more opportunities to find bugs.
//
// void V_wcsncpy( OUT_Z_BYTECAP(maxLenInBytes) wchar_t *pDest, wchar_t const
// *pSrc, int maxLenInBytes );
//
// int V_snwprintf( OUT_Z_CAP(maxLenInCharacters) wchar_t
// *pDest, int maxLenInCharacters, PRINTF_FORMAT_STRING const wchar_t
// *pFormat, ... );

#else

#define ANALYZE_SUPPRESS(wnum)
#define ANALYZE_SUPPRESS2(wnum1, wnum2)
#define ANALYZE_SUPPRESS3(wnum1, wnum2, wnum3)
#define ANALYZE_SUPPRESS4(wnum1, wnum2, wnum3, wnum4)

// Tag all printf style format strings with this
#define PRINTF_FORMAT_STRING
#define SCANF_FORMAT_STRING
// Various macros for specifying the capacity of the buffer pointed
// to by a function parameter. Variations include in/out/inout,
// CAP (elements) versus BYTECAP (bytes), and null termination or
// not (_Z).
#define IN_P
#define IN_Z
#define IN_OPT
#define IN_OPT_Z
#define IN_CAP(x)
#define IN_CAP_OPT(x)
#define IN_Z_CAP(x)
#define IN_Z_CAP_C(x)
#define IN_BYTECAP(x)
// dimhotepus: Add in read bytes annotation.
#define IN_READS_BYTES(x)
// dimhotepus: Add out annotation.
#define OUT_ARG
// dimhotepus: Add out opt annotation.
#define OUT_OPT_ARG
#define OUT_Z_CAP(x)
#define OUT_Z_CAP_OPT(x)
#define OUT_CAP(x)
#define OUT_CAP_OPT(x)
#define OUT_CAP_C(x)
#define OUT_BYTECAP(x)
#define OUT_BYTECAP_C(x)
#define OUT_OPT_BYTECAP(x)
// dimhotepus: Add out writes all bytes annotation.
#define OUT_WRITES_ALL_BYTES(x)
#define OUT_Z_BYTECAP(x)
#define INOUT_BYTECAP(x)
#define INOUT_Z
#define INOUT_Z_CAP(x)
#define INOUT_Z_BYTECAP(x)
// dimhotepus: Add return may be null annotation.
#define RET_MAY_BE_NULL
// dimhotepus: Element / byte count variants of the SAL 2 buffer annotations,
// result / analysis annotations.
#define IN_READS(x)
#define OUT_WRITES(x)
#define OUT_WRITES_BYTES(x)
#define SUCCESS_IF(expr)
#define USE_DECL_ANNOTATIONS
#define ANALYSIS_ASSUME(expr)
// These macros are used for annotating array reference parameters, typically
// used in functions such as V_strcpy_safe. Because they are array references
// the capacity is already known.
#define IN_Z_ARRAY
#define OUT_Z_ARRAY
#define INOUT_Z_ARRAY
// Used for annotating functions to describe their return types.
// dimhotepus: On GCC/Clang warn_unused_result is accepted anywhere among the
// decl-specifiers, so it fits every place _Check_return_ does.
#if defined(__GNUC__) || defined(__clang__)
#define MUST_CHECK_RETURN __attribute__((warn_unused_result))
#else
#define MUST_CHECK_RETURN
#endif
// Use the macros above to annotate string functions that fill buffers as shown
// here, in order to give VS's /analyze more opportunities to find bugs. void
// V_wcsncpy( OUT_Z_BYTECAP(maxLenInBytes) wchar_t *pDest, wchar_t const *pSrc,
// int maxLenInBytes ); int V_snwprintf( OUT_Z_CAP(maxLenInCharacters) wchar_t
// *pDest, int maxLenInCharacters, PRINTF_FORMAT_STRING const wchar_t *pFormat,
// ... );

// dimhotepus: Only MSVC ships <sal.h>, but third-party headers written for it
// (DirectXMath #includes "sal.h" and annotates its whole API) need the SAL
// spellings.  Map the ones they use onto the macros above.  common/posix/sal.h
// forwards here.  Keep this list minimal: these names are reserved and only
// exist for code we don't own.
#ifndef _In_
#define _In_ IN_P
#endif
#ifndef _Out_
#define _Out_ OUT_ARG
#endif
#ifndef _Out_opt_
#define _Out_opt_ OUT_OPT_ARG
#endif
#ifndef _In_reads_
#define _In_reads_(x) IN_READS(x)
#endif
#ifndef _In_reads_bytes_
#define _In_reads_bytes_(x) IN_READS_BYTES(x)
#endif
#ifndef _Out_writes_
#define _Out_writes_(x) OUT_WRITES(x)
#endif
#ifndef _Out_writes_bytes_
#define _Out_writes_bytes_(x) OUT_WRITES_BYTES(x)
#endif
#ifndef _Success_
#define _Success_(expr) SUCCESS_IF(expr)
#endif
#ifndef _Use_decl_annotations_
#define _Use_decl_annotations_ USE_DECL_ANNOTATIONS
#endif
#ifndef _Analysis_assume_
#define _Analysis_assume_(expr) ANALYSIS_ASSUME(expr)
#endif
// dimhotepus: memoverride.cpp replaces CRT functions (_malloc_dbg & co.) on
// POSIX too, and repeats the annotations of the CRT headers.
#ifndef _Check_return_
#define _Check_return_ MUST_CHECK_RETURN
#endif
#ifndef _Ret_maybenull_
#define _Ret_maybenull_ RET_MAY_BE_NULL
#endif
#ifndef _In_opt_z_
#define _In_opt_z_ IN_OPT_Z
#endif
#ifndef _Post_writable_byte_size_
#define _Post_writable_byte_size_(size)
#endif
#ifndef _Pre_maybenull_
#define _Pre_maybenull_
#endif
#ifndef _Pre_notnull_
#define _Pre_notnull_
#endif
#ifndef _Post_invalid_
#define _Post_invalid_
#endif

#endif  // defined(_MSC_VER)

#endif  // !SE_PUBLIC_TIER0_ANNOTATIONS_H_