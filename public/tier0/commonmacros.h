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

// dimhotepus: Backport from TF2. Detect the architecture we are running on
#if defined(__aarch64__) || defined(_M_ARM64)
#define PLATFORM_ARM 1
// dimhotepus: ARM64 detection.
#define PLATFORM_ARM_64 1
// dimhotepus: Define when 64 bits are used.
#define PLATFORM_64BITS 1
#elif defined(__arm__) || defined(_M_ARM)
#define PLATFORM_ARM 1
// dimhotepus: ARM detection.
#define PLATFORM_ARM_32 1
#elif defined(_M_X64) || defined(__x86_64__)
#define PLATFORM_INTEL
#define PLATFORM_X86 64

/**
 * @brief Defined when x86-64 CPU architecture used.
 */
#define PLATFORM_64BITS 1
#elif defined(_M_IX86) || defined(__i386__)
#define PLATFORM_INTEL
#define PLATFORM_X86 32
// dimhotepus: RISC-V detection (was #error).
#elif defined(__riscv)
#define PLATFORM_RISCV 1
#if defined(__riscv_xlen) && __riscv_xlen == 64
#define PLATFORM_RISCV_64 1
#define PLATFORM_64BITS 1
#else
#define PLATFORM_RISCV_32 1
#endif
#else
#error "Please define your processor architecture."
#endif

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

#if (defined(_M_IX86) || defined(_M_X64) || defined(__i386__) || \
     defined(__x86_64__)) &&                                     \
    !defined(_M_HYBRID_X86_ARM64) && !defined(_M_ARM64EC)
#define PLATFORM_SSE_INTRINSICS
#elif defined(_M_ARM) || defined(_M_ARM64) || defined(_M_HYBRID_X86_ARM64) || \
    defined(_M_ARM64EC) || defined(__arm__) || defined(__aarch64__)
#define PLATFORM_ARM_NEON_INTRINSICS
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

/**
 * @brief Makes a unsigned 4-byte "packed ID" int out of 4 characters.
 * @param d Byte.
 * @param c Byte.
 * @param b Byte.
 * @param a Byte.
 * @return Packed ID.
 */
constexpr inline unsigned MAKEUID(char d, char c, char b, char a) noexcept {
  // dimhotepus: Go through unsigned char so chars >= 0x80 don't sign-extend.
  return (static_cast<unsigned>(static_cast<unsigned char>(a)) << 24) |
         (static_cast<unsigned>(static_cast<unsigned char>(b)) << 16) |
         (static_cast<unsigned>(static_cast<unsigned char>(c)) << 8) |
         static_cast<unsigned>(static_cast<unsigned char>(d));
}

/**
 * @brief Makes a signed 4-byte "packed ID" int out of 4 characters.
 * @param d Byte.
 * @param c Byte.
 * @param b Byte.
 * @param a Byte.
 * @return Packed ID.
 */
constexpr inline int MAKEID(char d, char c, char b, char a) noexcept {
  // dimhotepus: Shifting into the sign bit of an int is UB before C++20, and a
  // negative char would sign-extend over the other bytes.
  return static_cast<int>(MAKEUID(d, c, b, a));
}

/**
 * @brief Compares a string with a 4-byte packed signed ID constant.
 * @param s String.
 * @param id Packed ID.
 * @return true if string is packed signed ID.
 */
inline bool STRING_MATCHES_ID(const char* s, int id) noexcept {
  // dimhotepus: Use assert here to not self-reference tier0.
  assert(strlen(s) >= sizeof(id));
  return memcmp(s, &id, sizeof(id)) == 0;
}

/**
 * @brief Compares a string with a 4-byte packed unsigned ID constant.
 * @param s String.
 * @param id Packed ID.
 * @return true if string is packed unsigned ID.
 */
inline bool STRING_MATCHES_ID(const char* s, unsigned id) noexcept {
  // dimhotepus: Use assert here to not self-reference tier0.
  assert(strlen(s) >= sizeof(id));
  return memcmp(s, &id, sizeof(id)) == 0;
}

/**
 * @brief Convert ID to string. Deprecated.
 * @tparam T
 * @param id Id.
 * @param p String.
 */
template <typename T>
[[deprecated("Unsafe buffer access.")]] void ID_TO_STRING(T id,
                                                          char* p) noexcept {
  p[3] = static_cast<char>((id >> 24) & 0xFF);
  p[2] = static_cast<char>((id >> 16) & 0xFF);
  p[1] = static_cast<char>((id >> 8) & 0xFF);
  p[0] = static_cast<char>((id >> 0) & 0xFF);
}

/**
 * @brief Set bits in bit vector.
 * @tparam T Vector type.
 * @tparam Y Bits type.
 * @param vector Vector.
 * @param bits Bits.
 * @return Bit vector with set bits.
 */
template <typename T, typename Y>
constexpr inline auto& SETBITS(T& vector, Y bits) noexcept {
  return vector |= bits;
}

/**
 * @brief Clear bits in vector.
 * @tparam T Vector type.
 * @tparam Y Bits type.
 * @param vector Vector.
 * @param bits Bits.
 * @return Bit vector with cleared bits.
 */
template <typename T, typename Y>
constexpr inline auto& CLEARBITS(T& vector, Y bits) noexcept {
  return vector &= ~bits;
}

/**
 * @brief Check bits set in vector.
 * @tparam T Vector type.
 * @tparam Y Bits type.
 * @param vector Vector.
 * @param bits Bits.
 * @return Bit mask with set bits.
 */
template <typename T, typename Y>
constexpr inline auto FBitSet(T vector, Y bits) noexcept {
  return vector & bits;
}

/**
 * @brief Check value is power of two.
 * @tparam T Value type.
 * @param value Value.
 * @return true if value is power of two.
 */
template <typename T, std::enable_if_t<
  (std::is_integral_v<std::remove_cv_t<T>> &&
   !std::is_same_v<std::remove_cv_t<T>, bool>) ||
  std::is_enum_v<std::remove_cv_t<T>>,
  int> = 0>
[[nodiscard]] constexpr inline bool IsPowerOfTwo(T value) noexcept {
  if constexpr (std::is_enum_v<std::remove_cv_t<T>>) {
    using U = std::underlying_type_t<std::remove_cv_t<T>>;
    const U n = static_cast<U>(value);
    return n > 0 && (n & (n - 1)) == 0;
  } else {
    return value > 0 && (value & (value - 1)) == 0;
  }
}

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

/**
 * @brief Type-safe copying for trivial types.  Note source and destination
 * sizes in T's should be >= size.
 * @tparam T Type to copy
 * @param src Source.
 * @param dest Destination.
 * @param size Size in T's to copy from source to destination.
 * @return void
 */
template <typename T>
std::enable_if_t<std::is_trivially_copyable_v<T>> BitwiseCopy(
    IN_READS_BYTES(sizeof(T) * size) const T* src,
    OUT_WRITES_ALL_BYTES(sizeof(T) * size) T* dest, size_t size) noexcept {
  static_assert(sizeof(*src) == sizeof(*dest));
  std::memcpy(dest, src, sizeof(T) * size);
}

/**
 * @brief Type-safe copying for arrays of trivial types.
 * @tparam T Type of array element to copy
 * @param src Source array.
 * @param dest Destination array.
 * @return void
 */
template <typename T, size_t size>
std::enable_if_t<std::is_trivially_copyable_v<T>> BitwiseCopy(
    IN_READS_BYTES(sizeof(T) * size) const T (&src)[size],
    OUT_WRITES_ALL_BYTES(sizeof(T) * size) T (&dest)[size]) noexcept {
  std::memcpy(dest, src, sizeof(T) * size);
}

/**
 * @brief std::copy_n.
 * @tparam InputIt Input iterator type.
 * @tparam Size Count type.
 * @tparam OutputIt Output iterator type.
 * @param first Input iterator.
 * @param count Size.
 * @param result Output iterator.
 * @return Output iterator after copying.
 */
template <class InputIt, class Size, class OutputIt>
constexpr OutputIt copy_n(InputIt first, Size count, OutputIt result) {
  if (count > 0) {
    *result = *first;
    ++result;
    for (Size i = 1; i != count; ++i, (void)++result) *result = *++first;
  }

  return result;
}

/**
 * @brief Type-safe copying for non-trivial types.  Note source and destination
 * sizes in T's should be >= size.
 * @tparam T Type to copy
 * @param src Source.
 * @param dest Destination.
 * @return void
 */
template <typename T>
std::enable_if_t<!std::is_trivially_copyable_v<T>> constexpr BitwiseCopy(
    const T* src, T* dest,
    std::size_t size = 1) noexcept(std::is_nothrow_copy_assignable_v<T>) {
  // dimhotepus: for T in namespace std, ADL would also find std::copy_n.
  ::copy_n(src, size, dest);
}

/**
 * @brief Type-safe memory set.
 * @tparam T Type.
 * @param src Source to clear.
 * @param byte Byte to fill src.
 * @return void.
 */
template <typename T>
std::enable_if_t<std::is_trivially_copyable_v<T> &&
                 std::is_trivially_constructible_v<T> && !std::is_pointer_v<T>>
BitwiseSet(T& src, unsigned char byte) noexcept {
  std::memset(&src, byte, sizeof(T));
}

/**
 * @brief Type-safe memory clear.
 * @tparam T Type.
 * @param src Source to clear.
 * @return void.
 */
template <typename T>
std::enable_if_t<std::is_trivially_copyable_v<T> &&
                 std::is_trivially_constructible_v<T> && !std::is_pointer_v<T>>
BitwiseClear(T& src) noexcept {
  BitwiseSet(src, 0);
}

/**
 * @brief Type-safe memory set for array.
 * @tparam T Type of array element.
 * @tparam size Array size.
 * @param src Source to set.
 * @param byte Byte to fill src.
 * @return void.
 */
template <typename T, size_t size>
std::enable_if_t<std::is_trivially_copyable_v<T> &&
                 std::is_trivially_constructible_v<T>>
BitwiseSet(OUT_WRITES_ALL_BYTES(sizeof(src)) T (&src)[size],
           unsigned char byte) noexcept {
  std::memset(src, byte, sizeof(src));
}

/**
 * @brief Type-safe memory clear for array.
 * @tparam T Type of array element.
 * @tparam size Array size.
 * @param src Source to clear.
 * @return void.
 */
template <typename T, size_t size>
std::enable_if_t<std::is_trivially_copyable_v<T> &&
                 std::is_trivially_constructible_v<T>>
BitwiseClear(OUT_WRITES_ALL_BYTES(sizeof(src)) T (&src)[size]) noexcept {
  BitwiseSet(src, 0);
}

/**
 * @brief Type-safe memory clear.  Note src size should be >= size.
 * @tparam T Type.
 * @param src Source.
 * @param size Source size to clear.
 * @return void.
 */
template <typename T>
std::enable_if_t<std::is_trivially_copyable_v<T> &&
                 std::is_trivially_constructible_v<T>>
BitwiseClear(OUT_WRITES_ALL_BYTES(size) T* src, size_t size) noexcept {
  assert(sizeof(*src) >= size);
  std::memset(src, 0, size);
}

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
#define SE_GCC_BEGIN_WARNING_OVERRIDE_SCOPE() \
  _Pragma("GCC diagnostic push") _Pragma(     \
      "GCC diagnostic ignored "               \
      "\"-Wpragmas\"")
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

// dimhotepus: Turn Valve defines back on only at the end of the header.  It
// used to happen right after the standard includes, so with STEAM +
// ENFORCE_WCHAR (see wchartypes.h) every "char" below - MAKEUID, MAKEID,
// STRING_MATCHES_ID, ID_TO_STRING, RtlpNumberOf, BitwiseSet - was rewritten to
// DontUseChar_SeeWchartypes_h and failed to compile.
#include "valve_on.h"

#endif  // !SE_PUBLIC_TIER0_COMMONMACROS_H_