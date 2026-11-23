// SPDX-License-Identifier: GPL-3.0-or-later
// Unified PowerPC detour and trampoline manager shared by all Hub modules.
#ifndef USB_MULTI_HUB_UNIFIED_HOOKS_H
#define USB_MULTI_HUB_UNIFIED_HOOKS_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define HUB_DETOUR_MAX_SLOTS 32
#define HUB_TRAMPOLINE_WORDS 32

struct hub_detour {
  uint32_t* target;
  uint32_t* trampoline;
  const void* hook;
  uint32_t saved[4];
  uint32_t tramp_words;
  int installed;
  char name[48];
};

// Initializes the shared 32-slot .text trampoline pool and lock.
void HubHooksInit(void);

// Flushes D-cache and invalidates I-cache across [addr, addr + len).
void HubFlushCacheRange(const void* addr, size_t len);

// Writes a (possibly conditional) PowerPC far branch to 32-bit target addr.
// Uses 4 words via scratch_reg when >= 0, or 6 words preserving r0 when < 0.
// Returns words written (4 or 6) or 0 if invalid.
uint32_t HubWriteFarBranchCond(uint32_t* out, uint32_t addr, int scratch_reg,
                               uint32_t bo, uint32_t bi, int link);

// Writes an absolute far branch (lis/ori/mtctr/bctr[l]) at destination.
// Returns bytes written (16) or 0 if invalid.
size_t HubWriteFarBranch(void* destination, const void* target, int scratch_reg,
                         int link);

// Installs a unified 4-instruction PowerPC inline hook on target -> hook.
// If another module already hooked the same target, attaches safely in chain
// (unless the exact same hook is already installed).
int HubDetourInstall(struct hub_detour* d, const char* name, void* target,
                     const void* hook);

// Removes a single detour (restoring saved instructions in reverse install order
// when appropriate) with cache flush.
void HubDetourRemove(struct hub_detour* d);

// Removes all active detours in reverse chronological installation order.
void HubDetoursRemoveAll(void);

#ifdef __cplusplus
}
#endif

#endif  // USB_MULTI_HUB_UNIFIED_HOOKS_H
