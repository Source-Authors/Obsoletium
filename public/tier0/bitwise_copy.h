// Copyright Valve Corporation, All rights reserved.
//
// Type-safe memcpy / memset wrappers (BitwiseCopy / BitwiseSet / BitwiseClear).
//
// dimhotepus: Split out of platform.h / basetypes.h / commonmacros.h,
// which still include this header for compatibility.

#ifndef SE_PUBLIC_TIER0_BITWISE_COPY_H_
#define SE_PUBLIC_TIER0_BITWISE_COPY_H_

#include <cassert>      // assert
#include <cstddef>      // std::size_t
#include <cstring>      // memcpy, memset
#include <type_traits>  // std::is_trivially_*_v
#include "annotations.h"  // IN_READS_BYTES, OUT_WRITES_ALL_BYTES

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
 * @brief Type-safe memory clear.  Note src size in bytes should be >= size.
 * @tparam T Type.
 * @param src Source.
 * @param size Size in bytes (not in T's) to clear.
 * @return void.
 */
template <typename T>
std::enable_if_t<std::is_trivially_copyable_v<T> &&
                 std::is_trivially_constructible_v<T>>
BitwiseClear(OUT_WRITES_ALL_BYTES(size) T* src, size_t size) noexcept {
  // dimhotepus: Was sizeof(*src) >= size: fired for every buffer larger than one
  // T (BITMAPINFO with its palette).  The real buffer size is not known here.
  assert(src);
  std::memset(src, 0, size);
}

#endif  // !SE_PUBLIC_TIER0_BITWISE_COPY_H_
