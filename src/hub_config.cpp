// SPDX-License-Identifier: GPL-3.0-or-later
#include "hub_config.h"

#include <string.h>

#include "diagnostics_path.h"
#include "storage_gate.h"
#include "xtl.h"

static struct hub_config g_hub_config;
static struct HubBootSettleState g_boot_settle;
static int g_has_internal_hdd = 1;
static volatile LONG g_boot_settled_cache = 0;
static volatile LONG g_disk_cfg_state = 0;
#if !defined(HUB_HOST_BUILD)
static HANDLE* g_exec_mod_ptr = NULL;
static volatile LONG g_settle_lock = 0;
#endif

static char ascii_tolower(char c) {
  return (c >= 'A' && c <= 'Z') ? (char)(c + ('a' - 'A')) : c;
}

static int ascii_eq_nocase(const char* a, size_t alen, const char* b) {
  size_t blen = strlen(b);
  if (alen != blen) return 0;
  for (size_t i = 0; i < alen; ++i) {
    if (ascii_tolower(a[i]) != ascii_tolower(b[i])) return 0;
  }
  return 1;
}

static int parse_bool_val(const char* val, size_t len, int* out) {
  if (!val || len == 0 || !out) return 0;
  if (len == 1 && val[0] == '1') {
    *out = 1;
    return 1;
  }
  if (len == 1 && val[0] == '0') {
    *out = 0;
    return 1;
  }
  if (ascii_eq_nocase(val, len, "true") || ascii_eq_nocase(val, len, "yes") ||
      ascii_eq_nocase(val, len, "on")) {
    *out = 1;
    return 1;
  }
  if (ascii_eq_nocase(val, len, "false") || ascii_eq_nocase(val, len, "no") ||
      ascii_eq_nocase(val, len, "off")) {
    *out = 0;
    return 1;
  }
  return 0;
}

static int parse_hex_part(const char* s, size_t len, unsigned short* out) {
  if (!s || len == 0 || !out) return 0;
  if (len >= 2 && s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) {
    s += 2;
    len -= 2;
  }
  if (len == 0 || len > 4) return 0;
  unsigned val = 0;
  for (size_t i = 0; i < len; ++i) {
    char c = s[i];
    unsigned d = 0;
    if (c >= '0' && c <= '9') d = (unsigned)(c - '0');
    else if (c >= 'a' && c <= 'f') d = (unsigned)(c - 'a' + 10);
    else if (c >= 'A' && c <= 'F') d = (unsigned)(c - 'A' + 10);
    else return 0;
    val = (val << 4) | d;
  }
  *out = (unsigned short)val;
  return 1;
}

static int parse_vid_pid(const char* val, size_t len, unsigned short* vid_out,
                         unsigned short* pid_out) {
  if (!val || len == 0 || !vid_out || !pid_out) return 0;
  if ((len == 1 && val[0] == '0') || ascii_eq_nocase(val, len, "none") ||
      ascii_eq_nocase(val, len, "off")) {
    *vid_out = 0;
    *pid_out = 0;
    return 1;
  }
  size_t colon = len;
  for (size_t i = 0; i < len; ++i) {
    if (val[i] == ':') {
      colon = i;
      break;
    }
  }
  if (colon == 0 || colon + 1 >= len) return 0;
  unsigned short v = 0, p = 0;
  if (!parse_hex_part(val, colon, &v) ||
      !parse_hex_part(val + colon + 1, len - colon - 1, &p)) {
    return 0;
  }
  *vid_out = v;
  *pid_out = p;
  return 1;
}

void HubConfigParseBuffer(const char* text, size_t length,
                          struct hub_config* out) {
  if (!out) return;
  out->enable_usbd_sec_patch = 1;
  out->enable_xinput_caps_patch = 1;
  out->enable_usb_audio = 1;
  out->enable_xbox_wireless_adapter = 1;
  out->enable_xbox_input = 1;
  out->enable_guide_ui = 1;
  out->enable_stereo_downmix = 1;
  out->ignore_gamepad_usb_audio = 0;
  out->preferred_audio_vid = 0;
  out->preferred_audio_pid = 0;
  out->ignored_audio_vid = 0;
  out->ignored_audio_pid = 0;
  if (!text || length == 0) return;

  size_t pos = 0;
  if (length >= 3 && (unsigned char)text[0] == 0xEF &&
      (unsigned char)text[1] == 0xBB && (unsigned char)text[2] == 0xBF) {
    pos = 3;
  }

  while (pos < length) {
    size_t line_start = pos;
    while (pos < length && text[pos] != '\n' && text[pos] != '\r') ++pos;
    size_t line_end = pos;
    while (pos < length && (text[pos] == '\n' || text[pos] == '\r')) ++pos;

    while (line_start < line_end &&
           (text[line_start] == ' ' || text[line_start] == '\t')) {
      ++line_start;
    }
    while (line_end > line_start &&
           (text[line_end - 1] == ' ' || text[line_end - 1] == '\t')) {
      --line_end;
    }
    if (line_start == line_end) continue;
    char first = text[line_start];
    if (first == ';' || first == '#' || first == '[') continue;

    // Strip inline comments
    for (size_t k = line_start; k < line_end; ++k) {
      if (text[k] == ';' || text[k] == '#') {
        line_end = k;
        break;
      }
    }
    while (line_end > line_start &&
           (text[line_end - 1] == ' ' || text[line_end - 1] == '\t')) {
      --line_end;
    }

    size_t eq = line_start;
    while (eq < line_end && text[eq] != '=') ++eq;
    if (eq == line_end) continue;

    size_t k_start = line_start;
    size_t k_end = eq;
    while (k_end > k_start &&
           (text[k_end - 1] == ' ' || text[k_end - 1] == '\t')) {
      --k_end;
    }

    size_t v_start = eq + 1;
    size_t v_end = line_end;
    while (v_start < v_end &&
           (text[v_start] == ' ' || text[v_start] == '\t')) {
      ++v_start;
    }

    const char* key = text + k_start;
    size_t klen = k_end - k_start;
    const char* val = text + v_start;
    size_t vlen = v_end - v_start;
    int flag = 0;

    if (ascii_eq_nocase(key, klen, "EnableUsbdSecPatch")) {
      if (parse_bool_val(val, vlen, &flag)) out->enable_usbd_sec_patch = flag;
    } else if (ascii_eq_nocase(key, klen, "EnableXInputCapsPatch")) {
      if (parse_bool_val(val, vlen, &flag)) {
        out->enable_xinput_caps_patch = flag;
      }
    } else if (ascii_eq_nocase(key, klen, "EnableUsbAudio")) {
      if (parse_bool_val(val, vlen, &flag)) out->enable_usb_audio = flag;
    } else if (ascii_eq_nocase(key, klen, "EnableXboxWirelessAdapter")) {
      if (parse_bool_val(val, vlen, &flag)) {
        out->enable_xbox_wireless_adapter = flag;
      }
    } else if (ascii_eq_nocase(key, klen, "EnableXboxInput")) {
      if (parse_bool_val(val, vlen, &flag)) out->enable_xbox_input = flag;
    } else if (ascii_eq_nocase(key, klen, "EnableGuideUi")) {
      if (parse_bool_val(val, vlen, &flag)) out->enable_guide_ui = flag;
    } else if (ascii_eq_nocase(key, klen, "EnableStereoDownmix")) {
      if (parse_bool_val(val, vlen, &flag)) out->enable_stereo_downmix = flag;
    } else if (ascii_eq_nocase(key, klen, "IgnoreGamepadUsbAudio")) {
      if (parse_bool_val(val, vlen, &flag)) {
        out->ignore_gamepad_usb_audio = flag;
      }
    } else if (ascii_eq_nocase(key, klen, "PreferredAudioVidPid")) {
      parse_vid_pid(val, vlen, &out->preferred_audio_vid,
                    &out->preferred_audio_pid);
    } else if (ascii_eq_nocase(key, klen, "IgnoredAudioVidPid")) {
      parse_vid_pid(val, vlen, &out->ignored_audio_vid,
                    &out->ignored_audio_pid);
    }
  }
}

int HubConfigShouldClaimAudioDevice(unsigned short vid, unsigned short pid,
                                    const struct hub_config* cfg) {
  if (!cfg) return 1;
  if (cfg->preferred_audio_vid || cfg->preferred_audio_pid) {
    return (vid == cfg->preferred_audio_vid && pid == cfg->preferred_audio_pid)
               ? 1
               : 0;
  }
  if ((cfg->ignored_audio_vid || cfg->ignored_audio_pid) &&
      vid == cfg->ignored_audio_vid && pid == cfg->ignored_audio_pid) {
    return 0;
  }
  if (cfg->ignore_gamepad_usb_audio) {
    static const unsigned short kGamepadAudioVendors[] = {
        0x3537u,  // GameSir (G7 Pro ZZZ 105F / Wuchang 10A9)
        0x045Eu,  // Microsoft Xbox headsets / chatpads
        0x2DC8u,  // 8BitDo
        0x20D6u,  // PowerA
        0x24C6u,  // PowerA / BDA
        0x0F0Du,  // HORI
        0x0E6Fu,  // PDP
    };
    for (size_t i = 0;
         i < sizeof(kGamepadAudioVendors) / sizeof(kGamepadAudioVendors[0]);
         ++i) {
      if (vid == kGamepadAudioVendors[i]) return 0;
    }
  }
  return 1;
}

#if !defined(HUB_HOST_BUILD)
static bool normalize_known_dos_plugin_dir(char* out, size_t cap) {
  if (!out || !out[0]) return false;
  const char* p = out;
  if (strncmp(p, "\\??\\", 4) == 0) p += 4;

  static const struct {
    const char* dos_prefix;
    size_t dos_len;
    const char* nt_prefix;
  } kMap[] = {
      {"Hdd:", 4u, "\\Device\\Harddisk0\\Partition1"},
      {"Usb0:", 5u, "\\Device\\Mass0"},
      {"Usb1:", 5u, "\\Device\\Mass1"},
      {"Usb2:", 5u, "\\Device\\Mass2"},
      {"Usb3:", 5u, "\\Device\\Mass3"},
  };
  for (size_t i = 0; i < sizeof(kMap) / sizeof(kMap[0]); ++i) {
    if (DiagnosticsStartsWithIgnoreCase(p, kMap[i].dos_prefix)) {
      const char next = p[kMap[i].dos_len];
      if (next != '\0' && next != '\\' && next != '/') continue;
      char norm[MAX_PATH];
      int n = hub_snprintf(norm, sizeof(norm), "%s%s", kMap[i].nt_prefix,
                           p + kMap[i].dos_len);
      if (n <= 0 || (size_t)n >= cap) return false;
      memcpy(out, norm, (size_t)n + 1u);
      return true;
    }
  }
  return true;
}

static bool extract_plugin_dir_from_ldr(void* module_handle, char* out,
                                        size_t cap) {
  if (!out || cap == 0) return false;
  out[0] = '\0';
  if (!module_handle || (((uintptr_t)module_handle & 3u) != 0u)) return false;

  const LDR_DATA_TABLE_ENTRY_MIN* ldr =
      (const LDR_DATA_TABLE_ENTRY_MIN*)module_handle;
  if (!ldr->FullDllName.Buffer ||
      (((uintptr_t)ldr->FullDllName.Buffer & 1u) != 0u)) {
    return false;
  }

  char raw_path[MAX_PATH];
  if (!DiagnosticsExtractUtf16Path((const uint16_t*)ldr->FullDllName.Buffer,
                                   (size_t)ldr->FullDllName.Length,
                                   raw_path, sizeof(raw_path))) {
    return false;
  }
  if (!DiagnosticsExtractPluginDir(raw_path, out, cap)) return false;
  normalize_known_dos_plugin_dir(out, cap);
  return out[0] != '\0';
}

static bool try_load_ini_file(const char* path, struct hub_config* cfg) {
  if (!path || !path[0]) return false;
  if (GetFileAttributesA(path) == INVALID_FILE_ATTRIBUTES) return false;

  HANDLE f = CreateFileA(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                         NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
  if (f == INVALID_HANDLE_VALUE) return false;

  bool loaded = false;
  char buf[2048];
  DWORD read_bytes = 0;
  if (ReadFile(f, buf, sizeof(buf) - 1, &read_bytes, NULL) && read_bytes > 0) {
    buf[read_bytes] = '\0';
    HubConfigParseBuffer(buf, read_bytes, cfg);
    cfg->ini_found = 1;
    size_t plen = strlen(path);
    if (plen >= sizeof(cfg->ini_path_nt)) plen = sizeof(cfg->ini_path_nt) - 1;
    memcpy(cfg->ini_path_nt, path, plen);
    cfg->ini_path_nt[plen] = '\0';
    loaded = true;
  }
  CloseHandle(f);
  return loaded;
}
#endif

void HubBootSettleInit(struct HubBootSettleState* st,
                       uint32_t attach_tick,
                       uint32_t initial_title) {
  if (!st) return;
  st->attach_tick = attach_tick;
  st->last_title_tick = attach_tick;
  st->last_poll_tick = attach_tick;
  st->accum_ms = 0u;
  st->last_title = initial_title;
  st->title_changed = 0;
  st->settled = 0;
}

int HubBootSettlePoll(struct HubBootSettleState* st,
                      uint32_t now_ms,
                      uint32_t current_title,
                      uint32_t min_attach_ms,
                      uint32_t min_post_title_ms,
                      uint32_t no_switch_fallback_ms) {
  if (!st) return 1;
  if (st->settled) return 1;
  uint32_t delta = (uint32_t)(now_ms - st->last_poll_tick);
  st->last_poll_tick = now_ms;
  // Guard against backward ticks or multi-year NTP wall-clock jumps.
  if (delta > 5000u) delta = 100u;
  st->accum_ms += delta;
  if (current_title != st->last_title) {
    st->last_title = current_title;
    st->last_title_tick = st->accum_ms;
    st->title_changed = 1;
    return 0;
  }
  if (st->accum_ms < min_attach_ms) return 0;
  if (st->title_changed) {
    uint32_t post_elapsed = (uint32_t)(st->accum_ms - st->last_title_tick);
    if (post_elapsed < min_post_title_ms) return 0;
  } else {
    if (st->accum_ms < no_switch_fallback_ms) return 0;
  }
  st->settled = 1;
  return 1;
}

int HubHasInternalHdd(void) { return g_has_internal_hdd; }

#ifdef HUB_HOST_BUILD
void HubSetHasInternalHddForTest(int has_hdd) {
  g_has_internal_hdd = has_hdd ? 1 : 0;
}
#endif

int HubIsBootStorageSettled(void) {
  if (InterlockedCompareExchange(&g_boot_settled_cache, 0, 0) != 0) return 1;
#if !defined(HUB_HOST_BUILD)
  while (InterlockedCompareExchange(&g_settle_lock, 1, 0) != 0) {
    Sleep(1);
  }
  uint32_t cur_title = (g_exec_mod_ptr != NULL)
      ? (uint32_t)(uintptr_t)(*g_exec_mod_ptr)
      : 0u;
  int settled = HubBootSettlePoll(&g_boot_settle, GetTickCount(), cur_title,
                                  8000u, 3000u, 12000u);
  if (settled) InterlockedExchange(&g_boot_settled_cache, 1);
  InterlockedExchange(&g_settle_lock, 0);
  return settled;
#else
  return 1;
#endif
}

void HubEnsureConfigLoadedFromDisk(void) {
  if (!HubIsBootStorageSettled()) return;
  if (InterlockedCompareExchange(&g_disk_cfg_state, 1, 0) != 0) {
#if !defined(HUB_HOST_BUILD)
    while (InterlockedCompareExchange(&g_disk_cfg_state, 0, 0) == 1) {
      Sleep(1);
    }
#endif
    return;
  }
#if !defined(HUB_HOST_BUILD)
  struct hub_config loaded_cfg = g_hub_config;
  StorageLock();
  if (loaded_cfg.plugin_dir_nt[0]) {
    char path[260];
    hub_snprintf(path, sizeof(path), "%s\\usb_multi_hub.ini",
                 loaded_cfg.plugin_dir_nt);
    try_load_ini_file(path, &loaded_cfg);
  } else {
    static const char* const kUsbIniCandidates[] = {
        "Usb:\\usb_multi_hub.ini",
        "Usb:\\Plugins\\usb_multi_hub.ini",
        "\\Device\\Mass0\\usb_multi_hub.ini",
        "\\Device\\Mass1\\usb_multi_hub.ini",
        "\\Device\\Mass2\\usb_multi_hub.ini",
        "\\Device\\Harddisk0\\Partition1\\usb_multi_hub.ini",
        "\\Device\\Harddisk0\\Partition1\\Plugins\\usb_multi_hub.ini",
    };
    size_t count = sizeof(kUsbIniCandidates) / sizeof(kUsbIniCandidates[0]);
    for (size_t i = 0; i < count; ++i) {
      if (!HubHasInternalHdd() &&
          memcmp(kUsbIniCandidates[i], "\\Device\\Harddisk0\\Partition1", 28u) == 0) {
        continue;
      }
      if (try_load_ini_file(kUsbIniCandidates[i], &loaded_cfg)) {
        char* slash = strrchr(loaded_cfg.ini_path_nt, '\\');
        if (slash && slash > loaded_cfg.ini_path_nt) {
          size_t dlen = (size_t)(slash - loaded_cfg.ini_path_nt);
          if (dlen >= sizeof(loaded_cfg.plugin_dir_nt))
            dlen = sizeof(loaded_cfg.plugin_dir_nt) - 1;
          memcpy(loaded_cfg.plugin_dir_nt, loaded_cfg.ini_path_nt, dlen);
          loaded_cfg.plugin_dir_nt[dlen] = '\0';
        }
        break;
      }
    }
  }
  StorageUnlock();
  g_hub_config = loaded_cfg;
#endif
  InterlockedExchange(&g_disk_cfg_state, 2);
}

int HubShouldRunXAdapterBootGrab(int enable_usb_audio,
                                  int boot_unrec_done,
                                  int has_unrec_dev,
                                  int has_fw0,
                                  int has_fw1) {
  if (enable_usb_audio != 0) return 0;
  if (boot_unrec_done != 0 || has_unrec_dev == 0) return 0;
  return (has_fw0 != 0 || has_fw1 != 0) ? 1 : 0;
}

int HubIsSupported17559Kernel(uint16_t kernel_build, int is_devkit) {
  return (kernel_build == 17559u && !is_devkit) ? 1 : 0;
}

uint16_t HubGetKernelBuild(void) { return g_hub_config.kernel_build; }

int HubIsDevkit(void) { return g_hub_config.is_devkit; }

void HubConfigInit(void* module_handle, struct hub_config* out) {
  struct hub_config* cfg = out ? out : &g_hub_config;
  memset(cfg, 0, sizeof(*cfg));
  HubConfigParseBuffer(NULL, 0, cfg);
  InterlockedExchange(&g_boot_settled_cache, 0);
  InterlockedExchange(&g_disk_cfg_state, 0);

  uint32_t initial_title = 0;
#if !defined(HUB_HOST_BUILD)
  HANDLE krnl = GetModuleHandleA("xboxkrnl.exe");
  void* pc_ldr = NULL;
  if (krnl) {
    struct XboxKrnlVerMin {
      WORD Major;
      WORD Minor;
      WORD Build;
      WORD Qfe;
    };
    struct XboxKrnlVerMin* kver = NULL;
    if (NT_SUCCESS(XexGetProcedureAddress(krnl, 344u, (void**)&kver)) && kver &&
        (uintptr_t)kver >= 0x80000000u) {
      cfg->kernel_build = kver->Build;
      if (kver->Build == 17489u || kver->Build == 17559u) {
        cfg->is_devkit =
            ((*(const volatile uint32_t*)(uintptr_t)0x8010D334u) == 0u) ? 1
                                                                          : 0;
      }
    }

    void* hw_info = NULL;
    if (NT_SUCCESS(XexGetProcedureAddress(krnl, 342u, &hw_info)) && hw_info) {
      g_has_internal_hdd =
          (((*(const volatile DWORD*)hw_info) & 0x20u) != 0u) ? 1 : 0;
    } else {
      g_has_internal_hdd = 1;
    }

    typedef NTSTATUS (*XexPcToFileHeaderFn)(PVOID, PVOID*);
    XexPcToFileHeaderFn pc_to_ldr = NULL;
    if (NT_SUCCESS(XexGetProcedureAddress(krnl, 412u, (void**)&pc_to_ldr)) &&
        pc_to_ldr) {
      PVOID found = NULL;
      pc_to_ldr((PVOID)HubConfigInit, &found);
      if (found) pc_ldr = found;
    }

    void* exec_mod = NULL;
    if (NT_SUCCESS(XexGetProcedureAddress(krnl, 403u, &exec_mod)) && exec_mod) {
      g_exec_mod_ptr = (HANDLE*)exec_mod;
      initial_title = (uint32_t)(uintptr_t)(*g_exec_mod_ptr);
    }
  }
  // Zero disk or symlink I/O during DLL_PROCESS_ATTACH. Only inspect our LDR path.
  bool dir_ok = false;
  if (pc_ldr) {
    dir_ok = extract_plugin_dir_from_ldr(pc_ldr, cfg->plugin_dir_nt,
                                         sizeof(cfg->plugin_dir_nt));
  }
  if (!dir_ok && module_handle && module_handle != pc_ldr) {
    extract_plugin_dir_from_ldr(module_handle, cfg->plugin_dir_nt,
                                sizeof(cfg->plugin_dir_nt));
  }
  HubBootSettleInit(&g_boot_settle, GetTickCount(), initial_title);
#else
  (void)module_handle;
  HubBootSettleInit(&g_boot_settle, 0u, initial_title);
#endif

  if (out && out != &g_hub_config) {
    g_hub_config = *out;
  }
}

const struct hub_config* HubConfigGet(void) { return &g_hub_config; }

const char* HubGetPluginDirNt(void) { return g_hub_config.plugin_dir_nt; }
