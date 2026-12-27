// SPDX-License-Identifier: GPL-3.0-or-later
#include "diagnostics.h"
#include "diagnostics_path.h"

#include "hub_config.h"
#include "hub_coordinator.h"
#include "playback_profile.h"
#include "capture_profile.h"
#include "storage_gate.h"

#include <stdarg.h>
#include <stddef.h>
#include <string.h>

extern "C" volatile DWORD UsbAudioActivationDiagnostic[16];
extern "C" volatile DWORD UsbAudioHwVolumeApplied;
extern "C" volatile DWORD UsbAudioCapHwVolSet;
extern "C" volatile DWORD UsbAudioCapHwVolMax;
extern "C" volatile DWORD UsbAudioCapHwVolCur;
extern "C" volatile DWORD UsbAudioCapHwVolMin;
extern "C" volatile DWORD UsbAudioCapHwVolInit;
extern "C" volatile DWORD UsbAudioCapHwVolErr;
extern "C" volatile DWORD UsbAudioCapSetupInfo;
extern "C" volatile DWORD UsbAudioCapOpenStatus;
extern "C" volatile DWORD UsbAudioCapRateRead;
extern "C" volatile DWORD UsbAudioHidInitInfo;

namespace {

const DWORD kDiagnosticSchema = 1;
const DWORD kMaximumLogBytes = 256 * 1024;
const unsigned kEventSlots = 32;
const unsigned kValueCount = 20;
const unsigned kPayloadBytes = 0x400;
// Format one batch into a static buffer and write in a single WriteFile call,
// avoiding CRT stdio locks while the Xbox Guide owns the screen.
const unsigned kWriteBufferBytes = 16 * 1024;

enum EventType {
  kEventStartup = 1,
  kEventDevice = 2,
  kEventConfiguration = 3,
  kEventSelected = 4,
  kEventFailure = 5,
  kEventStreaming = 6,
  kEventDisconnected = 7,
  kEventBootScan = 8,
  kEventGuideUi = 9,
  kEventUi = 10,
  kEventStorage = 11,
  kEventWorkerGap = 12,
  kEventMicDiag = 13,
  kEventBootStage = 14,
  kEventXboxInput = 15,
  kEventXboxInputMatch = 16,
};

struct Event {
  DWORD type;
  DWORD tick;
  DWORD values[kValueCount];
  DWORD payload_length;
  BYTE payload[kPayloadBytes];
};

struct Slot {
  volatile LONG state;  // 0=free, -1=producer, 1=ready, -2=consumer.
  Event event;
};

struct TextBuffer {
  TextBuffer(char* data, size_t capacity)
      : data(data), capacity(capacity), length(0), overflow(false) {}
  void Append(const char* format, ...) {
    if (overflow || length + 1 >= capacity) {
      overflow = true;
      return;
    }
    va_list args;
    va_start(args, format);
    int written = hub_vsnprintf(data + length, capacity - length, format, args);
    va_end(args);
    if (written < 0 || (size_t)written >= capacity - length) {
      data[capacity - 1] = 0;
      length = capacity - 1;
      overflow = true;
      return;
    }
    length += (size_t)written;
  }
  char* data;
  size_t capacity;
  size_t length;
  bool overflow;
};

static Slot g_slots[kEventSlots];
static volatile LONG g_next_slot = 0;
static volatile LONG g_dropped = 0;
static char g_log_path[MAX_PATH];
static char g_old_log_path[MAX_PATH];
static char g_write_buffer[kWriteBufferBytes];
// Closed at the end of every batch; DiagnosticsTick never opens or holds a file
// handle while Guide or Settings UI is active.
static HANDLE g_log_file = INVALID_HANDLE_VALUE;
static bool g_initialized = false;
static bool g_module_path_resolved = false;
static char g_raw_module_path[MAX_PATH];
static char g_confirmed_log_path[MAX_PATH];
static char g_diag_raw[MAX_PATH];
static bool g_has_raw_module_path = false;
static volatile LONG g_log_path_ready = 0;
static volatile LONG g_writable_path_confirmed = 0;
static DWORD g_diag_ldr = 0;
static DWORD g_diag_buf = 0;
static DWORD g_diag_wlen = 0;
static DWORD g_diag_src = 4;
static DWORD g_first_open_status = 0;
static bool g_first_open_recorded = false;
static bool g_path_diag_written = false;
static StorageUiDeferState g_ui_defer_state = {};
static const char kFallbackUsbLogPath[] = "Usb:\\Plugins\\usb_audio360.log";
static const char kFallbackHddLogPath[] = "Hdd:\\Plugins\\usb_audio360.log";

static const char* DefaultFallbackLogPath() {
  return HubHasInternalHdd() ? kFallbackHddLogPath : kFallbackUsbLogPath;
}

struct LoaderEntryPrefix {
  BYTE reserved[0x24];
  UNICODE_STRING full_name;
};

static void Queue(DWORD type, const DWORD* values, unsigned value_count,
                  const void* payload, DWORD payload_length) {
  if (!g_initialized) return;
  if (value_count > kValueCount) value_count = kValueCount;
  if (payload_length > kPayloadBytes) payload_length = kPayloadBytes;
  LONG start = InterlockedIncrement(&g_next_slot) - 1;
  for (unsigned attempt = 0; attempt < kEventSlots; ++attempt) {
    Slot& slot = g_slots[(start + attempt) % kEventSlots];
    if (InterlockedCompareExchange(&slot.state, -1, 0) != 0) continue;
    memset(&slot.event, 0, sizeof(slot.event));
    slot.event.type = type;
    slot.event.tick = GetTickCount();
    if (values && value_count)
      memcpy(slot.event.values, values, value_count * sizeof(DWORD));
    slot.event.payload_length = payload_length;
    if (payload && payload_length)
      memcpy(slot.event.payload, payload, payload_length);
    InterlockedExchange(&slot.state, 1);
    return;
  }
  InterlockedIncrement(&g_dropped);
}

static void CloseLog() {
  if (g_log_file != INVALID_HANDLE_VALUE) {
    CloseHandle(g_log_file);
    g_log_file = INVALID_HANDLE_VALUE;
  }
}

static HANDLE OpenAppend() {
  if (g_log_file != INVALID_HANDLE_VALUE) return g_log_file;
  g_log_file = CreateFileA(g_log_path, GENERIC_WRITE,
                           FILE_SHARE_READ | FILE_SHARE_WRITE |
                               FILE_SHARE_DELETE,
                           NULL, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
  if (g_log_file != INVALID_HANDLE_VALUE)
    SetFilePointer(g_log_file, 0, NULL, FILE_END);
  return g_log_file;
}

static void RotateIfNeeded() {
  if (StorageIsUiActive()) return;
  HANDLE existing = OpenAppend();
  if (existing == INVALID_HANDLE_VALUE) return;
  DWORD high = 0;
  DWORD size = GetFileSize(existing, &high);
  if (size == INVALID_SET_FILE_POINTER && !high) return;
  if (!high && size < kMaximumLogBytes) return;
  CloseLog();
  DeleteFileA(g_old_log_path);
  MoveFileA(g_log_path, g_old_log_path);
}

static bool SetLogPath(const char* path) {
  if (!path || strlen(path) + 5 > sizeof(g_old_log_path)) return false;
  CloseLog();
  strcpy(g_log_path, path);
  strcpy(g_old_log_path, path);
  strcat(g_old_log_path, ".old");
  return true;
}

static const char* DecisionName(DWORD decision) {
  switch (decision) {
    case kDeviceRejectedProfile: return "rejected-profile";
    case kDeviceSlotBusy: return "slot-busy";
    case kDeviceTransportRejected: return "transport-rejected";
    case kDeviceClaimed: return "claimed";
    default: return "unknown";
  }
}

static const char* RejectionName(DWORD rejection) {
  switch (rejection) {
    case 0: return "none";
    case 1: return "invalid-handle";
    case 2: return "missing-interface";
    case 3: return "nonzero-alternate";
    case 4: return "not-audio";
    case 5: return "not-audio-streaming";
    case 6: return "unsupported-uac-protocol";
    case 7: return "missing-controller";
    case 8: return "not-full-speed-ohci";
    case 9: return "ignored-by-config";
    default: return "unknown";
  }
}

static const char* StageName(DWORD stage) {
  static const char* const names[] = {
    "header", "descriptor", "configuration", "inactive", "clock",
    "uac1-rate", "unmute", "active", "finished", "opening",
    "read-mute", "read-volume", "verify-interface", "verify-clock",
    "verify-mute", "verify-volume", "uac1-fallback-inactive",
    "uac1-fallback-rate", "capture-active", "capture-rate",
    "verify-capture", "name-language", "name-product", "name-manufacturer",
    "hw-unmute", "hw-volume-range", "hw-volume-set",
    "capture-inactive", "capture-fallback-inactive", "capture-fallback-rate",
    "capture-pre-rate", "verify-capture-rate",
    "hid-set-idle", "hid-report-desc",
    "hw-mute-cur", "hw-volume-cur", "hw-volume-min",
    "capture-warmup", "capture-relatch-inactive",
    "capture-relatch-active", "capture-relatch-rate"
  };
  return stage < sizeof(names) / sizeof(names[0]) ? names[stage] : "unknown";
}

static const char* XboxInputStageName(DWORD stage) {
  switch (stage) {
    case 1: return "attach";
    case 2: return "open_fail";
    case 3: return "fallback";
    case 4: return "bound";
    case 5: return "input";
    case 6: return "remove";
    case 7: return "linked";
    default: return "unknown";
  }
}

static void WriteFormat(TextBuffer& out, size_t index, const uac::Format& f) {
  out.Append(
      "  format[%u] uac=%u cfg=%u ac_if=%u as_if=%u alt=%u channels=%u "
      "bytes=%u valid_bits=%u direction=%s terminal=%u clock=%u sync=%u "
      "data=0x%02x/%u/interval%u feedback=0x%02x/%u/interval%u "
      "rate_known=%u rate_48000=%u fixed_48000=%u rate_control=%u "
      "layout=%u topology=%u playback_supported=%u capture_supported=%u\n",
      (unsigned)index, f.version, f.configuration, f.control_interface,
      f.interface_number, f.alternate, f.channels, f.sample_bytes,
      f.valid_bits, f.direction == uac::kCapture ? "capture" : "playback",
      f.terminal, f.clock, f.sync, f.data.address,
      f.data.max_packet_bytes, f.data.interval, f.feedback.address,
      f.feedback.max_packet_bytes, f.feedback.interval,
      f.rate_48000_known ? 1 : 0, f.supports_48000 ? 1 : 0,
      f.fixed_48000 ? 1 : 0, f.endpoint_rate_control ? 1 : 0,
      f.endpoint_layout_supported ? 1 : 0, f.topology_valid ? 1 : 0,
      uac::SupportedFullSpeedPlayback(f) ? 1 : 0,
      uac::SupportedFullSpeedCapture(f) ? 1 : 0);
}

static void WriteConfiguration(TextBuffer& out, const Event& event) {
  uac::Format formats[32];
  size_t count = 0;
  uac::Result result = uac::Discover(event.payload, event.payload_length,
                                     formats, 32, &count);
  out.Append("tick=%lu event=configuration bytes=%lu discover=%u formats=%u\n",
             event.tick, event.payload_length, (unsigned)result, (unsigned)count);
  for (size_t index = 0; index < count; ++index)
    WriteFormat(out, index, formats[index]);
  for (DWORD offset = 0; offset < event.payload_length; offset += 16) {
    out.Append("  descriptor %04lx:", offset);
    DWORD end = offset + 16;
    if (end > event.payload_length) end = event.payload_length;
    for (DWORD index = offset; index < end; ++index)
      out.Append(" %02x", event.payload[index]);
    out.Append("\n");
  }
}

static void WriteEvent(TextBuffer& out, const Event& event) {
  const DWORD* v = event.values;
  switch (event.type) {
    case kEventStartup:
      out.Append(
          "\n=== USB-Multi-Hub-X360 " HUB_VERSION_STRING
          " (USB Audio) diagnostics schema=%lu kernel=%lu tick=%lu ===\n",
          v[0], v[1], event.tick);
      break;
    case kEventDevice:
      out.Append(
          "tick=%lu event=device decision=%s add_status=0x%08lx "
          "vid=%04lx pid=%04lx usb=%04lx device=%04lx "
          "device_class=%02lx/%02lx/%02lx configurations=%lu "
          "interface=%lu alt=%lu class=%02lx/%02lx/%02lx endpoints=%lu "
          "controller=%lu rejection=%lu(%s)\n",
          event.tick, DecisionName(v[0]), v[1], v[2], v[3], v[4], v[5],
          v[6], v[7], v[8], v[9], v[10], v[11], v[12], v[13], v[14],
          v[15], v[16], v[17], RejectionName(v[17]));
      break;
    case kEventConfiguration:
      WriteConfiguration(out, event);
      break;
    case kEventSelected:
      out.Append(
          "tick=%lu event=selected uac=%lu cfg=%lu ac_if=%lu as_if=%lu "
          "alt=%lu data=0x%02lx/%lu feedback=0x%02lx/%lu "
          "bytes=%lu valid_bits=%lu sync=%lu clock=%lu feature=%lu\n",
          event.tick, v[0], v[1], v[2], v[3], v[4], v[5], v[6], v[7],
          v[8], v[9], v[10], v[11], v[12], v[13]);
      break;
    case kEventFailure:
      out.Append(
          "tick=%lu event=failure error=0x%08lx stage=%lu(%s) "
          "request=0x%08lx index=0x%04lx status=0x%08lx received=%lu "
          "clock_error=%lu uac=%lu as_if=%lu alt=%lu data=0x%02lx/%lu "
          "feedback=0x%02lx/%lu\n",
          event.tick, v[0], v[1], StageName(v[1]), v[2], v[3], v[4], v[5], v[6], v[7],
          v[8], v[9], v[10], v[11], v[12], v[13]);
      break;
    case kEventStreaming:
      out.Append(
          "tick=%lu event=streaming hw_vol_set=%lu hw_vol_max=0x%04lx hw_vol_cur=0x%04lx hw_vol_err=0x%08lx "
          "cap_vol_set=%lu cap_vol_max=0x%04lx cap_vol_cur=0x%04lx cap_vol_err=0x%08lx "
          "uac1_fb=%lu cap_sup=%lu cap_fb=%lu cap_setup_err=0x%08lx cap_open_st=0x%08lx cap_rate=%lu hid_init=0x%lx cap_pre_ok=%lu "
          "cap_vol_min=0x%04lx cap_vol_init=0x%04lx\n",
          event.tick, v[0], v[1], v[3], v[2], v[4], v[5], v[6], v[7],
          v[8], v[9], v[10], v[11], v[12], v[13], v[14], v[15], v[16], v[17]);
      break;
    case kEventMicDiag:
      out.Append(
          "tick=%lu event=mic_diag cb=%lu ok_pkts=%lu zero_pkts=%lu "
          "miss_pkts=%lu err_pkts=%lu last_st=0x%08lx last_len=%lu "
          "peak_l=%lu peak_r=%lu decim_peak=%lu downmix=%lu relatch=%lu hid_rx=%lu hid_vol=%lu hid_last=0x%08lx\n",
          event.tick, v[0], v[1], v[2], v[3], v[4], v[5], v[6],
          v[7], v[8], v[9], v[10], v[11], v[12], v[14], v[13]);
      break;
    case kEventDisconnected:
      if (v[0] || v[1] || v[2] || v[3] || v[4]) {
        out.Append(
            "tick=%lu event=disconnected hid_init=0x%lx hid_rx=%lu hid_vol=%lu hid_len=%lu hid_last=0x%08lx\n",
            event.tick, v[0], v[1], v[2], v[4], v[3]);
      } else {
        out.Append("tick=%lu event=disconnected\n", event.tick);
      }
      break;
    case kEventBootScan:
      out.Append(
          "tick=%lu event=boot_scan pass=%lu tier=%lu unrec_entries=%lu detail=0x%08lx attached=%lu\n",
          event.tick, v[0], v[1], v[2], v[3], v[4]);
      break;
    case kEventGuideUi:
      out.Append(
          "tick=%lu event=guide_ui stage=%lu status=0x%08lx\n",
          event.tick, v[0], v[1]);
      break;
    case kEventUi:
      out.Append("tick=%lu event=ui tag=%s a=0x%08lx b=0x%08lx\n",
                 event.tick, (const char*)event.payload, v[0], v[1]);
      break;
    case kEventStorage:
      out.Append("tick=%lu event=storage tag=%s a=%lu b=%lu\n",
                 event.tick, (const char*)event.payload, v[0], v[1]);
      break;
    case kEventWorkerGap:
      out.Append("tick=%lu event=worker-gap gap_ms=%lu\n", event.tick, v[0]);
      break;
    case kEventBootStage:
      out.Append("tick=%lu event=boot_stage tag=%s a=%lu b=%lu\n",
                 event.tick, (const char*)event.payload, v[0], v[1]);
      break;
    case kEventXboxInput:
      out.Append(
          "tick=%lu event=xboxinput stage=%s slot=%lu vid=%04lx pid=%04lx "
          "ep_in=0x%02lx ep_out=0x%02lx open=0x%02lx rx=%lu tx=%lu "
          "frames=%lu errs=%lu state=0x%02lx user=%lu hdr=0x%08lx\n",
          event.tick, XboxInputStageName(v[0]), v[1], (v[2] >> 16) & 0xFFFFul,
          v[2] & 0xFFFFul, (v[3] >> 16) & 0xFFul, (v[3] >> 8) & 0xFFul,
          v[3] & 0xFFul, v[4], v[5], v[6], v[9], (v[7] >> 8) & 0xFFul,
          v[7] & 0xFFul, v[8]);
      break;
    case kEventXboxInputMatch:
      out.Append(
          "tick=%lu event=xi_match call=%lu vid=%04lx pid=%04lx "
          "dev=0x%08lx if0=0x%08lx if1=0x%08lx match=%lu reason=%lu "
          "flags=0x%08lx\n",
          (unsigned long)event.tick, (unsigned long)v[0],
          (unsigned long)((v[1] >> 16) & 0xFFFFu),
          (unsigned long)(v[1] & 0xFFFFu), (unsigned long)v[2],
          (unsigned long)v[3], (unsigned long)v[4],
          (unsigned long)((v[5] >> 8) & 0xFFu),
          (unsigned long)(v[5] & 0xFFu), (unsigned long)v[6]);
      break;
  }
}

}  // namespace

static void AppendPathDiag(TextBuffer& out) {
  out.Append(
      "tick=%lu event=path_diag has_hdd=%lu ldr=0x%08lx buf=0x%08lx "
      "wlen=%lu src=%lu resolved=%lu first_st=0x%08lx raw=%s log=%s\n",
      GetTickCount(),
      (DWORD)(HubHasInternalHdd() ? 1u : 0u),
      g_diag_ldr,
      g_diag_buf,
      g_diag_wlen,
      g_diag_src,
      (DWORD)(g_module_path_resolved ? 1u : 0u),
      g_first_open_status,
      g_diag_raw[0] ? g_diag_raw : "none",
      g_log_path);
}

static bool TryExtractLdrPath(HANDLE handle, char* out_path, size_t cap,
                              DWORD* out_ldr, DWORD* out_buf,
                              DWORD* out_wlen, char* diag_raw,
                              size_t diag_cap) {
  if (!handle || (((uintptr_t)handle & 3u) != 0u)) return false;
  const LoaderEntryPrefix* entry = (const LoaderEntryPrefix*)handle;
  *out_ldr = (DWORD)(uintptr_t)handle;
  *out_buf = (DWORD)(uintptr_t)entry->full_name.Buffer;
  *out_wlen = (DWORD)(entry->full_name.Length / 2u);
  if (!entry->full_name.Buffer ||
      (((uintptr_t)entry->full_name.Buffer & 1u) != 0u)) {
    return false;
  }
  if (!DiagnosticsExtractUtf16Path((const uint16_t*)entry->full_name.Buffer,
                                   (size_t)entry->full_name.Length,
                                   out_path, cap)) {
    return false;
  }
  if (diag_raw && diag_cap > 0 && diag_raw[0] == '\0') {
    size_t len = strlen(out_path);
    if (len >= diag_cap) len = diag_cap - 1;
    memcpy(diag_raw, out_path, len);
    diag_raw[len] = '\0';
  }
  return DiagnosticsIsAbsoluteKernelOrDrivePath(out_path);
}

static bool ResolveLogPathFromModuleOrDir(const char* raw, bool has_filename) {
  char resolved[MAX_PATH];
  memset(resolved, 0, sizeof(resolved));
  if (!DiagnosticsFormatLogPath(raw, has_filename, resolved, sizeof(resolved)))
    return false;
  if (!SetLogPath(resolved)) return false;
  g_module_path_resolved = true;
  return true;
}

void DiagnosticsInitialize(HANDLE primary_ldr, HANDLE fallback_ldr,
                           WORD kernel_build) {
  CloseLog();
  memset(&g_ui_defer_state, 0, sizeof(g_ui_defer_state));
  memset(g_slots, 0, sizeof(g_slots));
  memset(g_raw_module_path, 0, sizeof(g_raw_module_path));
  memset(g_confirmed_log_path, 0, sizeof(g_confirmed_log_path));
  memset(g_diag_raw, 0, sizeof(g_diag_raw));
  g_has_raw_module_path = false;
  InterlockedExchange(&g_log_path_ready, 0);
  InterlockedExchange(&g_writable_path_confirmed, 0);
  g_diag_ldr = 0;
  g_diag_buf = 0;
  g_diag_wlen = 0;
  g_diag_src = 4;
  g_first_open_status = 0;
  g_first_open_recorded = false;
  g_path_diag_written = false;
  SetLogPath(DefaultFallbackLogPath());
  g_initialized = true;
  g_module_path_resolved = false;

  // Zero file I/O in DllMain: cache raw LDR path only.
  bool extracted = TryExtractLdrPath(
      primary_ldr, g_raw_module_path, sizeof(g_raw_module_path),
      &g_diag_ldr, &g_diag_buf, &g_diag_wlen,
      g_diag_raw, sizeof(g_diag_raw));
  if (extracted) {
    g_has_raw_module_path = true;
    g_diag_src = 1;
  } else if (fallback_ldr && fallback_ldr != primary_ldr) {
    DWORD fb_ldr = 0;
    DWORD fb_buf = 0;
    DWORD fb_wlen = 0;
    char fb_path[MAX_PATH];
    memset(fb_path, 0, sizeof(fb_path));
    bool fb_ok = TryExtractLdrPath(
        fallback_ldr, fb_path, sizeof(fb_path),
        &fb_ldr, &fb_buf, &fb_wlen,
        g_diag_raw, sizeof(g_diag_raw));
    if (fb_ok) {
      strcpy(g_raw_module_path, fb_path);
      g_has_raw_module_path = true;
      g_diag_ldr = fb_ldr;
      g_diag_buf = fb_buf;
      g_diag_wlen = fb_wlen;
      g_diag_src = 2;
    } else if (g_diag_ldr == 0 && fb_ldr != 0) {
      g_diag_ldr = fb_ldr;
      g_diag_buf = fb_buf;
      g_diag_wlen = fb_wlen;
    }
  }
  DWORD values[2] = {kDiagnosticSchema, kernel_build};
  Queue(kEventStartup, values, 2, 0, 0);
}

void DiagnosticsEnsureLogPathReady() {
  if (!g_initialized || !HubIsBootStorageSettled()) return;
  if (InterlockedCompareExchange(&g_log_path_ready, 1, 0) != 0) {
    while (InterlockedCompareExchange(&g_log_path_ready, 0, 0) == 1) {
      Sleep(1);
    }
    return;
  }

  bool resolved = false;
  if (g_has_raw_module_path) {
    resolved = ResolveLogPathFromModuleOrDir(g_raw_module_path, true);
  }
  if (!resolved) {
    const char* hub_dir = HubGetPluginDirNt();
    if (hub_dir && hub_dir[0]) {
      resolved = ResolveLogPathFromModuleOrDir(hub_dir, false);
      if (resolved) {
        g_diag_src = 3;
        if (g_diag_raw[0] == '\0') {
          size_t len = strlen(hub_dir);
          if (len >= sizeof(g_diag_raw)) len = sizeof(g_diag_raw) - 1;
          memcpy(g_diag_raw, hub_dir, len);
          g_diag_raw[len] = '\0';
        }
      }
    }
  }
  if (resolved) {
    strcpy(g_confirmed_log_path, g_log_path);
  } else {
    g_diag_src = 4;
  }
  InterlockedExchange(&g_log_path_ready, 2);
}

bool DiagnosticsSettingsPath(char* output, DWORD capacity) {
  const bool confirmed =
      InterlockedCompareExchange(&g_writable_path_confirmed, 0, 0) != 0;
  const bool path_ready = g_module_path_resolved || confirmed;
  const char* base_log =
      (confirmed && g_confirmed_log_path[0] != '\0') ? g_confirmed_log_path
                                                     : g_log_path;
  return DiagnosticsDeriveSettingsPath(base_log, path_ready, output, capacity);
}

void DiagnosticsObserveDevice(const UsbAudioDeviceObservation& o) {
  DWORD values[kValueCount] = {
    o.decision, (DWORD)o.add_status, o.vendor_id, o.product_id,
    o.usb_version, o.device_version, o.device_class, o.device_subclass,
    o.device_protocol, o.configuration_count, o.interface_number,
    o.alternate_setting, o.interface_class, o.interface_subclass,
    o.interface_protocol, o.endpoint_count, o.controller, o.rejection, 0, 0
  };
  Queue(kEventDevice, values, kValueCount, 0, 0);
}

void DiagnosticsConfiguration(const BYTE* descriptor, DWORD length) {
  Queue(kEventConfiguration, 0, 0, descriptor, length);
}

void DiagnosticsSelected(const AudioProfile& p, const uac::Format& f) {
  DWORD values[14] = {
    p.audio_class_version, p.configuration, p.control_interface_number,
    p.interface_number, p.alternate_setting, p.endpoint_address,
    p.endpoint_packet_size, p.feedback_endpoint_address,
    p.feedback_endpoint_packet_size, p.bytes_per_sample, f.valid_bits,
    f.sync, p.clock_source_id, p.feature_unit_id
  };
  Queue(kEventSelected, values, 14, 0, 0);
}

void DiagnosticsFailure(DWORD error, DWORD stage, DWORD request,
                        DWORD index, LONG status, DWORD received,
                        DWORD clock_error, const AudioProfile& p,
                        const uac::Format& f) {
  DWORD values[14] = {
    error, stage, request, index, (DWORD)status, received, clock_error,
    p.audio_class_version, p.interface_number, p.alternate_setting,
    p.endpoint_address, p.endpoint_packet_size, p.feedback_endpoint_address,
    f.feedback.max_packet_bytes
  };
  Queue(kEventFailure, values, 14, 0, 0);
}

void DiagnosticsStreaming() {
  DWORD values[18] = {
    UsbAudioActivationDiagnostic[13],
    UsbAudioActivationDiagnostic[14],
    UsbAudioActivationDiagnostic[12],
    UsbAudioHwVolumeApplied,
    UsbAudioCapHwVolSet,
    UsbAudioCapHwVolMax,
    UsbAudioCapHwVolCur,
    UsbAudioCapHwVolErr,
    UsbAudioActivationDiagnostic[10],
    UsbAudioCapSetupInfo & 1u,
    (UsbAudioCapSetupInfo >> 1) & 3u,
    UsbAudioActivationDiagnostic[15],
    UsbAudioCapOpenStatus,
    UsbAudioCapRateRead,
    UsbAudioHidInitInfo,
    UsbAudioCapSetupInfo >> 16,
    UsbAudioCapHwVolMin,
    UsbAudioCapHwVolInit,
  };
  Queue(kEventStreaming, values, 18, 0, 0);
}

void DiagnosticsMicDiag(DWORD cb_count, DWORD ok_pkts, DWORD zero_pkts,
                        DWORD miss_pkts, DWORD err_pkts, DWORD last_status,
                        DWORD last_len, DWORD raw_peak_l, DWORD raw_peak_r,
                        DWORD decim_peak, DWORD downmix_mode,
                        DWORD relatch_flags, DWORD hid_rx,
                        DWORD hid_vol_events, DWORD hid_last) {
  DWORD values[15] = {
    cb_count, ok_pkts, zero_pkts, miss_pkts, err_pkts, last_status,
    last_len, raw_peak_l, raw_peak_r, decim_peak, downmix_mode,
    relatch_flags, hid_rx, hid_last, hid_vol_events,
  };
  Queue(kEventMicDiag, values, 15, 0, 0);
}
void DiagnosticsDisconnected(DWORD hid_init, DWORD hid_rx,
                             DWORD hid_vol_events, DWORD hid_last,
                             DWORD hid_last_len) {
  DWORD values[5] = { hid_init, hid_rx, hid_vol_events, hid_last, hid_last_len };
  Queue(kEventDisconnected, values, 5, 0, 0);
}

void DiagnosticsBootScan(DWORD pass, DWORD tier, DWORD unrec_entries,
                         DWORD detail, DWORD attached) {
  DWORD values[5] = {pass, tier, unrec_entries, detail, attached};
  Queue(kEventBootScan, values, 5, 0, 0);
}

void DiagnosticsBootStage(const char* tag, DWORD a, DWORD b) {
  if (!tag) return;
  DWORD values[2] = {a, b};
  Queue(kEventBootStage, values, 2, tag, (DWORD)strlen(tag) + 1);
}

void DiagnosticsGuideUi(DWORD stage, DWORD status) {
  DWORD values[2] = {stage, status};
  Queue(kEventGuideUi, values, 2, 0, 0);
}

void DiagnosticsUi(const char* tag, DWORD a, DWORD b) {
  if (!tag) return;
  DWORD values[2] = {a, b};
  Queue(kEventUi, values, 2, tag, (DWORD)strlen(tag) + 1);
}

void DiagnosticsStorage(const char* tag, DWORD a, DWORD b) {
  if (!tag) return;
  DWORD values[2] = {a, b};
  Queue(kEventStorage, values, 2, tag, (DWORD)strlen(tag) + 1);
}

void DiagnosticsWorkerGap(DWORD gap_ms) {
  DWORD values[1] = {gap_ms};
  Queue(kEventWorkerGap, values, 1, 0, 0);
}

extern "C" void HubDiagnosticsXboxInput(uint32_t stage, uint32_t slot,
                                        uint32_t vid_pid, uint32_t ep_open,
                                        uint32_t rx_pkts, uint32_t tx_pkts,
                                        uint32_t gip_frames,
                                        uint32_t state_user,
                                        uint32_t last_rx_hdr,
                                        uint32_t in_errs) {
  DWORD values[10] = {
      (DWORD)stage,      (DWORD)slot,       (DWORD)vid_pid,
      (DWORD)ep_open,    (DWORD)rx_pkts,    (DWORD)tx_pkts,
      (DWORD)gip_frames, (DWORD)state_user, (DWORD)last_rx_hdr,
      (DWORD)in_errs,
  };
  Queue(kEventXboxInput, values, 10, 0, 0);
}

extern "C" void HubDiagnosticsXboxInputMatch(uint32_t call_idx,
                                             uint32_t vid_pid,
                                             uint32_t dev_info,
                                             uint32_t if_hdr0,
                                             uint32_t if_hdr1,
                                             uint32_t match_reason,
                                             uint32_t flags_extra) {
  DWORD values[7] = {
      (DWORD)call_idx,     (DWORD)vid_pid,      (DWORD)dev_info,
      (DWORD)if_hdr0,      (DWORD)if_hdr1,      (DWORD)match_reason,
      (DWORD)flags_extra,
  };
  Queue(kEventXboxInputMatch, values, 7, 0, 0);
}

static bool HasPendingEvents() {
  if (g_dropped != 0) return true;
  for (unsigned index = 0; index < kEventSlots; ++index) {
    if (g_slots[index].state == 1) return true;
  }
  return false;
}

static void FlushPendingUnderLock(bool try_lock_only) {
  if (try_lock_only) {
    if (!HasPendingEvents()) return;
    // Never block behind the settings save: the notification thread also feeds
    // audio notifications and Guide UI installation.
    if (!StorageTryLock()) return;
  } else {
    StorageLock();
    if (HubIsUnloading() || StorageIsUiActive() || !HasPendingEvents()) {
      CloseLog();
      StorageUnlock();
      return;
    }
  }
  DWORD started = GetTickCount();
  RotateIfNeeded();
  HANDLE file = OpenAppend();
  if (file == INVALID_HANDLE_VALUE) {
    if (!g_first_open_recorded) {
      g_first_open_status = HubGetLastNtStatus();
      g_first_open_recorded = true;
    }
    static const char* const kLogFallbacks[] = {
      "Usb:\\Plugins\\usb_audio360.log",
      "\\System??\\Usb:\\Plugins\\usb_audio360.log",
      "\\Device\\Mass0\\Plugins\\usb_audio360.log",
      "\\Device\\Mass1\\Plugins\\usb_audio360.log",
      "\\Device\\Mass2\\Plugins\\usb_audio360.log",
      "\\Device\\Mass3\\Plugins\\usb_audio360.log",
      "Usb:\\usb_audio360.log",
      "\\System??\\Usb:\\usb_audio360.log",
      "\\Device\\Mass0\\usb_audio360.log",
      "\\Device\\Mass1\\usb_audio360.log",
      "\\Device\\Mass2\\usb_audio360.log",
      "\\Device\\Mass3\\usb_audio360.log",
      "Hdd:\\Plugins\\usb_audio360.log",
      "Hdd:\\usb_audio360.log",
    };
    const size_t fb_count = sizeof(kLogFallbacks) / sizeof(kLogFallbacks[0]);
    for (size_t i = 0; i < fb_count && file == INVALID_HANDLE_VALUE; ++i) {
      if (!HubHasInternalHdd() && strncmp(kLogFallbacks[i], "Hdd:", 4) == 0) {
        continue;
      }
      if (strcmp(g_log_path, kLogFallbacks[i]) != 0) {
        SetLogPath(kLogFallbacks[i]);
        RotateIfNeeded();
        file = OpenAppend();
        if (file != INVALID_HANDLE_VALUE) {
          g_diag_src = 4;
        }
      }
    }
  } else if (!g_first_open_recorded) {
    g_first_open_status = 0u;
    g_first_open_recorded = true;
  }
  if (file == INVALID_HANDLE_VALUE) {
    StorageUnlock();
    return;
  }
  if (DiagnosticsIsAbsoluteKernelOrDrivePath(g_log_path)) {
    strcpy(g_confirmed_log_path, g_log_path);
    InterlockedExchange(&g_writable_path_confirmed, 1);
  }

  TextBuffer out(g_write_buffer, sizeof(g_write_buffer));
  LONG dropped = InterlockedExchange(&g_dropped, 0);
  if (dropped)
    out.Append("tick=%lu event=queue-overflow dropped=%ld\n",
               GetTickCount(), dropped);
  unsigned consumed[kEventSlots];
  unsigned consumed_count = 0;
  const bool emit_path_diag_this_flush = !g_path_diag_written;
  bool path_diag_emitted = false;
  for (unsigned index = 0; index < kEventSlots; ++index) {
    Slot& slot = g_slots[index];
    if (InterlockedCompareExchange(&slot.state, -2, 1) != 1) continue;
    size_t before = out.length;
    WriteEvent(out, slot.event);
    if (emit_path_diag_this_flush && !path_diag_emitted &&
        slot.event.type == kEventStartup && !out.overflow) {
      AppendPathDiag(out);
      if (!out.overflow) path_diag_emitted = true;
    }
    if (out.overflow) {
      // Leave the slot pending so the next tick writes it cleanly instead of
      // truncating an event mid-line.
      out.length = before;
      out.overflow = false;
      InterlockedExchange(&slot.state, 1);
      break;
    }
    consumed[consumed_count++] = index;
  }
  if (emit_path_diag_this_flush && !path_diag_emitted && !out.overflow) {
    size_t before = out.length;
    AppendPathDiag(out);
    if (out.overflow) {
      out.length = before;
      out.overflow = false;
    } else {
      path_diag_emitted = true;
    }
  }
  DWORD written = 0;
  bool wrote = true;
  if (out.length) {
    wrote = WriteFile(file, g_write_buffer, (DWORD)out.length, &written, NULL) != FALSE;
  }
  if (wrote) {
    if (path_diag_emitted) g_path_diag_written = true;
    for (unsigned i = 0; i < consumed_count; ++i)
      InterlockedExchange(&g_slots[consumed[i]].state, 0);
  } else {
    for (unsigned i = 0; i < consumed_count; ++i)
      InterlockedExchange(&g_slots[consumed[i]].state, 1);
  }
  CloseLog();
  StorageUnlock();
  DWORD elapsed = GetTickCount() - started;
  if (elapsed >= 1000u || !wrote)
    DiagnosticsStorage("log-write", elapsed, wrote ? written : 0xffffffffu);
}

void DiagnosticsFlushBootNow(void) {
  if (!g_initialized || !HubIsBootStorageSettled() || StorageIsUiActive() ||
      HubIsUnloading()) {
    return;
  }
  DiagnosticsEnsureLogPathReady();
  FlushPendingUnderLock(false);
}

extern "C" void HubDiagnosticsBootStage(const char* tag, uint32_t a,
                                        uint32_t b) {
  DiagnosticsBootStage(tag, (DWORD)a, (DWORD)b);
}

extern "C" void HubDiagnosticsFlushNow(void) {
  DiagnosticsFlushBootNow();
}

void DiagnosticsTick() {
  if (!g_initialized || !HubIsBootStorageSettled()) return;
  DiagnosticsEnsureLogPathReady();
  const DWORD ui_now = GetTickCount();
  if (StorageShouldDeferForUi(&g_ui_defer_state, StorageIsUiActive(), ui_now,
                              NULL)) {
    if (g_log_file != INVALID_HANDLE_VALUE && StorageTryLock()) {
      CloseLog();
      StorageUnlock();
    }
    return;
  }
  FlushPendingUnderLock(true);
}
