// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef XA_DETOUR_H
#define XA_DETOUR_H

#include "unified_hooks.h"

#define detour hub_detour

static inline int detour_install(struct hub_detour* d, const char* name,
                                 void* target, const void* hook) {
  return HubDetourInstall(d, name, target, hook);
}

static inline void detour_remove(struct hub_detour* d) { HubDetourRemove(d); }

#endif  // XA_DETOUR_H
