// SPDX-License-Identifier: GPL-3.0-or-later
// Unified DashLaunch System DLL entrypoint orchestrating:
//   1. UsbdSecPatch + XInputCapsPatch (synchronous RAM patches with rollback)
//   2. Boot settlement & usb_multi_hub.ini loading (offloaded from DllMain)
//   3. Kernel 17559 Guard (safe skip + log on non-17559 kernels like 17526)
//   4. Xbox Wireless Adapter (xadapter) + XboxInput (wired GIP) + USB Audio 360
#include <stddef.h>
#include <string.h>
#include "xtl.h"
#include "xui.h"

#include "hub_config.h"
#include "hub_coordinator.h"
#include "secpatch.h"
#include "unified_hooks.h"
#include "usbaudio_module.h"
#include "diagnostics.h"
#include "xadapter_module.h"
#include "xboxinput_module.h"

#define HUB_ABI_ASSERT(name, expr) typedef char hub_abi_assert_##name[(expr) ? 1 : -1]
HUB_ABI_ASSERT(xui_propval_size, sizeof(XUIElementPropVal) == 32);
HUB_ABI_ASSERT(xui_propval_uval, offsetof(XUIElementPropVal, uVal) == 4);
HUB_ABI_ASSERT(xui_propval_fval, offsetof(XUIElementPropVal, fVal) == 4);
HUB_ABI_ASSERT(xui_propval_szval, offsetof(XUIElementPropVal, szVal) == 4);
HUB_ABI_ASSERT(xui_class_size, sizeof(XUIClass) == 40);
HUB_ABI_ASSERT(xui_class_methods, offsetof(XUIClass, Methods) == 16);
HUB_ABI_ASSERT(xui_class_object_proc, offsetof(XUIClass, Methods.ObjectProc) == 16);
HUB_ABI_ASSERT(xui_class_create_instance, offsetof(XUIClass, Methods.CreateInstance) == 20);
HUB_ABI_ASSERT(xui_class_destroy_instance, offsetof(XUIClass, Methods.DestroyInstance) == 24);
HUB_ABI_ASSERT(xui_message_size, sizeof(XUIMessage) == 20);
HUB_ABI_ASSERT(xui_message_cbsize, offsetof(XUIMessage, cbSize) == 0);
HUB_ABI_ASSERT(xui_message_dwmessage, offsetof(XUIMessage, dwMessage) == 4);
HUB_ABI_ASSERT(xui_message_bhandled, offsetof(XUIMessage, bHandled) == 8);
HUB_ABI_ASSERT(xui_message_cbdata, offsetof(XUIMessage, cbData) == 12);
HUB_ABI_ASSERT(xui_message_pvdata, offsetof(XUIMessage, pvData) == 16);
HUB_ABI_ASSERT(xui_notify_dwnotify, offsetof(XUINotify, dwNotify) == 0);
HUB_ABI_ASSERT(xui_notify_hobjsource, offsetof(XUINotify, hObjSource) == 4);
HUB_ABI_ASSERT(xui_notify_cbdata, offsetof(XUINotify, cbData) == 8);
HUB_ABI_ASSERT(xui_notify_pvdata, offsetof(XUINotify, pvData) == 12);
HUB_ABI_ASSERT(xui_figure_point_size, sizeof(XUIFigurePoint) == 28);
HUB_ABI_ASSERT(xui_notify_size, sizeof(XUINotify) == 16);
HUB_ABI_ASSERT(critical_section_size, sizeof(CRITICAL_SECTION) == 28);
#undef HUB_ABI_ASSERT

// Keep at least one initialized writable symbol in .data so BssGap stays 0.
extern "C" uint32_t g_hub_data_anchor = 0x58333630u;

typedef void (*crt_ctor_fn)(void);
extern "C" const crt_ctor_fn g_hub_ctors_start[];
extern "C" const crt_ctor_fn g_hub_ctors_end[];

static volatile LONG g_crt_ran = 0;
static volatile LONG g_lifecycle_lock_init = 0;
static CRITICAL_SECTION g_lifecycle_lock;
static HANDLE g_hub_module = NULL;
static volatile LONG g_bootstrap_done = 0;

extern "C" void HubBootstrapThunk(void);

static void hub_init_lifecycle_lock(void) {
  if (InterlockedCompareExchange(&g_lifecycle_lock_init, 1, 0) == 0) {
    InitializeCriticalSection(&g_lifecycle_lock);
  }
}

static void hub_run_cpp_constructors(void) {
  if (InterlockedCompareExchange(&g_crt_ran, 1, 0) != 0) return;
  for (const crt_ctor_fn* cur = g_hub_ctors_start + 1; cur < g_hub_ctors_end;
       ++cur) {
    if (*cur) (*cur)();
  }
}

static void hub_kernel_sleep_ms(uint32_t ms) {
  LONGLONG interval = -(LONGLONG)ms * 10000LL;
  KeDelayExecutionThread(0, FALSE, &interval);
}

static void hub_write_unsupported_kernel_log(uint16_t build, int is_devkit) {
  char msg[256];
  int len = hub_snprintf(
      msg, sizeof(msg),
      "[USB-Multi-Hub-X360 v%s] Unsupported kernel build %u%s detected "
      "(retail 17559 required for USB Audio, Wireless Adapter, XboxInput, "
      "and XInputCapsPatch). Skipping 17559-only modules safely.\r\n",
      HUB_VERSION_STRING, (unsigned)build, is_devkit ? " devkit" : "");
  if (len <= 0) return;

  char candidates[3][280];
  int count = 0;
  const char* dir = HubGetPluginDirNt();
  if (dir && dir[0]) {
    hub_snprintf(candidates[count++], sizeof(candidates[0]),
                 "%s\\usb_audio360.log", dir);
  }
  hub_snprintf(candidates[count++], sizeof(candidates[0]),
               "Usb:\\usb_audio360.log");
  if (HubHasInternalHdd()) {
    hub_snprintf(candidates[count++], sizeof(candidates[0]),
                 "\\Device\\Harddisk0\\Partition1\\usb_audio360.log");
  }

  for (int i = 0; i < count; ++i) {
    HANDLE f = CreateFileA(candidates[i], GENERIC_WRITE, FILE_SHARE_READ, NULL,
                           CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (f != INVALID_HANDLE_VALUE) {
      DWORD written = 0;
      WriteFile(f, msg, (DWORD)len, &written, NULL);
      FlushFileBuffers(f);
      CloseHandle(f);
      break;
    }
  }
}

extern "C" DWORD HubBootstrapWorkerC(void* arg) {
  (void)arg;
  while (!HubIsUnloading() && !HubIsBootStorageSettled()) {
    hub_kernel_sleep_ms(50u);
  }
  if (HubIsUnloading()) {
    InterlockedExchange(&g_bootstrap_done, 1);
    ExTerminateThread(0);
    return 0;
  }

  HubEnsureConfigLoadedFromDisk();
  const struct hub_config* cfg = HubConfigGet();

  if (!cfg->enable_usbd_sec_patch) {
    UsbdSecPatchRevert();
  }
  if (!cfg->enable_xinput_caps_patch) {
    XInputCapsPatchRevert();
  }

  const DWORD cfg_mask =
      (cfg->enable_usbd_sec_patch ? 0x01u : 0u) |
      (cfg->enable_xinput_caps_patch ? 0x02u : 0u) |
      (cfg->enable_usb_audio ? 0x04u : 0u) |
      (cfg->enable_xbox_wireless_adapter ? 0x08u : 0u) |
      (cfg->enable_xbox_input ? 0x10u : 0u);
  DiagnosticsBootStage("hub_settled", (DWORD)cfg->kernel_build, cfg_mask);
  DiagnosticsFlushBootNow();

  if (!HubIsSupported17559Kernel(cfg->kernel_build, cfg->is_devkit)) {
    hub_write_unsupported_kernel_log(cfg->kernel_build, cfg->is_devkit);
    InterlockedExchange(&g_bootstrap_done, 1);
    ExTerminateThread(0);
    return 0;
  }

  EnterCriticalSection(&g_lifecycle_lock);
  if (!HubIsUnloading()) {
    int xa_ok = 0;
    int xi_ok = 0;
    int ua_ok = 0;
    // Link USB class drivers into K_DRIVER_LIST before UsbAudio starts its boot
    // rescan so cold-boot parked adapters and wired Series pads attach together.
    if (cfg->enable_xbox_wireless_adapter) {
      xa_ok = XaModuleInit(g_hub_module);
      if (xa_ok) {
        for (int i = 0; i < 20 && !XaIsDriverLinked() && !HubIsUnloading();
             ++i) {
          hub_kernel_sleep_ms(10u);
        }
      }
      DiagnosticsBootStage("hub_xa", xa_ok ? 1u : 0u,
                           (DWORD)XaIsDriverLinked());
    }
    if (cfg->enable_xbox_input && !HubIsUnloading()) {
      xi_ok = XboxInputModuleInit(g_hub_module);
      if (xi_ok) {
        for (int i = 0;
             i < 20 && !XboxInputIsDriverLinked() && !HubIsUnloading(); ++i) {
          hub_kernel_sleep_ms(10u);
        }
      }
      DiagnosticsBootStage("hub_xi", xi_ok ? 1u : 0u,
                           (DWORD)XboxInputIsDriverLinked());
    }
    if (cfg->enable_usb_audio && !HubIsUnloading()) {
      ua_ok = UsbAudioModuleInit(g_hub_module);
    }
    DiagnosticsBootStage("hub_ua", ua_ok ? 1u : 0u,
                         cfg->enable_usb_audio ? 1u : 0u);
    DiagnosticsFlushBootNow();
  }
  LeaveCriticalSection(&g_lifecycle_lock);

  InterlockedExchange(&g_bootstrap_done, 1);
  ExTerminateThread(0);
  return 0;
}

extern "C" BOOL hub_dll_main(HANDLE hModule, DWORD reason, LPVOID lpReserved) {
  (void)lpReserved;
  if (reason == DLL_PROCESS_ATTACH) {
    hub_run_cpp_constructors();
    hub_init_lifecycle_lock();
    HubHooksInit();
    HubCoordinatorInit();
    g_hub_module = hModule;
    InterlockedExchange(&g_bootstrap_done, 0);

    struct hub_config cfg;
    HubConfigInit(hModule, &cfg);

    // Phase 1 (CRITICAL): Apply synchronous RAM patches, boot snapshot, and
    // static UsbAudio detours (armed later after storage settles) in DllMain
    // BEFORE Dash runs multi-threaded or any USB driver enumerates.
    UsbdSecPatchInit();
    if (HubIsSupported17559Kernel(cfg.kernel_build, cfg.is_devkit)) {
      XInputCapsPatchInit();
      UsbAudioSnapshotBootUnrecTable();
      UsbAudioInstallHooksInDllMain(hModule);
    }

    // Defer disk I/O, USB arming, class drivers, and worker startup until
    // DashLaunch -> Aurora boot/storage settlement completes (fixes BadUpdate).
    HANDLE boot_thread = NULL;
    DWORD tid = 0;
    const DWORD kBootThreadFlags = 0x2u | ((1u << 5) << 24);
    if (NT_SUCCESS(ExCreateThread(&boot_thread, 0x8000u, &tid, NULL,
                                  (PVOID)HubBootstrapThunk, NULL,
                                  kBootThreadFlags)) &&
        boot_thread) {
      NtClose(boot_thread);
    } else {
      InterlockedExchange(&g_bootstrap_done, 1);
    }

    return TRUE;
  }

  if (reason == DLL_PROCESS_DETACH) {
    HubSetUnloading(1);
    for (int i = 0;
         i < 30 && InterlockedCompareExchange(&g_bootstrap_done, 0, 0) == 0;
         ++i) {
      hub_kernel_sleep_ms(10u);
    }
    hub_init_lifecycle_lock();
    EnterCriticalSection(&g_lifecycle_lock);
    XboxInputModuleShutdown();
    XaModuleShutdown();
    UsbAudioModuleShutdown();
    UsbdSecPatchRevert();
    XInputCapsPatchRevert();
    HubDetoursRemoveAll();
    HubCoordinatorShutdown();
    LeaveCriticalSection(&g_lifecycle_lock);
    return TRUE;
  }

  return TRUE;
}
