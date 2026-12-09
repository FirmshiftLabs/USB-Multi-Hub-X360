// SPDX-License-Identifier: GPL-3.0-or-later
// Adapted from InvoxiPlayGames/UsbdSecPatch (GPL-3.0) and
// dispew/XInputCapsPatch (MIT) for OpenXeChain + USB Multi-Hub X360.
#include "secpatch.h"

#include <stdint.h>

int SecPatchCheckXInputCapsWords(uint32_t bail_word, uint32_t flags_word) {
  int bail_orig = (bail_word == XINPUT_CAPS_BAIL_ORIG_17559);
  int bail_patched = (bail_word == XINPUT_CAPS_BAIL_PATCH_17559);
  int flags_orig = (flags_word == XINPUT_CAPS_FLAGS_ORIG_17559);
  int flags_patched = (flags_word == XINPUT_CAPS_FLAGS_PATCH_17559);
  if ((!bail_orig && !bail_patched) || (!flags_orig && !flags_patched)) {
    return 0;
  }
  if (bail_patched && flags_patched) {
    return 2;
  }
  return 1;
}

#ifndef HUB_HOST_BUILD

#include "unified_hooks.h"
#include "xtl.h"

#define WGCADDDEVICE_INST_17559 0x800F98E0u
#define WGCADDDEVICE_INST_17489_DEV 0x801341F4u
#define WGCADDDEVICE_INST_15574 0x800F9BD0u
#define WGCADDDEVICE_INST_13604 0x800F75D0u
#define WGCADDDEVICE_INST_9199 0x800ED7DCu
#define WGCADDDEVICE_INST_7258 0x800E618Cu
#define WGCADDDEVICE_INST_6717 0x800E48A4u
#define WGCADDDEVICE_INST_1888 0x800B862Cu

#define USBDISDEVICEAUTHENTICATED_9199 0x800CF280u
#define USBDISDEVICEAUTHENTICATED_7258 0x800C7128u
#define USBDISDEVICEAUTHENTICATED_6717 0x800C5950u
#define USBDISDEVICEAUTHENTICATED_1888 0x800A0A08u

#define WGCBINDTOUSER_INST_17489_DEV 0x801331F0u

#define PPC_LI_R3_1 0x38600001u
#define PPC_BLR 0x4E800020u
#define PPC_NOP 0x60000000u

typedef struct _XBOX_KRNL_VERSION {
  WORD Major;
  WORD Minor;
  WORD Build;
  WORD Qfe;
} XBOX_KRNL_VERSION;

static volatile uint32_t* g_usbd_auth_addr = NULL;
static uint32_t g_usbd_auth_orig[2] = {0, 0};
static int g_usbd_auth_modified = 0;

static uint32_t g_wgc_addr[2] = {0, 0};
static uint32_t g_wgc_orig[2] = {0, 0};
static int g_wgc_modified[2] = {0, 0};

static int g_caps_bail_modified = 0;
static int g_caps_flags_modified = 0;

static void patch_u32_and_flush_checked(int slot, uint32_t addr, uint32_t insn,
                                        uint32_t expected_mask,
                                        uint32_t expected_val) {
  volatile uint32_t* p = (volatile uint32_t*)(uintptr_t)addr;
  uint32_t cur = *p;
  if (cur == insn) {
    return;
  }
  if (expected_mask != 0u && (cur & expected_mask) != expected_val) {
    return;
  }
  if (slot >= 0 && slot < 2) {
    g_wgc_addr[slot] = addr;
    g_wgc_orig[slot] = cur;
    g_wgc_modified[slot] = 1;
  }
  *p = insn;
  HubFlushCacheRange((const void*)(uintptr_t)addr, sizeof(uint32_t));
}

static uint32_t make_uncond_branch(uint32_t from_addr, uint32_t to_addr) {
  return 0x48000000u | ((to_addr - from_addr) & 0x03FFFFFCu);
}

static const XBOX_KRNL_VERSION* query_krnl_version(HANDLE* out_krnl) {
  HANDLE hKernel = NULL;
  if (!NT_SUCCESS(XexGetModuleHandle("xboxkrnl.exe", &hKernel)) || !hKernel) {
    return NULL;
  }
  XBOX_KRNL_VERSION* ver = NULL;
  if (!NT_SUCCESS(XexGetProcedureAddress(hKernel, 344u, (PVOID*)&ver)) ||
      !ver || (uintptr_t)ver < 0x80000000u) {
    return NULL;
  }
  if (out_krnl) *out_krnl = hKernel;
  return ver;
}

int UsbdSecPatchInit(void) {
  HANDLE hKernel = NULL;
  const XBOX_KRNL_VERSION* ver = query_krnl_version(&hKernel);
  if (!ver || !hKernel) {
    return 0;
  }

  WORD build = ver->Build;
  // 0x8010D334 devkit marker is verified only on 17489 / 17559; reading it on
  // unrelated retail builds (such as 17526) could misclassify them as devkit.
  int is_devkit = 0;
  if (build == 17489u || build == 17559u) {
    is_devkit = (*(volatile uint32_t*)(uintptr_t)0x8010D334u) == 0u;
  }

  volatile uint32_t* auth_fn = NULL;
  if (build >= 13604u) {
    PVOID resolved = NULL;
    if (NT_SUCCESS(XexGetProcedureAddress(hKernel, 745u, &resolved))) {
      auth_fn = (volatile uint32_t*)resolved;
    }
  } else if (build == 9199u) {
    auth_fn = (volatile uint32_t*)(uintptr_t)USBDISDEVICEAUTHENTICATED_9199;
  } else if (build == 7258u) {
    auth_fn = (volatile uint32_t*)(uintptr_t)USBDISDEVICEAUTHENTICATED_7258;
  } else if (build == 6717u) {
    auth_fn = (volatile uint32_t*)(uintptr_t)USBDISDEVICEAUTHENTICATED_6717;
  } else if (build == 1888u) {
    auth_fn = (volatile uint32_t*)(uintptr_t)USBDISDEVICEAUTHENTICATED_1888;
  }

  if (!auth_fn || (uintptr_t)auth_fn < 0x80000000u) {
    return 0;
  }

  // Auto-skip if already patched in RAM (e.g. XeUnshackle MAX / xeBuild).
  if (auth_fn[0] != PPC_LI_R3_1 || auth_fn[1] != PPC_BLR) {
    g_usbd_auth_addr = auth_fn;
    g_usbd_auth_orig[0] = auth_fn[0];
    g_usbd_auth_orig[1] = auth_fn[1];
    g_usbd_auth_modified = 1;
    auth_fn[0] = PPC_LI_R3_1;
    auth_fn[1] = PPC_BLR;
    HubFlushCacheRange((const void*)auth_fn, 8u);
  }

  if (is_devkit && build == 17489u) {
    patch_u32_and_flush_checked(
        0, WGCADDDEVICE_INST_17489_DEV,
        make_uncond_branch(WGCADDDEVICE_INST_17489_DEV,
                           WGCADDDEVICE_INST_17489_DEV + 0x10u),
        0xFC00FFFFu, 0x40000010u);
    patch_u32_and_flush_checked(1, WGCBINDTOUSER_INST_17489_DEV, PPC_NOP, 0u,
                                0u);
  } else if (build == 1888u) {
    patch_u32_and_flush_checked(
        0, WGCADDDEVICE_INST_1888,
        make_uncond_branch(WGCADDDEVICE_INST_1888, WGCADDDEVICE_INST_1888 + 4u),
        0u, 0u);
  } else if (build == 6717u) {
    patch_u32_and_flush_checked(
        0, WGCADDDEVICE_INST_6717,
        make_uncond_branch(WGCADDDEVICE_INST_6717, WGCADDDEVICE_INST_6717 + 4u),
        0u, 0u);
  } else if (build == 7258u) {
    patch_u32_and_flush_checked(
        0, WGCADDDEVICE_INST_7258,
        make_uncond_branch(WGCADDDEVICE_INST_7258, WGCADDDEVICE_INST_7258 + 4u),
        0u, 0u);
  } else if (build == 9199u) {
    patch_u32_and_flush_checked(
        0, WGCADDDEVICE_INST_9199,
        make_uncond_branch(WGCADDDEVICE_INST_9199, WGCADDDEVICE_INST_9199 + 4u),
        0u, 0u);
  } else if (build == 13604u) {
    patch_u32_and_flush_checked(
        0, WGCADDDEVICE_INST_13604,
        make_uncond_branch(WGCADDDEVICE_INST_13604,
                           WGCADDDEVICE_INST_13604 + 0x10u),
        0xFC00FFFFu, 0x40000010u);
  } else if (build == 15574u) {
    patch_u32_and_flush_checked(
        0, WGCADDDEVICE_INST_15574,
        make_uncond_branch(WGCADDDEVICE_INST_15574,
                           WGCADDDEVICE_INST_15574 + 0x10u),
        0xFC00FFFFu, 0x40000010u);
  } else if (build == 17559u && !is_devkit) {
    patch_u32_and_flush_checked(
        0, WGCADDDEVICE_INST_17559,
        make_uncond_branch(WGCADDDEVICE_INST_17559,
                           WGCADDDEVICE_INST_17559 + 0x10u),
        0xFC00FFFFu, 0x40000010u);
  }

  return 1;
}

void UsbdSecPatchRevert(void) {
  for (int i = 0; i < 2; ++i) {
    if (g_wgc_modified[i] && g_wgc_addr[i] >= 0x80000000u) {
      volatile uint32_t* p = (volatile uint32_t*)(uintptr_t)g_wgc_addr[i];
      *p = g_wgc_orig[i];
      HubFlushCacheRange((const void*)p, sizeof(uint32_t));
      g_wgc_modified[i] = 0;
    }
  }
  if (g_usbd_auth_modified && g_usbd_auth_addr) {
    g_usbd_auth_addr[0] = g_usbd_auth_orig[0];
    g_usbd_auth_addr[1] = g_usbd_auth_orig[1];
    HubFlushCacheRange((const void*)g_usbd_auth_addr, 8u);
    g_usbd_auth_modified = 0;
  }
}

int XInputCapsPatchInit(void) {
  const XBOX_KRNL_VERSION* ver = query_krnl_version(NULL);
  if (!ver || ver->Build != 17559u) {
    return 0;
  }
  // Retail 17559 only.
  if ((*(volatile uint32_t*)(uintptr_t)0x8010D334u) == 0u) {
    return 0;
  }

  volatile uint32_t* p_bail =
      (volatile uint32_t*)(uintptr_t)XINPUT_CAPS_BAIL_ADDR_17559;
  volatile uint32_t* p_flags =
      (volatile uint32_t*)(uintptr_t)XINPUT_CAPS_FLAGS_ADDR_17559;
  int chk = SecPatchCheckXInputCapsWords(*p_bail, *p_flags);
  if (chk == 0) {
    return 0;
  }
  if (chk == 2) {
    return 1;
  }

  if (*p_bail != XINPUT_CAPS_BAIL_PATCH_17559) {
    *p_bail = XINPUT_CAPS_BAIL_PATCH_17559;
    HubFlushCacheRange((const void*)p_bail, sizeof(uint32_t));
    g_caps_bail_modified = 1;
  }
  if (*p_flags != XINPUT_CAPS_FLAGS_PATCH_17559) {
    *p_flags = XINPUT_CAPS_FLAGS_PATCH_17559;
    HubFlushCacheRange((const void*)p_flags, sizeof(uint32_t));
    g_caps_flags_modified = 1;
  }
  return 1;
}

void XInputCapsPatchRevert(void) {
  if (g_caps_flags_modified) {
    volatile uint32_t* p_flags =
        (volatile uint32_t*)(uintptr_t)XINPUT_CAPS_FLAGS_ADDR_17559;
    *p_flags = XINPUT_CAPS_FLAGS_ORIG_17559;
    HubFlushCacheRange((const void*)p_flags, sizeof(uint32_t));
    g_caps_flags_modified = 0;
  }
  if (g_caps_bail_modified) {
    volatile uint32_t* p_bail =
        (volatile uint32_t*)(uintptr_t)XINPUT_CAPS_BAIL_ADDR_17559;
    *p_bail = XINPUT_CAPS_BAIL_ORIG_17559;
    HubFlushCacheRange((const void*)p_bail, sizeof(uint32_t));
    g_caps_bail_modified = 0;
  }
}

#endif  // !HUB_HOST_BUILD
