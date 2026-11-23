// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef USB_MULTI_HUB_SECPATCH_H
#define USB_MULTI_HUB_SECPATCH_H

#ifdef __cplusplus
extern "C" {
#endif

// Synchronously patches UsbdIsDeviceAuthenticated + WGC auth checks and flushes
// PowerPC D-cache/I-cache BEFORE any USB driver registration or worker thread starts.
// Returns 1 on success (including >=13604 ordinal 745 or supported legacy kernels).
int UsbdSecPatchInit(void);

#ifdef __cplusplus
}
#endif

#endif  // USB_MULTI_HUB_SECPATCH_H
