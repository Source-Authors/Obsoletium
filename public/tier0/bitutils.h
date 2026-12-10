// Copyright Valve Corporation, All rights reserved.
//
// Packed 4-character IDs (MAKEID / MAKEUID / STRING_MATCHES_ID) and bit vector
// helpers (SETBITS / CLEARBITS / FBitSet / IsPowerOfTwo).
//
// dimhotepus: Split out of platform.h / basetypes.h / commonmacros.h,
// which still include this header for compatibility.

#ifndef SE_PUBLIC_TIER0_BITUTILS_H_
#define SE_PUBLIC_TIER0_BITUTILS_H_

#include <cassert>      // assert
#include <cstring>      // strlen, memcmp
#include <type_traits>  // std::enable_if_t, std::is_*_v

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
  // dimhotepus: Detect behavior change. IsPowerOfTwo(0) was true, become false.
  assert(value != T{});

  if constexpr (std::is_enum_v<std::remove_cv_t<T>>) {
    using U = std::underlying_type_t<std::remove_cv_t<T>>;
    const U n = static_cast<U>(value);
    return n > 0 && (n & (n - 1)) == 0;
  } else {
    return value > 0 && (value & (value - 1)) == 0;
  }
}

#endif  // !SE_PUBLIC_TIER0_BITUTILS_H_
