// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef USB_AUDIO360_BOOT_RECOVERY_POLICY_H_
#define USB_AUDIO360_BOOT_RECOVERY_POLICY_H_

namespace usb_boot {

// Decides whether an OHCI root-hub port captured in the boot unrecognized
// port table (or exposing an unclaimed 3rd-party XInput FF/5D interface) should
// be reset after UsbdSecPatch has been applied.
inline bool ShouldResetBootPort(unsigned saved_unrec_mask,
                                unsigned reset_done_mask,
                                unsigned port,
                                bool has_active_playback,
                                bool primary_if_claimed,
                                bool has_if_desc,
                                unsigned char if_class,
                                unsigned char if_subclass) {
  if (port >= 8u) return false;
  const unsigned bit = 1u << port;
  if ((reset_done_mask & bit) != 0u) return false;
  if (has_if_desc && (if_class == 0x08u || if_class == 0x09u)) return false;
  const bool is_unclaimed_xinput = !primary_if_claimed && has_if_desc &&
                                   if_class == 0xFFu && if_subclass == 0x5Du;
  if ((saved_unrec_mask & bit) == 0u && !is_unclaimed_xinput) return false;
  if (has_active_playback) {
    // Audio slot is already owned (e.g. HyperX DAC). Only reset an
    // unauthenticated 3rd-party XInput controller port (FF/5D with no
    // claimed Wgc driver) so the gamepad works without disturbing the DAC.
    return is_unclaimed_xinput;
  }
  if (has_if_desc && if_class == 0xFFu && if_subclass == 0x5Du &&
      primary_if_claimed) {
    return false;
  }
  return true;
}

// Decides whether an OHCI root port hosting a downstream USB Hub (class 0x09,
// e.g. a controller charging dock) should be reset at boot recovery without
// disturbing mass-storage drives or an already-claimed USB Audio DAC on that hub.
inline bool ShouldResetBootHubPort(unsigned reset_done_mask,
                                   unsigned root_port,
                                   bool has_active_playback,
                                   bool hub_has_unsafe_child,
                                   bool hub_has_active_audio,
                                   bool hub_has_unclaimed_xinput,
                                   bool hub_has_unrec_audio_candidate) {
  if (root_port >= 8u) return false;
  if ((reset_done_mask & (1u << root_port)) != 0u) return false;
  if (hub_has_unsafe_child) return false;
  if (has_active_playback) {
    return !hub_has_active_audio && hub_has_unclaimed_xinput;
  }
  return hub_has_unclaimed_xinput || hub_has_unrec_audio_candidate;
}

}  // namespace usb_boot

#endif  // USB_AUDIO360_BOOT_RECOVERY_POLICY_H_
