// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef USB_AUDIO360_MIC_PCM_H
#define USB_AUDIO360_MIC_PCM_H

#include <stddef.h>

namespace usb_mic {

// Stateful 48 kHz -> 16 kHz decimator. A three-sample box filter prevents the
// worst aliasing of a sample-dropper while keeping the capture path bounded.
class Decimator48To16 {
 public:
  Decimator48To16() : count_(0), sum_(0) {}

  void Reset() { count_ = 0; sum_ = 0; }

  size_t Convert(const short* input, size_t count, short* output,
                 size_t capacity) {
    if ((!input && count) || (!output && capacity)) return 0;
    size_t written = 0;
    for (size_t i = 0; i < count; ++i) {
      sum_ += input[i];
      if (++count_ != 3) continue;
      if (written == capacity) {
        // Drop a complete output sample, never retain an unbounded backlog.
        count_ = 0; sum_ = 0;
        continue;
      }
      output[written++] = static_cast<short>(sum_ / 3);
      count_ = 0; sum_ = 0;
    }
    return written;
  }

 private:
  unsigned count_;
  long sum_;
};

// Stateful stereo -> mono downmixer for 16-bit LE stereo USB microphones.
// Handles duplicated L==R, single-sided (L only / R only), and differential
// anti-phase (L=+mic, R=-mic) ADCs without losing 6 dB or cancelling speech.
class StereoToMonoDownmixer {
 public:
  StereoToMonoDownmixer() : mode_(0) {}

  void Reset() { mode_ = 0; }
  unsigned mode() const { return mode_; }

  void Downmix(const unsigned char* interleaved_le16, unsigned frames,
               short* mono_out) {
    if ((!interleaved_le16 && frames) || (!mono_out && frames) || !frames) return;
    long l_peak = 0;
    long r_peak = 0;
    unsigned long sum_abs = 0;
    unsigned long diff_abs = 0;
    for (unsigned i = 0; i < frames; ++i) {
      const unsigned char* p = interleaved_le16 + i * 4u;
      short l = (short)((unsigned short)p[0] | ((unsigned short)p[1] << 8));
      short r = (short)((unsigned short)p[2] | ((unsigned short)p[3] << 8));
      long lv = l;
      long rv = r;
      long al = lv < 0 ? -lv : lv;
      long ar = rv < 0 ? -rv : rv;
      if (al > l_peak) l_peak = al;
      if (ar > r_peak) r_peak = ar;
      long s = lv + rv;
      long d = lv - rv;
      sum_abs += (unsigned long)(s < 0 ? -s : s);
      diff_abs += (unsigned long)(d < 0 ? -d : d);
    }

    if (l_peak >= 96 || r_peak >= 96) {
      if (r_peak <= 8 && l_peak >= 96) {
        mode_ = 2;
      } else if (l_peak <= 8 && r_peak >= 96) {
        mode_ = 3;
      } else if (diff_abs > sum_abs * 2UL &&
                 diff_abs > (unsigned long)frames * 128UL) {
        mode_ = 1;
      } else if (sum_abs >= diff_abs &&
                 sum_abs > (unsigned long)frames * 128UL) {
        mode_ = 0;
      }
    }

    for (unsigned i = 0; i < frames; ++i) {
      const unsigned char* p = interleaved_le16 + i * 4u;
      short l = (short)((unsigned short)p[0] | ((unsigned short)p[1] << 8));
      short r = (short)((unsigned short)p[2] | ((unsigned short)p[3] << 8));
      long v = 0;
      if (mode_ == 1) {
        v = ((long)l - (long)r) / 2;
      } else if (mode_ == 2) {
        v = l;
      } else if (mode_ == 3) {
        v = r;
      } else {
        v = ((long)l + (long)r) / 2;
      }
      if (v > 32767) v = 32767;
      if (v < -32768) v = -32768;
      mono_out[i] = (short)v;
    }
  }

 private:
  unsigned mode_;
};

}  // namespace usb_mic
#endif
