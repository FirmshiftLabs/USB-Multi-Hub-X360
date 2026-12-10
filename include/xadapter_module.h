// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef USB_MULTI_HUB_XADAPTER_MODULE_H
#define USB_MULTI_HUB_XADAPTER_MODULE_H

#ifdef __cplusplus
extern "C" {
#endif

int XaModuleInit(void* module_handle);
void XaModuleShutdown(void);
int XaIsDriverLinked(void);
int XaOwnsDeviceNode(const void* node);

#ifdef __cplusplus
}
#endif

#endif  // USB_MULTI_HUB_XADAPTER_MODULE_H
