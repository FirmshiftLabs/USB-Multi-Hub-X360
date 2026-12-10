// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef USB_MULTI_HUB_XBOXINPUT_MODULE_H
#define USB_MULTI_HUB_XBOXINPUT_MODULE_H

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

#ifdef __cplusplus
}
#endif

#endif  // USB_MULTI_HUB_XBOXINPUT_MODULE_H
