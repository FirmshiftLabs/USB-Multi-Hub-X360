// SPDX-License-Identifier: GPL-3.0-or-later
#include <xtl.h>
#include <string.h>

#include "audio.h"
#include "settings.h"
#include "diagnostics.h"
#include "guide_ui.h"
#include "remote_volume.h"
#include "device_claim_gate.h"
#include "playback_profile.h"
#include "uac_descriptors.h"
#include "boot_recovery_policy.h"
#include "xbox_usb_transport.h"
#include "detour.h"
#include "hub_coordinator.h"
#include "hub_config.h"
#include "storage_gate.h"
#include "usbaudio_module.h"
#include "xadapter_module.h"
#include "xboxinput_module.h"

extern "C" void ua_thunk_add_device_complete(void);
extern "C" void ua_thunk_remove_device_complete(void);
extern "C" void ua_thunk_voice_headset_present(void);
extern "C" void ua_thunk_voice_submit_packet(void);
extern "C" void ua_thunk_voice_get_battery(void);
extern "C" void ua_thunk_settings_worker(void);
extern "C" void ua_thunk_audio_worker(void);
extern "C" void ua_thunk_notify_worker(void);

extern "C" volatile DWORD UsbAudioDiagnostic[64];

namespace {

const WORD kSupportedKernel = 17559;
const DWORD kUsbDeviceStateTable = 0x801A8220;
const DWORD kUsbHcdTable = 0x801A8230;
const DWORD kGetInterfaceDescriptor = 0x800D8500;
const DWORD kResetRootHubPort = 0x800D7D20;
const DWORD kResetAllUnrecognizedPorts = 0x800D9BB8;
const DWORD kResetAllCtxBytes = 0x1000;
const DWORD kResetAllEventOffset = 0x1C;
const DWORD kNodePoolBytes = 0x1000;
const DWORD kVoiceBindingCategory = 1;
const DWORD kVirtualVoiceDeviceId = 0xA7554D49;
// XVoiced context family 4 is the standalone voice-device path. The low
// 28 bits select its player/device slot, so player zero uses slot zero.
const DWORD kVirtualStandaloneVoiceContext = 0x40000000;
const DWORD kRetailBindWrapper21256 = 0x816D9060;
const DWORD kRetailBindingTablePointer21256 = 0x81A82FF4;
const DWORD kVoiceBindingRetryMs = 2000;

struct XboxKernelVersion {
  WORD major;
  WORD minor;
  WORD build;
  WORD qfe;
};

struct DeviceHandle;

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

struct UsbPacket {
  BYTE request_type;
  BYTE request;
  WORD value;
  WORD index;
  WORD length;
};

struct UsbControlTrb {
  UsbTrb trb;
  BYTE pad[4];
  UsbPacket packet;
};

struct __declspec(align(2)) DriverExtension {
  DeviceHandle* device_handle;
  UsbTrb interrupt_trb;
  BYTE interface_number;
  BYTE gap20[3];
  UsbControlTrb control_trb;
  BYTE gap4c[4];
  DWORD cleanup_handler;
  BYTE gap54[24];
  DWORD queue;
  BYTE always_one;
  BYTE always_one_two;
  BYTE unknown_flag;
  BYTE always_zero;
  BYTE cleanup_done;
  BYTE init_transfer_pending;
  BYTE always_zero_two;
  BYTE device_type;
  BYTE always_zero_three;
  BYTE always_zero_four;
};

struct DeviceHandle {
  DriverExtension* driver;
};

static bool IsNodeClaimedByAnyDriver(const DeviceHandle* node) {
  return node && usb_boot::IsNodeClaimedByAnyDriver(
                     node->driver != 0, XboxInputOwnsDeviceNode(node) != 0,
                     XaOwnsDeviceNode(node) != 0);
}

// Retail XAM 21256 keeps one 0x40-byte device-binding record per player.
// Category zero remains the controller association; category one is the
// active chat route switched by an original wireless headset's quadrant
// button. This layout is used only after ResolveVoiceBinding validates the
// corresponding retail binding routine instruction-for-instruction.
struct VoiceBindingRecord {
  DWORD primary_device_id;
  DWORD secondary_device_id;
  struct {
    DWORD active;
    DWORD context;
  } category[7];
};

struct UsbDeviceDescriptor {
  BYTE length;
  BYTE descriptor_type;
  WORD usb_version;
  BYTE device_class;
  BYTE device_subclass;
  BYTE device_protocol;
  BYTE max_packet_size0;
  WORD vendor_id;
  WORD product_id;
  WORD device_version;
  BYTE manufacturer_index;
  BYTE product_index;
  BYTE serial_index;
  BYTE configuration_count;
};

struct UsbInterfaceDescriptor {
  BYTE length;
  BYTE descriptor_type;
  BYTE interface_number;
  BYTE alternate_setting;
  BYTE endpoint_count;
  BYTE interface_class;
  BYTE interface_subclass;
  BYTE interface_protocol;
  BYTE interface_index;
};

typedef UsbDeviceDescriptor* (*GetDeviceDescriptorFn)(DeviceHandle*);
typedef UsbInterfaceDescriptor* (*GetInterfaceDescriptorFn)(DeviceHandle*);
typedef int (*AddDeviceCompleteFn)(DeviceHandle*, int);
typedef LONG (*RemoveDeviceCompleteFn)(DeviceHandle*);
typedef DeviceHandle* (*GetRootHubDeviceNodeFn)(DWORD);
typedef DeviceHandle* (*GetPortDeviceNodeFn)(DeviceHandle*, DWORD);
typedef VOID (*ResetRootHubPortFn)(DeviceHandle*, DWORD);
typedef void (*ResetAllUnrecognizedPortsFn)(void*);
typedef PVOID (*XexPcToFileHeaderFn)(PVOID, PVOID*);
typedef BOOL (*XamVoiceHeadsetPresentFn)(void*);
typedef LONG (*XamVoiceSubmitPacketFn)(void*, DWORD, void*);
typedef LONG (*XamVoiceGetBatteryStatusFn)(DWORD, DWORD*);
typedef int (*XamUserBindDeviceCallbackFn)(DWORD, DWORD, BYTE, BOOL, BYTE*);
typedef LONG (*XamUserGetDeviceContextFn)(DWORD, DWORD, DWORD*);

static GetDeviceDescriptorFn g_get_device_descriptor = 0;
static GetInterfaceDescriptorFn g_get_interface_descriptor = 0;
static AddDeviceCompleteFn g_add_device_complete = 0;
static RemoveDeviceCompleteFn g_remove_device_complete = 0;
static GetRootHubDeviceNodeFn g_get_root_hub_device_node = 0;
static GetPortDeviceNodeFn g_get_port_device_node = 0;
static ResetAllUnrecognizedPortsFn g_reset_all_unrecognized = 0;
static BYTE* g_boot_rescan_ctx = 0;
static PowerPcDetour g_add_detour;
static PowerPcDetour g_remove_detour;
static PowerPcDetour g_voice_present_detour;
static PowerPcDetour g_voice_submit_detour;
static PowerPcDetour g_voice_battery_detour;
static XamUserBindDeviceCallbackFn g_bind_device = 0;
static XamUserGetDeviceContextFn g_get_device_context = 0;
static volatile LONG g_voice_binding_active = 0;
static volatile LONG g_ua_hooks_armed = 0;
static BYTE g_voice_binding_user = 0xFF;
static DWORD g_voice_binding_retry_at = 0;
static DWORD g_displaced_voice_context = 0;
static DWORD g_displaced_voice_device_id = 0;
static DriverExtension* g_extension = 0;
static volatile DeviceHandle* g_playback_handle = 0;
static volatile HANDLE* g_executable_module_handle = 0;
static usb_transport::DeviceClaimGate g_device_gate;
static AudioHostApi g_audio_api;
struct SavedUnrecEntry {
  DeviceHandle* hub;
  DWORD bits;
};
static SavedUnrecEntry g_saved_unrec[20] = {};
static DWORD g_boot_unrec_masks[4] = {0, 0, 0, 0};
static DWORD g_boot_reset_done_masks[4] = {0, 0, 0, 0};

static BOOL XamVoiceHeadsetPresentHook(void* handle) {
  XamVoiceHeadsetPresentFn original =
      g_voice_present_detour.Original<XamVoiceHeadsetPresentFn>();
  if (__atomic_load_n(&g_ua_hooks_armed, __ATOMIC_ACQUIRE) == 0) {
    return original ? original(handle) : FALSE;
  }
  if (original && original(handle)) return TRUE;
  return AudioMicrophoneAvailable();
}

static LONG XamVoiceSubmitPacketHook(void* handle, DWORD direction,
                                     void* packet) {
  XamVoiceHeadsetPresentFn present =
      g_voice_present_detour.Original<XamVoiceHeadsetPresentFn>();
  XamVoiceSubmitPacketFn submit =
      g_voice_submit_detour.Original<XamVoiceSubmitPacketFn>();
  if (__atomic_load_n(&g_ua_hooks_armed, __ATOMIC_ACQUIRE) == 0) {
    return submit ? submit(handle, direction, packet) : (LONG)0x80004005;
  }
  // A category-1 virtual binding makes the original presence query succeed,
  // but it has no radio hardware from which XVoiced can obtain packets. Feed
  // that binding from USB; before it is active, preserve native arbitration.
  if (direction == 1 &&
      (g_voice_binding_active || !present || !present(handle)) &&
      AudioSubmitMicrophonePacket(packet))
    return 0;
  return submit ? submit(handle, direction, packet) : (LONG)0x80004005;
}

static LONG XamVoiceGetBatteryStatusHook(DWORD user, DWORD* status) {
  // The virtual headset is USB-powered and therefore always available at
  // full charge. XAM/XVoiced use the same four-level value as XInput, where
  // 3 is full. Do not alter battery reporting for any native voice device.
  if (__atomic_load_n(&g_ua_hooks_armed, __ATOMIC_ACQUIRE) != 0 &&
      status && g_voice_binding_active && user == g_voice_binding_user) {
    *status = 3;
    return 0;
  }
  XamVoiceGetBatteryStatusFn original =
      g_voice_battery_detour.Original<XamVoiceGetBatteryStatusFn>();
  return original ? original(user, status) : (LONG)0x80004005;
}

static bool ResolveVoiceBinding() {
  HANDLE xam = GetModuleHandleA("xam.xex");
  if (!xam) return false;
  XexGetProcedureAddress(xam, 520, &g_get_device_context);

  static const DWORD expected[] = {
      0x7C8B2378, 0x7CA42B78, 0x54CA063F, 0x41820010,
      0x7CE53B78, 0x7D635B78, 0x4BFFFED8, 0x7C852378,
      0x7CE63B78, 0x7D645B78, 0x4BFFFC50,
  };
  volatile const DWORD* code =
      (volatile const DWORD*)kRetailBindWrapper21256;
  for (DWORD i = 0; i < sizeof(expected) / sizeof(expected[0]); ++i) {
    if (code[i] != expected[i]) {
      return false;
    }
  }
  g_bind_device =
      (XamUserBindDeviceCallbackFn)kRetailBindWrapper21256;
  return true;
}

static VoiceBindingRecord* VoiceBindingRecords() {
  volatile VoiceBindingRecord* const* pointer =
      (volatile VoiceBindingRecord* const*)kRetailBindingTablePointer21256;
  VoiceBindingRecord* records = (VoiceBindingRecord*)*pointer;
  const DWORD address = (DWORD)records;
  if (!records || (address & 3) || address < 0x80000000 ||
      address >= 0xA0000000) {
    return 0;
  }
  return records;
}

static void RestoreDisplacedVoiceRoute() {
  if (!g_displaced_voice_context || !g_bind_device) return;
  BYTE requested_user = 0;
  HubXamBindDevice(g_bind_device, g_displaced_voice_device_id,
                   g_displaced_voice_context, (BYTE)kVoiceBindingCategory,
                   FALSE, &requested_user);
  g_displaced_voice_context = 0;
  g_displaced_voice_device_id = 0;
}

static bool MakePlayerZeroVoiceSlotAvailable() {
  DWORD context = 0;
  if (!g_get_device_context ||
      g_get_device_context(0, kVoiceBindingCategory, &context) < 0 ||
      !context || context == kVirtualStandaloneVoiceContext) {
    return true;
  }

  VoiceBindingRecord* records = VoiceBindingRecords();
  if (!records || !records[0].category[kVoiceBindingCategory].active ||
      records[0].category[kVoiceBindingCategory].context != context) {
    return false;
  }

  const DWORD family = context & 0xF0000000;
  g_displaced_voice_context = context;
  g_displaced_voice_device_id = family == 0x40000000 ||
      family == 0x50000000
      ? records[0].secondary_device_id
      : records[0].primary_device_id;

  BYTE removed_user = 0xFF;
  const int result = HubXamBindDevice(
      g_bind_device, g_displaced_voice_device_id, context,
      (BYTE)kVoiceBindingCategory, TRUE, &removed_user);
  if (result < 0 || removed_user != 0) {
    g_displaced_voice_context = 0;
    g_displaced_voice_device_id = 0;
    return false;
  }
  return true;
}

static void UnbindVirtualVoiceHeadset() {
  if (!g_voice_binding_active || !g_bind_device) return;
  BYTE removed_user = 0xFF;
  HubXamBindDevice(
      g_bind_device, kVirtualVoiceDeviceId, kVirtualStandaloneVoiceContext,
      (BYTE)kVoiceBindingCategory, TRUE, &removed_user);
  InterlockedExchange(&g_voice_binding_active, 0);
  g_voice_binding_user = 0xFF;
  RestoreDisplacedVoiceRoute();
}

static void VoiceBindingTick() {
  const bool microphone_available = AudioMicrophoneAvailable() != FALSE;
  if (!microphone_available) {
    UnbindVirtualVoiceHeadset();
    return;
  }
  if (g_voice_binding_active || !g_bind_device) return;
  if (XUserGetSigninState(0) == eXUserSigninState_NotSignedIn) return;

  const DWORD now = GetTickCount();
  if ((LONG)(now - g_voice_binding_retry_at) < 0) return;
  g_voice_binding_retry_at = now + kVoiceBindingRetryMs;

  // XAM has a single active chat route per player. This is the same category
  // an original standalone wireless headset replaces, while the controller
  // remains associated independently in category zero. Save the exact prior
  // route so disconnect and every failure path are reversible.
  if (!MakePlayerZeroVoiceSlotAvailable()) return;

  BYTE requested_user = 0;
  int result = HubXamBindDevice(
      g_bind_device, kVirtualVoiceDeviceId, kVirtualStandaloneVoiceContext,
      (BYTE)kVoiceBindingCategory, FALSE, &requested_user);
  if (result < 0) {
    RestoreDisplacedVoiceRoute();
    return;
  }

  // This first implementation deliberately emulates a headset pinned to the
  // first quadrant. Silently accepting XAM's fallback slot would associate
  // voice with the wrong profile.
  if (requested_user != 0 ||
      XUserGetSigninState(0) == eXUserSigninState_NotSignedIn) {
    BYTE removed_user = 0xFF;
    HubXamBindDevice(
        g_bind_device, kVirtualVoiceDeviceId, kVirtualStandaloneVoiceContext,
        (BYTE)kVoiceBindingCategory, TRUE, &removed_user);
    RestoreDisplacedVoiceRoute();
    return;
  }

  g_voice_binding_user = requested_user;
  InterlockedExchange(&g_voice_binding_active, 1);
}

template <typename T>
static bool Resolve(HANDLE module, DWORD ordinal, T* result) {
  *result = 0;
  return XexGetProcedureAddress(module, ordinal, result) >= 0 && *result != 0;
}

static WORD ReadWord(const BYTE* value) {
  return (WORD)value[0] | ((WORD)value[1] << 8);
}

static bool InNodePool(const BYTE* pool, const void* address) {
  const BYTE* value = (const BYTE*)address;
  return pool && value >= pool && value < pool + kNodePoolBytes &&
         (((DWORD)(value - pool) & 0x0F) == 0);
}

static bool ValidateResetRoutine() {
  const volatile DWORD* code = (const volatile DWORD*)kResetRootHubPort;
  return code[0] == 0x7D8802A6 && code[1] == 0x9181FFF8 &&
         code[2] == 0xFBE1FFF0 && code[3] == 0x9421FFA0;
}

static bool RootHubContainsOnlyTarget(DeviceHandle* root,
                                      DeviceHandle* target) {
  if (!root || !target) return false;
  for (DWORD port = 0; port < 8; ++port) {
    DeviceHandle* device = g_get_port_device_node(root, port);
    if (device && device != target) return false;
  }
  return true;
}

static DWORD UnrecognizedPortMaskForHub(DeviceHandle* target_hub) {
  const DWORD kUnrecognizedTable = 0x801A7FA0;
  const DWORD kUnrecognizedCount = 20;
  DWORD mask = 0;
  if (!target_hub) return 0;
  for (DWORD i = 0; i < kUnrecognizedCount; ++i) {
    DeviceHandle* hub =
        *(DeviceHandle* volatile*)(kUnrecognizedTable + i * 8);
    DWORD bits = *(volatile DWORD*)(kUnrecognizedTable + i * 8 + 4);
    if (hub == target_hub) mask |= bits;
    if (g_saved_unrec[i].hub == target_hub) mask |= g_saved_unrec[i].bits;
  }
  return mask;
}

static bool RootHubTargetIsUnambiguous(DeviceHandle* root,
                                       DeviceHandle* target,
                                       DWORD target_port) {
  if (!root || !target || target_port >= 8) return false;
  if (RootHubContainsOnlyTarget(root, target)) return true;
  const DWORD unrec_mask = UnrecognizedPortMaskForHub(root);
  if (!(unrec_mask & (1u << target_port))) return false;
  for (DWORD port = 0; port < 8; ++port) {
    if (port == target_port) continue;
    DeviceHandle* device = g_get_port_device_node(root, port);
    if (device && (unrec_mask & (1u << port))) return false;
  }
  return true;
}

static DWORD CountUnrecognizedEntries() {
  const DWORD kUnrecognizedTable = 0x801A7FA0;
  const DWORD kUnrecognizedCount = 20;
  DWORD count = 0;
  for (DWORD i = 0; i < kUnrecognizedCount; ++i) {
    DeviceHandle* hub =
        *(DeviceHandle* volatile*)(kUnrecognizedTable + i * 8);
    DWORD bits = *(volatile DWORD*)(kUnrecognizedTable + i * 8 + 4);
    if (hub && bits) ++count;
  }
  return count;
}

static void FlushBootRescanDma(const void* ptr, DWORD bytes) {
  if (!ptr || !bytes) return;
  uintptr_t start = (uintptr_t)ptr & ~(uintptr_t)127u;
  uintptr_t end = ((uintptr_t)ptr + bytes + 127u) & ~(uintptr_t)127u;
  for (uintptr_t addr = start; addr < end; addr += 128u)
    __dcbst((const void*)addr);
  __sync();
}

static bool EnsureBootRescanContext() {
  if (g_boot_rescan_ctx) return true;
#ifdef HUB_HOST_BUILD
  static BYTE g_host_rescan_ctx[kResetAllCtxBytes];
  g_boot_rescan_ctx = g_host_rescan_ctx;
#else
  PVOID raw = ExAllocatePool(kResetAllCtxBytes + 0x1000u);
  if (!raw) return false;
  uintptr_t aligned = ((uintptr_t)raw + 0xFFFu) & ~(uintptr_t)0xFFFu;
  g_boot_rescan_ctx = (BYTE*)aligned;
#endif
  memset(g_boot_rescan_ctx, 0, kResetAllCtxBytes);
  return true;
}

static void RunResetAllUnrecognizedOnDpc(void* context) {
  if (g_reset_all_unrecognized && context) g_reset_all_unrecognized(context);
}

static bool AnySavedUnrecState(bool* out_any_mask = 0, bool* out_any_hub = 0) {
  bool any_mask = false;
  for (DWORD controller = 0; controller < 4; ++controller) {
    if (g_boot_unrec_masks[controller] != 0u) {
      any_mask = true;
      break;
    }
  }
  bool any_hub = false;
  for (DWORD i = 0; i < 20; ++i) {
    if (g_saved_unrec[i].hub && g_saved_unrec[i].bits) {
      any_hub = true;
      break;
    }
  }
  if (out_any_mask) *out_any_mask = any_mask;
  if (out_any_hub) *out_any_hub = any_hub;
  return any_mask || any_hub;
}

static void CaptureBootUnrecDpc(void* context) {
  int* done = (int*)context;
  if (!g_get_root_hub_device_node) return;
  for (DWORD controller = 0; controller < 4; ++controller) {
    DeviceHandle* root = g_get_root_hub_device_node(controller);
    if (root) g_boot_unrec_masks[controller] |= UnrecognizedPortMaskForHub(root);
  }
  if (done) *done = 1;
}

static void SnapshotBootUnrecRamOnly() {
  const DWORD kUnrecognizedTable = 0x801A7FA0;
  const DWORD kUnrecognizedCount = 20;
  for (DWORD i = 0; i < kUnrecognizedCount; ++i) {
    DeviceHandle* hub =
        *(DeviceHandle* volatile*)(kUnrecognizedTable + i * 8);
    DWORD bits = *(volatile DWORD*)(kUnrecognizedTable + i * 8 + 4);
    if (!hub || !bits) continue;
    for (DWORD j = 0; j < 20; ++j) {
      if (g_saved_unrec[j].hub == hub) {
        g_saved_unrec[j].bits |= bits;
        break;
      }
      if (!g_saved_unrec[j].hub) {
        g_saved_unrec[j].hub = hub;
        g_saved_unrec[j].bits = bits;
        break;
      }
    }
  }
}

static void CaptureBootUnrecognizedMasks() {
  SnapshotBootUnrecRamOnly();
  bool any_mask = false;
  bool any_hub = false;
  AnySavedUnrecState(&any_mask, &any_hub);
  if (!any_hub || !g_get_root_hub_device_node) return;
  int done = 0;
  UsbTransportRunUnattached(CaptureBootUnrecDpc, &done);
}

static UsbInterfaceDescriptor* QueryNodeInterfaceDescriptorOnDpc(
    DeviceHandle* node, DWORD controller) {
  if (!node || controller >= 4u || !g_get_interface_descriptor) return 0;
  if (((BYTE**)kUsbDeviceStateTable)[controller] == 0) return 0;
  const DWORD node_ctrl = (*((const BYTE*)node + 8)) & 3u;
  if (((BYTE**)kUsbDeviceStateTable)[node_ctrl] == 0) return 0;
  return g_get_interface_descriptor(node);
}

static bool HasActiveAudioMatch(DeviceHandle* node, UsbInterfaceDescriptor* ifd,
                                bool attached_audio, DWORD controller) {
  if (!node) return false;
  if (node == (DeviceHandle*)g_playback_handle || node->driver == g_extension)
    return true;
  if (!attached_audio || !g_playback_handle) return false;
  const DWORD audio_ctrl = (*((const BYTE*)g_playback_handle + 8)) & 3u;
  if (controller != audio_ctrl) return false;
  return ifd && ifd->interface_class == 0x01u;
}

static bool PoolHasSavedUnrecExternalHub(const BYTE* pool, DeviceHandle* root) {
  const DWORD kUnrecognizedTable = 0x801A7FA0;
  const DWORD kUnrecognizedCount = 20;
  if (!pool) return false;
  for (DWORD i = 0; i < kUnrecognizedCount; ++i) {
    DeviceHandle* hub =
        *(DeviceHandle* volatile*)(kUnrecognizedTable + i * 8);
    DWORD bits = *(volatile DWORD*)(kUnrecognizedTable + i * 8 + 4);
    if (hub && bits && hub != root && InNodePool(pool, hub)) return true;
    if (g_saved_unrec[i].hub && g_saved_unrec[i].bits &&
        g_saved_unrec[i].hub != root &&
        InNodePool(pool, g_saved_unrec[i].hub)) {
      return true;
    }
  }
  return false;
}

static bool IsHubDeviceNode(const BYTE* pool, DeviceHandle* device,
                            UsbInterfaceDescriptor* ifd, bool attached_audio,
                            DWORD controller) {
  if (!device || !InNodePool(pool, device)) return false;
  const bool same_audio =
      HasActiveAudioMatch(device, ifd, attached_audio, controller);
  return usb_boot::IsExternalHubNodeCandidate(
      same_audio, IsNodeClaimedByAnyDriver(device), ifd != 0,
      ifd ? ifd->interface_class : 0, UnrecognizedPortMaskForHub(device) != 0u);
}

static DWORD CountRootHubPorts(const BYTE* pool, DeviceHandle* root,
                               bool attached_audio, DWORD controller) {
  if (!pool || !root || !g_get_port_device_node) return 0;
  DWORD count = 0;
  for (DWORD port = 0; port < 8; ++port) {
    DeviceHandle* device = g_get_port_device_node(root, port);
    if (!device || !InNodePool(pool, device)) continue;
    UsbInterfaceDescriptor* ifd =
        QueryNodeInterfaceDescriptorOnDpc(device, controller);
    if (IsHubDeviceNode(pool, device, ifd, attached_audio, controller)) ++count;
  }
  return count;
}

static void MaybeMarkSingleUnconfiguredRootHubPort(const BYTE* pool,
                                                   DeviceHandle* root,
                                                   DWORD root_hub_count,
                                                   bool attached_audio,
                                                   DWORD controller) {
  if (root_hub_count != 0u || !PoolHasSavedUnrecExternalHub(pool, root) ||
      !g_get_port_device_node) {
    return;
  }
  DeviceHandle* only_dev = 0;
  DWORD only_port = 0;
  DWORD occupied = 0;
  for (DWORD port = 0; port < 8; ++port) {
    DeviceHandle* device = g_get_port_device_node(root, port);
    if (!device || !InNodePool(pool, device)) continue;
    ++occupied;
    only_dev = device;
    only_port = port;
  }
  if (occupied == 1u && only_dev) {
    UsbInterfaceDescriptor* ifd =
        QueryNodeInterfaceDescriptorOnDpc(only_dev, controller);
    const bool same_audio =
        HasActiveAudioMatch(only_dev, ifd, attached_audio, controller);
    if (!IsNodeClaimedByAnyDriver(only_dev) && !ifd && !same_audio) {
      g_boot_unrec_masks[controller] |= (1u << only_port);
    }
  }
}

static void InspectHubSubtreeForBootRecovery(const BYTE* pool,
                                             DeviceHandle* root,
                                             DeviceHandle* hub_dev,
                                             UsbInterfaceDescriptor* hub_ifd,
                                             DWORD root_hub_count,
                                             bool attached_audio,
                                             DWORD controller,
                                             DWORD depth,
                                             bool* out_unsafe,
                                             bool* out_active_audio,
                                             bool* out_unclaimed_xinput,
                                             bool* out_unrec_child) {
  *out_unsafe = false;
  *out_active_audio =
      HasActiveAudioMatch(hub_dev, hub_ifd, attached_audio, controller);
  *out_unclaimed_xinput = false;
  const DWORD direct_unrec = UnrecognizedPortMaskForHub(hub_dev);
  *out_unrec_child = (direct_unrec != 0u);
  if (!pool || !hub_dev || !g_get_port_device_node) {
    *out_unsafe = true;
    return;
  }
  bool has_pool_child = false;
  for (DWORD port = 0; port < 8; ++port) {
    DeviceHandle* child = g_get_port_device_node(hub_dev, port);
    if (!child) continue;
    if (!InNodePool(pool, child)) {
      *out_unsafe = true;
      return;
    }
    has_pool_child = true;
    UsbInterfaceDescriptor* cifd =
        QueryNodeInterfaceDescriptorOnDpc(child, controller);
    if (cifd && cifd->interface_class == 0x08u) {
      *out_unsafe = true;
      return;
    }
    const bool child_same_audio =
        HasActiveAudioMatch(child, cifd, attached_audio, controller);
    if (child_same_audio) {
      *out_active_audio = true;
    }
    if (usb_boot::IsUnclaimedHubChildCandidate(
            IsNodeClaimedByAnyDriver(child), child_same_audio, cifd != 0,
            cifd ? cifd->interface_class : 0,
            cifd ? cifd->interface_subclass : 0)) {
      *out_unclaimed_xinput = true;
    }
    if (UnrecognizedPortMaskForHub(child) != 0u) {
      *out_unrec_child = true;
    }
    if (depth < 2u && child != root && child != hub_dev &&
        IsHubDeviceNode(pool, child, cifd, attached_audio, controller)) {
      bool child_unsafe = false, child_audio = false;
      bool child_xinput = false, child_unrec = false;
      InspectHubSubtreeForBootRecovery(
          pool, root, child, cifd, root_hub_count, attached_audio, controller,
          depth + 1u, &child_unsafe, &child_audio, &child_xinput,
          &child_unrec);
      if (child_unsafe) {
        *out_unsafe = true;
        return;
      }
      if (child_audio) *out_active_audio = true;
      if (child_xinput) *out_unclaimed_xinput = true;
      if (child_unrec) *out_unrec_child = true;
    }
  }
  if (depth == 0u && has_pool_child &&
      PoolHasSavedUnrecExternalHub(pool, root)) {
    *out_unrec_child = true;
  }
}

struct Tier3PortSnapshot {
  DeviceHandle* device;
  bool present;
  bool has_driver;
  bool same_audio;
  bool is_hub;
  bool has_ifd;
  BYTE if_class;
  BYTE if_subclass;
  bool hub_unsafe;
  bool hub_active_audio;
  bool hub_unclaimed_xinput;
  bool hub_unrec_child;
};

struct Tier3ControllerSnapshot {
  DeviceHandle* root;
  bool valid;
  bool had_saved_unrec_ext_hub;
  DWORD unrec_mask;
  Tier3PortSnapshot ports[8];
};

struct Tier3OhciSnapshot {
  bool attached_audio;
  volatile LONG completed;
  Tier3ControllerSnapshot controllers[4];
};

static void SnapshotTier3OhciOnDpc(void* context) {
  Tier3OhciSnapshot* snap = (Tier3OhciSnapshot*)context;
  if (!snap || !g_get_root_hub_device_node || !g_get_port_device_node) return;
  const bool attached_audio = snap->attached_audio;
  for (DWORD controller = 0; controller < 4; ++controller) {
    Tier3ControllerSnapshot& cs = snap->controllers[controller];
    BYTE* hcd = ((BYTE**)kUsbHcdTable)[controller];
    DeviceHandle* root = g_get_root_hub_device_node(controller);
    BYTE* pool = hcd ? *(BYTE**)(hcd + 0x40) : 0;
    if (!hcd || !(hcd[0x96] & 2) || !root || !InNodePool(pool, root) ||
        *(DeviceHandle**)(hcd + 0x48) != root) {
      continue;
    }
    cs.valid = true;
    cs.root = root;
    cs.had_saved_unrec_ext_hub = PoolHasSavedUnrecExternalHub(pool, root);
    g_boot_unrec_masks[controller] |= UnrecognizedPortMaskForHub(root);
    const DWORD root_hub_count =
        CountRootHubPorts(pool, root, attached_audio, controller);
    MaybeMarkSingleUnconfiguredRootHubPort(pool, root, root_hub_count,
                                           attached_audio, controller);
    cs.unrec_mask = g_boot_unrec_masks[controller];
    for (DWORD port = 0; port < 8; ++port) {
      DeviceHandle* device = g_get_port_device_node(root, port);
      if (!device || !InNodePool(pool, device)) continue;
      Tier3PortSnapshot& ps = cs.ports[port];
      ps.present = true;
      ps.device = device;
      ps.has_driver = IsNodeClaimedByAnyDriver(device);
      UsbInterfaceDescriptor* ifd =
          QueryNodeInterfaceDescriptorOnDpc(device, controller);
      ps.has_ifd = (ifd != 0);
      ps.if_class = ifd ? ifd->interface_class : 0;
      ps.if_subclass = ifd ? ifd->interface_subclass : 0;
      ps.same_audio =
          HasActiveAudioMatch(device, ifd, attached_audio, controller);
      ps.is_hub =
          IsHubDeviceNode(pool, device, ifd, attached_audio, controller);
      if (ps.is_hub) {
        InspectHubSubtreeForBootRecovery(
            pool, root, device, ifd, root_hub_count, attached_audio,
            controller, 0u, &ps.hub_unsafe, &ps.hub_active_audio,
            &ps.hub_unclaimed_xinput, &ps.hub_unrec_child);
      }
    }
  }
  snap->completed = 1;
}

static bool CaptureTier3OhciSnapshot(Tier3OhciSnapshot* out) {
  if (!out || !g_get_root_hub_device_node || !g_get_port_device_node)
    return false;
  memset(out, 0, sizeof(*out));
  out->attached_audio = (g_playback_handle != 0);
  if (UsbTransportRunUnattached(SnapshotTier3OhciOnDpc, out) < 0) return false;
  return out->completed != 0;
}

static bool HasPendingBootXInputRecovery() {
  CaptureBootUnrecognizedMasks();
  bool any_mask = false;
  bool any_hub = false;
  AnySavedUnrecState(&any_mask, &any_hub);
  if (!usb_boot::ShouldRunTier3OhciScan(CountUnrecognizedEntries(), any_mask,
                                        any_hub)) {
    return false;
  }
  Tier3OhciSnapshot snap;
  if (!CaptureTier3OhciSnapshot(&snap)) return false;
  for (DWORD controller = 0; controller < 4; ++controller) {
    const Tier3ControllerSnapshot& cs = snap.controllers[controller];
    if (!cs.valid) continue;
    for (DWORD port = 0; port < 8; ++port) {
      const Tier3PortSnapshot& ps = cs.ports[port];
      if (!ps.present) continue;
      if (usb_boot::ShouldResetBootPort(
              cs.unrec_mask, g_boot_reset_done_masks[controller], port, true,
              ps.same_audio, ps.has_driver, ps.is_hub ? 0x09u : 0u, ps.has_ifd,
              ps.if_class, ps.if_subclass)) {
        return true;
      }
      if (ps.is_hub &&
          usb_boot::ShouldResetBootHubPort(
              g_boot_reset_done_masks[controller], port, true, ps.hub_unsafe,
              ps.hub_active_audio, ps.hub_unclaimed_xinput,
              ps.hub_unrec_child)) {
        return true;
      }
    }
  }
  return false;
}

static bool WaitForPlaybackAttach(DWORD max_wait_ms) {
  for (DWORD waited = 0;
       waited < max_wait_ms && !g_playback_handle && !HubIsUnloading();
       waited += 50u) {
    Sleep(50);
  }
  return g_playback_handle != 0;
}

// Tier 1: Strict context+0x60 single-target root-port reset for standalone
// USB DACs whose cached configuration descriptor exposes UAC playback.
// DPC only captures candidate pointers & raw config bytes (<= 0x400) so stack
// stays minimal; UAC parsing runs at PASSIVE_LEVEL in TryResetTier1CachedConfig.
struct Tier1ControllerCandidate {
  DeviceHandle* selected;
  DeviceHandle* selected_root;
  DWORD selected_controller;
  DWORD selected_port;
  DWORD ambiguous_count;
  bool unambiguous_single;
  WORD config_length;
  BYTE config_bytes[0x400];
};

struct Tier1ProbeResult {
  Tier1ControllerCandidate candidates[4];
  DWORD candidate_count;
  volatile LONG completed;
};

static void ProbeTier1CachedConfigOnDpc(void* context) {
  Tier1ProbeResult* out = (Tier1ProbeResult*)context;
  if (!out || !g_get_root_hub_device_node || !g_get_port_device_node ||
      !g_get_device_descriptor) {
    return;
  }

  out->candidate_count = 0;
  for (DWORD controller = 0; controller < 4; ++controller) {
    BYTE* hcd = ((BYTE**)kUsbHcdTable)[controller];
    BYTE* context_ptr = ((BYTE**)kUsbDeviceStateTable)[controller];
    if (!hcd || !(hcd[0x96] & 2) || !context_ptr ||
        *(BYTE**)context_ptr != hcd ||
        *(DWORD*)(context_ptr + 4) != 0 || *(DWORD*)(context_ptr + 8) != 0 ||
        context_ptr[0x27A] != controller || context_ptr[0x27E] != 0) {
      continue;
    }
    const BYTE* cfg = context_ptr + 0x60;
    if (cfg[0] < 9u || cfg[1] != 2u) {
      continue;
    }
    const WORD cfg_total = ReadWord(cfg + 2);
    if (cfg_total < cfg[0] || cfg_total > 0x400u) {
      continue;
    }
    DeviceHandle* root = g_get_root_hub_device_node(controller);
    if (!root || *(DeviceHandle**)(hcd + 0x48) != root) {
      continue;
    }

    UsbDeviceDescriptor* cached = (UsbDeviceDescriptor*)(context_ptr + 0x4C);
    const WORD cached_vid = ReadWord((const BYTE*)cached + 8);
    const WORD cached_pid = ReadWord((const BYTE*)cached + 10);
    if (cached_vid == 0x045Eu &&
        (cached_pid == 0x0291u || cached_pid == 0x02A9u ||
         cached_pid == 0x02AAu)) {
      continue;
    }

    DeviceHandle* hub_device = 0;
    DWORD hub_port = 0;
    DWORD hub_matches = 0;
    for (DWORD port = 0; port < 8; ++port) {
      DeviceHandle* device = g_get_port_device_node(root, port);
      UsbDeviceDescriptor* descriptor = device
          ? g_get_device_descriptor(device) : 0;
      if (!descriptor || descriptor->vendor_id != cached->vendor_id ||
          descriptor->product_id != cached->product_id) {
        continue;
      }
      ++hub_matches;
      hub_device = device;
      hub_port = port;
    }
    if (hub_matches == 0u) continue;

    DeviceHandle* cand_dev = 0;
    DWORD cand_port = 0;
    DWORD cand_ambig = 0;
    if (hub_matches == 1u) {
      cand_dev = hub_device;
      cand_port = hub_port;
      cand_ambig = 1u;
    } else {
      const DWORD unrec_mask = UnrecognizedPortMaskForHub(root);
      DeviceHandle* unrec_device = 0;
      DWORD unrec_port = 0;
      DWORD unrec_matches = 0;
      for (DWORD port = 0; port < 8; ++port) {
        if (!(unrec_mask & (1u << port))) continue;
        DeviceHandle* device = g_get_port_device_node(root, port);
        UsbDeviceDescriptor* descriptor = device
            ? g_get_device_descriptor(device) : 0;
        if (!descriptor || descriptor->vendor_id != cached->vendor_id ||
            descriptor->product_id != cached->product_id) {
          continue;
        }
        ++unrec_matches;
        unrec_device = device;
        unrec_port = port;
      }
      if (unrec_matches == 1u) {
        cand_dev = unrec_device;
        cand_port = unrec_port;
        cand_ambig = 1u;
      } else {
        cand_ambig = hub_matches;
      }
    }

    if (out->candidate_count >= 4u) break;
    Tier1ControllerCandidate* cand = &out->candidates[out->candidate_count++];
    cand->selected = cand_dev;
    cand->selected_root = root;
    cand->selected_controller = controller;
    cand->selected_port = cand_port;
    cand->ambiguous_count = cand_ambig;
    cand->config_length = cfg_total;
    memcpy(cand->config_bytes, cfg, cfg_total);

    BYTE* pool = *(BYTE**)(hcd + 0x40);
    cand->unambiguous_single =
        (cand_ambig == 1u && cand_dev && root &&
         InNodePool(pool, cand_dev) && InNodePool(pool, root) &&
         g_get_port_device_node(root, cand_port) == cand_dev &&
         RootHubTargetIsUnambiguous(root, cand_dev, cand_port));
  }
  out->completed = 1;
}

static bool TryResetTier1CachedConfig(DWORD pass, DWORD unrec_entries) {
  if (!ValidateResetRoutine()) return false;

  Tier1ProbeResult probe;
  memset(&probe, 0, sizeof(probe));
  if (UsbTransportRunUnattached(ProbeTier1CachedConfigOnDpc, &probe) < 0 ||
      !probe.completed || probe.candidate_count == 0) {
    return false;
  }

  DWORD matches = 0;
  const Tier1ControllerCandidate* chosen = 0;
  for (DWORD i = 0; i < probe.candidate_count && i < 4u; ++i) {
    const Tier1ControllerCandidate& c = probe.candidates[i];
    if (!uac::HasSupportedPlaybackConfig(c.config_bytes, c.config_length)) {
      continue;
    }
    matches += c.ambiguous_count;
    if (c.unambiguous_single) {
      chosen = &c;
    }
  }
  if (matches != 1u || !chosen || !chosen->unambiguous_single ||
      !chosen->selected_root) {
    return false;
  }

  // If another root hub, external hub, or sibling port (such as EHCI Wireless
  // Adapter 045E:02FE) is also waiting in K_UNRECOGNIZED while no audio is
  // attached yet, yield Tier 1 so Tier 2 re-offers everything together cleanly.
  const DWORD kUnrecognizedTable = 0x801A7FA0;
  const DWORD kUnrecognizedCount = 20;
  unsigned long long table_hubs[20];
  unsigned table_bits[20];
  for (DWORD i = 0; i < kUnrecognizedCount; ++i) {
    DeviceHandle* hub =
        *(DeviceHandle* volatile*)(kUnrecognizedTable + i * 8);
    DWORD bits = *(volatile DWORD*)(kUnrecognizedTable + i * 8 + 4);
    table_hubs[i] = (unsigned long long)(uintptr_t)hub;
    table_bits[i] = (unsigned)bits;
  }
  if (usb_boot::HasOtherUnrecognizedHubOrPort(
          (unsigned long long)(uintptr_t)chosen->selected_root,
          (unsigned)chosen->selected_port, table_hubs, table_bits,
          kUnrecognizedCount)) {
    return false;
  }

  g_boot_reset_done_masks[chosen->selected_controller] |=
      (1u << chosen->selected_port);
  HubBootUsbLock();
  ((ResetRootHubPortFn)kResetRootHubPort)(chosen->selected_root,
                                          chosen->selected_port);
  HubBootUsbUnlock();
  const bool attached = WaitForPlaybackAttach(2000u);
  DiagnosticsBootScan(pass, 1, unrec_entries, chosen->selected_port & 0xFFu,
                      attached ? 1u : 0u);
  return true;
}

static void CheckSavedUnrecExternalHubOnDpc(void* context) {
  bool* found = (bool*)context;
  if (!found || !g_get_root_hub_device_node) return;
  for (DWORD controller = 0; controller < 4; ++controller) {
    BYTE* hcd = ((BYTE**)kUsbHcdTable)[controller];
    DeviceHandle* root = g_get_root_hub_device_node(controller);
    BYTE* pool = hcd ? *(BYTE**)(hcd + 0x40) : 0;
    if (hcd && (hcd[0x96] & 2) && root && InNodePool(pool, root) &&
        PoolHasSavedUnrecExternalHub(pool, root)) {
      *found = true;
      return;
    }
  }
}

static bool HasSavedUnrecExternalHubAnyController() {
  if (!g_get_root_hub_device_node) return false;
  bool found = false;
  if (UsbTransportRunUnattached(CheckSavedUnrecExternalHubOnDpc, &found) < 0) {
    return false;
  }
  return found;
}

// Tier 2: Ask Usbd on its DPC to re-offer all ports parked in K_UNRECOGNIZED.
// Mass0: USB drives and native claimed controllers are absent from that table.
static bool TryResetTier2UnrecognizedList(DWORD pass) {
  const DWORD unrec_entries = CountUnrecognizedEntries();
  if (!unrec_entries || !g_reset_all_unrecognized ||
      !EnsureBootRescanContext()) {
    return false;
  }

  const bool had_ext_hub = HasSavedUnrecExternalHubAnyController();
  HubBootUsbLock();
  LONG dispatch_status = -1;
  LONG signal_state = 0;
  if (!g_playback_handle && g_device_gate.available() && !HubIsUnloading()) {
    if (pass == 1u && HubDidBootUnrecRescanComplete()) {
      dispatch_status = 0;
      signal_state = 2;
      if (!g_playback_handle) {
        WaitForPlaybackAttach(had_ext_hub ? 1800u : 600u);
      }
    } else {
      memset(g_boot_rescan_ctx, 0, kResetAllCtxBytes);
      KeInitializeEvent(g_boot_rescan_ctx + kResetAllEventOffset, 0, 0);
      FlushBootRescanDma(g_boot_rescan_ctx, kResetAllCtxBytes);
      __lwsync();
      dispatch_status = UsbTransportRunUnattached(
          RunResetAllUnrecognizedOnDpc, g_boot_rescan_ctx);
      if (dispatch_status >= 0) {
        volatile LONG* done = (volatile LONG*)(
            g_boot_rescan_ctx + kResetAllEventOffset + 4);
        for (DWORD waited = 0; waited < 10000u && !HubIsUnloading(); waited += 50u) {
          __lwsync();
          signal_state = *done;
          if (signal_state) break;
          Sleep(50);
        }
        if (signal_state) {
          HubNoteBootUnrecRescanCompleted();
          if (!g_playback_handle) {
            WaitForPlaybackAttach(had_ext_hub ? 1800u : 600u);
          }
        }
      }
    }
  }
  HubBootUsbUnlock();
  if (signal_state && g_playback_handle && had_ext_hub) {
    for (DWORD waited = 0; waited < 1000u && !HubIsUnloading(); waited += 50u) {
      Sleep(50);
    }
  }

  const DWORD detail = dispatch_status >= 0
      ? (signal_state == 2 ? 2u : (signal_state ? 1u : 0u))
      : (DWORD)dispatch_status;
  DiagnosticsBootScan(pass, 2, unrec_entries, detail,
                      g_playback_handle ? 1u : 0u);
  return true;
}

// Tier 3: Fallback for composite OHCI devices (or unauthenticated XInput
// controllers parked pre-UsbdSecPatch) whose saved unrecognized port mask
// was wiped by Tier 2 or a title transition.
static bool TryResetTier3OhciComposite(DWORD pass, DWORD unrec_entries) {
  if (!ValidateResetRoutine()) return false;
  bool any_mask = false;
  bool any_hub = false;
  AnySavedUnrecState(&any_mask, &any_hub);
  if (!usb_boot::ShouldRunTier3OhciScan(unrec_entries, any_mask, any_hub)) {
    return false;
  }

  Tier3OhciSnapshot snap;
  if (!CaptureTier3OhciSnapshot(&snap)) return false;

  bool attempted = false;
  DWORD diag_summary = 0;

  for (DWORD controller = 0; controller < 4 && !HubIsUnloading(); ++controller) {
    const Tier3ControllerSnapshot& cs = snap.controllers[controller];
    if (!cs.valid || !cs.root) continue;

    if (cs.had_saved_unrec_ext_hub)
      diag_summary |= (1u << (24u + controller));
    for (DWORD port = 0; port < 8 && !HubIsUnloading(); ++port) {
      const Tier3PortSnapshot& ps = cs.ports[port];
      if (!ps.present) continue;
      const bool has_playback =
          snap.attached_audio || !g_device_gate.available();
      bool reset_direct = usb_boot::ShouldResetBootPort(
          cs.unrec_mask, g_boot_reset_done_masks[controller],
          port, has_playback, ps.same_audio, ps.has_driver,
          ps.is_hub ? 0x09u : 0u, ps.has_ifd, ps.if_class, ps.if_subclass);
      bool reset_hub = false;
      if (!reset_direct && ps.is_hub) {
        diag_summary |= (1u << (16u + port));
        if (ps.hub_unsafe) diag_summary |= (1u << (8u + port));
        if (ps.hub_active_audio) diag_summary |= (1u << port);
        reset_hub = usb_boot::ShouldResetBootHubPort(
            g_boot_reset_done_masks[controller], port, has_playback,
            ps.hub_unsafe, ps.hub_active_audio, ps.hub_unclaimed_xinput,
            ps.hub_unrec_child);
      }
      if (!reset_direct && !reset_hub) {
        continue;
      }

      g_boot_reset_done_masks[controller] |= (1u << port);
      attempted = true;
      HubBootUsbLock();
      ((ResetRootHubPortFn)kResetRootHubPort)(cs.root, port);
      HubBootUsbUnlock();
      bool attached = false;
      if (!has_playback) {
        attached = WaitForPlaybackAttach(2500u);
      } else {
        Sleep(reset_hub ? 800u : 500u);
        attached = g_playback_handle != 0;
      }
      DiagnosticsBootScan(
          pass, 3, unrec_entries,
          (reset_hub ? 0x10000u : 0u) | (controller << 8) | (port & 0xFFu),
          attached ? 1u : 0u);
      if (attached && !HasPendingBootXInputRecovery()) return true;
      if (!CaptureTier3OhciSnapshot(&snap)) return attempted;
    }
  }
  if (!attempted) {
    DiagnosticsBootScan(pass, 3, unrec_entries,
                        diag_summary ? diag_summary : 0xDEAD0000u,
                        g_playback_handle ? 1u : 0u);
    return true;
  }
  return attempted;
}

struct UnrecNodeSnapEntry {
  DWORD call_tag;     // 0x80000000u | (controller << 8) | port
  DWORD vid_pid;      // (vid_le << 16) | pid_le from g_get_device_descriptor
  DWORD dev_info;     // (dev[1]<<24)|(dev[4]<<16)|(dev[5]<<8)|dev[6]
  DWORD if_hdr0;      // (ifd[0]<<24)|(ifd[1]<<16)|(ifd[2]<<8)|ifd[3]
  DWORD if_hdr1;      // (ifd[4]<<24)|(ifd[5]<<16)|(ifd[6]<<8)|ifd[7]
  DWORD match_reason; // (has_driver << 8) | (is_unrec_port ? 1u : 0u)
  DWORD flags_extra;  // (controller << 24) | (port << 16) | (hcd_flags << 8) | entry_src
};

struct UnrecNodeSnap {
  DWORD count;
  volatile LONG completed;
  UnrecNodeSnapEntry entries[8];
};

static bool IsKernelPtrValid(const void* address, DWORD align_mask) {
  const uintptr_t v = (uintptr_t)address;
  return v >= 0x80000000u && v < 0xA0000000u && ((v & align_mask) == 0u);
}

static UsbDeviceDescriptor* QueryNodeDeviceDescriptorOnDpc(
    DeviceHandle* node, DWORD controller) {
  if (!node || controller >= 4u || !g_get_device_descriptor) return 0;
  if (!IsKernelPtrValid(((BYTE**)kUsbDeviceStateTable)[controller], 3u))
    return 0;
  const DWORD node_ctrl = (*((const BYTE*)node + 8)) & 3u;
  if (!IsKernelPtrValid(((BYTE**)kUsbDeviceStateTable)[node_ctrl], 3u))
    return 0;
  UsbDeviceDescriptor* dd = g_get_device_descriptor(node);
  return IsKernelPtrValid(dd, 0u) ? dd : 0;
}

static void PackDevDescBytes(const BYTE* db, DWORD* out_vid_pid,
                             DWORD* out_dev_info) {
  const DWORD vid = (DWORD)db[8] | ((DWORD)db[9] << 8);
  const DWORD pid = (DWORD)db[10] | ((DWORD)db[11] << 8);
  *out_vid_pid = (vid << 16) | pid;
  *out_dev_info = ((DWORD)db[1] << 24) | ((DWORD)db[4] << 16) |
                  ((DWORD)db[5] << 8) | (DWORD)db[6];
}

static void RecordUnrecSnapEntryOnDpc(UnrecNodeSnap* snap,
                                      DWORD controller,
                                      DWORD port,
                                      BYTE hcd_flags,
                                      const BYTE* hcd,
                                      const BYTE* pool,
                                      DeviceHandle* dev,
                                      bool is_unrec_port,
                                      BYTE entry_src) {
  if (!snap || snap->count >= 8u) return;
  DWORD vid_pid = 0u;
  DWORD dev_info = 0u;
  DWORD if_hdr0 = 0u;
  DWORD if_hdr1 = 0u;
  DWORD has_driver = 0u;

  if (pool && dev && InNodePool(pool, dev)) {
    has_driver = IsNodeClaimedByAnyDriver(dev) ? 1u : 0u;
    UsbDeviceDescriptor* dd = QueryNodeDeviceDescriptorOnDpc(dev, controller);
    if (dd) {
      PackDevDescBytes((const BYTE*)dd, &vid_pid, &dev_info);
    }
    UsbInterfaceDescriptor* ifd =
        QueryNodeInterfaceDescriptorOnDpc(dev, controller);
    if (IsKernelPtrValid(ifd, 0u)) {
      const BYTE* ib = (const BYTE*)ifd;
      if_hdr0 = ((DWORD)ib[0] << 24) | ((DWORD)ib[1] << 16) |
                ((DWORD)ib[2] << 8) | (DWORD)ib[3];
      if_hdr1 = ((DWORD)ib[4] << 24) | ((DWORD)ib[5] << 16) |
                ((DWORD)ib[6] << 8) | (DWORD)ib[7];
    }
  } else if ((hcd_flags & 2u) != 0u && hcd) {
    const BYTE* ctx = ((const BYTE* const*)kUsbDeviceStateTable)[controller];
    if (IsKernelPtrValid(ctx, 3u) && *(const BYTE* const*)ctx == hcd) {
      PackDevDescBytes(ctx + 0x4Cu, &vid_pid, &dev_info);
    }
  }

  UnrecNodeSnapEntry& e = snap->entries[snap->count++];
  e.call_tag = 0x80000000u | ((controller & 0xFFu) << 8) | (port & 0xFFu);
  e.vid_pid = vid_pid;
  e.dev_info = dev_info;
  e.if_hdr0 = if_hdr0;
  e.if_hdr1 = if_hdr1;
  e.match_reason = (has_driver << 8) | (is_unrec_port ? 1u : 0u);
  e.flags_extra = ((controller & 0xFFu) << 24) | ((port & 0xFFu) << 16) |
                  ((DWORD)hcd_flags << 8) | (DWORD)entry_src;
}

static void ProbeUnrecNodesOnDpc(void* context) {
  UnrecNodeSnap* snap = (UnrecNodeSnap*)context;
  if (!snap || !g_get_root_hub_device_node || !g_get_port_device_node) return;
  snap->count = 0u;

  for (DWORD controller = 0u; controller < 4u && snap->count < 8u;
       ++controller) {
    BYTE* hcd = ((BYTE**)kUsbHcdTable)[controller];
    if (!IsKernelPtrValid(hcd, 3u)) continue;
    DeviceHandle* root = g_get_root_hub_device_node(controller);
    if (!IsKernelPtrValid(root, 3u)) continue;

    const BYTE hcd_flags = hcd[0x96];
    const BYTE* raw_pool = *(const BYTE* const*)(hcd + 0x40);
    const BYTE* pool =
        (IsKernelPtrValid(raw_pool, 3u) && InNodePool(raw_pool, root))
            ? raw_pool
            : 0;
    const DWORD mask = UnrecognizedPortMaskForHub(root);

    for (DWORD port = 0u; port < 8u && snap->count < 8u; ++port) {
      const bool in_mask = (mask & (1u << port)) != 0u;
      if (!in_mask && !pool) continue;
      DeviceHandle* dev = pool ? g_get_port_device_node(root, port) : 0;
      if (in_mask) {
        const BYTE src = pool ? (dev ? 1u : 0x81u) : 0x41u;
        RecordUnrecSnapEntryOnDpc(snap, controller, port, hcd_flags, hcd, pool,
                                  dev, true, src);
      } else if (dev && InNodePool(pool, dev) &&
                 !IsNodeClaimedByAnyDriver(dev)) {
        RecordUnrecSnapEntryOnDpc(snap, controller, port, hcd_flags, hcd, pool,
                                  dev, false, 2u);
      }
    }

    if (!pool || snap->count >= 8u) continue;

    const DWORD kUnrecognizedTable = 0x801A7FA0;
    const DWORD kUnrecognizedCount = 20;
    DeviceHandle* seen_hubs[8];
    DWORD seen_count = 0u;
    for (DWORD pass_src = 0u; pass_src < 2u && snap->count < 8u; ++pass_src) {
      for (DWORD i = 0u; i < kUnrecognizedCount && snap->count < 8u; ++i) {
        DeviceHandle* hub =
            (pass_src == 0u)
                ? *(DeviceHandle* volatile*)(kUnrecognizedTable + i * 8u)
                : g_saved_unrec[i].hub;
        DWORD bits =
            (pass_src == 0u)
                ? *(volatile DWORD*)(kUnrecognizedTable + i * 8u + 4u)
                : g_saved_unrec[i].bits;
        if (!hub || !bits || hub == root || !InNodePool(pool, hub) ||
            !IsKernelPtrValid(hub->driver, 3u)) {
          continue;
        }
        bool already_seen = false;
        for (DWORD s = 0u; s < seen_count; ++s) {
          if (seen_hubs[s] == hub) {
            already_seen = true;
            break;
          }
        }
        if (already_seen) continue;
        if (seen_count < 8u) seen_hubs[seen_count++] = hub;
        const DWORD ext_mask = UnrecognizedPortMaskForHub(hub);
        for (DWORD port = 0u; port < 8u && snap->count < 8u; ++port) {
          if (!(ext_mask & (1u << port))) continue;
          DeviceHandle* child = g_get_port_device_node(hub, port);
          const BYTE src = child ? 3u : 0x83u;
          RecordUnrecSnapEntryOnDpc(snap, controller, port, hcd_flags, hcd,
                                    pool, child, true, src);
        }
      }
    }
  }

  snap->completed = 1;
}

static void ProbeAndFlushUnrecNodesBeforeTier2() {
  UnrecNodeSnap snap;
  memset(&snap, 0, sizeof(snap));
  if (UsbTransportRunUnattached(ProbeUnrecNodesOnDpc, &snap) < 0 ||
      !snap.completed || snap.count == 0u) {
    return;
  }
  for (DWORD i = 0u; i < snap.count && i < 8u; ++i) {
    const UnrecNodeSnapEntry& e = snap.entries[i];
    HubDiagnosticsXboxInputMatch(e.call_tag, e.vid_pid, e.dev_info,
                                 e.if_hdr0, e.if_hdr1, e.match_reason,
                                 e.flags_extra);
  }
  DiagnosticsFlushBootNow();
}

// DashLaunch can load the plugin after the kernel has already rejected the
// DAC's AudioStreaming interface or an unauthenticated 3rd-party XInput
// interface. Progress through three boot recovery tiers using saved masks.
static bool ReenumerateBootDevice(DWORD pass) {
  if (HubIsUnloading()) return false;
  CaptureBootUnrecognizedMasks();
  const bool need_audio = !g_playback_handle && g_device_gate.available();
  if (!need_audio && !HasPendingBootXInputRecovery()) {
    return g_playback_handle != 0;
  }

  DWORD unrec_entries = CountUnrecognizedEntries();
  if (!unrec_entries) {
    for (DWORD controller = 0; controller < 4; ++controller) {
      if (g_boot_unrec_masks[controller]) ++unrec_entries;
    }
  }
  if (!unrec_entries) {
    for (DWORD i = 0; i < 20; ++i) {
      if (g_saved_unrec[i].hub && g_saved_unrec[i].bits) ++unrec_entries;
    }
  }

  bool logged = false;
  if (!g_playback_handle && g_device_gate.available() && !HubIsUnloading()) {
    if (TryResetTier1CachedConfig(pass, unrec_entries)) logged = true;
    if (pass == 1u) {
      DiagnosticsBootStage("t1_done", logged ? 1u : 0u,
                           CountUnrecognizedEntries());
      DiagnosticsFlushBootNow();
    }
    if (g_playback_handle && !HasPendingBootXInputRecovery()) return true;
  }

  if (!g_playback_handle && g_device_gate.available() && !HubIsUnloading()) {
    if (pass == 1u) {
      if (CountUnrecognizedEntries() > 0u) {
        ProbeAndFlushUnrecNodesBeforeTier2();
      }
      DiagnosticsBootStage("t2_enter", CountUnrecognizedEntries(),
                           g_reset_all_unrecognized ? 1u : 0u);
      DiagnosticsFlushBootNow();
    }
    if (TryResetTier2UnrecognizedList(pass)) logged = true;
    if (pass == 1u) {
      DiagnosticsBootStage("t2_done", logged ? 1u : 0u,
                           CountUnrecognizedEntries());
      DiagnosticsFlushBootNow();
    }
    if (g_playback_handle && !HasPendingBootXInputRecovery()) return true;
  }

  bool any_mask = false;
  bool any_hub = false;
  AnySavedUnrecState(&any_mask, &any_hub);
  const bool has_tier3_work = usb_boot::ShouldRunTier3OhciScan(
      unrec_entries ? unrec_entries : CountUnrecognizedEntries(),
      any_mask, any_hub);

  if (has_tier3_work &&
      ((!g_playback_handle && g_device_gate.available()) ||
       HasPendingBootXInputRecovery()) &&
      !HubIsUnloading()) {
    if (TryResetTier3OhciComposite(pass, unrec_entries)) logged = true;
    if (g_playback_handle && !HasPendingBootXInputRecovery()) return true;
  }

  if (!logged) {
    DiagnosticsBootScan(pass, 0, unrec_entries, 0, g_playback_handle ? 1u : 0u);
  }
  return g_playback_handle != 0;
}

static bool ProfileForHandle(DeviceHandle* handle, AudioProfile* profile,
                             BYTE* rejection) {
  if (rejection) *rejection = 0;
  if (!handle || !profile || !g_get_interface_descriptor) {
    if (rejection) *rejection = 1;
    return false;
  }
  UsbInterfaceDescriptor* interface_descriptor =
      g_get_interface_descriptor(handle);
  if (!interface_descriptor) {
    if (rejection) *rejection = 2;
    return false;
  }
  if (interface_descriptor->alternate_setting != 0) {
    if (rejection) *rejection = 3;
    return false;
  }
  if (interface_descriptor->interface_class != 1) {
    if (rejection) *rejection = 4;
    return false;
  }
  if (interface_descriptor->interface_subclass != 2) {
    if (rejection) *rejection = 5;
    return false;
  }
  BYTE protocol = interface_descriptor->interface_protocol;
  if (protocol != 0 && protocol != 0x20) {
    if (rejection) *rejection = 6;
    return false;
  }
  // First test supports only the OHCI path whose control-length contract was
  // inspected. Do not assume high-speed/EHCI endpoint or completion semantics.
  DWORD controller = *((BYTE*)handle + 8) & 3;
  BYTE* hcd = ((BYTE**)kUsbHcdTable)[controller];
  if (!hcd) {
    if (rejection) *rejection = 7;
    return false;
  }
  if (!(hcd[0x96] & 2)) {
    if (rejection) *rejection = 8;
    return false;
  }
  UsbDeviceDescriptor* device_descriptor =
      g_get_device_descriptor ? g_get_device_descriptor(handle) : 0;
  if (device_descriptor) {
    const BYTE* db = (const BYTE*)device_descriptor;
    WORD vid = (WORD)(db[8] | (db[9] << 8));
    WORD pid = (WORD)(db[10] | (db[11] << 8));
    if (!HubConfigShouldClaimAudioDevice(vid, pid, HubConfigGet())) {
      if (rejection) *rejection = 9;
      return false;
    }
  }
  memset(profile, 0, sizeof(*profile));
  profile->audio_class_version = protocol == 0x20 ? 2 : 1;
  profile->interface_number = interface_descriptor->interface_number;
  return true;
}

static void RecordDevice(DeviceHandle* handle, int status,
                         UsbAudioDeviceDecision decision, BYTE rejection) {
  static volatile LONG g_non_audio_diag_count = 0;
  UsbInterfaceDescriptor* interface_descriptor =
      handle && g_get_interface_descriptor
          ? g_get_interface_descriptor(handle) : 0;
  UsbDeviceDescriptor* device_descriptor =
      handle && g_get_device_descriptor ? g_get_device_descriptor(handle) : 0;
  const bool is_audio_streaming =
      interface_descriptor && interface_descriptor->interface_class == 1 &&
      interface_descriptor->interface_subclass == 2;
  if (!is_audio_streaming) {
    if (status == 0) return;
    const WORD vid_le = device_descriptor
                            ? ReadWord((const BYTE*)device_descriptor + 8)
                            : 0u;
    const bool is_gip_if =
        interface_descriptor &&
        interface_descriptor->interface_class == 0xFFu &&
        interface_descriptor->interface_subclass == 0x47u;
    if (vid_le != 0x3537u && vid_le != 0x045Eu && !is_gip_if) return;
    if (__atomic_load_n(&g_non_audio_diag_count, __ATOMIC_RELAXED) >= 16)
      return;
    if (InterlockedIncrement(&g_non_audio_diag_count) > 16) return;
  }
  UsbAudioDeviceObservation observation;
  memset(&observation, 0, sizeof(observation));
  if (device_descriptor) {
    observation.vendor_id = device_descriptor->vendor_id;
    observation.product_id = device_descriptor->product_id;
    observation.usb_version = device_descriptor->usb_version;
    observation.device_version = device_descriptor->device_version;
    observation.device_class = device_descriptor->device_class;
    observation.device_subclass = device_descriptor->device_subclass;
    observation.device_protocol = device_descriptor->device_protocol;
    observation.configuration_count = device_descriptor->configuration_count;
  }
  if (interface_descriptor) {
    observation.interface_number = interface_descriptor->interface_number;
    observation.alternate_setting = interface_descriptor->alternate_setting;
    observation.interface_class = interface_descriptor->interface_class;
    observation.interface_subclass = interface_descriptor->interface_subclass;
    observation.interface_protocol = interface_descriptor->interface_protocol;
    observation.endpoint_count = interface_descriptor->endpoint_count;
  }
  observation.controller = handle ? (*((BYTE*)handle + 8) & 3) : 0xff;
  observation.rejection = rejection;
  observation.add_status = status;
  observation.decision = decision;
  DiagnosticsObserveDevice(observation);
}

static int AddDeviceCompleteHook(DeviceHandle* handle, int status) {
  // When unarmed (pre-boot settle or EnableUsbAudio=0), pass through 100%.
  // The first compatible playback interface owns the only plugin slot. A
  // secondary DAC/interface is left entirely to the kernel's normal path.
  if (__atomic_load_n(&g_ua_hooks_armed, __ATOMIC_ACQUIRE) == 0 ||
      status == 0)
    return g_add_detour.Original<AddDeviceCompleteFn>()(handle, status);

  AudioProfile profile;
  BYTE rejection = 0;
  if (!ProfileForHandle(handle, &profile, &rejection)) {
    RecordDevice(handle, status, kDeviceRejectedProfile, rejection);
    return g_add_detour.Original<AddDeviceCompleteFn>()(handle, status);
  }
  if (!g_device_gate.available()) {
    RecordDevice(handle, status, kDeviceSlotBusy, 0);
    return g_add_detour.Original<AddDeviceCompleteFn>()(handle, status);
  }
  if (!g_device_gate.Activate(handle)) {
    RecordDevice(handle, status, kDeviceSlotBusy, 0);
    return g_add_detour.Original<AddDeviceCompleteFn>()(handle, status);
  }
  if (!UsbTransportAttach(handle)) {
    RecordDevice(handle, status, kDeviceTransportRejected, 0);
    g_device_gate.CancelActivation(handle);
    return g_add_detour.Original<AddDeviceCompleteFn>()(handle, status);
  }
  if (!g_extension) {
    RecordDevice(handle, status, kDeviceTransportRejected, 0);
    g_device_gate.CancelActivation(handle);
    return g_add_detour.Original<AddDeviceCompleteFn>()(handle, status);
  }
  RecordDevice(handle, status, kDeviceClaimed, 0);
  UsbAudioDiagnostic[0] = profile.audio_class_version;
  memset(g_extension, 0, sizeof(*g_extension));
  g_extension->device_handle = handle;
  g_extension->interface_number = profile.interface_number;
  g_extension->interrupt_trb.flags = 1;
  handle->driver = g_extension;
  UsbDeviceDescriptor* device_descriptor = g_get_device_descriptor(handle);
  // USB descriptors are little-endian; the PPC native WORD view is swapped.
  const BYTE* device_bytes = (const BYTE*)device_descriptor;
  g_audio_api.vendor_id = device_bytes ? device_bytes[8] | (device_bytes[9] << 8) : 0;
  g_audio_api.product_id = device_bytes ? device_bytes[10] | (device_bytes[11] << 8) : 0;
  g_audio_api.usb_version = device_bytes ? device_bytes[2] | (device_bytes[3] << 8) : 0;
  g_audio_api.device_version = device_bytes ? device_bytes[12] | (device_bytes[13] << 8) : 0;
  g_audio_api.manufacturer_index = device_bytes ? device_bytes[14] : 0;
  g_audio_api.product_index = device_bytes ? device_bytes[15] : 0;
  g_audio_api.profile = profile;
  InterlockedExchange((volatile LONG*)&g_playback_handle, (LONG)handle);
  int result = g_add_detour.Original<AddDeviceCompleteFn>()(handle, 0);
  // This internal completion routine does not expose a documented
  // NTSTATUS-style success contract. The established working path claims the
  // interface after forcing the completion status to zero and preserves its
  // return value only for the caller.
  return result;
}

static void DeviceRearmComplete() {
  // Invoked only after transport ownership has drained and reset, in the same
  // USB DPC domain that serializes add/remove callbacks.
  g_device_gate.CompleteRemoval();
}

static LONG RemoveDeviceCompleteHook(DeviceHandle* handle) {
  if (__atomic_load_n(&g_ua_hooks_armed, __ATOMIC_ACQUIRE) == 0 &&
      g_playback_handle == 0) {
    return g_remove_detour.Original<RemoveDeviceCompleteFn>()(handle);
  }
  if (handle && g_device_gate.BeginRemoval(handle)) {
    UsbRemoveCompleteRoutine remove_complete =
        (UsbRemoveCompleteRoutine)
            g_remove_detour.Original<RemoveDeviceCompleteFn>();
    UsbTransportDetach(handle, remove_complete, DeviceRearmComplete);
    InterlockedExchange((volatile LONG*)&g_playback_handle, 0);
    AudioDeviceRemoved();
    return 0;
  }
  return g_remove_detour.Original<RemoveDeviceCompleteFn>()(handle);
}

static DWORD WINAPI AudioWorker(void*) {
  for (DWORD i = 0; i < 10 && !HubIsUnloading(); ++i) {
    Sleep(50);
  }
  if (HubIsUnloading()) return 0;
  g_audio_api.playback_handle = (void*)g_playback_handle;
  if (!AudioInitialize(&g_audio_api)) return 0;

  // Always respect the unified Hub boot/storage settlement gate, even if a USB
  // headset attached early during an exploit / BadUpdate -> Aurora switch.
  while (!HubIsUnloading() && !HubIsBootStorageSettled()) {
    Sleep(100);
  }
  if (HubIsUnloading()) return 0;

  HANDLE watched_title =
      g_executable_module_handle ? *g_executable_module_handle : 0;
  const DWORD boot_start = GetTickCount();

  for (DWORD rearm_wait = 0;
       rearm_wait < 1000u && !g_playback_handle &&
       !g_device_gate.available() && !HubIsUnloading();
       rearm_wait += 50u) {
    g_audio_api.playback_handle = (void*)g_playback_handle;
    AudioTick(&g_audio_api);
    Sleep(50);
  }
  if ((!g_playback_handle || HasPendingBootXInputRecovery()) &&
      !HubIsUnloading()) {
    for (DWORD cfg_wait = 0;
         cfg_wait < 2000u && !SettingsIsBootLoadDone() && !HubIsUnloading();
         cfg_wait += 50u) {
      if (!g_playback_handle && !g_device_gate.available()) {
        g_audio_api.playback_handle = (void*)g_playback_handle;
        AudioTick(&g_audio_api);
      }
      Sleep(50);
    }
    if (!HubIsUnloading()) {
      CaptureBootUnrecognizedMasks();
      const DWORD unrec_now = CountUnrecognizedEntries();
      bool boot_any_mask = false;
      bool boot_any_hub = false;
      AnySavedUnrecState(&boot_any_mask, &boot_any_hub);
      const DWORD saved_flags =
          (boot_any_mask ? 1u : 0u) | (boot_any_hub ? 2u : 0u);
      DiagnosticsBootStage("scan_enter", unrec_now, saved_flags);
      DiagnosticsFlushBootNow();
      ReenumerateBootDevice(1);
      DiagnosticsBootStage("scan_done", g_playback_handle ? 1u : 0u, 0u);
      DiagnosticsFlushBootNow();
    }
  }

  bool did_pass2 = false;
  bool late_switched = false;
  DWORD late_stable_since = 0;

  while (!HubIsUnloading()) {
    if (!did_pass2 && (!g_playback_handle || HasPendingBootXInputRecovery())) {
      const DWORD tick_now = GetTickCount();
      if ((tick_now - boot_start) < 60000u || late_switched) {
        HANDLE now =
            g_executable_module_handle ? *g_executable_module_handle : 0;
        if (now != watched_title) {
          watched_title = now;
          late_switched = true;
          late_stable_since = tick_now;
        } else if (late_switched && (tick_now - late_stable_since) >= 4500u) {
          did_pass2 = true;
          ReenumerateBootDevice(2);
        }
      }
    }
    g_audio_api.playback_handle = (void*)g_playback_handle;
    AudioTick(&g_audio_api);
    Sleep(g_playback_handle ? 0 : 10);
  }
  return 0;
}

static DWORD WINAPI NotificationWorker(void*) {
  DWORD last = GetTickCount();
  while (!HubIsUnloading()) {
    GuideUiTick();
    AudioNotificationTick();
    VoiceBindingTick();
    DiagnosticsTick();
    DWORD now = GetTickCount();
    LONG gap = (LONG)(now - last);
    last = now;
    if (gap >= 1000) DiagnosticsWorkerGap((DWORD)gap);
    Sleep(100);
  }
  return 0;
}

static bool StartWorker(PVOID entry_thunk, int priority, bool pin_notification) {
  HANDLE thread = 0;
  const DWORD kSystemThreadFlags = 0x18000427;
  DWORD status = ExCreateThread(&thread, 0, 0, 0, entry_thunk, 0,
                                kSystemThreadFlags);
  if (status != 0 || !thread) return false;
  if (pin_notification) XSetThreadProcessor(thread, 5);
  SetThreadPriority(thread, priority);
  bool started = ResumeThread(thread) != (DWORD)-1;
  CloseHandle(thread);
  return started;
}

}  // namespace

extern "C" {

int ua_add_device_complete_hook(DeviceHandle* handle, int status) {
  return AddDeviceCompleteHook(handle, status);
}

LONG ua_remove_device_complete_hook(DeviceHandle* handle) {
  return RemoveDeviceCompleteHook(handle);
}

BOOL ua_voice_headset_present_hook(void* handle) {
  return XamVoiceHeadsetPresentHook(handle);
}

LONG ua_voice_submit_packet_hook(void* handle, DWORD direction, void* packet) {
  return XamVoiceSubmitPacketHook(handle, direction, packet);
}

LONG ua_voice_get_battery_hook(DWORD user, DWORD* status) {
  return XamVoiceGetBatteryStatusHook(user, status);
}

DWORD ua_audio_worker(void* arg) {
  AudioWorker(arg);
  ExTerminateThread(0);
  return 0;
}

DWORD ua_notify_worker(void* arg) {
  NotificationWorker(arg);
  ExTerminateThread(0);
  return 0;
}

}  // extern "C"

static int g_ua_hooks_prepared = 0;
static int g_ua_initialized = 0;

int UsbAudioInstallHooksInDllMain(void* module) {
  if (g_ua_hooks_prepared) return 1;
  if (!HubIsSupported17559Kernel(HubGetKernelBuild(), HubIsDevkit())) {
    return 0;
  }

  if (!g_extension) {
#ifdef HUB_HOST_BUILD
    static DriverExtension g_host_extension;
    g_extension = &g_host_extension;
#else
    PVOID raw = ExAllocatePool((DWORD)(sizeof(DriverExtension) + 128u));
    if (!raw) return 0;
    uintptr_t aligned = ((uintptr_t)raw + 127u) & ~(uintptr_t)127u;
    g_extension = (DriverExtension*)aligned;
#endif
    memset(g_extension, 0, sizeof(*g_extension));
  }

  HANDLE kernel = GetModuleHandleA("xboxkrnl.exe");
  XboxKernelVersion* version = 0;
  if (!kernel || !Resolve(kernel, 344, &version) || !version ||
      version->build != kSupportedKernel) {
    return 0;
  }
  XexPcToFileHeaderFn pc_to_file_header = 0;
  PVOID pc_loader_entry = 0;
  if (Resolve(kernel, 412, &pc_to_file_header))
    pc_to_file_header((PVOID)DiagnosticsInitialize, &pc_loader_entry);
  DiagnosticsInitialize(pc_loader_entry, module, version->build);
  StorageInitialize();
  SettingsInitialize();

  if (!Resolve(kernel, 759, &g_get_device_descriptor) ||
      !Resolve(kernel, 740, &g_add_device_complete) ||
      !Resolve(kernel, 751, &g_remove_device_complete) ||
      !Resolve(kernel, 880, &g_get_root_hub_device_node) ||
      !Resolve(kernel, 881, &g_get_port_device_node)) {
    return 0;
  }
  Resolve(kernel, 403, (HANDLE**)&g_executable_module_handle);
  void* reset_all = 0;
  if (Resolve(kernel, 890, &reset_all) &&
      (DWORD)reset_all == kResetAllUnrecognizedPorts &&
      ((const volatile DWORD*)reset_all)[0] == 0x7D8802A6u &&
      ((const volatile DWORD*)reset_all)[1] == 0x4803300Du) {
    g_reset_all_unrecognized = (ResetAllUnrecognizedPortsFn)reset_all;
  }

  memset(&g_audio_api, 0, sizeof(g_audio_api));
  Resolve(kernel, 746, &g_audio_api.usbd_open_default_endpoint);
  Resolve(kernel, 747, &g_audio_api.usbd_open_endpoint);
  Resolve(kernel, 748, &g_audio_api.usbd_queue_async_transfer);
  Resolve(kernel, 895, &g_audio_api.usbd_queue_isoch_transfer);
  Resolve(kernel, 749, &g_audio_api.usbd_close_default_endpoint);
  Resolve(kernel, 750, &g_audio_api.usbd_close_endpoint);
  if (!g_audio_api.usbd_open_default_endpoint ||
      !g_audio_api.usbd_open_endpoint ||
      !g_audio_api.usbd_queue_async_transfer ||
      !g_audio_api.usbd_queue_isoch_transfer) {
    return 0;
  }

  g_get_interface_descriptor =
      (GetInterfaceDescriptorFn)kGetInterfaceDescriptor;
  if (!UsbTransportInitialize(&g_audio_api)) return 0;

  // Keep all 5 hooks pass-through until storage settles & EnableUsbAudio == 1.
  InterlockedExchange(&g_ua_hooks_armed, 0);

  g_add_detour = PowerPcDetour((void*)g_add_device_complete,
                               (const void*)ua_thunk_add_device_complete);
  g_remove_detour = PowerPcDetour((void*)g_remove_device_complete,
                                  (const void*)ua_thunk_remove_device_complete);
  if (!g_remove_detour.Install() || !g_add_detour.Install()) {
    g_add_detour.Remove();
    g_remove_detour.Remove();
    return 0;
  }

  HANDLE xam = GetModuleHandleA("xam.xex");
  XamVoiceHeadsetPresentFn voice_present = 0;
  XamVoiceSubmitPacketFn voice_submit = 0;
  XamVoiceGetBatteryStatusFn voice_battery = 0;
  if (xam && Resolve(xam, 0x30D, &voice_present) &&
      Resolve(xam, 0x30E, &voice_submit) &&
      Resolve(xam, 0x310, &voice_battery)) {
    ResolveVoiceBinding();
    g_voice_present_detour = PowerPcDetour(
        (void*)voice_present, (const void*)ua_thunk_voice_headset_present);
    g_voice_submit_detour = PowerPcDetour(
        (void*)voice_submit, (const void*)ua_thunk_voice_submit_packet);
    g_voice_battery_detour = PowerPcDetour(
        (void*)voice_battery, (const void*)ua_thunk_voice_get_battery);
    if (!g_voice_present_detour.Install() ||
        !g_voice_submit_detour.Install() ||
        !g_voice_battery_detour.Install()) {
      g_voice_battery_detour.Remove();
      g_voice_submit_detour.Remove();
      g_voice_present_detour.Remove();
    }
  }

  g_ua_hooks_prepared = 1;
  return 1;
}

int UsbAudioModuleInit(void* module) {
  if (g_ua_initialized) return 1;
  if (!g_ua_hooks_prepared && !UsbAudioInstallHooksInDllMain(module)) {
    return 0;
  }

  InterlockedExchange(&g_ua_hooks_armed, 1);
  StartWorker((PVOID)ua_thunk_settings_worker, THREAD_PRIORITY_BELOW_NORMAL,
              false);
  if (!StartWorker((PVOID)ua_thunk_audio_worker, THREAD_PRIORITY_ABOVE_NORMAL,
                   false)) {
    InterlockedExchange(&g_ua_hooks_armed, 0);
    return 0;
  }
  StartWorker((PVOID)ua_thunk_notify_worker, THREAD_PRIORITY_BELOW_NORMAL,
              true);
  HANDLE kernel = GetModuleHandleA("xboxkrnl.exe");
  if (kernel) RemoteVolumeInitialize(kernel);
  g_ua_initialized = 1;
  return 1;
}

void UsbAudioModuleShutdown(void) {
  InterlockedExchange(&g_ua_hooks_armed, 0);
  if (g_ua_initialized) {
    g_ua_initialized = 0;
    UnbindVirtualVoiceHeadset();
    RemoteVolumeShutdown();
    GuideUiShutdown();
  }
  if (g_ua_hooks_prepared) {
    g_ua_hooks_prepared = 0;
    g_voice_battery_detour.Remove();
    g_voice_submit_detour.Remove();
    g_voice_present_detour.Remove();
    g_add_detour.Remove();
    g_remove_detour.Remove();
  }
}

int UsbAudioHasActiveDevice(void) {
  return g_playback_handle != 0 ? 1 : 0;
}

void UsbAudioSnapshotBootUnrecTable(void) {
  if (!HubIsSupported17559Kernel(HubGetKernelBuild(), HubIsDevkit())) return;
  SnapshotBootUnrecRamOnly();
}
