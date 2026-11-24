// SPDX-License-Identifier: GPL-3.0-or-later
// Runtime configuration (optional usb_multi_hub.ini) and plugin path discovery.
#ifndef USB_MULTI_HUB_CONFIG_H
#define USB_MULTI_HUB_CONFIG_H

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

struct hub_config {
  int enable_usbd_sec_patch;
  int enable_usb_audio;
  int enable_xbox_wireless_adapter;
  int enable_stereo_downmix;
  int ignore_gamepad_usb_audio;
  unsigned short preferred_audio_vid;
  unsigned short preferred_audio_pid;
  unsigned short ignored_audio_vid;
  unsigned short ignored_audio_pid;
  int ini_found;
  char plugin_dir_nt[256];
  char ini_path_nt[260];
};

// Parses an optional INI buffer into defaults (all modules enabled if missing).
void HubConfigParseBuffer(const char* text, size_t length,
                          struct hub_config* out);

// Returns non-zero if USB Audio should claim a device with the given VID/PID.
int HubConfigShouldClaimAudioDevice(unsigned short vid, unsigned short pid,
                                    const struct hub_config* cfg);

// Resolves plugin directory from hModule->FullDllName (with Hdd/Usb fallbacks)
// and loads <plugin_dir>\usb_multi_hub.ini if present.
void HubConfigInit(void* module_handle, struct hub_config* out);

const struct hub_config* HubConfigGet(void);
const char* HubGetPluginDirNt(void);

#ifdef __cplusplus
}
#endif

#endif  // USB_MULTI_HUB_CONFIG_H
