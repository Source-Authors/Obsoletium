// Copyright Valve Corporation, All rights reserved.
//
// This should contain ONLY general purpose macros that are
// appropriate for use in engine/launcher/all tools.

#ifndef SE_PUBLIC_TIER0_COMMONMACROS_H_
#define SE_PUBLIC_TIER0_COMMONMACROS_H_

// dimhotepus: Standard headers must not see Valve's malloc/free/char overrides.
#include "valve_off.h"

#include <cassert>      // assert
#include <cstddef>      // std::ptrdiff_t, std::size_t
#include <cstring>      // strlen, memcmp, memcpy, memset
#include <iterator>     // std::ssize (C++20)
#include <type_traits>  // std::enable_if_t, std::is_*_v
#include <utility>      // std::to_underlying, std::unreachable
#if __has_include(<version>)
#include <version>  // __cpp_lib_* feature-test macros
#endif

// dimhotepus: Add SAL annotations.
#include "annotations.h"

// dimhotepus: Semantic sub-headers, commonmacros.h keeps including them for
// compatibility.
#include "arch.h"
#include "compiler.h"
#include "bitutils.h"
#include "arraysize.h"
#include "bitwise_copy.h"

/**
 * @brief Reference cast.
 * @tparam R Result type.
 * @tparam T Source type.
 * @param ref Reference to cast from.
 * @return Reference to cast to.
 */
template <typename R, typename T>
[[nodiscard]] inline R& reference_cast(T& ref) noexcept {
  static_assert(sizeof(T) == sizeof(R));
  static_assert(alignof(T) == alignof(R));
  return *reinterpret_cast<R*>(&ref);
}

/**
 * @brief Reference cast.
 * @tparam R Result type.
 * @tparam T Source type.
 * @param ref Reference to cast from.
 * @return Reference to cast to.
 */
template <typename R, typename T>
[[nodiscard]] inline const R& reference_cast(const T& ref) noexcept {
  static_assert(sizeof(T) == sizeof(R));
  static_assert(alignof(T) == alignof(R));
  return *reinterpret_cast<const R*>(&ref);
}

// dimhotepus: ssize support.
#ifdef __cpp_lib_ssize
// C++20 ssize
using std::ssize;
#else
#include <type_traits>

template <class C>
constexpr auto ssize(const C& c) noexcept(noexcept(c.size()))
    -> std::common_type_t<std::ptrdiff_t,
                          std::make_signed_t<decltype(c.size())>> {
  using R = std::common_type_t<std::ptrdiff_t,
                               std::make_signed_t<decltype(c.size())>>;
  return static_cast<R>(c.size());
}

template <class T, std::ptrdiff_t N>
constexpr std::ptrdiff_t ssize(const T (&)[N]) noexcept {
  return N;
}
#endif

#ifdef __cpp_lib_to_underlying
// C++23 to_underlying
using std::to_underlying;
#else
template <typename T>
[[nodiscard]] constexpr std::enable_if_t<std::is_enum_v<T>,
                                         std::underlying_type_t<T>>
to_underlying(T value) noexcept {
  return static_cast<std::underlying_type_t<T>>(value);
}
#endif  // !__cpp_lib_to_underlying

#ifdef __cpp_lib_unreachable
// C++23 unreachable
using std::unreachable;
#else
[[noreturn]]
#ifdef COMPILER_MSVC
__forceinline
#else
inline
#endif
    void unreachable() noexcept {  //-V1082 It is UB by design
#ifdef COMPILER_MSVC
  __assume(false);
#else
  __builtin_unreachable();
#endif
}
#endif  // !__cpp_lib_unreachable

#ifndef REFERENCE
#define REFERENCE(arg) ((void)(arg))
#endif

// Wraps the integer in quotes, allowing us to form constant strings with it.
#define CONST_INTEGER_AS_STRING(x) #x

//__LINE__ can only be converted to an actual number by going through
// this, otherwise the output is literally "__LINE__".
// dimhotepus: __HACK_LINE_AS_STRING__ -> HACK_LINE_AS_STRING
#define HACK_LINE_AS_STRING(x) CONST_INTEGER_AS_STRING(x)

// Gives you the line number in constant string form.
// dimhotepus: __LINE__AS_STRING -> LINE__AS_STRING
#define LINE__AS_STRING HACK_LINE_AS_STRING(__LINE__)

// dimhotepus: Turn Valve defines back on only at the end of the header.  It
// used to happen right after the standard includes, so with STEAM +
// ENFORCE_WCHAR (see wchartypes.h) every "char" below - MAKEUID, MAKEID,
// STRING_MATCHES_ID, ID_TO_STRING, RtlpNumberOf, BitwiseSet - was rewritten to
// DontUseChar_SeeWchartypes_h and failed to compile.
#include "valve_on.h"

#endif  // !SE_PUBLIC_TIER0_COMMONMACROS_H_