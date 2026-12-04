// SPDX-License-Identifier: GPL-3.0-or-later
#include "hub_coordinator.h"

#include "xtl.h"

static CRITICAL_SECTION g_boot_usb_lock;
static CRITICAL_SECTION g_xam_bind_lock;
static LONG g_coord_init = 0;
static volatile LONG g_hub_unloading = 0;
static volatile LONG g_boot_unrec_rescan_done = 0;

void HubCoordinatorInit(void) {
  InterlockedExchange(&g_hub_unloading, 0);
  if (InterlockedCompareExchange(&g_coord_init, 1, 0) == 0) {
    InitializeCriticalSection(&g_boot_usb_lock);
    InitializeCriticalSection(&g_xam_bind_lock);
    InterlockedExchange(&g_boot_unrec_rescan_done, 0);
  }
}

void HubCoordinatorShutdown(void) {
  InterlockedExchange(&g_hub_unloading, 1);
  InterlockedExchange(&g_boot_unrec_rescan_done, 0);
}

void HubBootUsbLock(void) {
  HubCoordinatorInit();
  EnterCriticalSection(&g_boot_usb_lock);
}

void HubBootUsbUnlock(void) {
  if (g_coord_init) LeaveCriticalSection(&g_boot_usb_lock);
}

int HubXamBindDevice(int (*bind_fn)(uint32_t, uint32_t, uint8_t, int32_t,
                                    uint8_t*),
                     uint32_t controller_id, uint32_t context, uint8_t category,
                     int32_t disconnect, uint8_t* out_user) {
  if (!bind_fn) return -1;
  HubCoordinatorInit();
  EnterCriticalSection(&g_xam_bind_lock);
  int rc = bind_fn(controller_id, context, category, disconnect, out_user);
  LeaveCriticalSection(&g_xam_bind_lock);
  return rc;
}

uint32_t HubXamNotifyQueueUI(
    const void* notify_fn, uint32_t type, uint32_t user_index,
    uint32_t priority, const void* message, void* context) {
  typedef uint32_t (*fn_t)(uint32_t, uint32_t, uint32_t, const void*, void*);
  if (!notify_fn) return 0;
  HubCoordinatorInit();
  EnterCriticalSection(&g_xam_bind_lock);
  uint32_t rc = ((fn_t)notify_fn)(type, user_index, priority, message, context);
  LeaveCriticalSection(&g_xam_bind_lock);
  return rc;
}

void HubSetUnloading(int unloading) {
  InterlockedExchange(&g_hub_unloading, unloading ? 1 : 0);
}

int HubIsUnloading(void) { return g_hub_unloading != 0; }

void HubNoteBootUnrecRescanCompleted(void) {
  InterlockedExchange(&g_boot_unrec_rescan_done, 1);
}

int HubDidBootUnrecRescanComplete(void) {
  return InterlockedCompareExchange(&g_boot_unrec_rescan_done, 0, 0) != 0;
}

#ifdef HUB_HOST_BUILD
void HubResetBootUnrecRescanForTest(void) {
  InterlockedExchange(&g_boot_unrec_rescan_done, 0);
}
#endif
