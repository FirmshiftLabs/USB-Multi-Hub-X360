// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef USB_AUDIO360_DOWNMIX_51_H
#define USB_AUDIO360_DOWNMIX_51_H

#include <stdint.h>
#include <string.h>

namespace uac {

// XAudioRenderCapture outputs six planar 256-sample channel blocks:
// [0..255]=L, [256..511]=R, [512..767]=C, [768..1023]=LFE,
// [1024..1279]=LS, [1280..1535]=RS.
// Use IEEE-754 integer bit checks so silent or uninitialized channels avoid
// soft-float calls and NaN/Inf values never poison stereo output.
inline bool FiniteBoundedAudioSample(float value, float* sanitized) {
  uint32_t bits = 0;
  memcpy(&bits, &value, sizeof(bits));
  uint32_t mag = bits & 0x7FFFFFFFu;
  if (mag < 0x33800000u || mag > 0x40800000u) {
    *sanitized = 0.0f;
    return false;
  }
  *sanitized = value;
  return true;
}

inline void Downmix51SampleToStereo(const float* samples_6x256, int sample,
                                    bool enable_downmix, float* out_l,
                                    float* out_r) {
  if (!samples_6x256 || sample < 0 || sample >= 256 || !out_l || !out_r)
    return;

  float left = 0.0f;
  float right = 0.0f;
  FiniteBoundedAudioSample(samples_6x256[sample], &left);
  FiniteBoundedAudioSample(samples_6x256[256 + sample], &right);

  if (enable_downmix) {
    const float kInvSqrt2 = 0.70710678f;  // -3.01 dB ITU-R BS.775-1
    float center = 0.0f;
    if (FiniteBoundedAudioSample(samples_6x256[512 + sample], &center)) {
      float mixed = center * kInvSqrt2;
      left += mixed;
      right += mixed;
    }
    float ls = 0.0f;
    if (FiniteBoundedAudioSample(samples_6x256[1024 + sample], &ls)) {
      left += ls * kInvSqrt2;
    }
    float rs = 0.0f;
    if (FiniteBoundedAudioSample(samples_6x256[1280 + sample], &rs)) {
      right += rs * kInvSqrt2;
    }
  }

  *out_l = left;
  *out_r = right;
}

// Collapse the post-downmix stereo pair into a single channel so mono
// single-ear listening never peaks above the stereo signal it came from.
static inline float FoldStereoToMono(float left, float right) {
  return 0.5f * (left + right);
}

}  // namespace uac

#endif  // USB_AUDIO360_DOWNMIX_51_H
