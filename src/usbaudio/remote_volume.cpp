// SPDX-License-Identifier: GPL-3.0-or-later
#include "remote_volume.h"
#include "remote_volume_policy.h"
#include "audio.h"

extern "C" void ua_thunk_smc_notification(void);
extern "C" LONG XexGetProcedureAddress(HANDLE, DWORD, PVOID);

namespace {
struct Registration;
typedef VOID (NTAPI* Callback)(Registration*, const BYTE*);
struct Registration {
  Callback callback;
  LONG priority;
  LIST_ENTRY link;
};
typedef char RequireRegistration16[sizeof(Registration) == 16 ? 1 : -1];
typedef VOID (NTAPI* RegisterFn)(Registration*, BOOL);
static RegisterFn g_register = 0;
static bool g_registered = false;
static volatile LONG g_busy = 0;
static remote_volume::Policy g_policy;

static Registration g_registration = {
    (Callback)ua_thunk_smc_notification, 0, {0, 0}};
}  // namespace

extern "C" VOID ua_smc_notification_callback(Registration*,
                                             const BYTE* message) {
  if (!message || message[0] != 0x83 || message[1] != 0x23) return;
  if (InterlockedCompareExchange(&g_busy, 1, 0) != 0) return;
  remote_volume::Action action = g_policy.Input(message, 16, GetTickCount());
  if (action == remote_volume::Up) AudioSetVolume(AudioGetVolume() + 5);
  else if (action == remote_volume::Down) AudioSetVolume(AudioGetVolume() - 5);
  else if (action == remote_volume::ToggleMute)
    AudioSetOutputMuted(!AudioIsOutputMuted());
  InterlockedExchange(&g_busy, 0);
}

VOID RemoteVolumeInitialize(HANDLE kernel) {
  if (g_registered || !kernel) return;
  if (XexGetProcedureAddress(kernel, 39, &g_register) < 0 || !g_register) return;
  g_policy = remote_volume::Policy();
  g_register(&g_registration, TRUE);
  g_registered = true;
}

VOID RemoteVolumeShutdown() {
  if (!g_registered || !g_register) return;
  g_register(&g_registration, FALSE);
  g_registered = false;
}
