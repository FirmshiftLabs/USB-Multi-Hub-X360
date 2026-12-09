// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef USB_MULTI_HUB_SECPATCH_H
#define USB_MULTI_HUB_SECPATCH_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define XINPUT_CAPS_BAIL_ADDR_17559   0x800F9F98u
#define XINPUT_CAPS_FLAGS_ADDR_17559  0x800F9FC8u
#define XINPUT_CAPS_BAIL_ORIG_17559   0x418200DCu
#define XINPUT_CAPS_BAIL_PATCH_17559  0x60000000u
#define XINPUT_CAPS_FLAGS_ORIG_17559  0x896A00A2u
#define XINPUT_CAPS_FLAGS_PATCH_17559 0x3960000Eu

// Pure opcode validator (host-testable):
// Returns 1 if words match unpatched retail 17559 (or mixed orig/patched),
// 2 if both are already patched, 0 if opcodes mismatch (refuse patch).
int SecPatchCheckXInputCapsWords(uint32_t bail_word, uint32_t flags_word);

// Synchronously patches UsbdIsDeviceAuthenticated + WGC auth checks and flushes
// PowerPC D-cache/I-cache BEFORE any USB driver registration or worker thread starts.
// Returns 1 on success (including >=13604 ordinal 745 or supported legacy kernels).
int UsbdSecPatchInit(void);
void UsbdSecPatchRevert(void);

// Retail 17559 XInput capabilities fix (adapted from dispew/XInputCapsPatch, MIT):
// allows guitars/drums/third-party controllers missing full capabilities flags
// to bind cleanly across games such as Rock Band and Guitar Hero.
int XInputCapsPatchInit(void);
void XInputCapsPatchRevert(void);

#ifdef __cplusplus
}
#endif

#endif  // USB_MULTI_HUB_SECPATCH_H
