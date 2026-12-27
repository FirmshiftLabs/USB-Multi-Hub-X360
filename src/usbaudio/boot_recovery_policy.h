// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef USB_AUDIO360_BOOT_RECOVERY_POLICY_H_
#define USB_AUDIO360_BOOT_RECOVERY_POLICY_H_

namespace usb_boot {

inline bool IsNodeClaimedByAnyDriver(bool kernel_has_driver,
                                     bool xboxinput_owns,
                                     bool xadapter_owns) {
  return kernel_has_driver || xboxinput_owns || xadapter_owns;
}

inline bool IsUnclaimedControllerInterface(bool has_if_desc,
                                           unsigned char if_class,
                                           unsigned char if_subclass) {
  return has_if_desc && if_class == 0xFFu && if_subclass == 0x5Du;
}

inline bool HasOtherUnrecognizedHubOrPort(
    unsigned long long selected_root_addr,
    unsigned selected_port,
    const unsigned long long* table_hubs,
    const unsigned* table_bits,
    unsigned count) {
  if (!table_hubs || !table_bits) return false;
  const unsigned self_mask =
      (selected_port < 32u) ? (1u << selected_port) : 0u;
  for (unsigned i = 0u; i < count; ++i) {
    const unsigned long long hub = table_hubs[i];
    const unsigned bits = table_bits[i];
    if (hub == 0ull || bits == 0u) continue;
    if (hub != selected_root_addr) return true;
    if ((bits & ~self_mask) != 0u) return true;
  }
  return false;
}

// Decides whether an OHCI root-hub port captured in the boot unrecognized
// port table (or exposing an unclaimed 3rd-party XInput FF/5D interface)
// should be reset after UsbdSecPatch has been applied.
inline bool ShouldResetBootPort(unsigned saved_unrec_mask,
                                unsigned reset_done_mask,
                                unsigned port,
                                bool has_active_playback,
                                bool same_as_active_audio,
                                bool primary_if_claimed,
                                unsigned char dev_class,
                                bool has_if_desc,
                                unsigned char if_class,
                                unsigned char if_subclass) {
  if (port >= 8u) return false;
  const unsigned bit = 1u << port;
  if ((reset_done_mask & bit) != 0u) return false;
  if (same_as_active_audio) return false;
  if (primary_if_claimed) return false;
  if (dev_class == 0x08u || dev_class == 0x09u) return false;
  if (has_if_desc && (if_class == 0x08u || if_class == 0x09u)) return false;
  if (has_if_desc && if_class == 0xFFu && if_subclass == 0x47u) return false;
  const bool is_unclaimed_xinput =
      IsUnclaimedControllerInterface(has_if_desc, if_class, if_subclass);
  const bool is_saved_unrec = (saved_unrec_mask & bit) != 0u;
  if (!is_saved_unrec && !is_unclaimed_xinput) return false;
  if (has_active_playback) {
    // Audio slot is already owned (e.g. HyperX DAC). Reset an unauthenticated
    // 3rd-party XInput controller port (or its unrecognized composite parent)
    // without disturbing the active DAC.
    return is_unclaimed_xinput || (is_saved_unrec && !has_if_desc);
  }
  return true;
}

// Classifies whether an attached pool node looks like a USB hub candidate
// during boot recovery (since UsbdGetDeviceDescriptor ignores node pointers).
inline bool IsExternalHubNodeCandidate(bool same_as_active_audio,
                                       bool has_driver,
                                       bool has_if_desc,
                                       unsigned char if_class,
                                       bool has_unrec_mask) {
  if (!has_driver || same_as_active_audio) return false;
  if (has_unrec_mask) return true;
  return has_if_desc && if_class == 0x09u;
}

// Decides whether a downstream child node attached to an external USB Hub
// should trigger a root-hub port reset (unclaimed composite node cifd==NULL,
// or unclaimed XInput FF/5D node).
inline bool IsUnclaimedHubChildCandidate(bool has_driver,
                                         bool same_as_active_audio,
                                         bool has_if_desc,
                                         unsigned char if_class,
                                         unsigned char if_subclass) {
  if (has_driver || same_as_active_audio) return false;
  if (has_if_desc && if_class == 0xFFu && if_subclass == 0x47u) return false;
  if (!has_if_desc) return true;
  return IsUnclaimedControllerInterface(true, if_class, if_subclass);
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
                                   bool hub_has_unrec_child) {
  (void)has_active_playback;
  if (root_port >= 8u) return false;
  if ((reset_done_mask & (1u << root_port)) != 0u) return false;
  if (hub_has_unsafe_child || hub_has_active_audio) return false;
  return hub_has_unclaimed_xinput || hub_has_unrec_child;
}

// Only run Tier 3 OHCI boot recovery when at least one unrecognized USB
// device or saved unrecognized mask/hub was recorded for this boot.
inline bool ShouldRunTier3OhciScan(unsigned unrec_entries,
                                   bool any_saved_unrec_mask,
                                   bool any_saved_unrec_hub) {
  return unrec_entries > 0u || any_saved_unrec_mask || any_saved_unrec_hub;
}

}  // namespace usb_boot

#endif  // USB_AUDIO360_BOOT_RECOVERY_POLICY_H_
