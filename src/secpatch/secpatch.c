// SPDX-License-Identifier: GPL-3.0-or-later
// Adapted from InvoxiPlayGames/UsbdSecPatch for OpenXeChain + USB Multi-Hub X360.
#include "secpatch.h"

#include <stdint.h>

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

static void patch_u32_and_flush(uint32_t addr, uint32_t insn) {
  volatile uint32_t* p = (volatile uint32_t*)(uintptr_t)addr;
  // Auto-skip if already patched in RAM (e.g. XeUnshackle MAX / xeBuild).
  if (*p == insn) {
    return;
  }
  *p = insn;
  HubFlushCacheRange((const void*)(uintptr_t)addr, sizeof(uint32_t));
}

static uint32_t make_uncond_branch(uint32_t from_addr, uint32_t to_addr) {
  return 0x48000000u | ((to_addr - from_addr) & 0x03FFFFFCu);
}

int UsbdSecPatchInit(void) {
  HANDLE hKernel = NULL;
  if (!NT_SUCCESS(XexGetModuleHandle("xboxkrnl.exe", &hKernel)) || !hKernel) {
    return 0;
  }

  XBOX_KRNL_VERSION* ver = NULL;
  if (!NT_SUCCESS(XexGetProcedureAddress(hKernel, 344u, (PVOID*)&ver)) ||
      !ver || (uintptr_t)ver < 0x80000000u) {
    return 0;
  }

  WORD build = ver->Build;
  int is_devkit = (*(volatile uint32_t*)(uintptr_t)0x8010D334u) == 0u;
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

  // Synchronously force UsbdIsDeviceAuthenticated() to return TRUE (1)
  // and flush D-cache/I-cache across all Xenon hardware threads immediately.
  // Auto-skip if already patched in RAM (e.g. XeUnshackle MAX / xeBuild).
  if (auth_fn[0] != PPC_LI_R3_1 || auth_fn[1] != PPC_BLR) {
    auth_fn[0] = PPC_LI_R3_1;
    auth_fn[1] = PPC_BLR;
    HubFlushCacheRange((const void*)auth_fn, 8u);
  }

  if (is_devkit && build >= 17489u) {
    patch_u32_and_flush(WGCADDDEVICE_INST_17489_DEV,
                        make_uncond_branch(WGCADDDEVICE_INST_17489_DEV,
                                           WGCADDDEVICE_INST_17489_DEV + 0x10u));
    patch_u32_and_flush(WGCBINDTOUSER_INST_17489_DEV, PPC_NOP);
  } else if (build == 1888u) {
    patch_u32_and_flush(
        WGCADDDEVICE_INST_1888,
        make_uncond_branch(WGCADDDEVICE_INST_1888, WGCADDDEVICE_INST_1888 + 4u));
  } else if (build == 6717u) {
    patch_u32_and_flush(
        WGCADDDEVICE_INST_6717,
        make_uncond_branch(WGCADDDEVICE_INST_6717, WGCADDDEVICE_INST_6717 + 4u));
  } else if (build == 7258u) {
    patch_u32_and_flush(
        WGCADDDEVICE_INST_7258,
        make_uncond_branch(WGCADDDEVICE_INST_7258, WGCADDDEVICE_INST_7258 + 4u));
  } else if (build == 9199u) {
    patch_u32_and_flush(
        WGCADDDEVICE_INST_9199,
        make_uncond_branch(WGCADDDEVICE_INST_9199, WGCADDDEVICE_INST_9199 + 4u));
  } else if (build == 13604u) {
    patch_u32_and_flush(WGCADDDEVICE_INST_13604,
                        make_uncond_branch(WGCADDDEVICE_INST_13604,
                                           WGCADDDEVICE_INST_13604 + 0x10u));
  } else if (build == 15574u) {
    patch_u32_and_flush(WGCADDDEVICE_INST_15574,
                        make_uncond_branch(WGCADDDEVICE_INST_15574,
                                           WGCADDDEVICE_INST_15574 + 0x10u));
  } else if (build == 17559u) {
    patch_u32_and_flush(WGCADDDEVICE_INST_17559,
                        make_uncond_branch(WGCADDDEVICE_INST_17559,
                                           WGCADDDEVICE_INST_17559 + 0x10u));
  }

  return 1;
}
