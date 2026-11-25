// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef USB_AUDIO360_UAC_SETUP_POLICY_H_
#define USB_AUDIO360_UAC_SETUP_POLICY_H_

#include <stdint.h>

namespace uac {

enum InactiveAction {
  kBeginClockSetup,
  kActivateStreamingInterface
};

enum ActiveAction {
  kProgramEndpointRate,
  kVerifyStreamingInterface
};

// UAC1 endpoint controls belong to the active streaming alternate setting.
// UAC2 clock controls, by contrast, are configured before that setting is
// selected.
inline InactiveAction ActionAfterInactive(unsigned audio_class_version) {
  return audio_class_version == 2 ? kBeginClockSetup
                                  : kActivateStreamingInterface;
}

inline ActiveAction ActionAfterActive(unsigned audio_class_version,
                                      bool endpoint_rate_control,
                                      bool fixed_48000,
                                      bool rate_programmed) {
  return audio_class_version == 1 && endpoint_rate_control &&
                 !fixed_48000 && !rate_programmed
             ? kProgramEndpointRate
             : kVerifyStreamingInterface;
}

inline bool AllowRateBeforeInterfaceFallback(unsigned audio_class_version,
                                             bool fixed_48000,
                                             bool already_attempted) {
  return audio_class_version == 1 && !fixed_48000 && !already_attempted;
}

inline bool ShouldPreProgramCaptureRate(unsigned audio_class_version,
                                        bool endpoint_rate_control,
                                        bool fixed_48000) {
  return audio_class_version == 1 && endpoint_rate_control && !fixed_48000;
}

// Windows hidusb requests descriptor_length + 64 bytes when <= 256 so inline
// headset control MCUs see the exact same GET_DESCRIPTOR(Report) ask.
inline unsigned short HidReportRequestLength(unsigned short report_len) {
  if (report_len == 0u) return 0u;
  if (report_len + 64u <= 256u) return (unsigned short)(report_len + 64u);
  if (report_len <= 256u) return report_len;
  return 256u;
}

inline bool ShouldWriteInitialFeatureVolume(bool have_min,
                                            uint16_t raw_min,
                                            uint16_t raw_max,
                                            bool have_cur,
                                            uint16_t raw_cur,
                                            uint16_t target_cur) {
  if (have_min && raw_min == raw_max) return false;
  if (have_cur && raw_cur == target_cur) return false;
  return true;
}

}  // namespace uac

#endif  // USB_AUDIO360_UAC_SETUP_POLICY_H_
