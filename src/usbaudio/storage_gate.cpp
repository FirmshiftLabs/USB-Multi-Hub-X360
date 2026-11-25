// SPDX-License-Identifier: GPL-3.0-or-later
#include "storage_gate.h"

namespace {

volatile LONG g_initialized = 0;
volatile LONG g_io_state = 0;  // 0=free, 1=try-locked, 2=locked.
volatile LONG g_guide_depth = 0;
volatile LONG g_panel_depth = 0;

}  // namespace

void StorageInitialize() {
  InterlockedCompareExchange(&g_initialized, 1, 0);
}

bool StorageTryLock() {
  if (!InterlockedCompareExchange(&g_initialized, 0, 0)) return false;
  return InterlockedCompareExchange(&g_io_state, 1, 0) == 0;
}

void StorageLock() {
  if (!InterlockedCompareExchange(&g_initialized, 0, 0)) return;
  while (InterlockedCompareExchange(&g_io_state, 2, 0) != 0) {
#if !defined(HUB_HOST_BUILD)
    Sleep(5);
#endif
  }
}

void StorageUnlock() {
  if (InterlockedCompareExchange(&g_initialized, 0, 0))
    InterlockedExchange(&g_io_state, 0);
}

void StorageGuideEnter() { InterlockedIncrement(&g_guide_depth); }

void StorageGuideLeave() {
  for (;;) {
    LONG cur = InterlockedCompareExchange(&g_guide_depth, 0, 0);
    if (cur <= 0) return;
    if (InterlockedCompareExchange(&g_guide_depth, cur - 1, cur) == cur) return;
  }
}

bool StorageIsGuideOpen() {
  return InterlockedCompareExchange(&g_guide_depth, 0, 0) > 0;
}

void StoragePanelEnter() { InterlockedIncrement(&g_panel_depth); }

void StoragePanelLeave() {
  for (;;) {
    LONG cur = InterlockedCompareExchange(&g_panel_depth, 0, 0);
    if (cur <= 0) return;
    if (InterlockedCompareExchange(&g_panel_depth, cur - 1, cur) == cur) return;
  }
}

bool StorageIsPanelOpen() {
  return InterlockedCompareExchange(&g_panel_depth, 0, 0) > 0;
}

bool StorageIsUiActive() { return StorageIsGuideOpen() || StorageIsPanelOpen(); }
