// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef USB_AUDIO360_DETOUR_H
#define USB_AUDIO360_DETOUR_H

#include "unified_hooks.h"
#include "xtl.h"

class PowerPcDetour {
 public:
  PowerPcDetour();
  PowerPcDetour(void* source, const void* target);

  bool Install();
  bool Remove();

  template <typename Fn>
  Fn Original() const {
    return (Fn)detour_.trampoline;
  }

  static void FlushCache(const void* address, SIZE_T size);

 private:
  struct hub_detour detour_;
  void* source_;
  const void* target_;
  bool installed_;
};

#endif
