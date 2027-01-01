// SPDX-License-Identifier: MIT
#pragma once

// Which of 64 bytes are the ones that the CSV machine looks for, as bit masks. SSE2 is part of x86-64 and NEON of
// AArch64, so neither needs a check of the processor.

#include <bit>
#include <cstdint>
#if defined(__SSE2__) || defined(_M_X64)
#include <emmintrin.h>
#elif defined(__ARM_NEON)
#include <arm_neon.h>
#endif

namespace quixote::detail::csv {

inline constexpr uint64_t kBlock = 64;

// 64 bytes, compared with one byte at a time. Bit i of a mask is byte i.
class Block {
 public:
#if defined(__SSE2__) || defined(_M_X64)
  explicit Block(const char* data) {
    for (int i = 0; i < 4; ++i) v_[i] = _mm_loadu_si128(reinterpret_cast<const __m128i*>(data + 16 * i));
  }
  uint64_t Equal(char c) const {
    const __m128i want = _mm_set1_epi8(c);
    uint64_t mask = 0;
    for (int i = 0; i < 4; ++i)
      mask |= uint64_t(static_cast<uint32_t>(_mm_movemask_epi8(_mm_cmpeq_epi8(v_[i], want)))) << (16 * i);
    return mask;
  }

 private:
  __m128i v_[4];
#elif defined(__ARM_NEON)
  explicit Block(const char* data) : v_(vld1q_u8_x4(reinterpret_cast<const uint8_t*>(data))) {}
  uint64_t Equal(char c) const {
    // Each byte keeps the bit of its place in a group of eight; adding neighbors three times packs them.
    static constexpr uint8_t kBits[16] = {1, 2, 4, 8, 16, 32, 64, 128, 1, 2, 4, 8, 16, 32, 64, 128};
    const uint8x16_t want = vdupq_n_u8(static_cast<uint8_t>(c)), bits = vld1q_u8(kBits);
    const auto lane = [&](int i) { return vandq_u8(vceqq_u8(v_.val[i], want), bits); };
    const uint8x16_t low = vpaddq_u8(lane(0), lane(1)), high = vpaddq_u8(lane(2), lane(3));
    const uint8x16_t all = vpaddq_u8(low, high);
    return vgetq_lane_u64(vreinterpretq_u64_u8(vpaddq_u8(all, all)), 0);
  }

 private:
  uint8x16x4_t v_;
#else
  explicit Block(const char* data) : data_(data) {}
  uint64_t Equal(char c) const {
    uint64_t mask = 0;
    for (uint64_t i = 0; i < kBlock; ++i) mask |= uint64_t(data_[i] == c) << i;
    return mask;
  }

 private:
  const char* data_;
#endif
};

// The bits below bit `n`, for n < 64.
constexpr uint64_t BitsBelow(int n) { return (uint64_t{1} << n) - 1; }

}  // namespace quixote::detail::csv
