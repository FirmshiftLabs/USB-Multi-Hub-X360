// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef USB_AUDIO360_MIC_PACKET_POLICY_H_
#define USB_AUDIO360_MIC_PACKET_POLICY_H_

namespace usb_audio360 {

// XHV2 may retry a capture request immediately. Completing an undersized
// request with padded silence therefore creates an unbounded polling loop.
// Only complete when one whole requested PCM frame is available; USB capture
// then provides the natural real-time pacing.
inline bool MicrophoneFrameReady(long read, long write,
                                 unsigned long requested_samples) {
  return requested_samples != 0 &&
      static_cast<unsigned long>(write - read) >= requested_samples;
}

// A USB input runs continuously even when no title is requesting voice data.
// Treat the next request after an idle interval as a new capture session so
// the caller can discard audio accumulated while no consumer was listening.
// Unsigned subtraction deliberately remains correct across tick wraparound.
inline bool MicrophoneSessionRestarted(unsigned int previous_tick,
                                       unsigned int current_tick,
                                       unsigned int idle_threshold_ms) {
  return previous_tick == 0 ||
      current_tick - previous_tick >= idle_threshold_ms;
}

// Re-latches the isochronous capture interface if the device delivers sustained
// zero-length packets with zero valid frames across the check window.
inline bool ShouldRelatchZeroPacketStall(unsigned int zero_pkts_since_check,
                                         unsigned int ok_pkts_since_check,
                                         unsigned int elapsed_since_relatch_ms,
                                         unsigned char relatch_count) {
  return relatch_count < 10 &&
      ok_pkts_since_check == 0 &&
      zero_pkts_since_check >= 350 &&
      elapsed_since_relatch_ms >= 1500;
}

}  // namespace usb_audio360

#endif  // USB_AUDIO360_MIC_PACKET_POLICY_H_
