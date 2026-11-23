// SPDX-License-Identifier: GPL-3.0-or-later
#include "detour.h"

#include <string.h>

PowerPcDetour::PowerPcDetour() : source_(0), target_(0), installed_(false) {
  memset(&detour_, 0, sizeof(detour_));
}

PowerPcDetour::PowerPcDetour(void* source, const void* target)
    : source_(source), target_(target), installed_(false) {
  memset(&detour_, 0, sizeof(detour_));
}

bool PowerPcDetour::Install() {
  if (installed_) return true;
  if (!source_ || !target_) return false;
  if (HubDetourInstall(&detour_, "ua", source_, target_) == 0) {
    installed_ = true;
    return true;
  }
  return false;
}

bool PowerPcDetour::Remove() {
  if (!installed_) return false;
  HubDetourRemove(&detour_);
  installed_ = false;
  return true;
}

void PowerPcDetour::FlushCache(const void* address, SIZE_T size) {
  HubFlushCacheRange(address, (size_t)size);
}
