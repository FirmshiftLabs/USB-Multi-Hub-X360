// SPDX-License-Identifier: GPL-3.0-or-later
// Runtime configuration (optional usb_multi_hub.ini) and plugin path discovery.
#ifndef USB_MULTI_HUB_CONFIG_H
#define USB_MULTI_HUB_CONFIG_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#ifndef HUB_VERSION_STRING
#define HUB_VERSION_STRING "0.3.0-rc2"
#endif

struct HubBootSettleState {
  uint32_t attach_tick;
  uint32_t last_title_tick;
  uint32_t last_poll_tick;
  uint32_t accum_ms;
  uint32_t last_title;
  uint8_t title_changed;
  uint8_t settled;
};

struct hub_config {
  int enable_usbd_sec_patch;
  int enable_xinput_caps_patch;
  int enable_usb_audio;
  int enable_xbox_wireless_adapter;
  int enable_xbox_input;
  int enable_guide_ui;
  int enable_stereo_downmix;
  int ignore_gamepad_usb_audio;
  unsigned short preferred_audio_vid;
  unsigned short preferred_audio_pid;
  unsigned short ignored_audio_vid;
  unsigned short ignored_audio_pid;
  uint16_t kernel_build;
  int is_devkit;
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
int HubIsSupported17559Kernel(uint16_t kernel_build, int is_devkit);
uint16_t HubGetKernelBuild(void);
int HubIsDevkit(void);

void HubBootSettleInit(struct HubBootSettleState* st,
                       uint32_t attach_tick,
                       uint32_t initial_title);
int HubBootSettlePoll(struct HubBootSettleState* st,
                      uint32_t now_ms,
                      uint32_t current_title,
                      uint32_t min_attach_ms,
                      uint32_t min_post_title_ms,
                      uint32_t no_switch_fallback_ms);
int HubHasInternalHdd(void);
int HubIsBootStorageSettled(void);
void HubEnsureConfigLoadedFromDisk(void);
int HubShouldRunXAdapterBootGrab(int enable_usb_audio,
                                  int boot_unrec_done,
                                  int has_unrec_dev,
                                  int has_fw0,
                                  int has_fw1);
#ifdef HUB_HOST_BUILD
void HubSetHasInternalHddForTest(int has_hdd);
#endif

#ifdef __cplusplus
}
#endif

#endif  // USB_MULTI_HUB_CONFIG_H
