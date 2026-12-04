// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <xtl.h>

// Serializes every filesystem operation the plugin performs. The diagnostics
// writer only ever *tries* to take the lock so the notification thread can
// never block behind a slow settings save. Settings I/O takes it for real.
void StorageInitialize();
bool StorageTryLock();
void StorageLock();
void StorageUnlock();

// Two different lifetimes drive the save gate:
//  - the Guide volume panel, which is rebuilt with GuideMain.xur on every
//    Guide open, brackets the Guide itself;
//  - the settings panels (settings and properties pages), which are open only
//    while the user is editing.
// The settings worker refuses to write while a settings panel is alive, and
// waits a short quiet window after Guide open or panel close.
void StorageGuideEnter();
void StorageGuideLeave();
bool StorageIsGuideOpen();
void StoragePanelEnter();
void StoragePanelLeave();
bool StorageIsPanelOpen();
// True while either lifetime is alive; blocks all plugin disk I/O while the
// Guide or Settings UI is active.
bool StorageIsUiActive();

struct StorageUiDeferState {
  DWORD active_since;
  DWORD last_active_tick;
  bool active_latched;
  bool ever_active;
};

static const DWORD kStorageUiQuietWindowMs = 500u;
static const DWORD kStorageUiStuckTimeoutMs = 600000u;

// Returns true if disk I/O should be deferred at `now`. Sets *out_forced_stuck = true
// on the ticks where `ui_active` has been continuously stuck >= 600000 ms.
bool StorageShouldDeferForUi(StorageUiDeferState* state, bool ui_active,
                             DWORD now, bool* out_forced_stuck);
