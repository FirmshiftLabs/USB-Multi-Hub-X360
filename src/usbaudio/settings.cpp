// SPDX-License-Identifier: GPL-3.0-or-later
#include "settings.h"
#include "audio.h"
#include "diagnostics.h"
#include "hub_config.h"
#include "hub_coordinator.h"
#include "storage_gate.h"
#include <string.h>

namespace {
using namespace audio_settings;
static CRITICAL_SECTION g_lock;
static Table g_table;
static volatile LONG g_ready = 0, g_active = -1, g_generation = 0;
// A device can be claimed before the storage worker finishes its first read.
// Remember it instead of dropping it, and select it once the table is loaded.
static volatile LONG g_pending_key = 0, g_pending_device = 0;
static volatile LONG g_fallback = kDefault;
static char g_path[MAX_PATH], g_backup[MAX_PATH];
// Large buffers belong to this worker, not its stack or the audio thread.
static Table g_snapshot;
static char g_bytes[32769];
// Size of the last successful write. Rewriting the same size needs no
// SetEndOfFile, which itself can take seconds on console flash/USB storage.
static size_t g_last_size = (size_t)-1;
// The INI handle stays open for the whole session while writable, avoiding
// repeated CreateFile overhead on slow USB/FATX volumes.
static HANDLE g_ini = INVALID_HANDLE_VALUE;

static void CloseIni() {
  if (g_ini != INVALID_HANDLE_VALUE) {
    CloseHandle(g_ini);
    g_ini = INVALID_HANDLE_VALUE;
  }
}

static volatile LONG* Levels(LONG index) {
  return index >= 0 && index < (LONG)kCapacity
      ? (volatile LONG*)&g_table.entries[index].levels : &g_fallback;
}
// 1=valid, 0=missing, -1=unreadable/invalid. Never overwrite an unread file.
static int Read(const char* path, Table* table) {
  HANDLE f = CreateFileA(path, GENERIC_READ, FILE_SHARE_READ, 0, OPEN_EXISTING, 0, 0);
  if (f == INVALID_HANDLE_VALUE) return GetLastError() == ERROR_FILE_NOT_FOUND ? 0 : -1;
  DWORD high = 0, size = GetFileSize(f, &high), got = 0;
  bool ok = !high && size && size <= 32768 && ReadFile(f, g_bytes, size, &got, 0) && got == size;
  CloseHandle(f);
  return ok && Parse(g_bytes, size, table) ? 1 : -1;
}
static bool Load(bool* writable) {
  *writable = false;
  int primary = Read(g_path, &g_snapshot);
  if (primary == 1) { *writable = true; return true; }
  int backup = Read(g_backup, &g_snapshot);
  if (backup == 1) {
    // Use the valid backup and allow replacing an interrupted primary.
    *writable = true;
    return true;
  }
  if (primary == 0 && backup == 0) {
    memset(&g_snapshot, 0, sizeof(g_snapshot));
    *writable = true;
    return true;
  }
  return false;
}
static bool MergeLoaded() {
  EnterCriticalSection(&g_lock);
  unsigned missing = 0;
  for (unsigned i = 0; i < g_snapshot.count; ++i) {
    unsigned j = 0;
    while (j < g_table.count && g_table.entries[j].key != g_snapshot.entries[i].key) ++j;
    if (j == g_table.count) ++missing;
  }
  if (g_table.count + missing > kCapacity) { LeaveCriticalSection(&g_lock); return false; }
  for (unsigned i = 0; i < g_snapshot.count; ++i) {
    unsigned j = 0;
    while (j < g_table.count && g_table.entries[j].key != g_snapshot.entries[i].key) ++j;
    // Never change a live record on delayed storage recovery. It may already
    // contain user adjustments; its slot must remain stable for atomic setters.
    if (j == g_table.count) g_table.entries[g_table.count++] = g_snapshot.entries[i];
  }
  LeaveCriticalSection(&g_lock);
  return true;
}
static bool OpenIni() {
  if (g_ini != INVALID_HANDLE_VALUE) return true;
  DWORD started = GetTickCount();
  g_ini = CreateFileA(g_path, GENERIC_WRITE,
                      FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                      0, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, 0);
  DWORD open_ms = GetTickCount() - started;
  if (g_ini == INVALID_HANDLE_VALUE) {
    DiagnosticsStorage("save-open", open_ms, GetLastError());
    return false;
  }
  DiagnosticsStorage("save-open", open_ms, 1);
  return true;
}
static bool Save() {
  size_t size = 0;
  DWORD format_started = GetTickCount();
  if (!Format(g_snapshot, g_bytes, sizeof(g_bytes), &size)) return false;
  DiagnosticsStorage("save-format", GetTickCount() - format_started, (DWORD)size);
  if (!OpenIni()) return false;
  DWORD started = GetTickCount();
  if (SetFilePointer(g_ini, 0, 0, FILE_BEGIN) == INVALID_SET_FILE_POINTER) {
    CloseIni();
    return false;
  }
  DWORD written = 0;
  bool ok = WriteFile(g_ini, g_bytes, (DWORD)size, &written, 0) != FALSE &&
            written == size;
  DWORD write_ms = GetTickCount() - started;
  DWORD truncate_ms = 0;
  if (ok && size != g_last_size) {
    started = GetTickCount();
    ok = SetEndOfFile(g_ini) != FALSE;
    truncate_ms = GetTickCount() - started;
  }
  if (ok) FlushFileBuffers(g_ini);
  CloseIni();
  g_last_size = ok ? size : (size_t)-1;
  DiagnosticsStorage("save-io", write_ms, truncate_ms);
  return ok;
}
static int EncodeUtf16ToUtf8(LPCWSTR src, char* dst, int dst_cap) {
  if (!src || !dst || dst_cap <= 0) return 0;
  int pos = 0;
  for (size_t i = 0; src[i] != 0; ++i) {
    DWORD cp = (DWORD)src[i];
    if (cp < 0x80u) {
      if (pos + 1 >= dst_cap) break;
      dst[pos++] = (char)cp;
    } else if (cp < 0x800u) {
      if (pos + 2 >= dst_cap) break;
      dst[pos++] = (char)(0xC0u | (cp >> 6));
      dst[pos++] = (char)(0x80u | (cp & 0x3Fu));
    } else {
      if (pos + 3 >= dst_cap) break;
      dst[pos++] = (char)(0xE0u | (cp >> 12));
      dst[pos++] = (char)(0x80u | ((cp >> 6) & 0x3Fu));
      dst[pos++] = (char)(0x80u | (cp & 0x3Fu));
    }
  }
  dst[pos] = '\0';
  return pos;
}

static void UpdateName() {
  AudioDeviceInfo info;
  if (!AudioGetDeviceInfo(&info) || !info.connected || !info.product_name[0]) return;
  char encoded[256] = {}, name[128] = {};
  if (!EncodeUtf16ToUtf8(info.product_name, encoded, sizeof(encoded))) return;
  size_t length = strlen(encoded);
  if (length >= sizeof(name)) {
    length = sizeof(name)-1;
    while (length && ((unsigned char)encoded[length] & 0xc0) == 0x80) --length;
  }
  memcpy(name, encoded, length);
  for (size_t c = 0; c < length; ++c)
    if ((unsigned char)name[c] < 32 || name[c] == 127) name[c] = ' ';
  unsigned key = ((unsigned)info.vendor_id << 16) | info.product_id;
  EnterCriticalSection(&g_lock);
  for (unsigned i = 0; i < g_table.count; ++i) {
    Entry& e = g_table.entries[i];
    if (e.key == key && strcmp(e.name, name)) {
      strcpy(e.name, name);
      InterlockedIncrement(&g_generation);
      break;
    }
  }
  LeaveCriticalSection(&g_lock);
}
}

static void RefreshSettingsPaths() {
  if (DiagnosticsSettingsPath(g_path, sizeof(g_path))) {
    hub_snprintf(g_backup, sizeof(g_backup), "%s.bak", g_path);
  }
}

VOID SettingsInitialize() {
  InitializeCriticalSection(&g_lock);
  // Reuse the resolved module-directory alias, never a title-relative path.
  RefreshSettingsPaths();
}
BOOL SettingsIsBootLoadDone(void) {
  return InterlockedCompareExchange(&g_ready, 0, 0) != 0 ? TRUE : FALSE;
}
LONG SettingsGet(audio_settings::Field field) {
  LONG index = InterlockedCompareExchange(&g_active, 0, 0);
  return audio_settings::Get(InterlockedCompareExchange(Levels(index), 0, 0), field);
}
BOOL SettingsSet(audio_settings::Field field, LONG value) {
  LONG index = InterlockedCompareExchange(&g_active, 0, 0);
  volatile LONG* target = Levels(index);
  LONG old = InterlockedCompareExchange(target, 0, 0);
  for (unsigned attempt = 0; attempt < 16; ++attempt) {
    LONG next = audio_settings::Set(old, field, value < 0 ? 0 : (unsigned)value);
    if (next == old) return FALSE;
    LONG actual = InterlockedCompareExchange(target, next, old);
    if (actual == old) {
      if (index >= 0) InterlockedIncrement(&g_generation);
      return TRUE;
    }
    old = actual;
  }
  return FALSE; // Never wait indefinitely in the IR callback.
}
// Caller holds g_lock. Returns the entry index for key, creating it if needed.
static LONG SelectKeyLocked(unsigned key) {
  unsigned i = 0;
  while (i < g_table.count && g_table.entries[i].key != key) ++i;
  if (i == g_table.count && i < kCapacity) {
    Entry& e = g_table.entries[i];
    e.key = key; e.levels = kDefault; e.name[0] = 0;
    ++g_table.count;
    InterlockedIncrement(&g_generation);
  }
  return i < kCapacity ? (LONG)i : -1;
}
VOID SettingsSelectDevice(WORD vendor, WORD product) {
  // Only the audio worker selects devices, before opening their endpoints.
  // Disk I/O never holds this lock; setters/getters never acquire it.
  unsigned key = ((unsigned)vendor << 16) | product;
  if (!InterlockedCompareExchange(&g_ready, 0, 0)) {
    // Storage is optional: do not wait on a blocked initial read. Keep the
    // key so the first device of the boot still gets persisted.
    InterlockedExchange(&g_pending_key, (LONG)key);
    InterlockedExchange(&g_pending_device, 1);
    if (!InterlockedCompareExchange(&g_ready, 0, 0)) {
      InterlockedExchange(&g_active, -1);
      return;
    }
  }
  EnterCriticalSection(&g_lock);
  InterlockedExchange(&g_pending_device, 0);
  InterlockedExchange(&g_active, SelectKeyLocked(key));
  LeaveCriticalSection(&g_lock);
}
extern "C" DWORD ua_settings_worker(void*) {
  while (!HubIsUnloading() && !HubIsBootStorageSettled()) {
    Sleep(200);
  }
  if (HubIsUnloading()) return 0;
  HubEnsureConfigLoadedFromDisk();
  DiagnosticsEnsureLogPathReady();
  RefreshSettingsPaths();
  bool writable = false;
  if (g_path[0]) {
    StorageLock();
    bool loaded = Load(&writable);
    StorageUnlock();
    if (loaded) g_table = g_snapshot;
  }
  bool first_path_load_done = (g_path[0] != '\0');
  const DWORD boot_cfg_count = (DWORD)g_table.count;
  InterlockedExchange(&g_ready, 1);
  DiagnosticsBootStage("cfg_done", writable ? 1u : 0u, boot_cfg_count);
  DiagnosticsFlushBootNow();
  if (InterlockedCompareExchange(&g_pending_device, 0, 0) == 1) {
    unsigned key = (unsigned)InterlockedCompareExchange(&g_pending_key, 0, 0);
    EnterCriticalSection(&g_lock);
    InterlockedExchange(&g_active, SelectKeyLocked(key));
    InterlockedExchange(&g_pending_device, 0);
    LeaveCriticalSection(&g_lock);
    DiagnosticsStorage("settings-pending", key, 1);
  }
  LONG saved = 0, observed = 0;
  DWORD changed = GetTickCount(), attempted = changed - 10000u;
  DWORD retry = 10000;
  DWORD last_load = changed;
  StorageUiDeferState ui_defer = {};
  bool forced_logged = false;
  while (!HubIsUnloading()) {
    Sleep(500);
    if (HubIsUnloading()) break;
    if (!writable) {
      if (g_path[0] == '\0') {
        char latest[MAX_PATH];
        StorageLock();
        if (DiagnosticsSettingsPath(latest, sizeof(latest)) && latest[0]) {
          strcpy(g_path, latest);
          hub_snprintf(g_backup, sizeof(g_backup), "%s.bak", g_path);
          first_path_load_done = false;
        }
        StorageUnlock();
      }
      if (g_path[0] &&
          (!first_path_load_done || GetTickCount() - last_load >= 30000u)) {
        first_path_load_done = true;
        bool can_write = false;
        StorageLock();
        bool loaded = Load(&can_write);
        if (loaded && can_write && MergeLoaded()) {
          writable = true;
        }
        StorageUnlock();
        last_load = GetTickCount();
      }
    }
    UpdateName();
    LONG generation = InterlockedCompareExchange(&g_generation, 0, 0);
    DWORD now = GetTickCount();
    if (generation != observed) { observed = generation; changed = now; }
    bool forced_stuck = false;
    const bool ui_deferred =
        StorageShouldDeferForUi(&ui_defer, StorageIsUiActive(), now, &forced_stuck);
    if (!forced_stuck) forced_logged = false;
    if (!writable || generation == saved) continue;
    if (ui_deferred) continue;
    if (forced_stuck && !forced_logged) {
      DiagnosticsStorage("settings-forced", ui_defer.active_since, now);
      forced_logged = true;
    }
    if (!SaveDue(now, changed, attempted, retry)) continue;
    EnterCriticalSection(&g_lock);
    LONG snapshot_generation = InterlockedCompareExchange(&g_generation, 0, 0);
    g_snapshot.count = g_table.count;
    for (unsigned i = 0; i < g_table.count; ++i) {
      g_snapshot.entries[i].key = g_table.entries[i].key;
      strcpy(g_snapshot.entries[i].name, g_table.entries[i].name);
      g_snapshot.entries[i].levels = InterlockedCompareExchange(Levels(i), 0, 0);
    }
    LeaveCriticalSection(&g_lock);
    DWORD save_started = GetTickCount();
    StorageLock();
    DWORD lock_ms = GetTickCount() - save_started;
    bool ok = Save();
    StorageUnlock();
    DWORD elapsed = GetTickCount() - save_started;
    DiagnosticsStorage("settings-lock", lock_ms, elapsed);
    DiagnosticsStorage("settings-save", elapsed, ok ? 1 : 0);
    attempted = GetTickCount();
    DWORD backoff = elapsed < 5000u ? 5000u : elapsed;
    if (backoff > 60000u) backoff = 60000u;
    retry = ok ? backoff : 30000;
    if (ok) saved = snapshot_generation;
  }
  StorageLock();
  CloseIni();
  StorageUnlock();
  return 0;
}
