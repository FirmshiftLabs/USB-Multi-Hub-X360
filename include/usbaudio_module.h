// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef USB_MULTI_HUB_USBAUDIO_MODULE_H
#define USB_MULTI_HUB_USBAUDIO_MODULE_H

#ifdef __cplusplus
extern "C" {
#endif

int UsbAudioInstallHooksInDllMain(void* module_handle);
int UsbAudioModuleInit(void* module_handle);
void UsbAudioModuleShutdown(void);
int UsbAudioHasActiveDevice(void);
void UsbAudioSnapshotBootUnrecTable(void);

#ifdef __cplusplus
}
#endif

#endif  // USB_MULTI_HUB_USBAUDIO_MODULE_H
