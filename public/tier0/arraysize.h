// Copyright Valve Corporation, All rights reserved.
//
// Compile-time array size (SE_ARRAYSIZE) and bounds-clamped array access.
//
// dimhotepus: Split out of platform.h / basetypes.h / commonmacros.h,
// which still include this header for compatibility.

#ifndef SE_PUBLIC_TIER0_ARRAYSIZE_H_
#define SE_PUBLIC_TIER0_ARRAYSIZE_H_

#include <cassert>      // assert
#include <cstddef>      // std::size_t
#include <type_traits>  // std::is_*_v

// dimhotepus: ARRAYSIZE -> SE_ARRAYSIZE to not clash with windows headers.
#ifdef SE_ARRAYSIZE
#undef SE_ARRAYSIZE
#endif

// Return the number of elements in a statically sized array.
//   DWORD Buffer[100];
//   RTL_NUMBER_OF(Buffer) == 100
// This is also popularly known as: NUMBER_OF, ARRSIZE, _countof, NELEM, etc.
//
// dimhotepus: RTL_NUMBER_OF_V0 -> SE_RTL_NUMBER_OF_V0 to not clash with windows headers.
#ifndef SE_RTL_NUMBER_OF_V0
#define SE_RTL_NUMBER_OF_V0(A) (sizeof(A) / sizeof((A)[0]))
#endif

// dimhotepus: RTL_NUMBER_OF_V1 -> SE_RTL_NUMBER_OF_V1 to not clash with windows headers.
#ifndef SE_RTL_NUMBER_OF_V1
#define SE_RTL_NUMBER_OF_V1(A) SE_RTL_NUMBER_OF_V0(A)
#endif

// dimhotepus: The template form works on every C++17 compiler, not just MSVC,
// so use it everywhere: it rejects pointers at compile time.
#if defined(__cplusplus) && !defined(MIDL_PASS) && !defined(RC_INVOKED) && \
    !defined(SORTPP_PASS)

// From crtdefs.h
#if !defined(UNALIGNED)
#if defined(_MSC_VER) && (defined(_M_IA64) || defined(_M_AMD64))
#define UNALIGNED __unaligned
#else
#define UNALIGNED
#endif
#endif

// RtlpNumberOf is a function that takes a reference to an array of N Ts.
//
// typedef T array_of_T[N];
// typedef array_of_T &reference_to_array_of_T;
//
// RtlpNumberOf returns a pointer to an array of N chars.
// We could return a reference instead of a pointer but older compilers do not
// accept that.
//
// typedef char array_of_char[N];
// typedef array_of_char *pointer_to_array_of_char;
//
// sizeof(array_of_char) == N
// sizeof(*pointer_to_array_of_char) == N
//
// pointer_to_array_of_char RtlpNumberOf(reference_to_array_of_T);
//
// We never even call RtlpNumberOf, we just take the size of dereferencing its
// return type. We do not even implement RtlpNumberOf, we just declare it.
//
// Attempts to pass pointers instead of arrays to this macro result in compile
// time errors. That is the point.
extern "C++"  // templates cannot be declared to have 'C' linkage
    template <typename T, std::size_t N>
    char (*RtlpNumberOf(UNALIGNED T (&)[N]))[N];

#ifdef _PREFAST_
// The +0 is so that we can go:
// size = SE_ARRAYSIZE(array) * sizeof(array[0]) without triggering a /analyze
// warning about multiplying sizeof.
// dimhotepus: RTL_NUMBER_OF_V2 -> SE_RTL_NUMBER_OF_V2 to not clash with windows headers.
#define SE_RTL_NUMBER_OF_V2(A) (sizeof(*RtlpNumberOf(A)) + 0)
#else
// dimhotepus: RTL_NUMBER_OF_V2 -> SE_RTL_NUMBER_OF_V2 to not clash with windows headers.
#define SE_RTL_NUMBER_OF_V2(A) (sizeof(*RtlpNumberOf(A)))
#endif

// This does not work with:
//
// void Foo()
// {
//    struct { int x; } y[2];
//    SE_RTL_NUMBER_OF_V2(y); // illegal use of anonymous local type in template
//    instantiation
// }
//
// You must instead do:
//
// struct Foo1 { int x; };
//
// void Foo()
// {
//    Foo1 y[2];
//    SE_RTL_NUMBER_OF_V2(y); // ok
// }
//
// OR
//
// void Foo()
// {
//    struct { int x; } y[2];
//    SE_RTL_NUMBER_OF_V0(y); // ok
// }
//
// OR
//
// void Foo()
// {
//    struct { int x; } y[2];
//    _ARRAYSIZE(y); // ok
// }

#else
// dimhotepus: RTL_NUMBER_OF_V2 -> SE_RTL_NUMBER_OF_V2 to not clash with windows headers.
#define SE_RTL_NUMBER_OF_V2(A) SE_RTL_NUMBER_OF_V1(A)
#endif

// dimhotepus: ARRAYSIZE -> SE_ARRAYSIZE to not clash with windows headers.
// SE_ARRAYSIZE is more readable version of SE_RTL_NUMBER_OF_V2.
#define SE_ARRAYSIZE(A) SE_RTL_NUMBER_OF_V2(A)

// dimhotepus: Try to hide this one. Looks like not used anymore.
// _ARRAYSIZE is a version useful for anonymous types.
// #define _ARRAYSIZE(A) SE_RTL_NUMBER_OF_V0(A)

// dimhotepus: Deprecated.
// #define Q_ARRAYSIZE(p) SE_ARRAYSIZE(p)

// dimhotepus: Deprecated.
// #define V_ARRAYSIZE(p) SE_ARRAYSIZE(p)

/**
 * @brief Clamp array index to be in bounds.
 * @tparam IndexType Index type.
 * @tparam T Array element type.
 * @tparam N Array size.
 * @param buffer Array.
 * @param index Index to clamp.
 * @return Clamped array index.
 */
template <typename IndexType, typename T, std::size_t N>
constexpr IndexType ClampedArrayIndex([[maybe_unused]] const T (&buffer)[N],
                                      IndexType index) noexcept {
  static_assert(std::is_integral_v<IndexType>);
  static_assert(N > 0);

  if constexpr (std::is_signed_v<IndexType>) {
    if (index < 0) return 0;
  }
  if (static_cast<std::make_unsigned_t<IndexType>>(index) >= N)
    return static_cast<IndexType>(N - 1);

  return index;
}

/**
 * @brief Get array element by index. Clamp index if out of range.
 * @tparam T Array element type.
 * @tparam N Array size.
 * @param buffer Array.
 * @param index Index to clamp.
 * @return Array element.
 */
template <typename T, std::size_t N>
constexpr T ClampedArrayElement(const T (&buffer)[N],
                                std::size_t index) noexcept {
  // Put index in an unsigned type to halve the clamping.
  if (index >= N) index = N - 1;

  return buffer[index];
}

#endif  // !SE_PUBLIC_TIER0_ARRAYSIZE_H_
