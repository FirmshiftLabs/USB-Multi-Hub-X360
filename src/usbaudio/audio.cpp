// SPDX-License-Identifier: GPL-3.0-or-later
#include "audio.h"
#include "settings.h"
#include "hub_coordinator.h"
#include "hub_config.h"
#include "diagnostics.h"
#include "downmix_51.h"
#include "xbox_usb_transport.h"
#include "cleanup_lifecycle.h"
#include "isoch_result.h"
#include "stream_test_budget.h"
#include "feedback_pacer.h"
#include "control_deadline.h"
#include "test_tone.h"
#include "pcm_packet.h"
#include "playback_pacer.h"
#include "playback_profile.h"
#include "capture_profile.h"
#include "mic_pcm.h"
#include "mic_gain.h"
#include "mic_test.h"
#include "usb_strings.h"
#include "mic_packet_policy.h"
#include "uac_clock.h"
#include "uac_descriptors.h"
#include "uac_setup_policy.h"
#include "hid_volume.h"

#include <stddef.h>
#include <string.h>
#if USB_AUDIO360_DEBUG_API
#include "debug_command.h"
#endif

extern "C" void ua_thunk_mec_render_capture(void);
extern "C" void ua_thunk_control_urb_complete(void);
extern "C" void ua_thunk_feedback_urb_complete(void);
extern "C" void ua_thunk_isoch_urb_complete(void);
extern "C" void ua_thunk_mic_urb_complete(void);
extern "C" void ua_thunk_hid_urb_complete(void);

// Release builds stream captured system PCM. Debug builds open the same
// descriptor-selected endpoints, then wait for bounded mailbox smoke tests.
#ifndef USB_AUDIO360_TEST_STAGE
#if USB_AUDIO360_DEBUG_API
#define USB_AUDIO360_TEST_STAGE 5
#else
#define USB_AUDIO360_TEST_STAGE 0
#endif
#endif

extern "C" volatile DWORD UsbAudioDiagnostic[64] = {0};
extern "C" volatile DWORD UsbAudioControlDiagnostic[16] = {0};
extern "C" volatile DWORD UsbAudioToneDiagnostic[16] = {0};
extern "C" volatile DWORD UsbAudioActivationDiagnostic[16] = {0};
extern "C" volatile DWORD UsbAudioHwVolumeApplied = 0;
extern "C" volatile DWORD UsbAudioCapHwVolSet = 0;
extern "C" volatile DWORD UsbAudioCapHwVolMax = 0;
extern "C" volatile DWORD UsbAudioCapHwVolCur = 0;
extern "C" volatile DWORD UsbAudioCapHwVolMin = 0;
extern "C" volatile DWORD UsbAudioCapHwVolInit = 0;
extern "C" volatile DWORD UsbAudioCapHwVolErr = 0;
extern "C" volatile DWORD UsbAudioCapSetupInfo = 0;
extern "C" volatile DWORD UsbAudioCapOpenStatus = 0;
extern "C" volatile DWORD UsbAudioCapRateRead = 0;
extern "C" volatile DWORD UsbAudioHidInitInfo = 0;
extern "C" volatile DWORD UsbAudioCleanupDiagnostic[16] = {0};
// First 32 setup requests, eight words each; never wraps or owns USB storage.
extern "C" volatile DWORD UsbAudioSetupTrace[256] = {0};
#if USB_AUDIO360_DEBUG_API
// ABI: magic, version, build, command, acknowledgement, result, run, stopped,
// followed by pointers to main/control/tone/activation/trace diagnostics.
extern "C" volatile DWORD UsbAudioDebugMailbox[16] = {0};
#endif

namespace {

const int kIsochRingDepth = 2;
const int kIsochPacketCount = 4;
const int kFramesPerUsbPacket = 48;
const int kChannels = 2;
const int kMaxBytesPerSample = 4;
const int kMaxFramesPerUsbPacket = 49;
const int kMaxPacketBytes =
    kMaxFramesPerUsbPacket * kChannels * kMaxBytesPerSample;
const int kMaxBatchBytes = kMaxPacketBytes * kIsochPacketCount;
const int kIsochBufferStride = (kMaxBatchBytes + 127) & ~127;
// Descriptor-sized feedback reads; two independent batches keep the endpoint
// queued while the audio worker processes completions.
const int kFeedbackTransferBytes = 4;
const int kFeedbackPacketCount = 4;
const int kFeedbackRingDepth = 2;
const int kPcmRingFrames = 4096;
const int kPcmTargetFrames = 768;
// 64 ms at 16 kHz: enough to absorb title scheduling jitter without allowing
// a newly opened voice client to start with a quarter-second of stale audio.
const int kMicRingSamples = 1024;
// XHV submits microphone reads in bursts. Keep enough pending requests to
// bridge those bursts without failing packets back into its microphone proxy.
const int kVoicePacketDepth = 64;
const DWORD kVoiceSessionIdleMs = 1000;
const DWORD kVoicePacketPending = 0x103;
const DWORD kVoicePacketFailure = 0xc0000001;
const int kMicPacketCount = 4;
const int kMicRingDepth = 2;
const int kMicMaxPacketBytes = 1023;
const int kMicBufferStride =
    (kMicPacketCount * kMicMaxPacketBytes + 127) & ~127;
const int kVolumeFeedbackSamples = 1440;
const DWORD kRemovalSettleMs = 1000;
const DWORD kRearmRetryMs = 250;
const DWORD kRearmDeadlineMs = 5000;
const DWORD kNotifyTypeCustom = 80;

const SHORT kVolumeFeedbackWave[48] = {
     0,  157,  311,  459,  600,  731,  849,  952,
  1039, 1109, 1159, 1190, 1200, 1190, 1159, 1109,
  1039,  952,  849,  731,  600,  459,  311,  157,
     0, -157, -311, -459, -600, -731, -849, -952,
 -1039,-1109,-1159,-1190,-1200,-1190,-1159,-1109,
 -1039, -952, -849, -731, -600, -459, -311, -157
};

enum NotificationEvent {
  kNotificationNone = 0,
  kNotificationConnected = 1,
  kNotificationDisconnected = 2,
};

struct UsbTrb {
  DWORD endpoint;
  DWORD callback;
  DWORD saved_endpoint;
  BYTE padding[4];
  BYTE flags;
  BYTE controller_index;
  BYTE pad2;
  BYTE endpoint_index;
  void* buffer;
  DWORD length;
};

struct UsbIsochTrb {
  DWORD endpoint;
  DWORD callback;
  DWORD saved_endpoint;
  BYTE padding[4];
  void* buffer;
  DWORD length;
  BYTE packet_count;
  BYTE controller_index;
  BYTE pad2;
  BYTE endpoint_index;
};

struct UsbPacket {
  BYTE request_type;
  BYTE request;
  WORD value;
  WORD index;
  WORD length;
};

struct UsbControlTrb {
  UsbTrb trb;
  DWORD actual_length;  // OHCI writes completed data bytes at TRB + 0x1c.
  UsbPacket packet;
};
typedef char ControlActualOffset[offsetof(UsbControlTrb, actual_length) == 0x1c ? 1 : -1];
typedef char ControlSetupOffset[offsetof(UsbControlTrb, packet) == 0x20 ? 1 : -1];
typedef char IsochBufferOffset[offsetof(UsbIsochTrb, buffer) == 0x10 ? 1 : -1];

struct RenderMecClient {
  DWORD callback;
  DWORD context;
};

struct __declspec(align(128)) RenderCaptureBuffer {
  float samples[6 * 256];
};

typedef LONG (*RegisterMecFn)(RenderMecClient*, void**);
typedef LONG (*CaptureRenderFrameFn)(void*, float*);
typedef DWORD (*NotifyQueueUiFn)(DWORD, DWORD, DWORD, LPCWSTR, PVOID);

static const AudioHostApi* g_api = 0;
static void* g_last_handle = 0;
static volatile LONG g_started = 0;
static volatile LONG g_control_pending = 0;
static volatile LONG g_streaming = 0;
static volatile LONG g_stopping = 0;
static volatile LONG g_bridge_started = 0;
static volatile LONG g_notification_event = kNotificationNone;
static volatile LONG g_notification_shown = 0;
static volatile LONG g_diagnostic_streaming = 0;
static usb_mic::LiveMonitor g_mic_test;
static volatile LONG g_mic_test_lock = 0;
static volatile LONG g_mic_test_command = 0;
static volatile LONG g_mic_test_status = 0;
static volatile LONG g_mic_test_peak = 0;
static volatile LONG g_mic_peak_clipped = 0;
static volatile LONG g_mic_peak_time = 0;
static volatile LONG g_mic_test_heartbeat = 0;

// Never wait for another callback. The short try-lock protects only test
// indices and samples, not USB or game voice state. UI start resets indices;
// recording and playback of samples are performed only by audio callbacks.
static bool BeginMicTestAccess() {
  if (InterlockedCompareExchange(&g_mic_test_lock, 1, 0)) return false;
  LONG command = InterlockedExchange(&g_mic_test_command, 0);
  DWORD now = GetTickCount();
  if (command == 2 || !AudioMicrophoneAvailable() || AudioIsMicrophoneMuted() ||
      (LONG)(now - (DWORD)InterlockedCompareExchange(&g_mic_test_heartbeat, 0, 0)) > 1000)
    g_mic_test.Stop();
  return true;
}

static void EndMicTestAccess() {
  InterlockedExchange(&g_mic_test_status, g_mic_test.phase());
  InterlockedExchange(&g_mic_test_lock, 0);
}
static volatile LONG g_volume_feedback_pending = 0;
static volatile LONG g_rearm_pending = 0;
static volatile LONG g_mic_active = 0;
static volatile LONG g_mic_healthy = 0;
static volatile LONG g_mic_write = 0;
static volatile LONG g_mic_read = 0;
static volatile LONG g_mic_busy[kMicRingDepth];
static usb_transport::RearmSchedule g_rearm_schedule = {0u, 0u, 0u, false};
static volatile LONG g_isoch_slot_busy[kIsochRingDepth];
static volatile LONG g_pcm_write = 0;
static volatile LONG g_pcm_read = 0;
static volatile LONG g_feedback_busy[kFeedbackRingDepth];
static uac::PlaybackPacer g_playback_pacer;
static void* g_io_handle = 0;
static uac::Format g_format;
static uac::Format g_capture_format;
// ResetDeviceState and SelectProfile run on the audio worker and are the
// snapshot's only writers. Removal callbacks publish a separate atomic flag
// so they cannot overlap a write and make an odd sequence appear even.
static AudioDeviceInfo g_device_info;
static volatile LONG g_device_info_sequence = 0;
static volatile LONG g_device_info_removed = 0;
static usb_mic::Decimator48To16 g_mic_decimator;
static usb_mic::StereoToMonoDownmixer g_mic_downmixer;
static bool g_capture_supported = false;
static DWORD g_capture_rate_hz = 48000u;
static uac::ClockSetup g_clock;
static uac::ClockRequest g_clock_request;
static volatile LONG g_control_done = 0;
static LONG g_control_status = 0;
static DWORD g_control_issued = 0;
static DWORD g_control_deadline = 1000;
static volatile LONG g_control_completed_at = 0;
enum SetupStage { kHeader, kDescriptor, kConfiguration, kInactive,
                  kClock, kUac1Rate, kUnmute, kActive, kFinished, kOpening,
                  kReadMute, kReadVolume, kVerifyInterface, kVerifyClock,
                  kVerifyMute, kVerifyVolume, kUac1FallbackInactive,
                  kUac1FallbackRate, kCaptureActive, kCaptureRate,
                  kVerifyCapture, kNameLanguage, kNameProduct, kNameManufacturer,
                  kHwUnmute, kHwVolumeRange, kHwVolumeSet,
                  kCaptureInactive, kCaptureFallbackInactive, kCaptureFallbackRate,
                  kCapturePreRate, kVerifyCaptureRate,
                  kHidSetIdle, kHidReportDesc,
                  kHwMuteCur, kHwVolumeCur, kHwVolumeMin,
                  kCaptureWarmup, kCaptureRelatchInactive,
                  kCaptureRelatchActive, kCaptureRelatchRate };
enum HwControlKind { kHwOpUnmute = 1, kHwOpMaxVolume = 2 };
struct HwControlOp { BYTE kind, unit_id, channel, control_if, is_capture; };
static HwControlOp g_hw_ops[32];
static unsigned g_hw_op_count = 0;
static unsigned g_hw_op_index = 0;
static bool g_hw_capture_phase = false;
static bool g_hw_controls_done = false;
static BYTE g_hw_active_unit = 0;
static BYTE g_hw_active_channel = 0;
static BYTE g_hw_active_control_if = 0;
static BYTE g_hw_active_is_capture = 0;
static WORD g_hw_raw_min = 0;
static WORD g_hw_raw_cur = 0;
static bool g_hw_have_min = false;
static bool g_hw_have_cur = false;
static uac::HidInterfaceInfo g_hid_interfaces[uac::kMaxSiblingHidInterfaces];
static unsigned g_hid_count = 0;
static unsigned g_hid_index = 0;
static bool g_has_xinput_interface = false;
static volatile LONG g_hid_active = 0;
static volatile LONG g_hid_busy = 0;
static WORD g_hid_max_packet = 0;
static DWORD g_hid_rx_count = 0;
static DWORD g_hid_last_report = 0;
static DWORD g_hid_last_rx_len = 0;
static unsigned g_hid_open_index = 0;
static unsigned g_hid_best_score = 0;
static hid_volume::ReportMap g_hid_volume_map = {};
static hid_volume::Policy g_hid_volume_policy = {};
static BYTE g_hid_dpc_held_mask = 0;
static volatile LONG g_hid_held_mask = 0;
static volatile LONG g_hid_press_latch = 0;
static volatile LONG g_hid_vol_events = 0;

static void UpdateHidInitInfoBits(DWORD clear_mask, DWORD set_bits) {
  volatile LONG* target = (volatile LONG*)&UsbAudioHidInitInfo;
  LONG cur = InterlockedCompareExchange(target, 0, 0);
  for (unsigned attempt = 0; attempt < 16u; ++attempt) {
    LONG next = (LONG)((((DWORD)cur) & ~clear_mask) | set_bits);
    LONG actual = InterlockedCompareExchange(target, next, cur);
    if (actual == cur) return;
    cur = actual;
  }
}

static void OrAtomicMask(volatile LONG* target, LONG bits) {
  if (!bits) return;
  LONG cur = InterlockedCompareExchange(target, 0, 0);
  for (unsigned attempt = 0; attempt < 16u; ++attempt) {
    LONG next = cur | bits;
    if (next == cur) return;
    LONG actual = InterlockedCompareExchange(target, next, cur);
    if (actual == cur) return;
    cur = actual;
  }
}
static WORD g_name_language = 0;
static bool g_names_started = false, g_names_abandoned = false;
static BYTE g_read_feature_id = 0;
static BYTE g_read_feature_controls = 0;
static bool g_uac1_rate_programmed = false;
static bool g_uac1_rate_fallback = false;
static bool g_capture_rate_programmed = false;
static bool g_capture_rate_fallback = false;
static bool g_capture_first_flow = false;
static DWORD g_capture_warmup_started = 0;
static bool g_mic_watch_sampled = false;
static DWORD g_mic_watch_baseline = 0;
static BYTE g_capture_relatch_count = 0;
static DWORD g_mic_stall_ok_base = 0;
static DWORD g_mic_stall_zero_base = 0;
static DWORD g_last_relatch_tick = 0;
static DWORD g_mic_cb_count = 0;
static DWORD g_mic_ok_pkts = 0;
static DWORD g_mic_zero_pkts = 0;
static DWORD g_mic_miss_pkts = 0;
static DWORD g_mic_err_pkts = 0;
static DWORD g_mic_last_status = 0;
static DWORD g_mic_last_len = 0;
static DWORD g_mic_raw_peak_l = 0;
static DWORD g_mic_raw_peak_r = 0;
static DWORD g_mic_decim_peak = 0;
static DWORD g_mic_diag_since = 0;
static bool g_mic_diag_logged = false;
static SetupStage g_setup_stage = kHeader;
static DWORD g_endpoint_phase_time = 0;
static int g_endpoint_phase = 0;
const DWORD kStreamTestDurationMs = 2000;
static usb_transport::StreamTestBudget g_test_budget(kStreamTestDurationMs, 1024);
static uac::FeedbackPacer g_test_pacer;
static unsigned g_test_tone_frame = 0;
static DWORD g_test_started = 0;
static DWORD g_test_drain_started = 0;
static DWORD g_test_duration = kStreamTestDurationMs;
static volatile LONG g_test_cancelled = 0;
#if USB_AUDIO360_DEBUG_API
static volatile LONG g_debug_mailbox = 0; // 0=free, 1=writer, 2=ready, 3=worker.
static usb_debug::Request g_debug_request;
static volatile LONG g_debug_result = 0; // 0=none, 1=accepted, 2=started, -1=rejected.
static volatile LONG g_debug_run = 0;
static bool g_debug_silent = false;
static bool g_debug_controls = false;
#endif
static bool SubmitBoundedSlot(unsigned direction, int slot);
static bool SubmitContinuousSlot(unsigned direction, int slot);
static void ActivateInterface();
static void ActivateCaptureInterface();
static void StartPreStreamHwControls();
static void IssueNextHwControlOrContinue();

// DPC-owned diagnostic: 1-based completion ordinal and 0-based packet index.
// Zero means no miss. Retain first/last locations, not just aggregate counts.
static void RecordMiss(unsigned direction, unsigned packet) {
  DWORD batch = UsbAudioDiagnostic[direction ? 13 : 15];
  DWORD location = (batch << 3) | packet;
  if (!UsbAudioDiagnostic[16 + direction])
    UsbAudioDiagnostic[16 + direction] = location;
  UsbAudioDiagnostic[18 + direction] = location;
}

// Allocate all OHCI USB TRBs/DMA buffers and MEC client storage in 4 KB
// page-safe Non-Paged Pool (0x8xxxxxxx) so USB transfers never cross 4 KB
// virtual page boundaries in 0x915xxxxx SynthXEX image space.
struct UsbAudioDmaStorage {
  // Page 0 (0x0000..0x0FFF): TRBs, packet length tables, control/descriptor/feedback buffers.
  UsbControlTrb control;
  UsbIsochTrb isoch[kIsochRingDepth];
  UsbIsochTrb feedback_isoch[kFeedbackRingDepth];
  UsbIsochTrb mic_isoch[kMicRingDepth];
  UsbTrb hid_trb;
  WORD packet_lengths[kIsochRingDepth][kIsochPacketCount];
  WORD feedback_packet_lengths[kFeedbackRingDepth][kFeedbackPacketCount];
  WORD mic_packet_lengths[kMicRingDepth][kMicPacketCount];
  BYTE sample_rate[16];
  BYTE unmuted_pad[16];
  __declspec(align(128)) BYTE feedback_packets[kFeedbackRingDepth][128];
  __declspec(align(128)) BYTE control_data[256];
  __declspec(align(128)) BYTE name_descriptor[256];
  __declspec(align(128)) BYTE hid_packet[128];
  __declspec(align(1024)) BYTE configuration_descriptor[0x400];

  // Page 1 (0x1000..0x1FFF): two 0x680B playback isoch buffers at [0x1000..0x17FF] and [0x1800..0x1FFF].
  __declspec(align(4096)) BYTE usb_packets[kIsochRingDepth][0x800];

  // Pages 2-3 (0x2000..0x3FFF): two 4096B mic isoch buffers, one page each.
  __declspec(align(4096)) BYTE mic_packets[kMicRingDepth][kMicBufferStride];

  // Page 4+ (0x4000..): render capture MEC client & frame buffer in 0x8xxxxxxx pool.
  __declspec(align(4096)) RenderMecClient mec_client;
  __declspec(align(128)) RenderCaptureBuffer render_frame;
};

#ifndef HUB_HOST_BUILD
typedef char HubCheckDmaPage0Fits[
    (offsetof(UsbAudioDmaStorage, configuration_descriptor) + 0x400u <= 0x1000u) ? 1 : -1];
typedef char HubCheckDmaUsbPacketsPage1[
    offsetof(UsbAudioDmaStorage, usb_packets) == 0x1000u ? 1 : -1];
typedef char HubCheckDmaMicPacketsPage2[
    offsetof(UsbAudioDmaStorage, mic_packets) == 0x2000u ? 1 : -1];
#endif

static UsbAudioDmaStorage* g_dma = 0;
static void FlushDmaRange(const void* ptr, DWORD bytes);
static void InvalidateDmaRange(const void* ptr, DWORD bytes);

static bool EnsureDmaStorage() {
  if (g_dma) return true;
#ifdef HUB_HOST_BUILD
  static UsbAudioDmaStorage g_host_dma;
  g_dma = &g_host_dma;
#else
  PVOID raw = ExAllocatePool((DWORD)(sizeof(UsbAudioDmaStorage) + 0x1000u));
  if (!raw) return false;
  uintptr_t aligned = ((uintptr_t)raw + 0xFFFu) & ~(uintptr_t)0xFFFu;
  g_dma = (UsbAudioDmaStorage*)aligned;
#endif
  memset(g_dma, 0, sizeof(*g_dma));
  g_dma->sample_rate[0] = 0x80;
  g_dma->sample_rate[1] = 0xBB;
  g_dma->sample_rate[2] = 0x00;
  FlushDmaRange(g_dma->sample_rate, 3);
  g_dma->sample_rate[8] = 0x80;
  g_dma->sample_rate[9] = 0xBB;
  g_dma->sample_rate[10] = 0x00;
  FlushDmaRange(&g_dma->sample_rate[8], 3);
  FlushDmaRange(&g_dma->unmuted_pad[0], 1);
  return true;
}

#define g_control (g_dma->control)
#define g_isoch (g_dma->isoch)
#define g_feedback_isoch (g_dma->feedback_isoch)
#define g_mic_isoch (g_dma->mic_isoch)
#define g_hid_trb (g_dma->hid_trb)
#define g_packet_lengths (g_dma->packet_lengths)
#define g_feedback_packet_lengths (g_dma->feedback_packet_lengths)
#define g_mic_packet_lengths (g_dma->mic_packet_lengths)
#define g_usb_packets (g_dma->usb_packets)
#define g_feedback_packets (g_dma->feedback_packets)
#define g_mic_packets (g_dma->mic_packets)
#define g_configuration_descriptor (g_dma->configuration_descriptor)
#define g_control_data (g_dma->control_data)
#define g_name_descriptor (g_dma->name_descriptor)
#define g_hid_packet (g_dma->hid_packet)
#define g_sample_rate (g_dma->sample_rate)
#define g_capture_sample_rate (&g_dma->sample_rate[8])
#define g_unmuted (g_dma->unmuted_pad[0])
#define g_mec_client (g_dma->mec_client)
#define g_render_frame (g_dma->render_frame)

static void FlushDmaRange(const void* ptr, DWORD bytes) {
  if (!ptr || !bytes) return;
  uintptr_t start = (uintptr_t)ptr & ~(uintptr_t)127u;
  uintptr_t end = ((uintptr_t)ptr + bytes + 127u) & ~(uintptr_t)127u;
  for (uintptr_t addr = start; addr < end; addr += 128u)
    __dcbst((const void*)addr);
  __sync();
}

static void InvalidateDmaRange(const void* ptr, DWORD bytes) {
  if (!ptr || !bytes) return;
  uintptr_t start = (uintptr_t)ptr & ~(uintptr_t)127u;
  uintptr_t end = ((uintptr_t)ptr + bytes + 127u) & ~(uintptr_t)127u;
  for (uintptr_t addr = start; addr < end; addr += 128u)
    __dcbf((const void*)addr);
  __sync();
}

static void PrepareMicSlot(int slot) {
  const WORD pkt_bytes = g_capture_format.data.max_packet_bytes;
  g_mic_isoch[slot].endpoint = g_mic_isoch[0].endpoint;
  g_mic_isoch[slot].saved_endpoint = g_mic_isoch[0].endpoint;
  g_mic_isoch[slot].callback = (DWORD)ua_thunk_mic_urb_complete;
  memset(g_mic_isoch[slot].padding, 0, sizeof(g_mic_isoch[slot].padding));
  g_mic_isoch[slot].buffer = g_mic_packets[slot];
  g_mic_isoch[slot].length = (DWORD)pkt_bytes * kMicPacketCount;
  g_mic_isoch[slot].packet_count = kMicPacketCount;
  for (int packet = 0; packet < kMicPacketCount; ++packet)
    g_mic_packet_lengths[slot][packet] = pkt_bytes;
  InvalidateDmaRange(g_mic_packets[slot], g_mic_isoch[slot].length);
}

static void PrepareFeedbackSlot(int slot) {
  const WORD pkt_bytes = g_format.feedback.max_packet_bytes;
  g_feedback_isoch[slot].endpoint = g_feedback_isoch[0].endpoint;
  g_feedback_isoch[slot].saved_endpoint = g_feedback_isoch[0].endpoint;
  g_feedback_isoch[slot].callback = (DWORD)ua_thunk_feedback_urb_complete;
  memset(g_feedback_isoch[slot].padding, 0, sizeof(g_feedback_isoch[slot].padding));
  g_feedback_isoch[slot].buffer = g_feedback_packets[slot];
  g_feedback_isoch[slot].length = (DWORD)pkt_bytes * kFeedbackPacketCount;
  g_feedback_isoch[slot].packet_count = kFeedbackPacketCount;
  for (int packet = 0; packet < kFeedbackPacketCount; ++packet)
    g_feedback_packet_lengths[slot][packet] = pkt_bytes;
  InvalidateDmaRange(g_feedback_packets[slot], g_feedback_isoch[slot].length);
}

static __declspec(align(128)) LONG g_pcm_ring[kPcmRingFrames][kChannels];
static __declspec(align(128)) SHORT g_mic_ring[kMicRingSamples];
static __declspec(align(128)) SHORT g_mic_mono[kMicRingDepth][512];
static __declspec(align(128)) SHORT g_mic_converted[kMicRingDepth][192];
static AudioProfile g_profile;

struct VoicePacketSlot {
  // 0 = free, 1 = reserved, 2 = queued, 3 = completion owns the slot.
  volatile LONG state;
  volatile DWORD* words;
  DWORD units;
  DWORD queued_at;
  DWORD sequence;
};

static VoicePacketSlot g_voice_packets[kVoicePacketDepth];
static void* volatile g_mec_handle = 0;
static CaptureRenderFrameFn g_capture_render_frame = 0;
static NotifyQueueUiFn g_notify_queue_ui = 0;
static LONG g_volume_feedback_remaining = 0;
static LONG g_volume_feedback_phase = 0;
static volatile LONG g_voice_packet_sequence = 0;
static volatile LONG g_voice_last_submit = 0;

static void ResetDeviceState() {
  AudioStopMicrophoneTest();
  InterlockedExchange(&g_mic_test_peak, 0);
  InterlockedExchange(&g_mic_peak_clipped, 0);
  g_names_started = g_names_abandoned = false;
  g_name_language = 0;
  DWORD marker = UsbAudioDiagnostic[63];
  DWORD rearm_attempts = UsbAudioDiagnostic[58];
  DWORD rearm_pending = UsbAudioDiagnostic[59];
  DWORD rearm_result = UsbAudioDiagnostic[60];
  memset((void*)UsbAudioDiagnostic, 0, sizeof(UsbAudioDiagnostic));
  memset((void*)UsbAudioControlDiagnostic, 0,
         sizeof(UsbAudioControlDiagnostic));
  memset((void*)UsbAudioToneDiagnostic, 0, sizeof(UsbAudioToneDiagnostic));
  memset((void*)UsbAudioActivationDiagnostic, 0,
         sizeof(UsbAudioActivationDiagnostic));
  memset((void*)UsbAudioSetupTrace, 0, sizeof(UsbAudioSetupTrace));
  UsbAudioDiagnostic[1] = 1;
  UsbAudioDiagnostic[58] = rearm_attempts;
  UsbAudioDiagnostic[59] = rearm_pending;
  UsbAudioDiagnostic[60] = rearm_result;
  UsbAudioDiagnostic[63] = marker;
  g_clock.Cancel();
  g_last_handle = 0;
  g_io_handle = 0;
  memset(&g_profile, 0, sizeof(g_profile));
  memset(&g_format, 0, sizeof(g_format));
  memset(&g_capture_format, 0, sizeof(g_capture_format));
  InterlockedIncrement(&g_device_info_sequence);
  memset(&g_device_info, 0, sizeof(g_device_info));
  InterlockedIncrement(&g_device_info_sequence);
  // Transport re-arm has drained the previous device before this reset.
  // Publish the empty snapshot before admitting information for a new device.
  InterlockedExchange(&g_device_info_removed, 0);
  memset(&g_clock_request, 0, sizeof(g_clock_request));
  memset(&g_control, 0, sizeof(g_control));
  memset(g_isoch, 0, sizeof(g_isoch));
  memset(g_feedback_isoch, 0, sizeof(g_feedback_isoch));
  memset(g_mic_isoch, 0, sizeof(g_mic_isoch));
  memset(&g_hid_trb, 0, sizeof(g_hid_trb));
  memset(g_packet_lengths, 0, sizeof(g_packet_lengths));
  memset(g_feedback_packet_lengths, 0, sizeof(g_feedback_packet_lengths));
  memset(g_mic_packet_lengths, 0, sizeof(g_mic_packet_lengths));
  memset(g_configuration_descriptor, 0, sizeof(g_configuration_descriptor));
  memset(g_control_data, 0, sizeof(g_control_data));
  memset(g_hid_packet, 0, sizeof(g_hid_packet));
  g_sample_rate[0] = 0x80;
  g_sample_rate[1] = 0xbb;
  g_sample_rate[2] = 0;
  FlushDmaRange(g_sample_rate, 3);
  g_capture_rate_hz = 48000u;
  g_capture_sample_rate[0] = 0x80;
  g_capture_sample_rate[1] = 0xbb;
  g_capture_sample_rate[2] = 0;
  FlushDmaRange(g_capture_sample_rate, 3);
  g_unmuted = 0;
  FlushDmaRange(&g_unmuted, 1);
  g_read_feature_id = 0;
  g_read_feature_controls = 0;
  g_hw_op_count = 0;
  g_hw_op_index = 0;
  g_hw_capture_phase = false;
  g_hw_controls_done = false;
  g_hw_active_unit = 0;
  g_hw_active_channel = 0;
  g_hw_active_control_if = 0;
  g_hw_active_is_capture = 0;
  g_hw_raw_min = 0;
  g_hw_raw_cur = 0;
  g_hw_have_min = false;
  g_hw_have_cur = false;
  memset(g_hid_interfaces, 0, sizeof(g_hid_interfaces));
  g_hid_count = 0;
  g_hid_index = 0;
  g_has_xinput_interface = false;
  InterlockedExchange(&g_hid_active, 0);
  InterlockedExchange(&g_hid_busy, 0);
  g_hid_max_packet = 0;
  g_hid_rx_count = 0;
  g_hid_last_report = 0;
  g_hid_last_rx_len = 0;
  g_hid_open_index = 0;
  g_hid_best_score = 0;
  g_hid_volume_map.Reset();
  g_hid_volume_policy.Reset();
  g_hid_dpc_held_mask = 0;
  InterlockedExchange(&g_hid_held_mask, 0);
  InterlockedExchange(&g_hid_press_latch, 0);
  InterlockedExchange(&g_hid_vol_events, 0);
  UsbAudioActivationDiagnostic[12] = 0;
  UsbAudioActivationDiagnostic[13] = 0;
  UsbAudioActivationDiagnostic[14] = 0;
  UsbAudioHwVolumeApplied = 0;
  UsbAudioCapHwVolSet = 0;
  UsbAudioCapHwVolMax = 0;
  UsbAudioCapHwVolCur = 0;
  UsbAudioCapHwVolMin = 0;
  UsbAudioCapHwVolInit = 0;
  UsbAudioCapHwVolErr = 0;
  UsbAudioCapSetupInfo = 0;
  UsbAudioCapOpenStatus = 0;
  UsbAudioCapRateRead = 0;
  UsbAudioHidInitInfo = 0;
  g_uac1_rate_programmed = false;
  g_uac1_rate_fallback = false;
  g_capture_rate_programmed = false;
  g_capture_rate_fallback = false;
  g_capture_first_flow = false;
  g_capture_warmup_started = 0;
  g_mic_watch_sampled = false;
  g_mic_watch_baseline = 0;
  g_capture_relatch_count = 0;
  g_mic_stall_ok_base = 0;
  g_mic_stall_zero_base = 0;
  g_last_relatch_tick = 0;
  g_capture_supported = false;
  g_mic_decimator.Reset();
  g_mic_downmixer.Reset();
  g_mic_cb_count = 0;
  g_mic_ok_pkts = 0;
  g_mic_zero_pkts = 0;
  g_mic_miss_pkts = 0;
  g_mic_err_pkts = 0;
  g_mic_last_status = 0;
  g_mic_last_len = 0;
  g_mic_raw_peak_l = 0;
  g_mic_raw_peak_r = 0;
  g_mic_decim_peak = 0;
  g_mic_diag_since = 0;
  g_mic_diag_logged = false;
  g_setup_stage = kHeader;
  g_endpoint_phase = 0;
  g_endpoint_phase_time = 0;
  g_control_status = 0;
  g_control_issued = 0;
  g_control_deadline = 1000;
  g_playback_pacer = uac::PlaybackPacer();
  g_test_pacer = uac::FeedbackPacer();
  g_test_budget = usb_transport::StreamTestBudget(kStreamTestDurationMs, 1024);
  g_test_tone_frame = 0;
  g_test_started = 0;
  g_test_drain_started = 0;
  g_test_duration = kStreamTestDurationMs;
  g_volume_feedback_remaining = 0;
  g_volume_feedback_phase = 0;
  for (int slot = 0; slot < kIsochRingDepth; ++slot)
    InterlockedExchange(&g_isoch_slot_busy[slot], 0);
  for (int slot = 0; slot < kFeedbackRingDepth; ++slot)
    InterlockedExchange(&g_feedback_busy[slot], 0);
  for (int slot = 0; slot < kMicRingDepth; ++slot)
    InterlockedExchange(&g_mic_busy[slot], 0);
  for (int slot = 0; slot < kVoicePacketDepth; ++slot) {
    g_voice_packets[slot].words = 0;
    g_voice_packets[slot].units = 0;
    g_voice_packets[slot].queued_at = 0;
    g_voice_packets[slot].sequence = 0;
    InterlockedExchange(&g_voice_packets[slot].state, 0);
  }
  InterlockedExchange(&g_voice_packet_sequence, 0);
  InterlockedExchange(&g_voice_last_submit, 0);
  InterlockedExchange(&g_control_pending, 0);
  InterlockedExchange(&g_control_done, 0);
  InterlockedExchange(&g_control_completed_at, 0);
  InterlockedExchange(&g_streaming, 0);
  InterlockedExchange(&g_stopping, 0);
  InterlockedExchange(&g_bridge_started, 0);
  InterlockedExchange(&g_diagnostic_streaming, 0);
  InterlockedExchange(&g_volume_feedback_pending, 0);
  InterlockedExchange(&g_mic_active, 0);
  InterlockedExchange(&g_mic_healthy, 0);
  InterlockedExchange(&g_mic_read, g_mic_write);
  InterlockedExchange(&g_test_cancelled, 0);
#if USB_AUDIO360_DEBUG_API
  InterlockedExchange(&g_debug_mailbox, 0);
  InterlockedExchange(&g_debug_result, 0);
  memset(&g_debug_request, 0, sizeof(g_debug_request));
  g_debug_silent = false;
  g_debug_controls = false;
#endif
  InterlockedExchange(&g_pcm_read, g_pcm_write);
  g_rearm_schedule.Reset(0u);
  InterlockedExchange(&g_rearm_pending, 0);
  InterlockedExchange(&g_started, 0);
}

static WORD Swap16(WORD value) {
  return (WORD)((value >> 8) | (value << 8));
}

static WORD Read16(const BYTE* value) {
  return (WORD)value[0] | ((WORD)value[1] << 8);
}

static DWORD Read32(const BYTE* value) {
  return (DWORD)value[0] | ((DWORD)value[1] << 8) |
         ((DWORD)value[2] << 16) | ((DWORD)value[3] << 24);
}

static bool FillUsbPacket(int slot) {
  uac::PcmPacketBuilder builder(g_usb_packets[slot], kIsochBufferStride,
      g_profile.bytes_per_sample, g_format.valid_bits,
      g_profile.endpoint_packet_size);
  const int bytes_per_frame = g_profile.bytes_per_sample * kChannels;
  int frame_count = 0;
  for (int packet = 0; packet < kIsochPacketCount; ++packet) {
    unsigned frames = 0;
    if (!g_playback_pacer.Next(&frames)) return false;
    if (!builder.Append(frames, &g_packet_lengths[slot][packet])) return false;
    frame_count += frames;
  }
  LONG read = g_pcm_read;
  LONG write = g_pcm_write;
  LONG available = write - read;
  int copied = available < frame_count ? (int)available : frame_count;

  int byte_offset = 0;
  for (int frame = 0; frame < copied; ++frame) {
    LONG* source = g_pcm_ring[(read + frame) & (kPcmRingFrames - 1)];
    BYTE* destination = &g_usb_packets[slot][byte_offset];
    builder.Stereo(destination, (unsigned)source[0], (unsigned)source[1]);
    byte_offset += bytes_per_frame;
  }
  if (copied < frame_count) {
    memset(&g_usb_packets[slot][byte_offset], 0,
           (frame_count - copied) * bytes_per_frame);
  }
  g_isoch[slot].length = builder.total();
  FlushDmaRange(g_usb_packets[slot], g_isoch[slot].length);
  InterlockedExchange(&g_pcm_read, read + copied);
  return true;
}

static void __cdecl RenderCaptureCallback(void*) {
  void* handle = g_mec_handle;
  CaptureRenderFrameFn capture = g_capture_render_frame;
  if (!handle || !capture || capture(handle, g_render_frame.samples) < 0)
    return;

  LONG write = g_pcm_write;
  LONG read = g_pcm_read;
  if ((DWORD)(write - read) > kPcmRingFrames - 256) return;
  // Treat the UI value as a position on a 60 dB attenuation range.  A
  // linear amplitude multiplier makes almost all of the perceived change
  // happen in the lower half of the slider because hearing is logarithmic.
  // Cache the conversion so powf only runs after the user changes volume,
  // never once per callback or sample.
  static LONG rendered_percent = -1;
  static float rendered_gain = 1.0f;
  LONG volume_percent = AudioGetVolume();
  if (volume_percent != rendered_percent) {
    rendered_gain = volume_percent == 0
        ? 0.0f
        : powf(10.0f, ((float)volume_percent - 100.0f) * 0.03f);
    rendered_percent = volume_percent;
  }
  float gain = AudioIsOutputMuted() ? 0.0f : rendered_gain;
  SHORT test_samples[256];
  bool test_playback = g_mic_test_status != 0;
  if (test_playback) memset(test_samples, 0, sizeof(test_samples));
  if (g_mic_test_status || g_mic_test_command) {
    if (BeginMicTestAccess()) {
      test_playback = g_mic_test.Playback(test_samples, 256);
      EndMicTestAccess();
    }
  }
  if (InterlockedExchange(&g_volume_feedback_pending, 0)) {
    g_volume_feedback_remaining = kVolumeFeedbackSamples;
    g_volume_feedback_phase = 0;
  }

  const bool enable_downmix = HubConfigGet()->enable_stereo_downmix != 0;
  const bool mono = AudioIsOutputMono() != FALSE;
  for (int sample = 0; sample < 256; ++sample) {
    float left = 0.0f;
    float right = 0.0f;
    uac::Downmix51SampleToStereo(g_render_frame.samples, sample, enable_downmix,
                                 &left, &right);
    left *= gain;
    right *= gain;
    if (mono) {
      const float monaural = uac::FoldStereoToMono(left, right);
      left = monaural;
      right = monaural;
    }
    if (test_playback) {
      // Isolate live monitoring in USB output only; HDMI and game voice stay
      // unchanged. A busy monitor buffer emits silence, never unrelated audio.
      left = right = ((float)test_samples[sample] / 32768.0f) * gain;
    }
    if (g_volume_feedback_remaining > 0 && !test_playback) {
      LONG elapsed = kVolumeFeedbackSamples - g_volume_feedback_remaining;
      float envelope = 1.0f;
      if (elapsed < 96) envelope = (float)elapsed / 96.0f;
      if (g_volume_feedback_remaining < 240)
        envelope = (float)g_volume_feedback_remaining / 240.0f;
      float feedback =
          ((float)kVolumeFeedbackWave[g_volume_feedback_phase] * 4.0f /
           32767.0f) * gain * envelope;
      left += feedback;
      right += feedback;
      g_volume_feedback_phase = (g_volume_feedback_phase + 1) % 48;
      --g_volume_feedback_remaining;
    }
    if (left > 1.0f) left = 1.0f;
    if (left < -1.0f) left = -1.0f;
    if (right > 1.0f) right = 1.0f;
    if (right < -1.0f) right = -1.0f;
    LONG* destination = g_pcm_ring[(write + sample) & (kPcmRingFrames - 1)];
    destination[0] = (LONG)(left * 2147483647.0f);
    destination[1] = (LONG)(right * 2147483647.0f);
  }
  InterlockedExchange(&g_pcm_write, write + 256);
}

static bool StartRenderCapture() {
  HANDLE kernel = GetModuleHandleA("xboxkrnl.exe");
  RegisterMecFn register_mec = 0;
  if (!kernel || XexGetProcedureAddress(kernel, 800, &register_mec) < 0 ||
      XexGetProcedureAddress(kernel, 802, &g_capture_render_frame) < 0 ||
      !register_mec || !g_capture_render_frame) {
    return false;
  }

  memset(&g_mec_client, 0, sizeof(g_mec_client));
  g_mec_client.callback = (DWORD)ua_thunk_mec_render_capture;
  void* handle = 0;
  if (register_mec(&g_mec_client, &handle) < 0 || !handle) return false;
  g_mec_handle = handle;
  return true;
}

// Callbacks only publish completion. All setup and resubmission runs on the
// audio worker; no callback chains and no reuse following removal or timeout.
static LONG __cdecl ControlComplete(DWORD transfer, LONG status) {
  if (transfer != (DWORD)&g_control || !UsbTransportComplete((void*)transfer)) return 0;
  DWORD completed = GetTickCount();
  UsbAudioControlDiagnostic[6] = completed;
  UsbAudioControlDiagnostic[7] = completed - g_control_issued;
  UsbAudioControlDiagnostic[8] = (DWORD)status;
  UsbAudioControlDiagnostic[9] = g_control.actual_length;
  ++UsbAudioControlDiagnostic[10];
  UsbAudioControlDiagnostic[15] = g_stopping ? 1 : 0;
  if ((g_control.packet.request_type & 0x80) && g_control.trb.buffer &&
      g_control.actual_length) {
    DWORD inv = g_control.actual_length;
    if (inv > g_control.trb.length) inv = g_control.trb.length;
    InvalidateDmaRange(g_control.trb.buffer, inv);
  }
  DWORD sequence = UsbAudioControlDiagnostic[0];
  if (sequence && sequence <= 32) {
    volatile DWORD* row = UsbAudioSetupTrace + (sequence - 1) * 8;
    row[4] = completed - g_control_issued;
    row[5] = (DWORD)status;
    row[6] = g_control.actual_length;
    if ((g_control.packet.request_type & 0x80) && g_control.trb.buffer) {
      DWORD n = g_control.actual_length;
      if (n > g_control.trb.length) n = g_control.trb.length;
      if (n > 4) n = 4;
      const BYTE* data = (const BYTE*)g_control.trb.buffer;
      for (DWORD i = 0; i < n; ++i) row[7] |= (DWORD)data[i] << (8 * i);
    }
  }
  g_control_status = status;
  InterlockedExchange(&g_control_completed_at, (LONG)completed);
  InterlockedExchange(&g_control_done, 1);
  return 0;
}

static void QueueControl(BYTE type, BYTE request, WORD value, WORD index,
                         WORD length, void* buffer, SetupStage stage) {
  if (g_stopping || !g_io_handle || g_control_pending) return;
  g_setup_stage = stage;
  g_control.packet.request_type = type;
  g_control.packet.request = request;
  g_control.packet.value = Swap16(value);
  g_control.packet.index = Swap16(index);
  g_control.packet.length = Swap16(length);
  g_control.trb.buffer = buffer;
  g_control.trb.length = length;
  g_control.actual_length = 0;
  g_control.trb.flags = 1;  // Accept short IN; validate actual length ourselves.
  g_control.trb.callback = (DWORD)ua_thunk_control_urb_complete;
  g_control.trb.saved_endpoint = g_control.trb.endpoint;
  FlushDmaRange(&g_control.packet, sizeof(g_control.packet));
  if (buffer && length) {
    if (type & 0x80) InvalidateDmaRange(buffer, length);
    else FlushDmaRange(buffer, length);
  }
  g_control_issued = GetTickCount();
  g_control_deadline = usb_transport::ControlDeadline(type);
  ++UsbAudioControlDiagnostic[0];
  if (UsbAudioControlDiagnostic[0] <= 32) {
    volatile DWORD* row = UsbAudioSetupTrace + (UsbAudioControlDiagnostic[0] - 1) * 8;
    row[0] = stage;
    row[1] = (type << 24) | (request << 16) | value;
    row[2] = index; row[3] = length;
    row[5] = 0xffffffff; // No completion yet.
  }
  UsbAudioControlDiagnostic[1] = stage;
  UsbAudioControlDiagnostic[2] = (type << 24) | (request << 16) | value;
  UsbAudioControlDiagnostic[3] = index;
  UsbAudioControlDiagnostic[4] = g_control_issued;
  for (int i = 5; i <= 9; ++i) UsbAudioControlDiagnostic[i] = 0;
  UsbAudioControlDiagnostic[11] = 0;
  UsbAudioControlDiagnostic[12] = 0;
  UsbAudioControlDiagnostic[13] = g_control_deadline;
  UsbAudioControlDiagnostic[15] = 0;
  UsbAudioDiagnostic[32] = stage;
  UsbAudioDiagnostic[33] = (type << 24) | (request << 16) | value;
  UsbAudioDiagnostic[34] = index;
  InterlockedExchange(&g_control_done, 0);
  InterlockedExchange(&g_control_pending, 1);
  LONG submitted = UsbTransportControl(g_io_handle, &g_control);
  UsbAudioControlDiagnostic[5] = GetTickCount();
  if (submitted < 0) {
    g_control_status = submitted;
    InterlockedExchange(&g_control_done, 1);
  }
}

static void SetupFailed(DWORD error) {
  UsbAudioDiagnostic[38] = error;
  if (InterlockedCompareExchange(&g_stopping, 1, 0) == 0)
    DiagnosticsFailure(error, g_setup_stage, UsbAudioDiagnostic[33],
                       UsbAudioDiagnostic[34], g_control_status,
                       g_control.actual_length, g_clock.error(),
                       g_profile, g_format);
  g_clock.Cancel();
  // Outstanding TRBs/buffers stay allocated and are never recycled this boot.
}

static bool SelectProfile(DWORD received) {
  // The bounded 1 KiB configuration can contain many alternates. Discovery
  // retains unsupported candidates so selection can rank compatible profiles.
  uac::Format formats[32];
  size_t count = 0;
  DiagnosticsConfiguration(g_configuration_descriptor, received);
  if (received < 9 || Read16(g_configuration_descriptor + 2) != received)
    return false;
  if (uac::Discover(g_configuration_descriptor, received, formats, 32,
                    &count) != uac::kOk) return false;
  size_t selected = 0;
  if (!uac::SelectFullSpeedPlayback(
          formats, count, g_profile.interface_number, &selected)) return false;
  size_t capture_selected = 0;
  if (uac::SelectFullSpeedCapture(formats, count, &capture_selected) &&
      formats[capture_selected].version == 1) {
    g_capture_format = formats[capture_selected];
    g_capture_supported = true;
    g_capture_rate_hz = uac::PreferredUac1CaptureRate(g_capture_format);
    if (!g_capture_rate_hz) g_capture_rate_hz = 48000u;
    g_capture_sample_rate[0] = (BYTE)(g_capture_rate_hz & 0xFFu);
    g_capture_sample_rate[1] = (BYTE)((g_capture_rate_hz >> 8) & 0xFFu);
    g_capture_sample_rate[2] = (BYTE)((g_capture_rate_hz >> 16) & 0xFFu);
    FlushDmaRange(g_capture_sample_rate, 3);
  }
  {
    const uac::Format& f = formats[selected];
    g_format = f;
    memset(&g_profile, 0, sizeof(g_profile));
    g_profile.configuration = f.configuration;
    g_profile.interface_number = f.interface_number;
    g_profile.alternate_setting = f.alternate;
    g_profile.audio_class_version = f.version;
    g_profile.bytes_per_sample = f.sample_bytes;
    g_profile.endpoint_address = f.data.address;
    g_profile.endpoint_packet_size = f.data.max_packet_bytes;
    g_profile.feedback_endpoint_address = f.feedback.address;
    g_profile.feedback_endpoint_packet_size = f.feedback.max_packet_bytes;
    g_profile.control_interface_number = f.control_interface;
    g_profile.clock_source_id = f.clock;
    // Optional writable master mute on a directly linked UAC2 feature unit.
    // Do not issue unsupported controls or assume a fixed entity ID.
    bool in_control = false;
    for (DWORD o = g_configuration_descriptor[0]; o + 2 <= received;) {
      const BYTE* d = g_configuration_descriptor + o;
      if (d[0] < 2 || o + d[0] > received) break;
      if (d[1] == 4)
        in_control = d[2] == f.control_interface && d[3] == 0;
      if (f.version == 2 && in_control && d[1] == 0x24 && d[0] >= 10 &&
          d[2] == 6 && d[4] == f.terminal) {
        if (g_read_feature_id) return false; // Ambiguous direct feature path.
        g_read_feature_id = d[3];
        g_read_feature_controls = (BYTE)Read32(d + 5);
        UsbAudioToneDiagnostic[0] = d[3];
        UsbAudioToneDiagnostic[1] = Read32(d + 5);
        if (uac::ControlWritable(g_read_feature_controls, 1))
          g_profile.feature_unit_id = d[3];
      }
      o += d[0];
    }
    g_hw_op_count = 0;
    g_hw_op_index = 0;
    g_hw_active_unit = 0;
    g_hw_active_channel = 0;
    g_hw_active_control_if = 0;
    g_hw_active_is_capture = 0;
    UsbAudioActivationDiagnostic[12] = 0;
    UsbAudioActivationDiagnostic[13] = 0;
    UsbAudioActivationDiagnostic[14] = 0;
    UsbAudioHwVolumeApplied = 0;
    UsbAudioCapHwVolSet = 0;
    UsbAudioCapHwVolMax = 0;
    UsbAudioCapHwVolCur = 0;
    UsbAudioCapHwVolMin = 0;
    UsbAudioCapHwVolInit = 0;
    UsbAudioCapHwVolErr = 0;
    uac::PlaybackFeatureUnit hw_fus[uac::kMaxPlaybackFeatureUnits];
    unsigned hw_fu_count = uac::FindPlaybackFeatureUnits(
        g_configuration_descriptor, received, f.control_interface, f.version,
        f.terminal, hw_fus, uac::kMaxPlaybackFeatureUnits);
    if (!g_profile.feature_unit_id && hw_fu_count > 0 && f.version == 1)
      g_profile.feature_unit_id = hw_fus[0].id;
    auto push_hw_op = [](BYTE kind, BYTE unit_id, BYTE channel, BYTE control_if,
                         BYTE is_capture) {
      if (g_hw_op_count >= sizeof(g_hw_ops) / sizeof(g_hw_ops[0])) return;
      g_hw_ops[g_hw_op_count].kind = kind;
      g_hw_ops[g_hw_op_count].unit_id = unit_id;
      g_hw_ops[g_hw_op_count].channel = channel;
      g_hw_ops[g_hw_op_count].control_if = control_if;
      g_hw_ops[g_hw_op_count].is_capture = is_capture;
      ++g_hw_op_count;
    };
    auto queue_fu_list = [&](const uac::PlaybackFeatureUnit* units,
                             unsigned unit_count, BYTE control_if,
                             BYTE is_capture) {
      for (unsigned i = 0; i < unit_count; ++i) {
        for (BYTE ch = 0; ch < uac::kMaxFeatureChannels; ++ch) {
          if (units[i].mute_mask & (1u << ch))
            push_hw_op(kHwOpUnmute, units[i].id, ch, control_if, is_capture);
        }
        for (BYTE ch = 0; ch < uac::kMaxFeatureChannels; ++ch) {
          if (units[i].volume_mask & (1u << ch))
            push_hw_op(kHwOpMaxVolume, units[i].id, ch, control_if, is_capture);
        }
      }
    };
    queue_fu_list(hw_fus, hw_fu_count, f.control_interface, 0);
    if (g_capture_supported) {
      uac::PlaybackFeatureUnit cap_fus[uac::kMaxCaptureFeatureUnits];
      unsigned cap_fu_count = uac::FindCaptureFeatureUnits(
          g_configuration_descriptor, received,
          g_capture_format.control_interface, g_capture_format.version,
          g_capture_format.terminal, cap_fus, uac::kMaxCaptureFeatureUnits);
      queue_fu_list(cap_fus, cap_fu_count, g_capture_format.control_interface,
                    1);
    }
    uac::HidInterfaceInfo discovered_hids[uac::kMaxSiblingHidInterfaces];
    unsigned hid_count = uac::FindSiblingHidInterfaces(
        g_configuration_descriptor, received, discovered_hids,
        uac::kMaxSiblingHidInterfaces, &g_has_xinput_interface);
    if (!g_has_xinput_interface && hid_count > 0) {
      if (hid_count > uac::kMaxSiblingHidInterfaces)
        hid_count = uac::kMaxSiblingHidInterfaces;
      memcpy(g_hid_interfaces, discovered_hids,
             hid_count * sizeof(uac::HidInterfaceInfo));
      g_hid_count = hid_count;
    } else {
      g_hid_count = 0;
    }
    g_hid_index = 0;
    g_hid_last_rx_len = 0;
    g_hid_open_index = 0;
    g_hid_best_score = 0;
    g_hid_volume_map.Reset();
    g_hid_volume_policy.Reset();
    g_hid_dpc_held_mask = 0;
    InterlockedExchange(&g_hid_held_mask, 0);
    InterlockedExchange(&g_hid_press_latch, 0);
    InterlockedExchange(&g_hid_vol_events, 0);
    g_capture_first_flow =
        (USB_AUDIO360_TEST_STAGE == 0) && g_capture_supported && (f.version == 1);
    UsbAudioDiagnostic[39] = (f.interface_number << 24) | (f.alternate << 16) |
                             (f.sample_bytes << 8) | f.valid_bits;
    InterlockedIncrement(&g_device_info_sequence);
    g_device_info.connected = TRUE;
    g_device_info.vendor_id = g_api ? g_api->vendor_id : 0;
    g_device_info.product_id = g_api ? g_api->product_id : 0;
    g_device_info.audio_class_version = f.version;
    g_device_info.playback_valid_bits = f.valid_bits;
    g_device_info.capture_channels = g_capture_supported
        ? g_capture_format.channels : 0;
    g_device_info.capture_valid_bits = g_capture_supported
        ? g_capture_format.valid_bits : 0;
    g_device_info.microphone_available = g_capture_supported;
    g_device_info.usb_version = g_api ? g_api->usb_version : 0;
    g_device_info.device_version = g_api ? g_api->device_version : 0;
    g_device_info.output_interface = f.interface_number;
    g_device_info.output_alternate = f.alternate;
    g_device_info.output_endpoint = f.data.address;
    g_device_info.output_packet_bytes = f.data.max_packet_bytes;
    g_device_info.feedback_endpoint = f.feedback.address;
    g_device_info.clock_id = f.clock;
    g_device_info.sync_type = (BYTE)f.sync;
    g_device_info.capture_interface = g_capture_supported ? g_capture_format.interface_number : 0;
    g_device_info.capture_alternate = g_capture_supported ? g_capture_format.alternate : 0;
    g_device_info.capture_endpoint = g_capture_supported ? g_capture_format.data.address : 0;
    for (size_t i = 0; i < count; ++i) {
      if (formats[i].direction == uac::kPlayback) {
        ++g_device_info.advertised_outputs;
        if (formats[i].valid_bits > g_device_info.max_output_bits)
          g_device_info.max_output_bits = formats[i].valid_bits;
      } else {
        ++g_device_info.advertised_inputs;
        if (formats[i].valid_bits > g_device_info.max_input_bits)
          g_device_info.max_input_bits = formats[i].valid_bits;
      }
    }
    InterlockedIncrement(&g_device_info_sequence);
    DiagnosticsSelected(g_profile, g_format);
    return true;
  }
  return false;
}

static LONG __cdecl FeedbackComplete(DWORD transfer, DWORD* statuses,
                                     WORD* lengths) {
  int slot = -1;
  for (int i = 0; i < kFeedbackRingDepth; ++i)
    if (transfer == (DWORD)&g_feedback_isoch[i]) slot = i;
  if (slot < 0 || !UsbTransportComplete((void*)transfer)) return 0;
  InvalidateDmaRange(g_feedback_packets[slot],
      (DWORD)g_format.feedback.max_packet_bytes * kFeedbackPacketCount);
  ++UsbAudioDiagnostic[13];
  for (int packet = 0; packet < kFeedbackPacketCount; ++packet) {
    UsbAudioDiagnostic[40 + packet] = statuses ? statuses[packet] : 0xffffffff;
    UsbAudioDiagnostic[44 + packet] = lengths ? lengths[packet] : 0xffffffff;
#if USB_AUDIO360_TEST_STAGE == 0 || USB_AUDIO360_TEST_STAGE == 5
    if (statuses && lengths && usb_transport::IsochInSucceeded(
          statuses[packet], lengths[packet], g_format.feedback.max_packet_bytes))
      ++UsbAudioDiagnostic[7];
    else if (statuses && statuses[packet] == 0xc005100e) {
      ++UsbAudioDiagnostic[9];
      RecordMiss(1, packet);
    }
    else {
      ++UsbAudioDiagnostic[14];
#if USB_AUDIO360_TEST_STAGE == 0
      if (!g_stopping) SetupFailed(0xe010);
#endif
    }
#endif
    unsigned long raw = 0;
    if (!g_stopping && statuses && lengths &&
        usb_transport::ReadFeedbackPacket(statuses[packet], lengths[packet],
          g_format.feedback.max_packet_bytes,
          g_feedback_packets[slot] + packet * g_format.feedback.max_packet_bytes,
          &raw)) {
#if USB_AUDIO360_TEST_STAGE == 4 || USB_AUDIO360_TEST_STAGE == 5
      // Preserve the wire value; this transport test does not infer a rate.
      UsbAudioDiagnostic[48 + packet] = (DWORD)raw;
      ++UsbAudioDiagnostic[52];
#if USB_AUDIO360_TEST_STAGE == 5
      if (g_test_pacer.Update(raw, lengths[packet], GetTickCount())) {
        UsbAudioDiagnostic[22] = g_test_pacer.rate();
        ++UsbAudioDiagnostic[30];
      } else ++UsbAudioDiagnostic[29];
#endif
#else
      if (g_playback_pacer.Update((DWORD)raw)) {
        UsbAudioDiagnostic[48 + packet] = g_playback_pacer.rate();
        ++UsbAudioDiagnostic[52];
      }
#endif
    }
  }
#if USB_AUDIO360_TEST_STAGE == 5
  if (SubmitBoundedSlot(1, slot)) return 0;
#elif USB_AUDIO360_TEST_STAGE == 0
  if (SubmitContinuousSlot(1, slot)) return 0;
#endif
  InterlockedExchange(&g_feedback_busy[slot], 0);
  return 0;
}

static LONG __cdecl IsochComplete(DWORD transfer, DWORD* statuses,
                                  WORD* lengths) {
  ++UsbAudioDiagnostic[15];
#if USB_AUDIO360_TEST_STAGE != 5
  UsbAudioDiagnostic[22] = statuses ? 1 : 0;
#endif
  UsbAudioDiagnostic[23] = statuses ? statuses[0] : 0xFFFFFFFF;
  UsbAudioDiagnostic[24] = statuses ? statuses[1] : 0xFFFFFFFF;
  UsbAudioDiagnostic[25] = statuses ? statuses[2] : 0xFFFFFFFF;
  UsbAudioDiagnostic[26] = statuses ? statuses[3] : 0xFFFFFFFF;
#if USB_AUDIO360_TEST_STAGE != 5
  UsbAudioDiagnostic[27] = lengths ? 1 : 0;
  UsbAudioDiagnostic[28] = lengths ? lengths[0] : 0xFFFFFFFF;
  UsbAudioDiagnostic[29] = lengths ? lengths[1] : 0xFFFFFFFF;
  UsbAudioDiagnostic[30] = lengths ? lengths[2] : 0xFFFFFFFF;
  UsbAudioDiagnostic[31] = lengths ? lengths[3] : 0xFFFFFFFF;
#endif
  int slot = -1;
  for (int index = 0; index < kIsochRingDepth; ++index) {
    if ((DWORD)&g_isoch[index] == transfer) {
      slot = index;
      break;
    }
  }
  if (slot < 0 || !UsbTransportComplete((void*)transfer)) return 0;

#if USB_AUDIO360_TEST_STAGE == 0 || USB_AUDIO360_TEST_STAGE == 5
  for (int packet = 0; packet < kIsochPacketCount; ++packet) {
    if (statuses && statuses[packet] == 0) ++UsbAudioDiagnostic[6];
    else if (statuses && statuses[packet] == 0xc005100e) {
      ++UsbAudioDiagnostic[8];
      RecordMiss(0, packet);
    }
    else {
      ++UsbAudioDiagnostic[10];
#if USB_AUDIO360_TEST_STAGE == 0
      if (!g_stopping) SetupFailed(0xe00f);
#endif
    }
  }
#endif

  bool successful = statuses != 0;
  for (int packet = 0; successful && packet < kIsochPacketCount; ++packet)
    successful = statuses[packet] == 0;
  bool active = !g_stopping && g_streaming && g_api &&
                g_api->playback_handle;
  if (successful && active && !g_notification_shown)
    InterlockedCompareExchange(&g_notification_event,
                               kNotificationConnected,
                               kNotificationNone);
  if (successful && active &&
      InterlockedCompareExchange(&g_diagnostic_streaming, 1, 0) == 0)
    DiagnosticsStreaming();

#if USB_AUDIO360_TEST_STAGE == 5
  if (SubmitBoundedSlot(0, slot)) return 0;
#elif USB_AUDIO360_TEST_STAGE == 0
  if (SubmitContinuousSlot(0, slot)) return 0;
#endif
  InterlockedExchange(&g_isoch_slot_busy[slot], 0);
  return 0;
}

static void PushMicrophoneSamples(const SHORT* samples, unsigned count) {
  usb_mic::PeakReading reading = usb_mic::MeasurePeak(samples, count,
                                                     AudioGetMicrophoneGain());
  for (int attempt = 0; attempt < 3; ++attempt) {
    LONG previous = InterlockedCompareExchange(&g_mic_test_peak, 0, 0);
    if ((unsigned)previous >= reading.peak ||
        InterlockedCompareExchange(&g_mic_test_peak, reading.peak, previous) == previous) break;
  }
  if (reading.clipped) InterlockedExchange(&g_mic_peak_clipped, 1);
  InterlockedExchange(&g_mic_peak_time, (LONG)GetTickCount());
  // The game's voice ring can be full when no title requests microphone
  // packets. Testing must still receive USB capture independently.
  if ((g_mic_test_status || g_mic_test_command) && BeginMicTestAccess()) {
    g_mic_test.Record(samples, count, AudioGetMicrophoneGain());
    EndMicTestAccess();
  }
  LONG write = g_mic_write;
  LONG read = g_mic_read;
  if ((DWORD)(write - read) + count > kMicRingSamples) return;
  LONG gain = AudioGetMicrophoneGain();
  for (unsigned i = 0; i < count; ++i)
    g_mic_ring[(write + i) & (kMicRingSamples - 1)] =
        usb_mic::ApplyGain(samples[i], gain);
  InterlockedExchange(&g_mic_write, write + count);
}

static LONG __cdecl MicrophoneComplete(DWORD transfer, DWORD* statuses,
                                       WORD* lengths) {
  int slot = -1;
  for (int i = 0; i < kMicRingDepth; ++i)
    if (transfer == (DWORD)&g_mic_isoch[i]) slot = i;
  if (slot < 0 || !UsbTransportComplete((void*)transfer)) return 0;

  ++g_mic_cb_count;
  InvalidateDmaRange(g_mic_packets[slot],
      (DWORD)g_capture_format.data.max_packet_bytes * kMicPacketCount);

  bool batch_had_audio = false;
  bool batch_had_error = (!statuses || !lengths);
  const unsigned frame_bytes = g_capture_format.channels * 2;
  for (int packet = 0; packet < kMicPacketCount; ++packet) {
    if (!statuses || !lengths) break;
    const unsigned length = lengths[packet];
    g_mic_last_status = statuses[packet];
    g_mic_last_len = length;
    if (statuses[packet] == 0xc005100e) {
      ++g_mic_miss_pkts;
      continue;
    }
    const bool ok = usb_transport::IsochInSucceeded(
        statuses[packet], length, g_capture_format.data.max_packet_bytes) &&
        frame_bytes && (length % frame_bytes) == 0;
    if (!ok) {
      ++g_mic_err_pkts;
      batch_had_error = true;
      continue;
    }
    if (length == 0) {
      ++g_mic_zero_pkts;
      continue;
    }

    const unsigned frames = length / frame_bytes;
    if (frames > sizeof(g_mic_mono[slot]) / sizeof(g_mic_mono[slot][0])) {
      ++g_mic_err_pkts;
      batch_had_error = true;
      continue;
    }
    ++g_mic_ok_pkts;
    const BYTE* source = g_mic_packets[slot] +
        packet * g_capture_format.data.max_packet_bytes;
    if (g_capture_format.channels == 1) {
      for (unsigned frame = 0; frame < frames; ++frame) {
        const BYTE* sample = source + frame * 2u;
        SHORT left = (SHORT)Read16(sample);
        g_mic_mono[slot][frame] = left;
        DWORD mag = (DWORD)(left < 0 ? -(LONG)left : (LONG)left);
        if (mag > g_mic_raw_peak_l) g_mic_raw_peak_l = mag;
      }
    } else {
      for (unsigned frame = 0; frame < frames; ++frame) {
        const BYTE* sample = source + frame * 4u;
        SHORT left = (SHORT)Read16(sample);
        SHORT right = (SHORT)Read16(sample + 2);
        DWORD mag_l = (DWORD)(left < 0 ? -(LONG)left : (LONG)left);
        DWORD mag_r = (DWORD)(right < 0 ? -(LONG)right : (LONG)right);
        if (mag_l > g_mic_raw_peak_l) g_mic_raw_peak_l = mag_l;
        if (mag_r > g_mic_raw_peak_r) g_mic_raw_peak_r = mag_r;
      }
      g_mic_downmixer.Downmix(source, frames, g_mic_mono[slot]);
    }
    if (g_capture_rate_hz == 16000u) {
      for (unsigned i = 0; i < frames; ++i) {
        LONG sv = g_mic_mono[slot][i];
        DWORD mv = (DWORD)(sv < 0 ? -sv : sv);
        if (mv > g_mic_decim_peak) g_mic_decim_peak = mv;
      }
      PushMicrophoneSamples(g_mic_mono[slot], frames);
    } else {
      size_t produced = g_mic_decimator.Convert(
          g_mic_mono[slot], frames, g_mic_converted[slot],
          sizeof(g_mic_converted[slot]) / sizeof(g_mic_converted[slot][0]));
      for (size_t i = 0; i < produced; ++i) {
        LONG sv = g_mic_converted[slot][i];
        DWORD mv = (DWORD)(sv < 0 ? -sv : sv);
        if (mv > g_mic_decim_peak) g_mic_decim_peak = mv;
      }
      PushMicrophoneSamples(g_mic_converted[slot], (unsigned)produced);
    }
    batch_had_audio = true;
  }

  if (batch_had_audio && !batch_had_error)
    InterlockedExchange(&g_mic_healthy, 1);
  if (g_mic_active && !g_stopping) {
    PrepareMicSlot(slot);
    InterlockedExchange(&g_mic_busy[slot], 1);
    if (UsbTransportIsochInDomain(g_io_handle, &g_mic_isoch[slot],
                                  g_mic_packet_lengths[slot]) >= 0)
      return 0;
    InterlockedExchange(&g_mic_active, 0);
    InterlockedExchange(&g_mic_healthy, 0);
  }
  InterlockedExchange(&g_mic_busy[slot], 0);
  return 0;
}

static void PrimeMicrophoneStream(void*) {
  if (!g_capture_supported || g_stopping) return;
  InterlockedExchange(&g_mic_active, 1);
  for (int slot = 0; slot < kMicRingDepth; ++slot) {
    PrepareMicSlot(slot);
    InterlockedExchange(&g_mic_busy[slot], 1);
    if (UsbTransportIsochInDomain(g_io_handle, &g_mic_isoch[slot],
                                  g_mic_packet_lengths[slot]) < 0) {
      InterlockedExchange(&g_mic_busy[slot], 0);
      InterlockedExchange(&g_mic_active, 0);
      InterlockedExchange(&g_mic_healthy, 0);
      return;
    }
  }
}

static LONG __cdecl HidInterruptComplete(DWORD transfer, LONG status) {
  if (transfer != (DWORD)&g_hid_trb || !UsbTransportComplete((void*)transfer))
    return 0;
  if (status == 0 && !g_stopping && g_hid_active && g_hid_max_packet > 0) {
    InvalidateDmaRange(g_hid_packet, sizeof(g_hid_packet));
    ++g_hid_rx_count;
    const DWORD raw_len = g_hid_trb.length;
    g_hid_last_rx_len = raw_len;
    const DWORD rx_len = (DWORD)hid_volume::ResolveInterruptLength(
        raw_len, g_hid_max_packet);
    if (rx_len > 0u) {
      DWORD report = 0;
      const DWORD copy_len = rx_len < 4u ? rx_len : 4u;
      for (DWORD i = 0; i < copy_len; ++i)
        report |= (DWORD)g_hid_packet[i] << (8 * i);
      g_hid_last_report = report;
      if (g_hid_volume_map.valid) {
        hid_volume::DecodeResult dec = {};
        if (hid_volume::DecodeReport(g_hid_volume_map, g_hid_packet, rx_len,
                                     g_hid_dpc_held_mask, &dec) &&
            dec.matched) {
          const BYTE rising =
              (BYTE)((dec.held_mask & ~g_hid_dpc_held_mask) | dec.pulse_mask);
          g_hid_dpc_held_mask = dec.held_mask;
          InterlockedExchange(&g_hid_held_mask, (LONG)dec.held_mask);
          if (rising) OrAtomicMask(&g_hid_press_latch, (LONG)rising);
        }
      }
    }
    const DWORD rx_byte = g_hid_rx_count > 0xFFu ? 0xFFu : g_hid_rx_count;
    UpdateHidInitInfoBits(0x00FF0000u, rx_byte << 16);
    memset(g_hid_packet, 0, sizeof(g_hid_packet));
    InvalidateDmaRange(g_hid_packet, sizeof(g_hid_packet));
    g_hid_trb.saved_endpoint = g_hid_trb.endpoint;
    g_hid_trb.callback = (DWORD)ua_thunk_hid_urb_complete;
    g_hid_trb.flags = 1;
    g_hid_trb.buffer = g_hid_packet;
    g_hid_trb.length = g_hid_max_packet;
    if (UsbTransportAsyncInDomain(g_io_handle, &g_hid_trb) >= 0) return 0;
  }
  g_hid_dpc_held_mask = 0;
  InterlockedExchange(&g_hid_held_mask, 0);
  InterlockedExchange(&g_hid_press_latch, 0);
  InterlockedExchange(&g_hid_busy, 0);
  return 0;
}

static void PrimeHidInterrupt(void*) {
  if (g_stopping || !g_hid_trb.endpoint || g_hid_max_packet == 0) return;
  g_hid_dpc_held_mask = 0;
  InterlockedExchange(&g_hid_held_mask, 0);
  InterlockedExchange(&g_hid_press_latch, 0);
  InterlockedExchange(&g_hid_active, 1);
  memset(g_hid_packet, 0, sizeof(g_hid_packet));
  InvalidateDmaRange(g_hid_packet, sizeof(g_hid_packet));
  g_hid_trb.saved_endpoint = g_hid_trb.endpoint;
  g_hid_trb.callback = (DWORD)ua_thunk_hid_urb_complete;
  g_hid_trb.flags = 1;
  g_hid_trb.buffer = g_hid_packet;
  g_hid_trb.length = g_hid_max_packet;
  InterlockedExchange(&g_hid_busy, 1);
  if (UsbTransportAsyncInDomain(g_io_handle, &g_hid_trb) < 0) {
    InterlockedExchange(&g_hid_busy, 0);
    InterlockedExchange(&g_hid_active, 0);
  }
}

static void StartIsoch() {
#if USB_AUDIO360_TEST_STAGE == 0
  if (g_stopping) return;
  unsigned maximum = g_profile.endpoint_packet_size /
      (kChannels * g_profile.bytes_per_sample);
  if (maximum > kMaxFramesPerUsbPacket) maximum = kMaxFramesPerUsbPacket;
  if (!g_playback_pacer.Begin(g_format.sync == uac::kAsynchronous, maximum)) {
    SetupFailed(0xe00a);
    return;
  }
  if (g_format.feedback.address) {
    for (int slot = 0; slot < kFeedbackRingDepth; ++slot)
      PrepareFeedbackSlot(slot);
  }
  for (int slot = 0; slot < kIsochRingDepth; ++slot) {
    g_isoch[slot].endpoint = g_isoch[0].endpoint;
    g_isoch[slot].saved_endpoint = g_isoch[0].endpoint;
    g_isoch[slot].buffer = g_usb_packets[slot];
    g_isoch[slot].packet_count = kIsochPacketCount;
    g_isoch[slot].callback = (DWORD)ua_thunk_isoch_urb_complete;
  }
  UsbAudioCapSetupInfo =
      (UsbAudioCapSetupInfo & ~1u) |
      ((g_capture_supported && g_mic_isoch[0].endpoint) ? 1u : 0u);
  g_setup_stage = kFinished;
  UsbAudioDiagnostic[32] = kFinished;
  UsbAudioDiagnostic[53] = 1;
  InterlockedExchange(&g_streaming, 1);
#endif
}

static void SetupOnlyReady() {
  g_setup_stage = kFinished;
  UsbAudioDiagnostic[32] = kFinished;
  UsbAudioDiagnostic[53] = 1;
}

// Called only in the USB DPC domain, after copying completion metadata.
// Keep the slot busy across resubmission; no worker can reuse its storage.
static bool SubmitBoundedSlot(unsigned direction, int slot) {
#if USB_AUDIO360_TEST_STAGE == 5
  if (g_stopping || !g_test_budget.Take(direction, GetTickCount())) return false;
  volatile LONG* busy = direction ? &g_feedback_busy[slot] : &g_isoch_slot_busy[slot];
  UsbIsochTrb* trb = direction ? &g_feedback_isoch[slot] : &g_isoch[slot];
  WORD* lengths = direction ? g_feedback_packet_lengths[slot] : g_packet_lengths[slot];
  if (!direction) {
    uac::PcmPacketBuilder builder(g_usb_packets[slot], kIsochBufferStride,
        g_profile.bytes_per_sample, g_format.valid_bits, g_profile.endpoint_packet_size);
    bool nonzero_batch = false;
    for (int packet = 0; packet < kIsochPacketCount; ++packet) {
      unsigned frames;
      DWORD now = GetTickCount();
      UsbAudioDiagnostic[31] = g_test_pacer.age(now);
      if (!g_test_pacer.Next(now, &frames)) {
        UsbAudioDiagnostic[38] = 0xe009; // Missing/stale feedback or invalid pacing.
        InterlockedExchange(&g_stopping, 1);
        return false;
      }
      BYTE* packet_data = builder.Append(frames, &lengths[packet]);
      if (!packet_data) {
        UsbAudioDiagnostic[38] = 0xe00a;
        InterlockedExchange(&g_stopping, 1);
        return false;
      }
      for (unsigned frame = 0; frame < frames; ++frame) {
        // Multiply rather than left-shifting a negative signed value.
        unsigned frame_index = g_test_tone_frame++;
        int tone = uac::TestToneSample(frame_index);
#if USB_AUDIO360_DEBUG_API
        tone = g_debug_silent ? 0 : uac::TestToneSample(frame_index % 96000);
#endif
        LONG sample = (LONG)tone * 65536;
        BYTE* destination = packet_data +
            frame * kChannels * g_profile.bytes_per_sample;
        builder.Stereo(destination, (unsigned)sample, (unsigned)sample);
        ++UsbAudioToneDiagnostic[6];
        unsigned peak = (unsigned)(tone < 0 ? -tone : tone);
        if (peak) { ++UsbAudioToneDiagnostic[7]; nonzero_batch = true; }
        if (peak > UsbAudioToneDiagnostic[8]) UsbAudioToneDiagnostic[8] = peak;
        if (peak >= 800 && !UsbAudioToneDiagnostic[15]) {
          DWORD left = 0, right = 0;
          for (unsigned b = 0; b < g_profile.bytes_per_sample; ++b) {
            left |= (DWORD)destination[b] << (b * 8);
            right |= (DWORD)destination[g_profile.bytes_per_sample + b] << (b * 8);
          }
          UsbAudioToneDiagnostic[9] = frame_index;
          UsbAudioToneDiagnostic[10] = left;
          UsbAudioToneDiagnostic[11] = right;
          UsbAudioToneDiagnostic[12] = slot;
          UsbAudioToneDiagnostic[13] = UsbAudioDiagnostic[4] + 1;
          UsbAudioToneDiagnostic[15] = 1; // CPU snapshot, not DMA visibility proof.
        }
      }
      if (!UsbAudioDiagnostic[27] || frames < UsbAudioDiagnostic[27])
        UsbAudioDiagnostic[27] = frames;
      if (frames > UsbAudioDiagnostic[28]) UsbAudioDiagnostic[28] = frames;
    }
    trb->length = builder.total(); // Only completed/unsubmitted slots reach here.
    FlushDmaRange(g_usb_packets[slot], trb->length);
    if (nonzero_batch) ++UsbAudioToneDiagnostic[14];
  }
  InterlockedExchange(busy, 1);
  ++UsbAudioDiagnostic[4 + direction];
  LONG status = UsbTransportIsochInDomain(g_io_handle, trb, lengths);
  if (status < 0) {
    --UsbAudioDiagnostic[4 + direction];
    UsbAudioDiagnostic[38] = (DWORD)status;
    InterlockedExchange(&g_stopping, 1);
    return false;  // Adapter rejected this submission before the raw host call.
  }
  return true;
#else
  return false;
#endif
}

// Called only from the USB DPC domain. Completed slot storage is refilled and
// resubmitted there; the render callback only publishes frames to the PCM ring.
static bool SubmitContinuousSlot(unsigned direction, int slot) {
#if USB_AUDIO360_TEST_STAGE == 0
  if (g_stopping || !g_streaming || slot < 0 || slot >= 2) return false;
  volatile LONG* busy = direction ? &g_feedback_busy[slot] : &g_isoch_slot_busy[slot];
  UsbIsochTrb* trb = direction ? &g_feedback_isoch[slot] : &g_isoch[slot];
  WORD* lengths = direction ? g_feedback_packet_lengths[slot] : g_packet_lengths[slot];
  if (!direction && !FillUsbPacket(slot)) {
    SetupFailed(0xe00a);
    return false;
  }
  if (direction) PrepareFeedbackSlot(slot);
  InterlockedExchange(busy, 1);
  ++UsbAudioDiagnostic[4 + direction];
  LONG status = UsbTransportIsochInDomain(g_io_handle, trb, lengths);
  if (status < 0) {
    --UsbAudioDiagnostic[4 + direction];
    SetupFailed((DWORD)status);
    InterlockedExchange(busy, 0);
    return false;
  }
  return true;
#else
  return false;
#endif
}

static void PrimeContinuousStream(void*) {
#if USB_AUDIO360_TEST_STAGE == 0
  if (g_stopping) {
    SetupFailed(0xe00e);
    return;
  }
  for (int slot = 0; slot < 2; ++slot) {
    if (!SubmitContinuousSlot(0, slot)) return;
    if (g_format.feedback.address && !SubmitContinuousSlot(1, slot)) return;
  }
  if (g_capture_supported && g_mic_isoch[0].endpoint && !g_mic_active) {
    PrimeMicrophoneStream(0);
  }
#endif
}

static void PrimeBoundedStream(void*) {
#if USB_AUDIO360_TEST_STAGE == 5
  g_test_started = GetTickCount();
  unsigned maximum = g_profile.endpoint_packet_size / (kChannels * g_profile.bytes_per_sample);
  if (maximum > kMaxFramesPerUsbPacket) maximum = kMaxFramesPerUsbPacket;
  if (!g_test_pacer.Begin(g_test_started, maximum)) {
    UsbAudioDiagnostic[38] = 0xe00a;
    InterlockedExchange(&g_stopping, 1);
    return;
  }
  g_test_budget.Begin(g_test_started);
  for (int slot = 0; slot < 2; ++slot) {
    SubmitBoundedSlot(0, slot);
    SubmitBoundedSlot(1, slot);
  }
#endif
}

static void BoundedStreamTick() {
#if USB_AUDIO360_TEST_STAGE == 5
  if (g_stopping) return;
  DWORD now = GetTickCount();
  UsbAudioDiagnostic[21] = now - g_test_started;
  if (g_endpoint_phase == 7) {
    DWORD pending = 0;
    for (int i = 0; i < 2; ++i)
      pending += (g_isoch_slot_busy[i] != 0) + (g_feedback_busy[i] != 0);
    UsbAudioDiagnostic[20] = pending;
    if (!pending) {
      UsbAudioDiagnostic[60] =
          (UsbAudioDiagnostic[4] != UsbAudioDiagnostic[15]) +
          (UsbAudioDiagnostic[5] != UsbAudioDiagnostic[13]);
      if (UsbAudioDiagnostic[60]) { SetupFailed(0xe008); return; }
      UsbAudioDiagnostic[59] = 1;
      UsbAudioDiagnostic[58] = 4;  // All submitted transfers completed.
      SetupOnlyReady();
    } else if (now - g_test_drain_started >= 1000) SetupFailed(0xe007);
    return;
  }
  if (g_test_cancelled || now - g_test_started >= g_test_duration) {
    g_endpoint_phase = 7;
    g_test_drain_started = now;
    UsbAudioDiagnostic[58] = 3;  // Stop submitting; retain all storage.
    return;
  }
  // Worker observes only; replenishment and budget accounting are DPC-owned.
#endif
}

static void PrepareBoundedStream(void*) {
#if USB_AUDIO360_TEST_STAGE == 5
  if (g_stopping || !UsbTransportIdleInDomain()) { SetupFailed(0xe00e); return; }
  const DWORD feedback_bytes = g_format.feedback.max_packet_bytes;
  if (!g_format.feedback.address || (feedback_bytes != 3 && feedback_bytes != 4)) {
    SetupFailed(0xe006); return;
  }
  for (int slot = 0; slot < 2; ++slot) {
    g_isoch[slot].endpoint = g_isoch[0].endpoint;
    g_isoch[slot].saved_endpoint = g_isoch[0].endpoint;
    g_isoch[slot].buffer = g_usb_packets[slot];
    g_isoch[slot].length = 4 * 48 * 2 * g_profile.bytes_per_sample;
    g_isoch[slot].packet_count = 4;
    g_isoch[slot].callback = (DWORD)ua_thunk_isoch_urb_complete;
    memset(g_usb_packets[slot], 0, kIsochBufferStride);
    g_feedback_isoch[slot].endpoint = g_feedback_isoch[0].endpoint;
    g_feedback_isoch[slot].saved_endpoint = g_feedback_isoch[0].endpoint;
    g_feedback_isoch[slot].buffer = g_feedback_packets[slot];
    g_feedback_isoch[slot].length = 4 * feedback_bytes;
    g_feedback_isoch[slot].packet_count = 4;
    g_feedback_isoch[slot].callback = (DWORD)ua_thunk_feedback_urb_complete;
    for (int i = 0; i < 4; ++i) {
      g_packet_lengths[slot][i] = (WORD)(48 * 2 * g_profile.bytes_per_sample);
      g_feedback_packet_lengths[slot][i] = (WORD)feedback_bytes;
    }
  }
  g_endpoint_phase = 6;
  UsbAudioDiagnostic[58] = 2;
  PrimeBoundedStream(0);
#endif
}

static void BeginBoundedStream() {
  LONG status = UsbTransportRun(PrepareBoundedStream, 0);
  if (status < 0) SetupFailed(status);
}

static void BeginStageAAfterOpen() {
  g_endpoint_phase = 0;
  if (g_capture_first_flow) {
    ActivateCaptureInterface();
  } else if (!g_hw_controls_done) {
    StartPreStreamHwControls();
  } else {
    ActivateInterface();
  }
}

// Nonblocking gaps allow the debug monitor to observe each boundary. Endpoint
// objects remain owned by this single attachment until reboot; never recycled.
static void EndpointOpenTick() {
#if USB_AUDIO360_TEST_STAGE == 0 || (USB_AUDIO360_TEST_STAGE >= 2 && USB_AUDIO360_TEST_STAGE <= 5)
  if (g_endpoint_phase == 8) {
    if (g_stopping) return;
    if ((LONG)(g_pcm_write - g_pcm_read) >= kPcmTargetFrames ||
        (LONG)(GetTickCount() - g_endpoint_phase_time) >= 1500) {
      BeginStageAAfterOpen();
    }
    return;
  }
  if (g_endpoint_phase >= 6) { BoundedStreamTick(); return; }
  if (g_endpoint_phase == 5) {
    if (g_stopping) return;
#if USB_AUDIO360_TEST_STAGE == 4
    const bool completed = UsbAudioDiagnostic[13] && !g_feedback_busy[0];
    const int status_base = 40;
#else
    const bool completed = UsbAudioDiagnostic[15] && !g_isoch_slot_busy[0];
    const int status_base = 23;
#endif
    if (completed) {
      UsbAudioDiagnostic[59] = 1;  // Completion received, not proof of audio.
      UsbAudioDiagnostic[60] = 0;
      for (int i = 0; i < kIsochPacketCount; ++i)
        if (UsbAudioDiagnostic[status_base + i]) ++UsbAudioDiagnostic[60];
      SetupOnlyReady();
    } else if (GetTickCount() - g_endpoint_phase_time >= 1000) {
      SetupFailed(0xe005);  // Timeout: retain storage, never retry/reuse.
    }
    return;
  }
#if USB_AUDIO360_TEST_STAGE == 0
  const DWORD step_wait_ms = 5u;
#else
  const DWORD step_wait_ms = 250u;
#endif
  if (g_stopping ||
      (g_endpoint_phase_time != 0 &&
       (LONG)(GetTickCount() - g_endpoint_phase_time) < (LONG)step_wait_ms))
    return;
  LONG status = 0;
  if (g_endpoint_phase == 1) {
    UsbAudioDiagnostic[55] = 3;  // Before opening OUT.
    status = UsbTransportOpen(
        g_io_handle, g_profile.endpoint_address,
        g_profile.endpoint_packet_size, 1, (DWORD*)&g_isoch[0]);
    UsbAudioDiagnostic[11] = status;
    if (status < 0) { SetupFailed(status); return; }
    UsbAudioDiagnostic[55] = 4;  // OUT opened, no transfer queued.
    g_endpoint_phase = 2;
  } else if (g_endpoint_phase == 2) {
    if (g_format.feedback.address) {
      UsbAudioDiagnostic[55] = 5;  // Before opening feedback IN.
      status = UsbTransportOpen(
          g_io_handle, g_profile.feedback_endpoint_address,
          g_profile.feedback_endpoint_packet_size, 1, (DWORD*)&g_feedback_isoch[0]);
      UsbAudioDiagnostic[12] = status;
      if (status < 0) { SetupFailed(status); return; }
    }
    if (g_capture_supported) {
      status = UsbTransportOpen(
          g_io_handle, g_capture_format.data.address,
          g_capture_format.data.max_packet_bytes, 1,
          (DWORD*)&g_mic_isoch[0]);
      UsbAudioCapOpenStatus = (DWORD)status;
      if (status < 0) {
        g_capture_supported = false;
        g_capture_first_flow = false;
      }
    }
#if USB_AUDIO360_TEST_STAGE == 0
    if (!g_has_xinput_interface && g_hid_count > 0) {
      const unsigned hid_slot =
          g_hid_open_index < g_hid_count ? g_hid_open_index : 0u;
      if (g_hid_interfaces[hid_slot].interrupt_in_address != 0) {
        const WORD max_pkt =
            g_hid_interfaces[hid_slot].interrupt_in_max_packet <= 64u
                ? g_hid_interfaces[hid_slot].interrupt_in_max_packet
                : 64u;
        const BYTE interval =
            g_hid_interfaces[hid_slot].interrupt_in_interval <= 16u
                ? g_hid_interfaces[hid_slot].interrupt_in_interval
                : 16u;
        LONG hid_st = UsbTransportOpenInterrupt(
            g_io_handle, g_hid_interfaces[hid_slot].interrupt_in_address,
            max_pkt, interval, &g_hid_trb.endpoint);
        if (hid_st >= 0 && g_hid_trb.endpoint) {
          g_hid_max_packet = max_pkt;
          UpdateHidInitInfoBits(0x6000u, 0x100u | ((hid_slot & 3u) << 13));
          if (UsbTransportRun(PrimeHidInterrupt, 0) < 0)
            UpdateHidInitInfoBits(0u, 0x20000000u);
        } else {
          UpdateHidInitInfoBits(0u, 0x40000000u);
        }
      }
    }
#endif
    UsbAudioDiagnostic[55] = 6;  // Endpoint opens completed.
    g_endpoint_phase = 3;
  } else if (g_endpoint_phase == 3) {
    UsbAudioDiagnostic[55] = 7;
    UsbAudioDiagnostic[57] = 1;  // Activation/open-only test passed.
#if USB_AUDIO360_TEST_STAGE == 0
    if ((LONG)(g_pcm_write - g_pcm_read) >= kPcmTargetFrames) {
      BeginStageAAfterOpen();
      return;
    }
    g_endpoint_phase = 8;
    g_endpoint_phase_time = GetTickCount();
    return;
#elif USB_AUDIO360_TEST_STAGE >= 3 && USB_AUDIO360_TEST_STAGE <= 5
    g_endpoint_phase = 4;
#else
    SetupOnlyReady();
#endif
  } else if (g_endpoint_phase == 4) {
#if USB_AUDIO360_TEST_STAGE == 5
#if USB_AUDIO360_DEBUG_API
    // Open once, then wait for a remotely requested bounded test.
    g_endpoint_phase = 7;
    SetupOnlyReady();
#else
    BeginBoundedStream();
#endif
#endif
#if USB_AUDIO360_TEST_STAGE == 4
    const DWORD packet_bytes = g_format.feedback.max_packet_bytes;
    if (!g_format.feedback.address || (packet_bytes != 3 && packet_bytes != 4)) {
      SetupFailed(0xe006); return;
    }
    UsbAudioDiagnostic[58] = 1;
    g_feedback_isoch[0].saved_endpoint = g_feedback_isoch[0].endpoint;
    g_feedback_isoch[0].buffer = g_feedback_packets[0];
    g_feedback_isoch[0].length = kFeedbackPacketCount * packet_bytes;
    g_feedback_isoch[0].packet_count = kFeedbackPacketCount;
    g_feedback_isoch[0].callback = (DWORD)ua_thunk_feedback_urb_complete;
    memset(g_feedback_packets[0], 0, sizeof(g_feedback_packets[0]));
    for (int i = 0; i < kFeedbackPacketCount; ++i)
      g_feedback_packet_lengths[0][i] = (WORD)packet_bytes;
    g_endpoint_phase = 5;
    InterlockedExchange(&g_feedback_busy[0], 1);
    LONG submitted = UsbTransportIsoch(g_io_handle, &g_feedback_isoch[0],
                                       g_feedback_packet_lengths[0]);
    if (submitted < 0) { SetupFailed(submitted); return; }
    UsbAudioDiagnostic[58] = 2;
#endif
#if USB_AUDIO360_TEST_STAGE == 3
    UsbAudioDiagnostic[58] = 1;  // Before the single submission.
    g_isoch[0].saved_endpoint = g_isoch[0].endpoint;
    g_isoch[0].buffer = g_usb_packets[0];
    g_isoch[0].length = kIsochPacketCount * kFramesPerUsbPacket *
                        kChannels * g_profile.bytes_per_sample;
    g_isoch[0].packet_count = kIsochPacketCount;
    g_isoch[0].callback = (DWORD)ua_thunk_isoch_urb_complete;
    memset(g_usb_packets[0], 0, kIsochBufferStride);
    for (int i = 0; i < kIsochPacketCount; ++i)
      g_packet_lengths[0][i] = kFramesPerUsbPacket * kChannels *
                              g_profile.bytes_per_sample;
    // Commit the phase before calling the host: completion may be immediate.
    g_endpoint_phase = 5;
    InterlockedExchange(&g_isoch_slot_busy[0], 1);
    LONG submitted = UsbTransportIsoch(g_io_handle, &g_isoch[0], g_packet_lengths[0]);
    if (submitted < 0) { SetupFailed(submitted); return; }
    UsbAudioDiagnostic[58] = 2;  // Queue routine returned (void, not a status).
#endif
  }
  g_endpoint_phase_time = GetTickCount();
#endif
}

static void ActivateInterface() {
#if USB_AUDIO360_TEST_STAGE == 1
  SetupOnlyReady();
#else
  UsbAudioDiagnostic[55] = 1;  // Before SET_INTERFACE active alternate.
  QueueControl(1, 11, g_profile.alternate_setting, g_profile.interface_number,
               0, 0, kActive);
#endif
}

static void VerifyInterface() {
  QueueControl(0x81, 10, 0, g_profile.interface_number, 1,
               g_control_data, kVerifyInterface);
}

static void ReadVolumeOrActivate() {
  if (g_read_feature_id && uac::ControlReadable(g_read_feature_controls, 2))
    QueueControl(0xa1, 1, 0x0200,
        ((WORD)g_read_feature_id << 8) | g_profile.control_interface_number,
        2, g_control_data, kReadVolume);
  else {
#if USB_AUDIO360_TEST_STAGE == 0
    g_hw_op_index = 0;
    IssueNextHwControlOrContinue();
#else
    ActivateInterface();
#endif
  }
}

static void ReadMuteOrVolume() {
  if (g_read_feature_id && uac::ControlReadable(g_read_feature_controls, 1))
    QueueControl(0xa1, 1, 0x0100,
        ((WORD)g_read_feature_id << 8) | g_profile.control_interface_number,
        1, g_control_data, kReadMute);
  else ReadVolumeOrActivate();
}

static void ClockReady() {
#if USB_AUDIO360_TEST_STAGE == 1
  SetupOnlyReady();
#elif USB_AUDIO360_TEST_STAGE >= 2 && USB_AUDIO360_TEST_STAGE <= 4
  ActivateInterface();  // Isolate activation/open; no feature-unit writes yet.
#else
  if (g_profile.feature_unit_id)
    QueueControl(0x21, 1, 0x0100,
        ((WORD)g_profile.feature_unit_id << 8) | g_profile.control_interface_number,
        1, &g_unmuted, kUnmute);
  else ReadMuteOrVolume();
#endif
}

static void FinishActivation() {
#if USB_AUDIO360_DEBUG_API
  if (g_debug_controls) {
    g_debug_controls = false;
    SetupOnlyReady();
    return;
  }
#endif
#if USB_AUDIO360_TEST_STAGE != 1
  g_setup_stage = kOpening;
  UsbAudioDiagnostic[32] = kOpening;
  g_endpoint_phase = 1;
  g_endpoint_phase_time = (USB_AUDIO360_TEST_STAGE == 0) ? 0 : GetTickCount();
#else
  SetupOnlyReady();
#endif
}

static void DisableCaptureAndFinish(DWORD error) {
  g_capture_supported = false;
  g_capture_first_flow = false;
  UsbAudioActivationDiagnostic[15] = error;
  InterlockedExchange(&g_mic_active, 0);
  InterlockedExchange(&g_mic_healthy, 0);
#if USB_AUDIO360_TEST_STAGE == 0
  if (!g_hw_controls_done) {
    StartPreStreamHwControls();
    return;
  }
  StartIsoch();
#else
  FinishActivation();
#endif
}

static void ActivateCaptureInterface() {
  QueueControl(1, 11, g_capture_format.alternate,
               g_capture_format.interface_number, 0, 0, kCaptureActive);
}

static void StartCaptureStreamOrIsoch() {
#if USB_AUDIO360_TEST_STAGE == 0
  if (g_capture_supported && g_mic_isoch[0].endpoint &&
      !g_capture_first_flow && !g_mic_active) {
    ActivateCaptureInterface();
    return;
  }
#endif
  StartIsoch();
}

static void StartCaptureOrFinish() {
#if USB_AUDIO360_TEST_STAGE == 0
  FinishActivation();
#else
  FinishActivation();
#endif
}

static void StartCapturePreRateOrActive() {
  if (uac::ShouldPreProgramCaptureRate(
          g_capture_format.version, g_capture_format.endpoint_rate_control,
          uac::IsFixedUac1CaptureRate(g_capture_format))) {
    QueueControl(0x22, 1, 0x0100, g_capture_format.data.address, 3,
                 g_capture_sample_rate, kCapturePreRate);
  } else {
    ActivateCaptureInterface();
  }
}

static void VerifyCaptureRateOrInterface() {
  if (g_capture_format.version == 1 && g_capture_format.endpoint_rate_control) {
    memset(g_control_data, 0, 4);
    QueueControl(0xa2, 0x81, 0x0100, g_capture_format.data.address, 3,
                 g_control_data, kVerifyCaptureRate);
  } else {
    QueueControl(0x81, 10, 0, g_capture_format.interface_number, 1,
                 g_control_data, kVerifyCapture);
  }
}

static void IssueNextHwControlOrContinue();

static void StartPreStreamHwControls() {
  g_hw_capture_phase = false;
  g_hw_op_index = 0;
  IssueNextHwControlOrContinue();
}

static void AdvanceHidInitOrClock() {
  if (g_hid_index < g_hid_count) {
    QueueControl(0x21, 0x0A /* SET_IDLE */, 0x0000,
                 g_hid_interfaces[g_hid_index].interface_number, 0, 0,
                 kHidSetIdle);
    return;
  }
  if (uac::ActionAfterInactive(g_profile.audio_class_version) ==
      uac::kBeginClockSetup) {
    g_setup_stage = kClock;
    g_clock.Begin(g_configuration_descriptor,
        Read16(g_configuration_descriptor + 2), g_profile.control_interface_number,
        g_profile.clock_source_id, GetTickCount());
  } else if (g_capture_first_flow) {
    FinishActivation();
  } else {
    StartPreStreamHwControls();
  }
}

static void StartCaptureHwControlsOrFinish() {
  g_hw_capture_phase = true;
  g_hw_op_index = 0;
  IssueNextHwControlOrContinue();
}

static bool IsHwControlStage() {
  return g_setup_stage == kHwMuteCur || g_setup_stage == kHwUnmute ||
         g_setup_stage == kHwVolumeCur || g_setup_stage == kHwVolumeMin ||
         g_setup_stage == kHwVolumeRange || g_setup_stage == kHwVolumeSet;
}

static void IssueNextHwControlOrContinue() {
#if USB_AUDIO360_TEST_STAGE != 0
  StartCaptureOrFinish();
#else
  while (g_hw_op_index < g_hw_op_count) {
    const HwControlOp op = g_hw_ops[g_hw_op_index++];
    const WORD index = ((WORD)op.unit_id << 8) | op.control_if;
    g_hw_active_unit = op.unit_id;
    g_hw_active_channel = op.channel;
    g_hw_active_control_if = op.control_if;
    g_hw_active_is_capture = op.is_capture;
    g_hw_raw_min = 0;
    g_hw_raw_cur = 0;
    g_hw_have_min = false;
    g_hw_have_cur = false;
    const BYTE uac_ver = op.is_capture ? g_capture_format.version
                                       : g_profile.audio_class_version;
    if (op.kind == kHwOpUnmute) {
      if (uac_ver == 1) {
        memset(g_control_data, 0, 4);
        QueueControl(0xa1, 0x81 /* GET_CUR */, (WORD)(0x0100u | op.channel),
                     index, 1, g_control_data, kHwMuteCur);
      } else {
        g_control_data[0] = 0;
        QueueControl(0x21, 0x01 /* SET_CUR */, (WORD)(0x0100u | op.channel),
                     index, 1, g_control_data, kHwUnmute);
      }
      return;
    }
    if (uac_ver == 1) {
      memset(g_control_data, 0, 4);
      QueueControl(0xa1, 0x81 /* GET_CUR */, (WORD)(0x0200u | op.channel), index,
                   2, g_control_data, kHwVolumeCur);
    } else {
      memset(g_control_data, 0, 64);
      QueueControl(0xa1, 0x02 /* RANGE */, (WORD)(0x0200u | op.channel), index,
                   64, g_control_data, kHwVolumeRange);
    }
    return;
  }
  g_hw_controls_done = true;
  if (g_isoch[0].endpoint != 0) {
    ActivateInterface();
  } else {
    FinishActivation();
  }
#endif
}

static void CompleteHwControl(LONG status, DWORD received) {
  const WORD index = ((WORD)g_hw_active_unit << 8) | g_hw_active_control_if;
  if (g_setup_stage == kHwMuteCur) {
    g_control_data[0] = 0;
    QueueControl(0x21, 0x01 /* SET_CUR */,
                 (WORD)(0x0100u | g_hw_active_channel), index, 1,
                 g_control_data, kHwUnmute);
    return;
  }
  if (g_setup_stage == kHwVolumeCur) {
    if (status == 0 && received == 2) {
      g_hw_raw_cur = Read16(g_control_data);
      g_hw_have_cur = true;
    }
    memset(g_control_data, 0, 4);
    QueueControl(0xa1, 0x82 /* GET_MIN */,
                 (WORD)(0x0200u | g_hw_active_channel), index, 2,
                 g_control_data, kHwVolumeMin);
    return;
  }
  if (g_setup_stage == kHwVolumeMin) {
    if (status == 0 && received == 2) {
      g_hw_raw_min = Read16(g_control_data);
      g_hw_have_min = true;
    }
    memset(g_control_data, 0, 4);
    QueueControl(0xa1, 0x83 /* GET_MAX */,
                 (WORD)(0x0200u | g_hw_active_channel), index, 2,
                 g_control_data, kHwVolumeRange);
    return;
  }
  if (status != 0) {
    if (g_hw_active_is_capture) UsbAudioCapHwVolErr = (DWORD)status;
    else UsbAudioActivationDiagnostic[12] = (DWORD)status;
    IssueNextHwControlOrContinue();
    return;
  }
  if (g_setup_stage == kHwVolumeRange) {
    WORD raw_max = 0;
    bool have_max = false;
    const BYTE uac_ver = g_hw_active_is_capture ? g_capture_format.version
                                       : g_profile.audio_class_version;
    if (uac_ver == 1) {
      if (received == 2) {
        raw_max = Read16(g_control_data);
        have_max = raw_max != 0x8000u;
      }
    } else if (received >= 8) {
      WORD subranges = Read16(g_control_data);
      if (subranges >= 1 && received >= 2u + (DWORD)subranges * 6u) {
        for (WORD i = 0; i < subranges; ++i) {
          WORD wmin = Read16(g_control_data + 2u + (DWORD)i * 6u);
          WORD wmax = Read16(g_control_data + 2u + (DWORD)i * 6u + 2u);
          if (wmax == 0x8000u) continue;
          if (!have_max || (SHORT)wmax > (SHORT)raw_max) {
            raw_max = wmax;
            have_max = true;
            if (wmin != 0x8000u) {
              g_hw_raw_min = wmin;
              g_hw_have_min = true;
            }
          }
        }
      }
    }
    if (!have_max) {
      if (g_hw_active_is_capture) UsbAudioCapHwVolErr = 0xe501u;
      else UsbAudioActivationDiagnostic[12] = 0xe501u;
      IssueNextHwControlOrContinue();
      return;
    }
    WORD target_cur = g_hw_active_is_capture
        ? uac::SelectInitialCaptureHardwareVolumeRange(
              g_hw_have_min, g_hw_raw_min, raw_max, g_hw_have_cur, g_hw_raw_cur)
        : uac::SelectInitialHardwareVolume(raw_max);
    if (g_hw_active_is_capture) {
      UsbAudioCapHwVolMax = raw_max;
      UsbAudioCapHwVolCur = target_cur;
      UsbAudioCapHwVolMin = g_hw_have_min ? (DWORD)g_hw_raw_min : 0xFFFFu;
      UsbAudioCapHwVolInit = g_hw_have_cur ? (DWORD)g_hw_raw_cur : 0xFFFFu;
    } else {
      UsbAudioActivationDiagnostic[14] = raw_max;
      UsbAudioHwVolumeApplied = target_cur;
    }
    if (!uac::ShouldWriteInitialFeatureVolume(
            g_hw_have_min, g_hw_raw_min, raw_max, g_hw_have_cur, g_hw_raw_cur,
            target_cur)) {
      IssueNextHwControlOrContinue();
      return;
    }
    g_control_data[0] = (BYTE)(target_cur & 0xFFu);
    g_control_data[1] = (BYTE)(target_cur >> 8);
    QueueControl(0x21, 0x01 /* SET_CUR */,
                 (WORD)(0x0200u | g_hw_active_channel), index, 2,
                 g_control_data, kHwVolumeSet);
    return;
  }
  if (g_setup_stage == kHwVolumeSet) {
    if (g_hw_active_is_capture) ++UsbAudioCapHwVolSet;
    else ++UsbAudioActivationDiagnostic[13];
  }
  IssueNextHwControlOrContinue();
}

static void ActivationVerified() {
  UsbAudioActivationDiagnostic[0] = 1;
#if USB_AUDIO360_TEST_STAGE == 0
  StartCaptureStreamOrIsoch();
#else
  g_hw_capture_phase = false;
  g_hw_op_index = 0;
  IssueNextHwControlOrContinue();
#endif
}

static void VerifyVolume() {
  if (g_read_feature_id && uac::ControlReadable(g_read_feature_controls, 2))
    QueueControl(0xa1, 1, 0x0200,
        ((WORD)g_read_feature_id << 8) | g_profile.control_interface_number,
        2, g_control_data, kVerifyVolume);
  else ActivationVerified();
}

static void VerifyMute() {
  if (g_read_feature_id && uac::ControlReadable(g_read_feature_controls, 1))
    QueueControl(0xa1, 1, 0x0100,
        ((WORD)g_read_feature_id << 8) | g_profile.control_interface_number,
        1, g_control_data, kVerifyMute);
  else VerifyVolume();
}

static bool IsNameStage() {
  return g_setup_stage == kNameLanguage || g_setup_stage == kNameProduct ||
      g_setup_stage == kNameManufacturer;
}

static void NamesDone(BYTE status) {
  InterlockedIncrement(&g_device_info_sequence);
  g_device_info.name_status = status;
  InterlockedIncrement(&g_device_info_sequence);
  g_setup_stage = kFinished;
}

static void RequestManufacturerName() {
  if (g_api && g_api->manufacturer_index)
    QueueControl(0x80, 6, 0x0300 | g_api->manufacturer_index,
                 g_name_language, 255, g_name_descriptor, kNameManufacturer);
  else NamesDone(1);
}

static void CompleteName(LONG status, DWORD received) {
  if (g_names_abandoned) { NamesDone(2); return; }
  if (g_setup_stage == kNameLanguage) {
    g_name_language = status == 0
        ? (WORD)usb_strings::Language(g_name_descriptor, received) : 0;
    if (!g_name_language) { NamesDone(2); return; }
    if (g_api && g_api->product_index)
      QueueControl(0x80, 6, 0x0300 | g_api->product_index,
                   g_name_language, 255, g_name_descriptor, kNameProduct);
    else RequestManufacturerName();
  } else {
    InterlockedIncrement(&g_device_info_sequence);
    WCHAR* destination = g_setup_stage == kNameProduct
        ? g_device_info.product_name : g_device_info.manufacturer_name;
    if (status == 0) usb_strings::Decode(g_name_descriptor, received, destination, 64);
    InterlockedIncrement(&g_device_info_sequence);
    if (g_setup_stage == kNameProduct) RequestManufacturerName();
    else NamesDone(status == 0 ? 1 : 2);
  }
}

static void BeginCaptureWarmup() {
  LONG st = UsbTransportRun(PrimeMicrophoneStream, 0);
  if (st < 0) {
    DisableCaptureAndFinish((DWORD)st);
    return;
  }
  g_setup_stage = kCaptureWarmup;
  UsbAudioDiagnostic[32] = kCaptureWarmup;
  g_capture_warmup_started = GetTickCount();
}

static void SetupTick() {
  if (g_stopping) { g_clock.Cancel(); return; }
  if (g_control_pending && g_control_done) {
    const LONG status = g_control_status;
    DWORD settle_ms =
        (g_setup_stage == kConfiguration || g_setup_stage == kInactive ||
         g_setup_stage == kActive || g_setup_stage == kUac1FallbackInactive ||
         g_setup_stage == kCaptureInactive || g_setup_stage == kCaptureActive ||
         g_setup_stage == kCaptureFallbackInactive)
            ? 5u
            : 2u;
    if (g_setup_stage == kCaptureRelatchInactive) settle_ms = 20u;
#if USB_AUDIO360_TEST_STAGE == 0
    if (status == 0) {
      const bool cap_needs_rate = uac::ActionAfterActive(
          g_capture_format.version, g_capture_format.endpoint_rate_control,
          uac::IsFixedUac1CaptureRate(g_capture_format),
          g_capture_rate_programmed) ==
          uac::kProgramEndpointRate;
      const bool play_needs_rate = uac::ActionAfterActive(
          g_profile.audio_class_version, g_format.endpoint_rate_control,
          g_format.fixed_48000, g_uac1_rate_programmed) ==
          uac::kProgramEndpointRate;
      if (g_setup_stage == kCaptureRate ||
          g_setup_stage == kCaptureRelatchActive ||
          g_setup_stage == kCaptureRelatchRate ||
          (g_setup_stage == kCaptureActive && !cap_needs_rate) ||
          (g_setup_stage == kCaptureActive && cap_needs_rate) ||
          (g_setup_stage == kActive && g_profile.audio_class_version == 1 &&
           (play_needs_rate || !g_capture_supported || !g_mic_isoch[0].endpoint)) ||
          (g_setup_stage == kUac1Rate &&
           (!g_capture_supported || !g_mic_isoch[0].endpoint))) {
        settle_ms = 0u;
      }
    }
#endif
    const DWORD completed_at =
        (DWORD)InterlockedCompareExchange(&g_control_completed_at, 0, 0);
    if (settle_ms && (LONG)(GetTickCount() - completed_at) < (LONG)settle_ms)
      return;
    const DWORD received = g_control.actual_length;
    InterlockedExchange(&g_control_pending, 0);
    InterlockedExchange(&g_control_done, 0);
    UsbAudioDiagnostic[35] = status;
    UsbAudioDiagnostic[36] = received;
    // Optional strings accept valid short reads and stalls. They are queried
    // only after playback is running and cannot make audio activation fail.
    if (IsNameStage()) { CompleteName(status, received); return; }
    // Sibling HID control-box init (e.g. headset MCU telemetry/mute report)
    // is best-effort and accepts short report descriptors and stalls.
    if (g_setup_stage == kHidSetIdle) {
      if (g_hid_index < g_hid_count &&
          g_hid_interfaces[g_hid_index].report_descriptor_length > 0) {
        const WORD req_len = uac::HidReportRequestLength(
            g_hid_interfaces[g_hid_index].report_descriptor_length);
        QueueControl(0x81, 6, 0x2200,
                     g_hid_interfaces[g_hid_index].interface_number, req_len,
                     g_name_descriptor, kHidReportDesc);
      } else {
        ++g_hid_index;
        AdvanceHidInitOrClock();
      }
      return;
    }
    if (g_setup_stage == kHidReportDesc) {
      if (status == 0 && received > 0) {
        const DWORD next_cnt = (UsbAudioHidInitInfo & 0xFFu) + 1u;
        UpdateHidInitInfoBits(0xFFu, next_cnt <= 0xFFu ? next_cnt : 0xFFu);
        const DWORD desc_len = received <= sizeof(g_name_descriptor)
                                   ? received
                                   : sizeof(g_name_descriptor);
        hid_volume::ReportMap candidate = {};
        if (hid_volume::ParseReportDescriptor(g_name_descriptor, desc_len,
                                              &candidate) &&
            g_hid_index < g_hid_count) {
          const bool has_ep =
              g_hid_interfaces[g_hid_index].interrupt_in_address != 0 &&
              g_hid_interfaces[g_hid_index].interrupt_in_max_packet > 0;
          const unsigned score =
              hid_volume::ScoreCandidateInterface(has_ep, candidate);
          if (score > g_hid_best_score) {
            g_hid_best_score = score;
            g_hid_open_index = g_hid_index;
            g_hid_volume_map = candidate;
            DWORD info_bits = ((g_hid_open_index & 3u) << 13);
            if (candidate.control_mask & hid_volume::kBtnVolUp)
              info_bits |= 0x0200u;
            if (candidate.control_mask & hid_volume::kBtnVolDown)
              info_bits |= 0x0400u;
            if (candidate.control_mask & hid_volume::kBtnMute)
              info_bits |= 0x0800u;
            if (candidate.uses_array) info_bits |= 0x1000u;
            if (candidate.has_report_id) info_bits |= 0x8000u;
            UpdateHidInitInfoBits(0xFE00u, info_bits);
          }
        }
      } else {
        UpdateHidInitInfoBits(0u, 0x80000000u);
      }
      ++g_hid_index;
      AdvanceHidInitOrClock();
      return;
    }
    // Playback Feature Unit unmute / max-volume init is strictly best-effort.
    if (IsHwControlStage()) { CompleteHwControl(status, received); return; }
    if (status != 0) {
      if (g_setup_stage == kCaptureRelatchInactive ||
          g_setup_stage == kCaptureRelatchActive ||
          g_setup_stage == kCaptureRelatchRate) {
        UsbAudioCapSetupInfo |= 0x10u;
        g_setup_stage = kFinished;
        return;
      }
      if (g_setup_stage == kCaptureInactive) {
#if USB_AUDIO360_TEST_STAGE == 0
        if (g_capture_first_flow) {
          QueueControl(1, 11, 0, g_profile.interface_number, 0, 0, kInactive);
        } else {
          AdvanceHidInitOrClock();
        }
#else
        StartCapturePreRateOrActive();
#endif
        return;
      }
      if (g_setup_stage == kCapturePreRate) {
        UsbAudioCapSetupInfo |= 4u;
        ActivateCaptureInterface();
        return;
      }
      if (g_setup_stage == kCaptureRate) {
#if USB_AUDIO360_TEST_STAGE != 0
        if ((UsbAudioCapSetupInfo & 4u) == 0u) {
          g_capture_rate_programmed = true;
          UsbAudioCapSetupInfo |= 2u;
          VerifyCaptureRateOrInterface();
          return;
        }
#endif
        if (uac::AllowRateBeforeInterfaceFallback(
                g_capture_format.version,
                uac::IsFixedUac1CaptureRate(g_capture_format),
                g_capture_rate_fallback)) {
          g_capture_rate_fallback = true;
          UsbAudioCapSetupInfo |= 2u;
          QueueControl(1, 11, 0, g_capture_format.interface_number, 0, 0,
                       kCaptureFallbackInactive);
          return;
        }
      }
      if (g_setup_stage == kVerifyCaptureRate) {
        UsbAudioCapRateRead = 0xFFFFFFFFu;
        QueueControl(0x81, 10, 0, g_capture_format.interface_number, 1,
                     g_control_data, kVerifyCapture);
        return;
      }
      if (g_setup_stage == kVerifyCapture &&
          g_capture_format.version == 1) {
        StartCaptureHwControlsOrFinish();
        return;
      }
      if (g_setup_stage == kCaptureActive ||
          g_setup_stage == kCaptureRate ||
          g_setup_stage == kCaptureFallbackInactive ||
          g_setup_stage == kCaptureFallbackRate ||
          g_setup_stage == kVerifyCapture) {
        DisableCaptureAndFinish((DWORD)status);
        return;
      }
      // Most UAC1 devices accept endpoint-rate programming after their active
      // alternate is selected. A bounded fallback supports firmware that only
      // exposes the control while inactive: deactivate once, program, then
      // reactivate. Never retry another failed operation or loop indefinitely.
      if (g_setup_stage == kUac1Rate &&
          uac::AllowRateBeforeInterfaceFallback(
              g_profile.audio_class_version, g_format.fixed_48000,
              g_uac1_rate_fallback)) {
        g_uac1_rate_fallback = true;
        UsbAudioActivationDiagnostic[10] = 1;
        QueueControl(1, 11, 0, g_profile.interface_number, 0, 0,
                     kUac1FallbackInactive);
        return;
      }
      // Some otherwise conforming UAC1 devices accept SET_INTERFACE but stall
      // the standard GET_INTERFACE readback. The active SET already completed
      // successfully before this request was issued, so continue without
      // readback only for UAC1. UAC2 retains strict interface/clock checks.
      if (g_setup_stage == kVerifyInterface &&
          g_profile.audio_class_version == 1) {
        UsbAudioActivationDiagnostic[1] = 2;  // Active, readback unsupported.
        UsbAudioActivationDiagnostic[2] = g_profile.alternate_setting;
        ActivationVerified();
        return;
      }
      SetupFailed(status);
      return;
    }
    if (g_setup_stage != kClock && g_setup_stage != kVerifyCaptureRate &&
        received != g_control.trb.length) {
      if (g_setup_stage == kCaptureRelatchInactive ||
          g_setup_stage == kCaptureRelatchActive ||
          g_setup_stage == kCaptureRelatchRate) {
        UsbAudioCapSetupInfo |= 0x10u;
        g_setup_stage = kFinished;
        return;
      }
      if (g_setup_stage == kCaptureInactive ||
          g_setup_stage == kCapturePreRate ||
          g_setup_stage == kCaptureActive ||
          g_setup_stage == kCaptureRate ||
          g_setup_stage == kCaptureFallbackInactive ||
          g_setup_stage == kCaptureFallbackRate ||
          g_setup_stage == kVerifyCapture) {
        DisableCaptureAndFinish(0xe402);
        return;
      }
      SetupFailed(0xe001); return;
    }
    switch (g_setup_stage) {
      case kHeader: {
        DWORD length = Read16(g_configuration_descriptor + 2);
        if (g_configuration_descriptor[0] < 9 || g_configuration_descriptor[1] != 2 ||
            length < 9 || length > sizeof(g_configuration_descriptor)) {
          SetupFailed(0xe002); return;
        }
        QueueControl(0x80, 6, 0x0200, 0, (WORD)length,
                     g_configuration_descriptor, kDescriptor);
        break;
      }
      case kDescriptor:
        if (!SelectProfile(received)) { SetupFailed(0xe003); return; }
        QueueControl(0, 9, g_profile.configuration, 0, 0, 0, kConfiguration);
        break;
      case kConfiguration:
        if (g_capture_first_flow) {
          QueueControl(1, 11, 0, g_capture_format.interface_number, 0, 0,
                       kCaptureInactive);
        } else {
          QueueControl(1, 11, 0, g_profile.interface_number, 0, 0, kInactive);
        }
        break;
      case kInactive:
#if USB_AUDIO360_TEST_STAGE == 0
        if (g_capture_supported && !g_capture_first_flow) {
          QueueControl(1, 11, 0, g_capture_format.interface_number, 0, 0,
                       kCaptureInactive);
        } else {
          AdvanceHidInitOrClock();
        }
#else
        if (uac::ActionAfterInactive(g_profile.audio_class_version) ==
            uac::kBeginClockSetup) {
          g_setup_stage = kClock;
          g_clock.Begin(g_configuration_descriptor,
              Read16(g_configuration_descriptor + 2), g_profile.control_interface_number,
              g_profile.clock_source_id, GetTickCount());
        } else {
          ActivateInterface();
        }
#endif
        break;
      case kClock:
        if (g_clock_request.request_type == 0xa1 &&
            g_clock_request.value == 0x0100 && received == 4)
          UsbAudioDiagnostic[54] = Read32(g_control_data);
        g_clock.Complete(g_clock_request.token, true, g_control_data,
                         received, GetTickCount());
        break;
      case kUac1Rate:
        g_uac1_rate_programmed = true;
#if USB_AUDIO360_TEST_STAGE == 0
        if (g_profile.audio_class_version == 1) StartCaptureStreamOrIsoch();
        else VerifyInterface();
#else
        VerifyInterface();
#endif
        break;
      case kUac1FallbackInactive:
        QueueControl(0x22, 1, 0x0100, g_profile.endpoint_address, 3,
                     g_sample_rate, kUac1FallbackRate);
        break;
      case kUac1FallbackRate:
        g_uac1_rate_programmed = true;
        UsbAudioActivationDiagnostic[11] = 1;
        ActivateInterface();
        break;
      case kCaptureInactive:
#if USB_AUDIO360_TEST_STAGE == 0
        if (g_capture_first_flow) {
          QueueControl(1, 11, 0, g_profile.interface_number, 0, 0, kInactive);
        } else {
          AdvanceHidInitOrClock();
        }
#else
        StartCapturePreRateOrActive();
#endif
        break;
      case kCapturePreRate:
        ActivateCaptureInterface();
        break;
      case kCaptureActive:
        if (uac::ActionAfterActive(g_capture_format.version,
                                   g_capture_format.endpoint_rate_control,
                                   uac::IsFixedUac1CaptureRate(g_capture_format),
                                   g_capture_rate_programmed) ==
            uac::kProgramEndpointRate)
          QueueControl(0x22, 1, 0x0100,
                       g_capture_format.data.address, 3,
                       g_capture_sample_rate, kCaptureRate);
#if USB_AUDIO360_TEST_STAGE == 0
        else if (g_capture_first_flow)
          BeginCaptureWarmup();
        else
          StartIsoch();
#else
        else if (g_capture_rate_programmed)
          VerifyCaptureRateOrInterface();
        else
          QueueControl(0x81, 10, 0, g_capture_format.interface_number, 1,
                       g_control_data, kVerifyCapture);
#endif
        break;
      case kCaptureFallbackInactive:
        QueueControl(0x22, 1, 0x0100, g_capture_format.data.address, 3,
                     g_capture_sample_rate, kCaptureFallbackRate);
        break;
      case kCaptureFallbackRate:
        g_capture_rate_programmed = true;
        ActivateCaptureInterface();
        break;
      case kCaptureRate:
        g_capture_rate_programmed = true;
#if USB_AUDIO360_TEST_STAGE == 0
        UsbAudioCapRateRead = g_capture_rate_hz;
        if (g_capture_first_flow)
          BeginCaptureWarmup();
        else
          StartIsoch();
#else
        VerifyCaptureRateOrInterface();
#endif
        break;
      case kCaptureRelatchInactive:
        QueueControl(1, 11, g_capture_format.alternate,
                     g_capture_format.interface_number, 0, 0,
                     kCaptureRelatchActive);
        break;
      case kCaptureRelatchActive:
        if (g_capture_format.version == 1 &&
            g_capture_format.endpoint_rate_control &&
            !uac::IsFixedUac1CaptureRate(g_capture_format)) {
          QueueControl(0x22, 1, 0x0100, g_capture_format.data.address, 3,
                       g_capture_sample_rate, kCaptureRelatchRate);
        } else {
          g_setup_stage = kFinished;
        }
        break;
      case kCaptureRelatchRate:
        g_setup_stage = kFinished;
        break;
      case kVerifyCaptureRate:
        if (received == 3) {
          UsbAudioCapRateRead = (DWORD)g_control_data[0] |
              ((DWORD)g_control_data[1] << 8) |
              ((DWORD)g_control_data[2] << 16);
        } else {
          UsbAudioCapRateRead = 0xFFFFFFFEu;
        }
        QueueControl(0x81, 10, 0, g_capture_format.interface_number, 1,
                     g_control_data, kVerifyCapture);
        break;
      case kVerifyCapture:
        if (g_control_data[0] != g_capture_format.alternate) {
          DisableCaptureAndFinish(0xe401);
          return;
        }
        StartCaptureHwControlsOrFinish();
        break;
      case kUnmute: ReadMuteOrVolume(); break;
      case kReadMute:
        UsbAudioToneDiagnostic[3] = g_control_data[0];
        UsbAudioToneDiagnostic[2] = 1;
        ReadVolumeOrActivate();
        break;
      case kReadVolume:
        UsbAudioToneDiagnostic[5] = Read16(g_control_data); // Raw signed 8.8 dB.
        UsbAudioToneDiagnostic[4] = 1;
#if USB_AUDIO360_TEST_STAGE == 0
        StartPreStreamHwControls();
#else
        ActivateInterface();
#endif
        break;
      case kActive:
        UsbAudioDiagnostic[55] = 2;  // SET_INTERFACE completed successfully.
        if (uac::ActionAfterActive(g_profile.audio_class_version,
                                   g_format.endpoint_rate_control,
                                   g_format.fixed_48000,
                                   g_uac1_rate_programmed) ==
            uac::kProgramEndpointRate)
          QueueControl(0x22, 1, 0x0100, g_profile.endpoint_address, 3,
                       g_sample_rate, kUac1Rate);
#if USB_AUDIO360_TEST_STAGE == 0
        else if (g_profile.audio_class_version == 1)
          StartCaptureStreamOrIsoch();
        else VerifyInterface();
#else
        else VerifyInterface();
#endif
        break;
      case kVerifyInterface:
        UsbAudioActivationDiagnostic[1] = 1;
        UsbAudioActivationDiagnostic[2] = g_control_data[0];
        if (g_control_data[0] != g_profile.alternate_setting) {
          SetupFailed(0xe00b); return;
        }
        if (g_profile.audio_class_version == 2) {
          BYTE source = g_clock.source();
          UsbAudioActivationDiagnostic[3] = source;
          if (!source) { SetupFailed(0xe00c); return; }
          QueueControl(0xa1, 1, 0x0100,
              ((WORD)source << 8) | g_profile.control_interface_number,
              4, g_control_data, kVerifyClock);
        } else ActivationVerified();
        break;
      case kVerifyClock:
        UsbAudioActivationDiagnostic[4] = 1;
        UsbAudioActivationDiagnostic[5] = Read32(g_control_data);
        if (Read32(g_control_data) != 48000) { SetupFailed(0xe00c); return; }
        VerifyMute();
        break;
      case kVerifyMute:
        UsbAudioActivationDiagnostic[6] = 1;
        UsbAudioActivationDiagnostic[7] = g_control_data[0];
        if (g_control_data[0] != 0) { SetupFailed(0xe00d); return; }
        VerifyVolume();
        break;
      case kVerifyVolume:
        UsbAudioActivationDiagnostic[8] = 1;
        UsbAudioActivationDiagnostic[9] = Read16(g_control_data);
        ActivationVerified();
        break;
      default: break;
    }
  }
  if (g_stopping) return;
  if (g_setup_stage == kCaptureWarmup) {
    if ((LONG)(GetTickCount() - g_capture_warmup_started) >= 50) {
      const DWORD pre_ok = g_mic_ok_pkts;
      const DWORD capped = pre_ok > 0xFFFFu ? 0xFFFFu : pre_ok;
      UsbAudioCapSetupInfo =
          (UsbAudioCapSetupInfo & 0xFFFFu) | (capped << 16);
      StartPreStreamHwControls();
    }
    return;
  }
  if (g_setup_stage == kOpening) { EndpointOpenTick(); return; }
  if (g_setup_stage == kClock) {
    g_clock.Tick(GetTickCount());
    UsbAudioDiagnostic[37] = g_clock.error();
    if (g_clock.state() == uac::ClockSetup::kFailed) {
      SetupFailed(0xe100 | g_clock.error()); return;
    }
    if (!g_control_pending && g_clock.state() == uac::ClockSetup::kReady) ClockReady();
    else if (!g_control_pending && g_clock.Pending(&g_clock_request)) {
      memset(g_control_data, 0, sizeof(g_control_data));
      if (!(g_clock_request.request_type & 0x80))
        memcpy(g_control_data, g_clock_request.output, g_clock_request.length);
      QueueControl(g_clock_request.request_type, g_clock_request.request,
          g_clock_request.value, g_clock_request.index, g_clock_request.length,
          g_control_data, kClock);
    }
  } else if (g_control_pending) {
    DWORD now = GetTickCount();
    if (usb_transport::ControlExpired(g_control_issued, now, g_control_deadline,
                                      g_control_done != 0)) {
      if (IsNameStage()) {
        if (g_names_abandoned) return;
        g_names_abandoned = true;
        InterlockedIncrement(&g_device_info_sequence);
        g_device_info.name_status = 2;
        InterlockedIncrement(&g_device_info_sequence);
        // Keep the pending TRB and its buffer alive until completion/removal.
        // Do not cancel/reuse it or stop a healthy audio stream for a name.
        return;
      }
      UsbAudioControlDiagnostic[11] = now;
      UsbAudioControlDiagnostic[12] = now - g_control_issued;
      ++UsbAudioControlDiagnostic[14];
      if (g_setup_stage == kCaptureRelatchInactive ||
          g_setup_stage == kCaptureRelatchActive ||
          g_setup_stage == kCaptureRelatchRate) {
        UsbAudioCapSetupInfo |= 0x10u;
        g_setup_stage = kFinished;
        return;
      }
      if (g_setup_stage == kCaptureInactive ||
          g_setup_stage == kCapturePreRate ||
          g_setup_stage == kCaptureActive ||
          g_setup_stage == kCaptureRate ||
          g_setup_stage == kCaptureFallbackInactive ||
          g_setup_stage == kCaptureFallbackRate ||
          g_setup_stage == kVerifyCaptureRate ||
          g_setup_stage == kVerifyCapture)
        DisableCaptureAndFinish(0xe404);
      else
        SetupFailed(0xe004);
    }
  }
}

static void StartDevice() {
  UsbAudioDiagnostic[2] = 1;
  if (!g_api || !g_api->playback_handle || g_stopping) return;
  SettingsSelectDevice(g_api->vendor_id, g_api->product_id);
  g_io_handle = g_api->playback_handle;
  g_profile = g_api->profile;
  memset(&g_control, 0, sizeof(g_control));
  LONG status = UsbTransportOpenDefault(
      g_io_handle, (DWORD*)&g_control);
  UsbAudioDiagnostic[3] = status;
  if (status < 0) { SetupFailed(status); return; }
  QueueControl(0x80, 6, 0x0200, 0, 9, g_configuration_descriptor, kHeader);
}

static bool QueueNotification(NotificationEvent event) {
  if (!g_notify_queue_ui) {
    HANDLE xam = GetModuleHandleA("xam.xex");
    if (xam) XexGetProcedureAddress(xam, 656, &g_notify_queue_ui);
  }
  if (!g_notify_queue_ui) return false;

  WCHAR connected[] = L"USB Audio Connected";
  WCHAR disconnected[] = L"USB Audio Disconnected";
  LPCWSTR message = event == kNotificationConnected
      ? connected : disconnected;
  HubXamNotifyQueueUI((const void*)g_notify_queue_ui, kNotifyTypeCustom,
                      XUSER_INDEX_ANY, 1u, message, 0);
  return true;
}

#if USB_AUDIO360_DEBUG_API
static bool DebugIdle() {
  if (g_stopping || !g_io_handle || !g_api || g_api->playback_handle != g_io_handle ||
      g_control_pending || g_setup_stage != kFinished ||
      g_endpoint_phase != 7 || !UsbAudioActivationDiagnostic[0] ||
      !g_isoch[0].endpoint || !g_feedback_isoch[0].endpoint ||
      UsbAudioDiagnostic[10] || UsbAudioDiagnostic[14]) return false;
  for (int i = 0; i < 2; ++i)
    if (g_isoch_slot_busy[i] || g_feedback_busy[i]) return false;
  return UsbAudioDiagnostic[4] == UsbAudioDiagnostic[15] &&
         UsbAudioDiagnostic[5] == UsbAudioDiagnostic[13];
}

static void DebugStart(void*) {
  // Recheck in the USB domain, serialized against removal and completion.
  if (!DebugIdle() || !UsbTransportIdleInDomain()) {
    InterlockedExchange(&g_debug_result, -1); return;
  }
  for (int i = 4; i <= 31; ++i)
    if (i != 11 && i != 12) UsbAudioDiagnostic[i] = 0;
  for (int i = 40; i <= 52; ++i) UsbAudioDiagnostic[i] = 0;
  for (int i = 58; i <= 60; ++i) UsbAudioDiagnostic[i] = 0;
  for (int i = 6; i < 16; ++i) UsbAudioToneDiagnostic[i] = 0;
  g_test_tone_frame = 0;
  g_test_cancelled = 0;
  g_test_duration = g_debug_request.duration;
  g_debug_silent = g_debug_request.command == usb_debug::kSilence;
  g_test_budget = usb_transport::StreamTestBudget(g_test_duration, 4096);
  g_setup_stage = kOpening;
  UsbAudioDiagnostic[32] = kOpening;
  UsbAudioDiagnostic[53] = 0;
  InterlockedIncrement(&g_debug_run);
  InterlockedExchange(&g_debug_result, 2);
  PrepareBoundedStream(0);
}

static void DebugStop(void*) {
  g_test_budget.Stop(); // Completion retains ownership until each callback.
  InterlockedExchange(&g_test_cancelled, 1);
}

static void DebugTick() {
  if (InterlockedCompareExchange(&g_debug_mailbox, 3, 2) != 2) return;
  const usb_debug::Command command = g_debug_request.command;
  if (command == usb_debug::kStop) {
    if (!g_stopping && UsbTransportRun(DebugStop, 0) >= 0)
      InterlockedExchange(&g_debug_result, 2);
    else InterlockedExchange(&g_debug_result, -1);
  } else if (!DebugIdle()) InterlockedExchange(&g_debug_result, -1);
  else if (command == usb_debug::kControls) {
    g_debug_controls = true;
    memset((void*)UsbAudioActivationDiagnostic, 0, sizeof(UsbAudioActivationDiagnostic));
    QueueControl(0x81, 10, 0, g_profile.interface_number, 1,
                 g_control_data, kVerifyInterface);
    InterlockedExchange(&g_debug_result, 2);
  } else if (UsbTransportRun(DebugStart, 0) < 0)
    InterlockedExchange(&g_debug_result, -1);
  InterlockedExchange(&g_debug_mailbox, 0);
}

static void DebugMailboxTick() {
  // Same single-word, atomic-consume mechanism as legacy PluginCommand.
  DWORD encoded = (DWORD)InterlockedExchange(
      (volatile LONG*)&UsbAudioDebugMailbox[3], 0);
  if (encoded) {
    usb_debug::Request request = usb_debug::Decode(encoded);
    if (request.command == usb_debug::kInvalid) {
      InterlockedExchange(&g_debug_result, -1);
    } else {
      g_debug_request = request;
      InterlockedExchange(&g_debug_result, 1);
      InterlockedExchange(&g_debug_mailbox, 2);
      DebugTick();
    }
    UsbAudioDebugMailbox[5] = (DWORD)g_debug_result;
    InterlockedIncrement((volatile LONG*)&UsbAudioDebugMailbox[4]);
  }
  UsbAudioDebugMailbox[5] = (DWORD)g_debug_result;
  UsbAudioDebugMailbox[6] = (DWORD)g_debug_run;
  UsbAudioDebugMailbox[7] = (DWORD)g_stopping;
}

static void DebugInitialize() {
  UsbAudioDebugMailbox[1] = 1;
  UsbAudioDebugMailbox[2] = 0x55414342;
  UsbAudioDebugMailbox[8] = (DWORD)UsbAudioDiagnostic;
  UsbAudioDebugMailbox[9] = (DWORD)UsbAudioControlDiagnostic;
  UsbAudioDebugMailbox[10] = (DWORD)UsbAudioToneDiagnostic;
  UsbAudioDebugMailbox[11] = (DWORD)UsbAudioActivationDiagnostic;
  UsbAudioDebugMailbox[12] = (DWORD)UsbAudioSetupTrace;
  InterlockedExchange((volatile LONG*)&UsbAudioDebugMailbox[0], 0x55414d42);
}

#endif

}  // namespace

BOOL AudioInitialize(const AudioHostApi* api) {
  UsbAudioDiagnostic[63] = 0x5541434d;  // Single-owner device admission.
#if USB_AUDIO360_DEBUG_API
  UsbAudioDiagnostic[63] = 0x55414342;
#endif
  UsbAudioDiagnostic[1] = 1;
  if (!api || !EnsureDmaStorage()) return FALSE;
#if USB_AUDIO360_TEST_STAGE == 0
  if (!StartRenderCapture()) return FALSE;
#endif
  g_api = api;
#if USB_AUDIO360_DEBUG_API
  DebugInitialize();
#endif
  g_last_handle = api->playback_handle;
  if (g_last_handle && !InterlockedExchange(&g_started, 1)) StartDevice();
  return TRUE;
}

static void CompleteVoicePackets() {
  const DWORD now = GetTickCount();
  for (;;) {
    // Slot numbers are allocation details, not packet order. Completing a
    // newly reused low slot ahead of an older high slot makes the stateful
    // G.726 stream jump backwards and forwards in time. Always service the
    // oldest submitted request first.
    VoicePacketSlot* pending = 0;
    DWORD oldest_sequence = 0;
    bool reservation_in_progress = false;
    for (int slot = 0; slot < kVoicePacketDepth; ++slot) {
      VoicePacketSlot* candidate = &g_voice_packets[slot];
      LONG state = candidate->state;
      if (state == 1) {
        reservation_in_progress = true;
        continue;
      }
      if (state != 2) continue;
      DWORD sequence = candidate->sequence;
      if (!pending || (LONG)(sequence - oldest_sequence) < 0) {
        pending = candidate;
        oldest_sequence = sequence;
      }
    }
    // A submitter publishes its sequence and payload before changing state
    // from reserved to queued. Wait rather than risk overtaking it.
    if (reservation_in_progress || !pending ||
        now - pending->queued_at < 1)
      return;

    volatile DWORD* words = pending->words;
    const DWORD units = pending->units;
    const DWORD samples = units * 2;
    const bool available = AudioMicrophoneAvailable() && words &&
        words[2] && usb_audio360::MicrophoneFrameReady(
            g_mic_read, g_mic_write, samples);
    if (!available && AudioMicrophoneAvailable() &&
        now - pending->queued_at < 100)
      return;
    if (InterlockedCompareExchange(&pending->state, 3, 2) != 2) continue;

    if (!available) {
      if (words) {
        words[1] = 0;
        words[5] = 0;
        InterlockedExchange((volatile LONG*)&words[0], kVoicePacketFailure);
      }
    } else {
      SHORT* destination = (SHORT*)words[2];
      LONG read = g_mic_read;
      const bool muted = AudioIsMicrophoneMuted() != FALSE;
      for (DWORD i = 0; i < samples; ++i)
        destination[i] = muted ? 0 :
            g_mic_ring[(read + i) & (kMicRingSamples - 1)];
      InterlockedExchange(&g_mic_read, read + samples);
      // Direction 1 is XHV's microphone-capture request. Its initial length
      // is expressed in bytes of the selected capture codec: format 1 is
      // G.726, where one byte represents four 16-bit PCM bytes. We supply
      // uncompressed 16 kHz mono PCM instead, so report its true byte length
      // and format 0. Leaving format 1 here makes XHV decode our PCM as G.726,
      // producing recognizable but badly garbled speech. XHV still owns VAD,
      // outgoing encoding, packetization, and network transmission.
      words[3] = units * 4;
      words[5] = 0;
      words[1] = words[3];
      InterlockedExchange((volatile LONG*)&words[0], 0);
    }

    pending->words = 0;
    pending->units = 0;
    pending->queued_at = 0;
    pending->sequence = 0;
    InterlockedExchange(&pending->state, 0);
  }
}

static void FailVoicePackets() {
  for (int slot = 0; slot < kVoicePacketDepth; ++slot) {
    VoicePacketSlot* pending = &g_voice_packets[slot];
    if (InterlockedCompareExchange(&pending->state, 3, 2) != 2) continue;
    volatile DWORD* words = pending->words;
    if (words) {
      words[1] = 0;
      words[5] = 0;
      InterlockedExchange((volatile LONG*)&words[0], kVoicePacketFailure);
    }
    pending->words = 0;
    pending->units = 0;
    pending->queued_at = 0;
    pending->sequence = 0;
    InterlockedExchange(&pending->state, 0);
  }
}

static void ProcessHidVolumeTick() {
  if (g_stopping || !g_streaming || !g_hid_active || !g_last_handle ||
      g_device_info_removed || !g_hid_volume_map.valid) {
    InterlockedExchange(&g_hid_held_mask, 0);
    InterlockedExchange(&g_hid_press_latch, 0);
    g_hid_volume_policy.Reset();
    return;
  }
  const uint8_t latched =
      (uint8_t)InterlockedExchange(&g_hid_press_latch, 0);
  const uint8_t held =
      (uint8_t)InterlockedCompareExchange(&g_hid_held_mask, 0, 0);
  const hid_volume::StepOutput step =
      g_hid_volume_policy.Poll(latched, held, (uint32_t)GetTickCount());
  if (step.toggle_mute) {
    AudioSetOutputMuted(!AudioIsOutputMuted());
  }
  if (step.volume_delta != 0) {
    AudioSetVolume(AudioGetVolume() + (LONG)step.volume_delta);
  }
  if (step.action_count > 0u) {
    const LONG total = InterlockedIncrement(&g_hid_vol_events);
    const DWORD capped = (DWORD)total > 0x1Fu ? 0x1Fu : (DWORD)total;
    UpdateHidInitInfoBits(0x1F000000u, capped << 24);
  }
}

VOID AudioTick(const AudioHostApi* api) {
  CompleteVoicePackets();
  ProcessHidVolumeTick();
  if (!api || !EnsureDmaStorage()) return;
  if (g_rearm_pending) {
    DWORD now = GetTickCount();
    usb_transport::RearmAction act = g_rearm_schedule.Poll(
        now, kRemovalSettleMs, kRearmRetryMs, kRearmDeadlineMs);
    if (act == usb_transport::kRearmWait) return;
    if (act == usb_transport::kRearmDeadlineExpired) {
      UsbAudioDiagnostic[60] = 0xe201;  // Drain/re-arm deadline; fail closed.
      InterlockedExchange(&g_rearm_pending, 0);
      return;
    }
    if (!UsbTransportRearm()) {
      if ((DWORD)(now - g_rearm_schedule.first_attempt_at) >= kRearmDeadlineMs) {
        UsbAudioDiagnostic[60] = 0xe201;
        InterlockedExchange(&g_rearm_pending, 0);
      }
      return;
    }
    ResetDeviceState();
  }
  if (api->playback_handle != g_last_handle) {
    g_last_handle = api->playback_handle;
    if (g_last_handle && !InterlockedExchange(&g_started, 1)) StartDevice();
  }

  SetupTick();
#if USB_AUDIO360_DEBUG_API
  DebugMailboxTick();
#endif
#if USB_AUDIO360_TEST_STAGE != 0
  return;
#else
  if (!g_last_handle || !g_streaming || g_stopping) return;
  if (g_bridge_started && g_capture_supported && g_mic_active) {
    const DWORD now_tick = GetTickCount();
    const LONG elapsed = (LONG)(now_tick - g_mic_diag_since);
    if (!g_mic_watch_sampled && elapsed >= 60) {
      g_mic_watch_sampled = true;
      g_mic_watch_baseline = g_mic_ok_pkts;
    } else if (g_mic_watch_sampled && g_capture_relatch_count == 0 &&
               elapsed >= 160 && !g_control_pending &&
               g_setup_stage == kFinished) {
      g_capture_relatch_count = 1;
      g_last_relatch_tick = now_tick;
      if (g_mic_ok_pkts == g_mic_watch_baseline) {
        UsbAudioCapSetupInfo |= 0x08u;
        QueueControl(1, 11, 0, g_capture_format.interface_number, 0, 0,
                     kCaptureRelatchInactive);
      }
    } else if (g_capture_relatch_count == 1 && elapsed >= 1200 &&
               !g_control_pending && g_setup_stage == kFinished) {
      g_capture_relatch_count = 2;
      g_mic_stall_ok_base = g_mic_ok_pkts;
      g_mic_stall_zero_base = g_mic_zero_pkts;
      g_last_relatch_tick = now_tick;
      if (g_mic_ok_pkts == 0) {
        UsbAudioCapSetupInfo |= 0x20u;
        QueueControl(1, 11, 0, g_capture_format.interface_number, 0, 0,
                     kCaptureRelatchInactive);
      }
    } else if (g_capture_relatch_count >= 2 && !g_control_pending &&
               g_setup_stage == kFinished) {
      if (g_mic_ok_pkts != g_mic_stall_ok_base) {
        g_mic_stall_ok_base = g_mic_ok_pkts;
        g_mic_stall_zero_base = g_mic_zero_pkts;
      } else if (usb_audio360::ShouldRelatchZeroPacketStall(
                     (unsigned int)(g_mic_zero_pkts - g_mic_stall_zero_base),
                     (unsigned int)(g_mic_ok_pkts - g_mic_stall_ok_base),
                     (unsigned int)(now_tick - g_last_relatch_tick),
                     g_capture_relatch_count)) {
        ++g_capture_relatch_count;
        g_mic_stall_ok_base = g_mic_ok_pkts;
        g_mic_stall_zero_base = g_mic_zero_pkts;
        g_last_relatch_tick = now_tick;
        UsbAudioCapSetupInfo |= 0x20u;
        QueueControl(1, 11, 0, g_capture_format.interface_number, 0, 0,
                     kCaptureRelatchInactive);
      }
    }
  }
  if (g_bridge_started && !g_names_started && !g_control_pending &&
      g_setup_stage == kFinished &&
      (LONG)(GetTickCount() - g_mic_diag_since) >= 750) {
    g_names_started = true;
    if (g_api->product_index || g_api->manufacturer_index)
      QueueControl(0x80, 6, 0x0300, 0, 255, g_name_descriptor, kNameLanguage);
    else NamesDone(1);
  }
  if (g_bridge_started && g_capture_supported && !g_mic_diag_logged &&
      (LONG)(GetTickCount() - g_mic_diag_since) >= 2200) {
    g_mic_diag_logged = true;
    DiagnosticsMicDiag(
        g_mic_cb_count, g_mic_ok_pkts, g_mic_zero_pkts, g_mic_miss_pkts,
        g_mic_err_pkts, g_mic_last_status, g_mic_last_len, g_mic_raw_peak_l,
        g_mic_raw_peak_r, g_mic_decim_peak, g_mic_downmixer.mode(),
        ((UsbAudioCapSetupInfo >> 3) & 7u) | ((DWORD)g_capture_relatch_count << 8),
        g_hid_rx_count,
        (DWORD)InterlockedCompareExchange(&g_hid_vol_events, 0, 0),
        g_hid_last_report);
  }
  LONG available = g_pcm_write - g_pcm_read;
  if (!g_bridge_started) {
    if (available < kPcmTargetFrames) return;
    if (available > kPcmTargetFrames)
      InterlockedExchange(&g_pcm_read, g_pcm_write - kPcmTargetFrames);
    if (InterlockedCompareExchange(&g_bridge_started, 1, 0) == 0) {
      g_mic_diag_since = GetTickCount();
      LONG status = UsbTransportRun(PrimeContinuousStream, 0);
      if (status < 0) SetupFailed(status);
    }
  }
#endif
}

VOID AudioDeviceRemoved() {
  AudioStopMicrophoneTest();
  InterlockedExchange(&g_stopping, 1);
  InterlockedExchange(&g_device_info_removed, 1);
  g_hid_dpc_held_mask = 0;
  InterlockedExchange(&g_hid_active, 0);
  InterlockedExchange(&g_hid_held_mask, 0);
  InterlockedExchange(&g_hid_press_latch, 0);
  InterlockedExchange(&g_mic_active, 0);
  InterlockedExchange(&g_mic_healthy, 0);
  FailVoicePackets();
  InterlockedExchange(&g_mic_read, g_mic_write);
  bool was_connected = InterlockedExchange(&g_streaming, 0) != 0 ||
                       g_notification_shown;
  InterlockedExchange(&g_notification_shown, 0);
  InterlockedExchange(&g_bridge_started, 0);
  InterlockedExchange(&g_pcm_read, g_pcm_write);
  g_rearm_schedule.Reset(GetTickCount());
  InterlockedExchange(&g_rearm_pending, 1);
  const DWORD hid_vol_ev =
      (DWORD)InterlockedCompareExchange(&g_hid_vol_events, 0, 0);
  if (g_mic_cb_count > 0) {
    g_mic_diag_logged = true;
    DiagnosticsMicDiag(g_mic_cb_count, g_mic_ok_pkts, g_mic_zero_pkts,
                       g_mic_miss_pkts, g_mic_err_pkts, g_mic_last_status,
                       g_mic_last_len, g_mic_raw_peak_l, g_mic_raw_peak_r,
                       g_mic_decim_peak, g_mic_downmixer.mode(),
                       (UsbAudioCapSetupInfo >> 3) & 7u, g_hid_rx_count,
                       hid_vol_ev, g_hid_last_report);
  }
  DiagnosticsDisconnected(UsbAudioHidInitInfo, g_hid_rx_count, hid_vol_ev,
                          g_hid_last_report, g_hid_last_rx_len);
  InterlockedExchange(&g_notification_event, was_connected
      ? kNotificationDisconnected : kNotificationNone);
}

VOID AudioNotificationTick() {
  NotificationEvent event = (NotificationEvent)InterlockedExchange(
      &g_notification_event, kNotificationNone);
  if (event == kNotificationNone) return;
  if (event == kNotificationConnected && g_notification_shown) return;
  if (event == kNotificationConnected &&
      (g_stopping || !g_streaming || !g_api || !g_api->playback_handle)) {
    return;
  }
  if (!QueueNotification(event)) {
    InterlockedExchange(&g_notification_event, event);
    return;
  }
  if (event == kNotificationConnected)
    InterlockedExchange(&g_notification_shown, 1);
}

BOOL AudioSetVolume(LONG percent) {
  // Volume is user state, not endpoint state. Allow adjustment while idle or
  // disconnected, without dereferencing the audio worker's device context.
  if (percent < 0) percent = 0;
  if (percent > 100) percent = 100;
  if (!SettingsSet(audio_settings::Volume, percent)) return FALSE;
  InterlockedExchange(&g_volume_feedback_pending, 1);
  return TRUE;
}

LONG AudioGetVolume() {
  return SettingsGet(audio_settings::Volume);
}

VOID AudioSetOutputMuted(BOOL muted) {
  if (SettingsSet(audio_settings::OutputMute, muted ? 1 : 0) && !muted)
    InterlockedExchange(&g_volume_feedback_pending, 1);
}

BOOL AudioIsOutputMuted() {
  return SettingsGet(audio_settings::OutputMute) != 0;
}

VOID AudioSetOutputMono(BOOL mono) {
  SettingsSet(audio_settings::OutputMono, mono ? 1 : 0);
}

BOOL AudioIsOutputMono() {
  return SettingsGet(audio_settings::OutputMono) != 0;
}

VOID AudioSetMicrophoneMuted(BOOL muted) {
  SettingsSet(audio_settings::MicMute, muted ? 1 : 0);
}

BOOL AudioIsMicrophoneMuted() {
  return SettingsGet(audio_settings::MicMute) != 0;
}

BOOL AudioSetMicrophoneGain(LONG percent) {
  if (percent < 0) percent = 0;
  if (percent > 200) percent = 200;
  return SettingsSet(audio_settings::MicGain, percent);
}

LONG AudioGetMicrophoneGain() {
  return SettingsGet(audio_settings::MicGain);
}

BOOL AudioGetDeviceInfo(AudioDeviceInfo* info) {
  if (!info) return FALSE;
  for (int attempt = 0; attempt < 4; ++attempt) {
    // Interlocked reads bracket the copy with compiler and PowerPC memory
    // barriers. Plain volatile sequence loads do not order the struct reads.
    LONG removed_before = InterlockedCompareExchange(&g_device_info_removed, 0, 0);
    LONG before = InterlockedCompareExchange(&g_device_info_sequence, 0, 0);
    if (before & 1) continue;
    *info = g_device_info;
    LONG after = InterlockedCompareExchange(&g_device_info_sequence, 0, 0);
    LONG removed_after = InterlockedCompareExchange(&g_device_info_removed, 0, 0);
    if (before == after && !(after & 1) && removed_before == removed_after) {
      info->streaming = g_bridge_started && g_streaming && !g_stopping;
      info->last_error = UsbAudioDiagnostic[38];
      info->microphone_available = AudioMicrophoneAvailable();
      if (removed_after) {
        info->connected = FALSE;
        info->microphone_available = FALSE;
      }
      return TRUE;
    }
  }
  memset(info, 0, sizeof(*info));
  return FALSE;
}

BOOL AudioMicrophoneAvailable() {
  // Active is published when capture is queued, healthy after a valid USB
  // completion. Removal and capture failure clear these flags; stopping is
  // checked last so Guide/voice callers need no access to the USB context.
  return InterlockedCompareExchange(&g_mic_active, 0, 0) &&
      InterlockedCompareExchange(&g_mic_healthy, 0, 0) &&
      !InterlockedCompareExchange(&g_stopping, 0, 0);
}

BOOL AudioStartMicrophoneTest() {
  if (!AudioMicrophoneAvailable() || AudioIsMicrophoneMuted()) return FALSE;
  if (InterlockedCompareExchange(&g_mic_test_lock, 1, 0)) return FALSE;
  InterlockedExchange(&g_mic_test_command, 0);
  AudioKeepMicrophoneTestAlive();
  g_mic_test.Start();
  EndMicTestAccess();
  return TRUE;
}

VOID AudioStopMicrophoneTest() {
  InterlockedExchange(&g_mic_test_command, 2);
  InterlockedExchange(&g_mic_test_heartbeat, 0);
}

VOID AudioKeepMicrophoneTestAlive() {
  InterlockedExchange(&g_mic_test_heartbeat, (LONG)GetTickCount());
}

LONG AudioGetMicrophoneTestStatus(LONG* peak) {
  if (peak) *peak = InterlockedCompareExchange(&g_mic_test_peak, 0, 0);
  return InterlockedCompareExchange(&g_mic_test_status, 0, 0);
}

VOID AudioGetMicrophonePeak(LONG* peak, BOOL* clipped) {
  LONG level = InterlockedExchange(&g_mic_test_peak, 0);
  BOOL clip = InterlockedExchange(&g_mic_peak_clipped, 0) != 0;
  if (!AudioMicrophoneAvailable() ||
      (LONG)(GetTickCount() - (DWORD)InterlockedCompareExchange(&g_mic_peak_time, 0, 0)) > 250) {
    level = 0; clip = FALSE;
  }
  if (peak) *peak = level;
  if (clipped) *clipped = clip;
}

BOOL AudioSubmitMicrophonePacket(void* packet) {
  if (!AudioMicrophoneAvailable() || !packet) return FALSE;

  // XHV submits an asynchronous native microphone-capture request. Its unit
  // count maps to two 16 kHz PCM samples for capture format 1; XHV owns all
  // later codec selection, voice activity, packetization, and transmission.
  volatile DWORD* words = (volatile DWORD*)packet;
  DWORD units = words[3];
  if (!words[2] || !units || units > 512) return FALSE;

  const DWORD now = GetTickCount();
  const DWORD previous_submit = (DWORD)InterlockedExchange(
      &g_voice_last_submit, (LONG)now);
  if (usb_audio360::MicrophoneSessionRestarted(
          previous_submit, now, kVoiceSessionIdleMs)) {
    // Do not transmit audio captured while no title was listening. Starting
    // empty adds only the duration of the title's first requested frame and
    // establishes a low-latency steady state without trimming active speech.
    InterlockedExchange(&g_mic_read, g_mic_write);
  }

  for (int slot = 0; slot < kVoicePacketDepth; ++slot) {
    VoicePacketSlot* pending = &g_voice_packets[slot];
    if (InterlockedCompareExchange(&pending->state, 1, 0) != 0) continue;
    pending->sequence =
        (DWORD)InterlockedIncrement(&g_voice_packet_sequence);
    pending->words = words;
    pending->units = units;
    pending->queued_at = now;
    InterlockedExchange((volatile LONG*)&words[0], kVoicePacketPending);
    InterlockedExchange(&pending->state, 2);
    return TRUE;
  }
  return FALSE;
}

extern "C" {

void ua_mec_render_capture_callback(void* arg) {
  RenderCaptureCallback(arg);
}

LONG ua_control_urb_complete(DWORD transfer, LONG status) {
  return ControlComplete(transfer, status);
}

LONG ua_feedback_urb_complete(DWORD transfer, DWORD* statuses, WORD* lengths) {
  return FeedbackComplete(transfer, statuses, lengths);
}

LONG ua_isoch_urb_complete(DWORD transfer, DWORD* statuses, WORD* lengths) {
  return IsochComplete(transfer, statuses, lengths);
}

LONG ua_mic_urb_complete(DWORD transfer, DWORD* statuses, WORD* lengths) {
  return MicrophoneComplete(transfer, statuses, lengths);
}

LONG ua_hid_urb_complete(DWORD transfer, LONG status) {
  return HidInterruptComplete(transfer, status);
}

}  // extern "C"
