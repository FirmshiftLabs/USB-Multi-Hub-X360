// SPDX-License-Identifier: GPL-3.0-or-later
#include "diagnostics.h"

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
extern "C" volatile DWORD UsbAudioCapHwVolErr;
extern "C" volatile DWORD UsbAudioCapSetupInfo;
extern "C" volatile DWORD UsbAudioCapOpenStatus;
extern "C" volatile DWORD UsbAudioCapRateRead;
extern "C" volatile DWORD UsbAudioHidInitInfo;

namespace {

const DWORD kDiagnosticSchema = 1;
const DWORD kMaximumLogBytes = 256 * 1024;
const unsigned kEventSlots = 16;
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
// Kept open while Guide UI is active so scene transitions avoid create/close
// traffic on the volume; closed after each batch outside the Guide.
static HANDLE g_log_file = INVALID_HANDLE_VALUE;
static bool g_initialized = false;
static bool g_module_path_resolved = false;
static const char kFallbackLogPath[] = "\\Device\\Mass0\\Plugins\\usb_audio360.log";
static const char kDiagnosticDrive[] = "UsbAudio360:";
static const char kDiagnosticLink[] = "\\System??\\UsbAudio360:";

struct DevicePathAlias {
  const char* device;
  const char* drive;
};

static const DevicePathAlias kDevicePathAliases[] = {
  {"\\Device\\Mass0", "Usb:"},
  {"\\Device\\Harddisk0\\Partition1", "Hdd:"},
  {"\\Device\\BuiltInMuSfc", "OnBoardMU:"},
  {"\\Device\\Mu0", "MemUnit0:"},
  {"\\Device\\Mu1", "MemUnit1:"},
};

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
          "\n=== USB Multi-Hub (USB Audio) diagnostics schema=%lu kernel=%lu tick=%lu ===\n",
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
          "uac1_fb=%lu cap_sup=%lu cap_fb=%lu cap_setup_err=0x%08lx cap_open_st=0x%08lx cap_rate=%lu hid_init=0x%lx cap_pre_ok=%lu\n",
          event.tick, v[0], v[1], v[3], v[2], v[4], v[5], v[6], v[7],
          v[8], v[9], v[10], v[11], v[12], v[13], v[14], v[15]);
      break;
    case kEventMicDiag:
      out.Append(
          "tick=%lu event=mic_diag cb=%lu ok_pkts=%lu zero_pkts=%lu "
          "miss_pkts=%lu err_pkts=%lu last_st=0x%08lx last_len=%lu "
          "peak_l=%lu peak_r=%lu decim_peak=%lu downmix=%lu relatch=%lu hid_rx=%lu hid_last=0x%08lx\n",
          event.tick, v[0], v[1], v[2], v[3], v[4], v[5], v[6],
          v[7], v[8], v[9], v[10], v[11], v[12], v[13]);
      break;
    case kEventDisconnected:
      out.Append("tick=%lu event=disconnected\n", event.tick);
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
  }
}

}  // namespace

void DiagnosticsInitialize(HANDLE module, WORD kernel_build) {
  memset(g_slots, 0, sizeof(g_slots));
  SetLogPath(kFallbackLogPath);
  g_initialized = true;
  const LoaderEntryPrefix* entry = (const LoaderEntryPrefix*)module;
  if (entry && entry->full_name.Buffer && entry->full_name.Length &&
      !(entry->full_name.Length & 1) &&
      entry->full_name.Length <=
          (sizeof(g_log_path) - 1) * sizeof(WCHAR)) {
    char loaded_path[MAX_PATH];
    memset(loaded_path, 0, sizeof(loaded_path));
    DWORD length = entry->full_name.Length / sizeof(WCHAR);
    bool ascii = true;
    for (DWORD index = 0; index < length; ++index) {
      WCHAR value = entry->full_name.Buffer[index];
      if (value > 0x7f) {
        ascii = false;
        break;
      }
      loaded_path[index] = (char)value;
    }
    if (ascii) {
      loaded_path[length] = 0;
      const char* source = loaded_path;
      const char* prefix = 0;
      char device_root[MAX_PATH];
      memset(device_root, 0, sizeof(device_root));
      for (unsigned index = 0;
           index < sizeof(kDevicePathAliases) / sizeof(kDevicePathAliases[0]);
           ++index) {
        size_t device_length = strlen(kDevicePathAliases[index].device);
        if (strncmp(loaded_path, kDevicePathAliases[index].device,
                    device_length) == 0 &&
            (loaded_path[device_length] == '\\' ||
             loaded_path[device_length] == '/' ||
             loaded_path[device_length] == 0)) {
          if (device_length + 2 <= sizeof(device_root)) {
            memcpy(device_root, loaded_path, device_length);
            device_root[device_length] = '\\';
            ANSI_STRING link;
            ANSI_STRING device;
            RtlInitAnsiString(&link, kDiagnosticLink);
            RtlInitAnsiString(&device, device_root);
            ObCreateSymbolicLink(&link, &device);
            prefix = kDiagnosticDrive;
          } else {
            prefix = kDevicePathAliases[index].drive;
          }
          source = loaded_path + device_length;
          break;
        }
      }
      char resolved[MAX_PATH];
      memset(resolved, 0, sizeof(resolved));
      size_t prefix_length = prefix ? strlen(prefix) : 0;
      if (prefix_length + strlen(source) + 1 <= sizeof(resolved)) {
        if (prefix) strcpy(resolved, prefix);
        strcat(resolved, source);
        char* separator = 0;
        for (char* cursor = resolved; *cursor; ++cursor)
          if (*cursor == '\\' || *cursor == '/') separator = cursor;
        const char log_name[] = "usb_audio360.log";
        if (separator) {
          separator[1] = 0;
          if (strlen(resolved) + sizeof(log_name) <= sizeof(resolved)) {
            strcat(resolved, log_name);
            SetLogPath(resolved);
            g_module_path_resolved = true;
          }
        }
      }
    }
  }
  DWORD values[2] = {kDiagnosticSchema, kernel_build};
  Queue(kEventStartup, values, 2, 0, 0);
}

bool DiagnosticsSettingsPath(char* output, DWORD capacity) {
  if (!output || !g_module_path_resolved) return false;
  size_t length = strlen(g_log_path);
  if (length < 4 || length + 5 > capacity) return false;
  memcpy(output, g_log_path, length + 1);
  strcpy(output + length - 4, ".ini");
  return true;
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
  DWORD values[16] = {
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
  };
  Queue(kEventStreaming, values, 16, 0, 0);
}

void DiagnosticsMicDiag(DWORD cb_count, DWORD ok_pkts, DWORD zero_pkts,
                        DWORD miss_pkts, DWORD err_pkts, DWORD last_status,
                        DWORD last_len, DWORD raw_peak_l, DWORD raw_peak_r,
                        DWORD decim_peak, DWORD downmix_mode,
                        DWORD relatch_flags, DWORD hid_rx, DWORD hid_last) {
  DWORD values[14] = {
    cb_count, ok_pkts, zero_pkts, miss_pkts, err_pkts, last_status,
    last_len, raw_peak_l, raw_peak_r, decim_peak, downmix_mode,
    relatch_flags, hid_rx, hid_last,
  };
  Queue(kEventMicDiag, values, 14, 0, 0);
}
void DiagnosticsDisconnected() { Queue(kEventDisconnected, 0, 0, 0, 0); }

void DiagnosticsBootScan(DWORD pass, DWORD tier, DWORD unrec_entries,
                         DWORD detail, DWORD attached) {
  DWORD values[5] = {pass, tier, unrec_entries, detail, attached};
  Queue(kEventBootScan, values, 5, 0, 0);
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

void DiagnosticsTick() {
  if (!g_initialized) return;
  bool pending = g_dropped != 0;
  for (unsigned index = 0; !pending && index < kEventSlots; ++index)
    pending = g_slots[index].state == 1;
  if (!pending) return;

  // Never block behind the settings save: the notification thread also feeds
  // audio notifications and Guide UI installation.
  if (!StorageTryLock()) return;
  DWORD started = GetTickCount();
  RotateIfNeeded();
  HANDLE file = OpenAppend();
  if (file == INVALID_HANDLE_VALUE && strcmp(g_log_path, kFallbackLogPath) != 0) {
    SetLogPath(kFallbackLogPath);
    RotateIfNeeded();
    file = OpenAppend();
  }
  if (file == INVALID_HANDLE_VALUE) {
    StorageUnlock();
    return;
  }

  TextBuffer out(g_write_buffer, sizeof(g_write_buffer));
  LONG dropped = InterlockedExchange(&g_dropped, 0);
  if (dropped)
    out.Append("tick=%lu event=queue-overflow dropped=%ld\n",
               GetTickCount(), dropped);
  unsigned consumed[kEventSlots];
  unsigned consumed_count = 0;
  for (unsigned index = 0; index < kEventSlots; ++index) {
    Slot& slot = g_slots[index];
    if (InterlockedCompareExchange(&slot.state, -2, 1) != 1) continue;
    size_t before = out.length;
    WriteEvent(out, slot.event);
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
  DWORD written = 0;
  bool wrote = true;
  if (out.length) {
    SetFilePointer(file, 0, NULL, FILE_END);
    wrote = WriteFile(file, g_write_buffer, (DWORD)out.length, &written, NULL) != FALSE;
  }
  if (wrote) {
    for (unsigned i = 0; i < consumed_count; ++i)
      InterlockedExchange(&g_slots[consumed[i]].state, 0);
  } else {
    for (unsigned i = 0; i < consumed_count; ++i)
      InterlockedExchange(&g_slots[consumed[i]].state, 1);
    CloseLog();
  }
  if (!StorageIsUiActive()) CloseLog();
  StorageUnlock();
  DWORD elapsed = GetTickCount() - started;
  if (elapsed >= 1000u || !wrote)
    DiagnosticsStorage("log-write", elapsed, wrote ? written : 0xffffffffu);
}
