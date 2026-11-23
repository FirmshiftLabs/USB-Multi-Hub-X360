// SPDX-License-Identifier: GPL-3.0-or-later
#include "unified_hooks.h"

#include <string.h>

#include "xtl.h"

#if defined(HUB_HOST_BUILD)
uint32_t hub_trampolines[HUB_DETOUR_MAX_SLOTS * HUB_TRAMPOLINE_WORDS];
#else
extern uint32_t hub_trampolines[HUB_DETOUR_MAX_SLOTS * HUB_TRAMPOLINE_WORDS];
#endif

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
  uintptr_t start = ((uintptr_t)addr) & ~(uintptr_t)3u;
  uintptr_t end = ((uintptr_t)addr + len + 3u) & ~(uintptr_t)3u;
  uintptr_t p;
  for (p = start; p < end; p += 4u) {
    __dcbst((const void*)p);
  }
  __sync();
  for (p = start; p < end; p += 4u) {
    __icbi((const void*)p);
  }
  __sync();
  __isync();
}

uint32_t HubWriteFarBranchCond(uint32_t* out, uint32_t addr, int scratch_reg,
                               uint32_t bo, uint32_t bi, int link) {
  uint32_t hi = (addr >> 16) & 0xFFFFu;
  uint32_t lo = addr & 0xFFFFu;
  uint32_t bcctr = 0x4C000420u | ((bo & 31u) << 21) | ((bi & 31u) << 16) |
                   (link ? 1u : 0u);
  if (!out || !addr) return 0u;

  if (scratch_reg < 0) {
    out[0] = 0xF801FFD0u;        /* std r0, -0x30(r1) */
    out[1] = 0x3C000000u | hi;   /* lis r0, HI */
    out[2] = 0x60000000u | lo;   /* ori r0, r0, LO */
    out[3] = 0x7C0903A6u;        /* mtctr r0 */
    out[4] = 0xE801FFD0u;        /* ld r0, -0x30(r1) */
    out[5] = bcctr;
    return 6u;
  }

  uint32_t reg = (uint32_t)(scratch_reg & 31);
  out[0] = 0x3C000000u | (reg << 21) | hi;
  out[1] = 0x60000000u | (reg << 21) | (reg << 16) | lo;
  out[2] = 0x7C0903A6u | (reg << 21);
  out[3] = bcctr;
  return 4u;
}

size_t HubWriteFarBranch(void* destination, const void* target, int scratch_reg,
                         int link) {
  uint32_t words = HubWriteFarBranchCond(
      (uint32_t*)destination, (uint32_t)(uintptr_t)target, scratch_reg, 20u, 0u,
      link);
  return (size_t)words * 4u;
}

static int ppc_names_reg(uint32_t insn, int r) {
  uint32_t op = insn >> 26;
  uint32_t d = (insn >> 21) & 31u;
  uint32_t a = (insn >> 16) & 31u;
  uint32_t b = (insn >> 11) & 31u;
  uint32_t ur = (uint32_t)r;

  switch (op) {
    case 16u:
    case 17u:
    case 18u:
    case 19u: /* bc, sc, b, bclr/bcctr/CR ops: no GPRs */
      return 0;
    case 10u:
    case 11u: /* cmpli, cmpi: crfD, rA, immediate */
      return a == ur;
    case 20u:
    case 21u: /* rlwimi, rlwinm: rS, rA, SH immediate */
      return d == ur || a == ur;
    case 31u:
      switch ((insn >> 1) & 0x3FFu) {
        case 339u:
        case 467u:
        case 371u: /* mfspr, mtspr, mftb: rD/rS + SPR number */
        case 19u:
        case 144u:
        case 83u:  /* mfcr, mtcrf, mfmsr */
          return d == ur;
      }
      return d == ur || a == ur || b == ur;
    case 30u:
    case 23u: /* MD forms, rlwnm: three registers */
      return d == ur || a == ur || b == ur;
    default:  /* D/DS forms: rD/rS, rA, then an immediate */
      return d == ur || a == ur;
  }
}

static int ppc_pick_scratch_reg(const uint32_t saved[4]) {
  static const int candidates[3] = {12, 11, 0};
  for (int c = 0; c < 3; ++c) {
    int r = candidates[c];
    int used = 0;
    for (int i = 0; i < 4; ++i) {
      used |= ppc_names_reg(saved[i], r);
    }
    if (!used) return r;
  }
  return -1;
}

static uint32_t relocate_insn(uint32_t* dest, uint32_t* src, uint32_t* out_words,
                              int scratch_reg) {
  uint32_t insn = *src;
  uint32_t op = insn >> 26;

  if ((op == 18u || op == 16u) && (insn & 2u)) {
    /* Absolute branch ba/bla/bca/bcla does not depend on PC. */
    out_words[0] = insn;
    return 1u;
  }

  if (op == 18u) {
    uint32_t lk = insn & 1u;
    int32_t li = (int32_t)(insn & 0x03FFFFFCu);
    if (li & 0x02000000) li |= (int32_t)0xFC000000u;
    uintptr_t full_target = (uintptr_t)((intptr_t)(uintptr_t)src + (intptr_t)li);
    int64_t rel = (int64_t)(uintptr_t)full_target - (int64_t)(uintptr_t)dest;
    if (rel >= (int64_t)-0x02000000 && rel <= (int64_t)0x01FFFFFC) {
      out_words[0] = 0x48000000u | ((uint32_t)rel & 0x03FFFFFCu) | lk;
      return 1u;
    }
    return HubWriteFarBranchCond(out_words, (uint32_t)full_target, scratch_reg,
                                 20u, 0u, (int)lk);
  }

  if (op == 16u) {
    uint32_t lk = insn & 1u;
    uint32_t bo = (insn >> 21) & 31u;
    uint32_t bi = (insn >> 16) & 31u;
    if (!(bo & 4u)) {
      /* Cannot relocate CTR-decrementing branches (bdnz/bdz) via CTR. */
      return 0u;
    }
    int32_t bd = (int32_t)((int16_t)(insn & 0xFFFCu));
    uintptr_t full_target = (uintptr_t)((intptr_t)(uintptr_t)src + (intptr_t)bd);
    int64_t rel = (int64_t)(uintptr_t)full_target - (int64_t)(uintptr_t)dest;
    if (rel >= (int64_t)-0x8000 && rel <= (int64_t)0x7FFC) {
      out_words[0] =
          (16u << 26) | (bo << 21) | (bi << 16) | ((uint32_t)rel & 0xFFFCu) | lk;
      return 1u;
    }
    return HubWriteFarBranchCond(out_words, (uint32_t)full_target, scratch_reg,
                                 bo, bi, (int)lk);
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
  HubFlushCacheRange(t, 4u);
  t[1] = code[1];
  t[2] = code[2];
  t[3] = code[3];
  HubFlushCacheRange(t, 16u);
  t[0] = code[0];
  HubFlushCacheRange(t, 4u);
}

static int build_orig_trampoline(struct hub_detour* d, const uint32_t saved[4]) {
  int scratch = ppc_pick_scratch_reg(saved);
  uint32_t jump_words = scratch < 0 ? 6u : 4u;
  uint32_t pos = 0;
  for (int i = 0; i < 4; ++i) {
    uint32_t n = relocate_insn(d->trampoline + pos, d->target + i,
                               d->trampoline + pos, scratch);
    if (n == 0u) return -5;
    if (pos + n + jump_words > HUB_TRAMPOLINE_WORDS) return -4;
    pos += n;
  }
  pos += HubWriteFarBranchCond(d->trampoline + pos,
                               (uint32_t)(uintptr_t)(d->target + 4), scratch,
                               20u, 0u, 0);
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
                                                  12, 0) / 4u);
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
  HubWriteFarBranch(branch_code, hook, 12, 0);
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
            HubWriteFarBranch(g_hook_slots[i].owner->trampoline, prev->hook, 12, 0);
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
