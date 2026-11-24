// SPDX-License-Identifier: GPL-3.0-or-later
// Unified DashLaunch System DLL entrypoint orchestrating:
//   1. UsbdSecPatch (synchronous, cache-flushed before any USB/XAM hook)
//   2. USB Audio 360 (UAC1/UAC2 48 kHz game audio + microphone + Guide mixer)
//   3. Xbox Wireless Adapter (native Xbox One / Series X|S controller driver)
#include <stddef.h>
#include "xtl.h"
#include "xui.h"

#include "hub_config.h"
#include "hub_coordinator.h"
#include "secpatch.h"
#include "unified_hooks.h"
#include "usbaudio_module.h"
#include "xadapter_module.h"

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

static void hub_run_cpp_constructors(void) {
  if (InterlockedCompareExchange(&g_crt_ran, 1, 0) != 0) return;
  for (const crt_ctor_fn* cur = g_hub_ctors_start + 1; cur < g_hub_ctors_end;
       ++cur) {
    if (*cur) (*cur)();
  }
}

extern "C" BOOL hub_dll_main(HANDLE hModule, DWORD reason, LPVOID lpReserved) {
  (void)lpReserved;
  if (reason == DLL_PROCESS_ATTACH) {
    hub_run_cpp_constructors();
    HubHooksInit();
    HubCoordinatorInit();

    struct hub_config cfg;
    HubConfigInit(hModule, &cfg);

    // Phase 1 (CRITICAL): Patch UsbdIsDeviceAuthenticated synchronously + flush
    // PowerPC instruction/data caches BEFORE any USB driver or thread starts.
    if (cfg.enable_usbd_sec_patch) {
      UsbdSecPatchInit();
    }

    // Phase 2: USB Audio 48 kHz + mic + Guide UI module.
    if (cfg.enable_usb_audio) {
      UsbAudioModuleInit(hModule);
    }

    // Phase 3: Native Xbox Wireless Adapter module (non-blocking if absent).
    if (cfg.enable_xbox_wireless_adapter) {
      XaModuleInit(hModule);
    }

    return TRUE;
  }

  if (reason == DLL_PROCESS_DETACH) {
    HubSetUnloading(1);
    XaModuleShutdown();
    UsbAudioModuleShutdown();
    HubDetoursRemoveAll();
    HubCoordinatorShutdown();
    return TRUE;
  }

  return TRUE;
}
