// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef USB_AUDIO360_BOOT_RECOVERY_POLICY_H_
#define USB_AUDIO360_BOOT_RECOVERY_POLICY_H_

namespace usb_boot {

// Decides whether an OHCI root-hub port captured in the boot unrecognized
// port table should be reset after UsbdSecPatch has been applied.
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
  if ((saved_unrec_mask & bit) == 0u) return false;
  if (has_if_desc && (if_class == 0x08u || if_class == 0x09u)) return false;
  if (has_active_playback) {
    // Audio slot is already owned (e.g. HyperX DAC). Only reset an
    // unauthenticated 3rd-party XInput controller port (FF/5D with no
    // claimed Wgc driver) so the gamepad works without disturbing the DAC.
    return !primary_if_claimed && has_if_desc &&
           if_class == 0xFFu && if_subclass == 0x5Du;
  }
  if (has_if_desc && if_class == 0xFFu && if_subclass == 0x5Du &&
      primary_if_claimed) {
    return false;
  }
  return true;
}

}  // namespace usb_boot

#endif  // USB_AUDIO360_BOOT_RECOVERY_POLICY_H_
