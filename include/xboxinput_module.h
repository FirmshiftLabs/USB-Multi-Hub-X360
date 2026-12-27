// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef USB_MULTI_HUB_XBOXINPUT_MODULE_H
#define USB_MULTI_HUB_XBOXINPUT_MODULE_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// Initializes the wired GIP Xbox One / Series controller module on retail 17559.
// Returns 1 on success, 0 if kernel guard fails or module could not start.
int XboxInputModuleInit(void* module_handle);

// Unbinds virtual XAM pads, unlinks USB class driver, and removes hooks.
void XboxInputModuleShutdown(void);

// Returns 1 once the USB class driver DPC has linked into K_DRIVER_LIST.
int XboxInputIsDriverLinked(void);

// Returns the number of currently connected wired GIP controllers (0..4).
int XboxInputGetConnectedCount(void);

// Returns 1 if a USB device node is currently owned or being removed by XboxInput.
int XboxInputOwnsDeviceNode(const void* node);

// Queues a compact XboxInput milestone diagnostic event (non-blocking, bounded).
void HubDiagnosticsXboxInput(uint32_t stage, uint32_t slot, uint32_t vid_pid,
                             uint32_t ep_open, uint32_t rx_pkts,
                             uint32_t tx_pkts, uint32_t gip_frames,
                             uint32_t state_user, uint32_t last_rx_hdr,
                             uint32_t in_errs);

// Queues a compact XiMatchC descriptor diagnostic event (PASSIVE_LEVEL caller).
void HubDiagnosticsXboxInputMatch(uint32_t call_idx, uint32_t vid_pid,
                                  uint32_t dev_info, uint32_t if_hdr0,
                                  uint32_t if_hdr1, uint32_t match_reason,
                                  uint32_t flags_extra);

#ifdef __cplusplus
}
#endif

#endif  // USB_MULTI_HUB_XBOXINPUT_MODULE_H
