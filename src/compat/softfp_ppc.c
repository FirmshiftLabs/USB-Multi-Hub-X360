// SPDX-License-Identifier: GPL-3.0-or-later
// Pure integer IEEE-754 binary32 soft-float runtime overrides for OpenXeChain.
// OpenXeChain's libclang_rt.builtins-powerpc.a was built with hard-float ABI
// (spilling/reading f1-f2 via stfs/lfs), which crashes or corrupts state in
// kernel/DPC contexts and mismatches -msoft-float GPR calls (r3, r4 -> r3).
// Every routine below operates strictly in GPRs with zero FP instructions.

#include <stdint.h>

#ifdef HUB_HOST_BUILD
#define SF_FN(name) hub_sf_##name
#else
#define SF_FN(name) __##name
#endif

static inline uint32_t sf_clz32(uint32_t x) {
  if (x == 0) return 32u;
#if defined(__GNUC__) || defined(__clang__)
  return (uint32_t)__builtin_clz(x);
#else
  uint32_t n = 0;
  if ((x & 0xFFFF0000u) == 0) { n += 16u; x <<= 16; }
  if ((x & 0xFF000000u) == 0) { n += 8u; x <<= 8; }
  if ((x & 0xF0000000u) == 0) { n += 4u; x <<= 4; }
  if ((x & 0xC0000000u) == 0) { n += 2u; x <<= 2; }
  if ((x & 0x80000000u) == 0) { n += 1u; }
  return n;
#endif
}

static uint32_t sf_round_pack(uint32_t sign, int32_t exp, uint32_t sig29) {
  // sig29 keeps 1 implicit bit at bit 29 (so normal range is [2^29, 2^30) when aligned,
  // or bit 30 when normalized to bit 30 with sticky bit in bit 0).
  // Here sig29 has implicit bit at bit 29, 6 guard/round/sticky bits in [5:0].
  if (sig29 == 0) return sign;

  // Normalize sig29 so implicit leading 1 is at bit 29.
  uint32_t lz = sf_clz32(sig29);
  int32_t shift = (int32_t)lz - 2;  // bit 29 has clz == 2
  if (shift > 0) {
    sig29 <<= shift;
    exp -= shift;
  } else if (shift < 0) {
    uint32_t rshift = (uint32_t)(-shift);
    uint32_t sticky = (sig29 & ((1u << rshift) - 1u)) != 0 ? 1u : 0u;
    sig29 = (sig29 >> rshift) | sticky;
    exp += (int32_t)rshift;
  }

  if (exp >= 255) return sign | 0x7F800000u;
  if (exp <= 0) {
    // Subnormal or underflow to zero
    int32_t d = 1 - exp;
    if (d >= 31) return sign;
    uint32_t sticky = (sig29 & ((1u << d) - 1u)) != 0 ? 1u : 0u;
    sig29 = (sig29 >> (uint32_t)d) | sticky;
    exp = 0;
  }

  // Round to nearest, ties to even: drop low 6 bits (round bit = bit 5, sticky = [4:0])
  uint32_t round_bits = sig29 & 0x3Fu;
  uint32_t frac = (sig29 >> 6) & 0x007FFFFFu;
  uint32_t raw_mant = sig29 >> 6;
  if (round_bits > 0x20u || (round_bits == 0x20u && (raw_mant & 1u))) {
    ++raw_mant;
    if (raw_mant == (1u << 24)) {
      raw_mant >>= 1;
      ++exp;
      if (exp >= 255) return sign | 0x7F800000u;
    } else if (exp == 0 && raw_mant == (1u << 23)) {
      exp = 1;
    }
    frac = raw_mant & 0x007FFFFFu;
  }
  if (exp == 0 && frac == 0) return sign;
  return sign | ((uint32_t)exp << 23) | frac;
}

static int sf_is_nan(uint32_t x) {
  return (x & 0x7FFFFFFFu) > 0x7F800000u;
}

static uint32_t sf_unpack_sig(uint32_t x, int32_t* out_exp) {
  int32_t exp = (int32_t)((x >> 23) & 0xFFu);
  uint32_t mant = x & 0x007FFFFFu;
  if (exp == 0) {
    if (mant == 0) {
      *out_exp = 0;
      return 0;
    }
    uint32_t lz = sf_clz32(mant) - 8u;
    *out_exp = 1 - (int32_t)lz;
    return (mant << (lz + 6u));
  }
  *out_exp = exp;
  return (0x00800000u | mant) << 6;
}

uint32_t SF_FN(addsf3)(uint32_t a, uint32_t b) {
  uint32_t abs_a = a & 0x7FFFFFFFu;
  uint32_t abs_b = b & 0x7FFFFFFFu;
  uint32_t sign_a = a & 0x80000000u;
  uint32_t sign_b = b & 0x80000000u;

  if (sf_is_nan(a) || sf_is_nan(b)) return 0x7FC00000u;
  if (abs_a == 0x7F800000u) {
    if (abs_b == 0x7F800000u && sign_a != sign_b) return 0x7FC00000u;
    return a;
  }
  if (abs_b == 0x7F800000u) return b;
  if (abs_a == 0 && abs_b == 0) return sign_a & sign_b;
  if (abs_a == 0) return b;
  if (abs_b == 0) return a;

  if (abs_a < abs_b) {
    uint32_t t = a; a = b; b = t;
    t = sign_a; sign_a = sign_b; sign_b = t;
  }

  int32_t exp_a, exp_b;
  uint32_t sig_a = sf_unpack_sig(a, &exp_a);
  uint32_t sig_b = sf_unpack_sig(b, &exp_b);
  int32_t ediff = exp_a - exp_b;
  if (ediff >= 31) return a;
  if (ediff > 0) {
    uint32_t sticky = (sig_b & ((1u << (uint32_t)ediff) - 1u)) != 0 ? 1u : 0u;
    sig_b = (sig_b >> (uint32_t)ediff) | sticky;
  }

  if (sign_a == sign_b) {
    return sf_round_pack(sign_a, exp_a, sig_a + sig_b);
  }
  if (sig_a == sig_b) return 0u;  // exact cancellation -> +0.0f
  return sf_round_pack(sign_a, exp_a, sig_a - sig_b);
}

uint32_t SF_FN(subsf3)(uint32_t a, uint32_t b) {
  return SF_FN(addsf3)(a, b ^ 0x80000000u);
}

uint32_t SF_FN(mulsf3)(uint32_t a, uint32_t b) {
  uint32_t sign = (a ^ b) & 0x80000000u;
  uint32_t abs_a = a & 0x7FFFFFFFu;
  uint32_t abs_b = b & 0x7FFFFFFFu;

  if (sf_is_nan(a) || sf_is_nan(b)) return 0x7FC00000u;
  if (abs_a == 0x7F800000u || abs_b == 0x7F800000u) {
    if (abs_a == 0 || abs_b == 0) return 0x7FC00000u;
    return sign | 0x7F800000u;
  }
  if (abs_a == 0 || abs_b == 0) return sign;

  int32_t exp_a, exp_b;
  uint32_t sig_a = sf_unpack_sig(a, &exp_a) >> 6;  // 24 bits: [23] = 1
  uint32_t sig_b = sf_unpack_sig(b, &exp_b) >> 6;
  int32_t exp = exp_a + exp_b - 127;

  // Normalize subnormals up to bit 23 before 24x24 multiply
  uint32_t lza = sf_clz32(sig_a) - 8u;
  if (lza > 0) { sig_a <<= lza; exp -= (int32_t)lza; }
  uint32_t lzb = sf_clz32(sig_b) - 8u;
  if (lzb > 0) { sig_b <<= lzb; exp -= (int32_t)lzb; }

  uint64_t prod = (uint64_t)sig_a * (uint64_t)sig_b;  // bit 46 or 47
  // Shift down to bit 29 with sticky bit
  uint32_t shift = (prod & (1ULL << 47)) ? 18u : 17u;
  if (prod & (1ULL << 47)) ++exp;
  uint32_t sticky = (prod & ((1ULL << shift) - 1ULL)) != 0 ? 1u : 0u;
  uint32_t sig29 = (uint32_t)(prod >> shift) | sticky;
  return sf_round_pack(sign, exp, sig29);
}

uint32_t SF_FN(divsf3)(uint32_t a, uint32_t b) {
  uint32_t sign = (a ^ b) & 0x80000000u;
  uint32_t abs_a = a & 0x7FFFFFFFu;
  uint32_t abs_b = b & 0x7FFFFFFFu;

  if (sf_is_nan(a) || sf_is_nan(b)) return 0x7FC00000u;
  if (abs_a == 0x7F800000u && abs_b == 0x7F800000u) return 0x7FC00000u;
  if (abs_a == 0x7F800000u) return sign | 0x7F800000u;
  if (abs_b == 0x7F800000u) return sign;
  if (abs_b == 0) return abs_a == 0 ? 0x7FC00000u : (sign | 0x7F800000u);
  if (abs_a == 0) return sign;

  int32_t exp_a, exp_b;
  uint32_t sig_a = sf_unpack_sig(a, &exp_a) >> 6;
  uint32_t sig_b = sf_unpack_sig(b, &exp_b) >> 6;
  int32_t exp = exp_a - exp_b + 127;

  uint32_t lza = sf_clz32(sig_a) - 8u;
  if (lza > 0) { sig_a <<= lza; exp -= (int32_t)lza; }
  uint32_t lzb = sf_clz32(sig_b) - 8u;
  if (lzb > 0) { sig_b <<= lzb; exp += (int32_t)lzb; }

  if (sig_a < sig_b) {
    sig_a <<= 1;
    --exp;
  }

  // Binary long division yielding 30 quotient bits + sticky remainder (no __udivdi3).
  uint32_t rem = sig_a;
  uint32_t q = 0;
  for (int i = 29; i >= 0; --i) {
    if (rem >= sig_b) {
      rem -= sig_b;
      q |= (1u << (uint32_t)i);
    }
    rem <<= 1;
  }
  if (rem != 0) q |= 1u;
  return sf_round_pack(sign, exp, q);
}

int32_t SF_FN(fixsfsi)(uint32_t a) {
  uint32_t sign = a & 0x80000000u;
  int32_t exp = (int32_t)((a >> 23) & 0xFFu) - 127;
  uint32_t sig = 0x00800000u | (a & 0x007FFFFFu);
  if (exp < 0) return 0;
  if (exp >= 31) return sign ? (int32_t)0x80000000u : 0x7FFFFFFF;
  uint32_t mag = (exp >= 23) ? (sig << (uint32_t)(exp - 23))
                             : (sig >> (uint32_t)(23 - exp));
  return sign ? -(int32_t)mag : (int32_t)mag;
}

uint32_t SF_FN(fixunssfsi)(uint32_t a) {
  if (a & 0x80000000u) return 0;
  int32_t exp = (int32_t)((a >> 23) & 0xFFu) - 127;
  if (exp < 0) return 0;
  if (exp >= 32) return 0xFFFFFFFFu;
  uint32_t sig = 0x00800000u | (a & 0x007FFFFFu);
  return (exp >= 23) ? (sig << (uint32_t)(exp - 23))
                     : (sig >> (uint32_t)(23 - exp));
}

uint32_t SF_FN(floatunsisf)(uint32_t u) {
  if (u == 0) return 0u;
  uint32_t lz = sf_clz32(u);
  int32_t exp = 127 + (31 - (int32_t)lz);
  // Align leading 1 to bit 29 of sig29
  uint32_t sig29;
  if (lz >= 2u) {
    sig29 = u << (lz - 2u);
  } else {
    uint32_t r = 2u - lz;
    uint32_t sticky = (u & ((1u << r) - 1u)) != 0 ? 1u : 0u;
    sig29 = (u >> r) | sticky;
  }
  return sf_round_pack(0u, exp, sig29);
}

uint32_t SF_FN(floatsisf)(int32_t v) {
  if (v == 0) return 0u;
  uint32_t sign = (v < 0) ? 0x80000000u : 0u;
  uint32_t u = (v < 0) ? (0u - (uint32_t)v) : (uint32_t)v;
  return sign | SF_FN(floatunsisf)(u);
}

uint32_t SF_FN(negsf2)(uint32_t a) { return a ^ 0x80000000u; }

int32_t SF_FN(unordsf2)(uint32_t a, uint32_t b) {
  return sf_is_nan(a) || sf_is_nan(b);
}

static int32_t sf_cmp(uint32_t a, uint32_t b, int32_t unord_ret) {
  if (sf_is_nan(a) || sf_is_nan(b)) return unord_ret;
  uint32_t abs_a = a & 0x7FFFFFFFu;
  uint32_t abs_b = b & 0x7FFFFFFFu;
  if (abs_a == 0 && abs_b == 0) return 0;
  int32_t sa = (a & 0x80000000u) ? -(int32_t)abs_a : (int32_t)abs_a;
  int32_t sb = (b & 0x80000000u) ? -(int32_t)abs_b : (int32_t)abs_b;
  if (sa < sb) return -1;
  if (sa > sb) return 1;
  return 0;
}

int32_t SF_FN(lesf2)(uint32_t a, uint32_t b) { return sf_cmp(a, b, 1); }
int32_t SF_FN(gesf2)(uint32_t a, uint32_t b) { return sf_cmp(a, b, -1); }
int32_t SF_FN(eqsf2)(uint32_t a, uint32_t b) { return sf_cmp(a, b, 1); }
int32_t SF_FN(nesf2)(uint32_t a, uint32_t b) { return sf_cmp(a, b, 1); }
int32_t SF_FN(ltsf2)(uint32_t a, uint32_t b) { return sf_cmp(a, b, 1); }
int32_t SF_FN(gtsf2)(uint32_t a, uint32_t b) { return sf_cmp(a, b, -1); }
