// SPDX-License-Identifier: GPL-3.0-or-later
#include "unified_hooks.h"

#include <string.h>

#include "xtl.h"

extern uint32_t hub_trampolines[HUB_DETOUR_MAX_SLOTS * HUB_TRAMPOLINE_WORDS];

struct hub_hook_slot {
  int in_use;
  struct hub_detour* owner;
  struct hub_hook_slot* prev_on_target;
  uint32_t* target;
  const void* hook;
};

static CRITICAL_SECTION g_hook_lock;
static LONG g_hook_lock_init = 0;
static struct hub_hook_slot g_hook_slots[HUB_DETOUR_MAX_SLOTS];
static struct hub_detour* g_install_order[HUB_DETOUR_MAX_SLOTS];
static int g_install_count = 0;

void HubHooksInit(void) {
  if (InterlockedCompareExchange(&g_hook_lock_init, 1, 0) == 0) {
    InitializeCriticalSection(&g_hook_lock);
  }
}

void HubFlushCacheRange(const void* addr, size_t len) {
  uintptr_t start = ((uintptr_t)addr) & ~(uintptr_t)31u;
  uintptr_t end = ((uintptr_t)addr + len + 31u) & ~(uintptr_t)31u;
  uintptr_t p;
  for (p = start; p < end; p += 32u) {
    __dcbst((const void*)p);
  }
  __sync();
  for (p = start; p < end; p += 32u) {
    __icbi((const void*)p);
  }
  __sync();
  __isync();
}

size_t HubWriteFarBranch(void* destination, const void* target, int scratch_reg,
                         int link) {
  uint32_t* out = (uint32_t*)destination;
  uint32_t addr = (uint32_t)(uintptr_t)target;
  uint32_t reg = (uint32_t)(scratch_reg & 31);
  if (!out || !addr) return 0;

  out[0] = 0x3C000000u | (reg << 21) | ((addr >> 16) & 0xFFFFu);  // lis reg, HI
  out[1] = 0x60000000u | (reg << 21) | (reg << 16) | (addr & 0xFFFFu);  // ori reg, reg, LO
  out[2] = 0x7C0903A6u | (reg << 21);  // mtctr reg
  out[3] = link ? 0x4E800421u : 0x4E800420u;  // bctrl / bctr
  return 16u;
}

static int ppc_pick_scratch_reg(const uint32_t saved[4]) {
  int touches_r11 = 0;
  int touches_r12 = 0;
  for (int i = 0; i < 4; ++i) {
    uint32_t insn = saved[i];
    uint32_t op = insn >> 26;
    uint32_t rd = (insn >> 21) & 31u;
    uint32_t ra = (insn >> 16) & 31u;
    uint32_t rb = (insn >> 11) & 31u;
    if (rd == 11u || ra == 11u || (op == 31u && rb == 11u)) touches_r11 = 1;
    if (rd == 12u || ra == 12u || (op == 31u && rb == 12u)) touches_r12 = 1;
  }
  if (!touches_r11) return 11;
  if (!touches_r12) return 12;
  return 11;
}

static uint32_t relocate_insn(uint32_t* dest, uint32_t* src, uint32_t* out_words,
                              int scratch_reg) {
  uint32_t insn = *src;
  uint32_t op = insn >> 26;

  if (op == 18u) {
    // Unconditional branch b/bl/ba/bla
    uint32_t aa = (insn >> 1) & 1u;
    uint32_t lk = insn & 1u;
    int32_t li = (int32_t)(insn & 0x03FFFFFCu);
    if (li & 0x02000000) li |= (int32_t)0xFC000000u;
    uintptr_t target = aa ? (uintptr_t)(uint32_t)li
                          : (uintptr_t)((intptr_t)(uintptr_t)src + (intptr_t)li);
    intptr_t rel = (intptr_t)target - (intptr_t)(uintptr_t)dest;
    if (rel >= -0x02000000 && rel <= 0x01FFFFFC) {
      out_words[0] = 0x48000000u | ((uint32_t)rel & 0x03FFFFFCu) | lk;
      return 1u;
    }
    return (uint32_t)(HubWriteFarBranch(out_words, (const void*)target,
                                        scratch_reg, (int)lk) / 4u);
  }

  if (op == 16u) {
    // Conditional branch bc/bcl/bca/bcla
    uint32_t aa = (insn >> 1) & 1u;
    uint32_t lk = insn & 1u;
    uint32_t bo = (insn >> 21) & 31u;
    uint32_t bi = (insn >> 16) & 31u;
    int32_t bd = (int32_t)(insn & 0xFFFCu);
    if (bd & 0x8000) bd |= (int32_t)0xFFFF0000u;
    uintptr_t target = aa ? (uintptr_t)(uint32_t)bd
                          : (uintptr_t)((intptr_t)(uintptr_t)src + (intptr_t)bd);
    intptr_t rel = (intptr_t)target - (intptr_t)(uintptr_t)dest;
    if (rel >= (intptr_t)-0x8000 && rel <= (intptr_t)0x7FFCu) {
      out_words[0] =
          (16u << 26) | (bo << 21) | (bi << 16) | ((uint32_t)rel & 0xFFFCu) | lk;
      return 1u;
    }
    // Invert condition around a far branch:
    //   bc_inv +20; lis/ori/mtctr/bctr[l]
    uint32_t inv_bo = bo ^ 0x08u;
    if ((bo & 0x14u) == 0x14u) {
      // Unconditional bc: emit direct far branch
      return (uint32_t)(HubWriteFarBranch(out_words, (const void*)target,
                                          scratch_reg, (int)lk) / 4u);
    }
    out_words[0] = (16u << 26) | (inv_bo << 21) | (bi << 16) | 20u;
    uint32_t far_words = (uint32_t)(HubWriteFarBranch(
        out_words + 1, (const void*)target, scratch_reg, (int)lk) / 4u);
    return 1u + far_words;
  }

  out_words[0] = insn;
  return 1u;
}

static struct hub_hook_slot* find_top_slot_for_target(uint32_t* target) {
  for (int i = g_install_count - 1; i >= 0; --i) {
    struct hub_detour* d = g_install_order[i];
    if (d && d->installed && d->target == target) {
      for (int s = 0; s < HUB_DETOUR_MAX_SLOTS; ++s) {
        if (g_hook_slots[s].in_use && g_hook_slots[s].owner == d) {
          return &g_hook_slots[s];
        }
      }
    }
  }
  return NULL;
}

static void park_and_patch_target(uint32_t* t, const uint32_t code[4]) {
  t[0] = 0x48000000u;  // b . (park callers safely across SMP cores)
  HubFlushCacheRange(t, 16u);
  t[1] = code[1];
  t[2] = code[2];
  t[3] = code[3];
  HubFlushCacheRange(t, 16u);
  t[0] = code[0];
  HubFlushCacheRange(t, 16u);
}

static int build_orig_trampoline(struct hub_detour* d, const uint32_t saved[4]) {
  int scratch = ppc_pick_scratch_reg(saved);
  uint32_t pos = 0;
  for (int i = 0; i < 4; ++i) {
    uint32_t n = relocate_insn(d->trampoline + pos, d->target + i,
                               d->trampoline + pos, scratch);
    if (pos + n + 4u > HUB_TRAMPOLINE_WORDS) return -4;
    pos += n;
  }
  pos += (uint32_t)(HubWriteFarBranch(d->trampoline + pos, d->target + 4,
                                      scratch, 0) / 4u);
  d->tramp_words = pos;
  HubFlushCacheRange(d->trampoline, pos * 4u);
  return 0;
}

int HubDetourInstall(struct hub_detour* d, const char* name, void* target,
                     const void* hook) {
  if (!d || !target || !hook) return -1;
  if (((uintptr_t)target & 3u) != 0 || ((uintptr_t)hook & 3u) != 0) return -2;

  HubHooksInit();
  EnterCriticalSection(&g_hook_lock);

  if (d->installed) {
    LeaveCriticalSection(&g_hook_lock);
    return 0;
  }

  int slot_idx = -1;
  for (int i = 0; i < HUB_DETOUR_MAX_SLOTS; ++i) {
    if (!g_hook_slots[i].in_use) {
      slot_idx = i;
      break;
    }
  }
  if (slot_idx < 0 || g_install_count >= HUB_DETOUR_MAX_SLOTS) {
    LeaveCriticalSection(&g_hook_lock);
    return -3;
  }

  memset(d, 0, sizeof(*d));
  d->target = (uint32_t*)target;
  d->hook = hook;
  d->trampoline = &hub_trampolines[slot_idx * HUB_TRAMPOLINE_WORDS];
  if (name) {
    size_t n = strlen(name);
    if (n >= sizeof(d->name)) n = sizeof(d->name) - 1;
    memcpy(d->name, name, n);
    d->name[n] = '\0';
  }

  struct hub_hook_slot* existing = find_top_slot_for_target(d->target);
  for (int i = 0; i < 4; ++i) d->saved[i] = d->target[i];
  if (existing) {
    uint32_t words = (uint32_t)(HubWriteFarBranch(d->trampoline, existing->hook,
                                                  11, 0) / 4u);
    d->tramp_words = words;
    HubFlushCacheRange(d->trampoline, words * 4u);
  } else {
    int rc = build_orig_trampoline(d, d->saved);
    if (rc != 0) {
      LeaveCriticalSection(&g_hook_lock);
      return rc;
    }
  }

  uint32_t branch_code[4];
  HubWriteFarBranch(branch_code, hook, 11, 0);
  park_and_patch_target(d->target, branch_code);

  g_hook_slots[slot_idx].in_use = 1;
  g_hook_slots[slot_idx].owner = d;
  g_hook_slots[slot_idx].prev_on_target = existing;
  g_hook_slots[slot_idx].target = d->target;
  g_hook_slots[slot_idx].hook = hook;

  d->installed = 1;
  g_install_order[g_install_count++] = d;

  LeaveCriticalSection(&g_hook_lock);
  return 0;
}

void HubDetourRemove(struct hub_detour* d) {
  if (!d) return;
  HubHooksInit();
  EnterCriticalSection(&g_hook_lock);

  if (!d->installed || !d->target) {
    LeaveCriticalSection(&g_hook_lock);
    return;
  }

  int slot_idx = -1;
  for (int i = 0; i < HUB_DETOUR_MAX_SLOTS; ++i) {
    if (g_hook_slots[i].in_use && g_hook_slots[i].owner == d) {
      slot_idx = i;
      break;
    }
  }

  struct hub_hook_slot* top = find_top_slot_for_target(d->target);
  if (top && top->owner == d) {
    park_and_patch_target(d->target, d->saved);
  } else if (slot_idx >= 0) {
    struct hub_hook_slot* prev = g_hook_slots[slot_idx].prev_on_target;
    for (int i = 0; i < HUB_DETOUR_MAX_SLOTS; ++i) {
      if (g_hook_slots[i].in_use &&
          g_hook_slots[i].prev_on_target == &g_hook_slots[slot_idx]) {
        g_hook_slots[i].prev_on_target = prev;
        if (g_hook_slots[i].owner && g_hook_slots[i].owner->trampoline) {
          if (prev) {
            HubWriteFarBranch(g_hook_slots[i].owner->trampoline, prev->hook, 11, 0);
            HubFlushCacheRange(g_hook_slots[i].owner->trampoline, 16u);
          } else {
            for (int w = 0; w < 4; ++w) g_hook_slots[i].owner->saved[w] = d->saved[w];
            build_orig_trampoline(g_hook_slots[i].owner, d->saved);
          }
        }
      }
    }
  }

  if (slot_idx >= 0) {
    memset(&g_hook_slots[slot_idx], 0, sizeof(g_hook_slots[slot_idx]));
  }
  for (int i = 0; i < g_install_count; ++i) {
    if (g_install_order[i] == d) {
      for (int j = i + 1; j < g_install_count; ++j) {
        g_install_order[j - 1] = g_install_order[j];
      }
      g_install_order[--g_install_count] = NULL;
      break;
    }
  }
  d->installed = 0;

  LeaveCriticalSection(&g_hook_lock);
}

void HubDetoursRemoveAll(void) {
  HubHooksInit();
  for (;;) {
    EnterCriticalSection(&g_hook_lock);
    struct hub_detour* d =
        g_install_count > 0 ? g_install_order[g_install_count - 1] : NULL;
    LeaveCriticalSection(&g_hook_lock);
    if (!d) break;
    HubDetourRemove(d);
  }
}
