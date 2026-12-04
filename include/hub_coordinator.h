// SPDX-License-Identifier: GPL-3.0-or-later
// Shared cross-module synchronization for boot USB scans and XAM binding/UI.
// Header intentionally uses <stdint.h> only so both XTL (C++) and xecore (C)
// translation units can include it without type conflicts.
#ifndef USB_MULTI_HUB_COORDINATOR_H
#define USB_MULTI_HUB_COORDINATOR_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

void HubCoordinatorInit(void);
void HubCoordinatorShutdown(void);

// Serializes boot USB port resets / re-enumeration between USB Audio and
// Xbox Wireless Adapter so host controller port state is never mutated concurrently.
void HubBootUsbLock(void);
void HubBootUsbUnlock(void);

// Serializes XAM controller/headset binding and Guide toast notifications.
int HubXamBindDevice(int (*bind_fn)(uint32_t, uint32_t, uint8_t, int32_t,
                                    uint8_t*),
                     uint32_t controller_id, uint32_t context, uint8_t category,
                     int32_t disconnect, uint8_t* out_user);

uint32_t HubXamNotifyQueueUI(
    const void* notify_fn, uint32_t type, uint32_t user_index,
    uint32_t priority, const void* message, void* context);

// Tracks global plugin teardown state for worker threads.
void HubSetUnloading(int unloading);
int HubIsUnloading(void);

// Tracks whether the shared boot unrecognized-port rescan already ran.
void HubNoteBootUnrecRescanCompleted(void);
int HubDidBootUnrecRescanComplete(void);
#ifdef HUB_HOST_BUILD
void HubResetBootUnrecRescanForTest(void);
#endif

#ifdef __cplusplus
}
#endif

#endif  // USB_MULTI_HUB_COORDINATOR_H
