// SPDX-License-Identifier: GPL-3.0-or-later
// Binary-verified Xbox 360 XUI definitions (verified against usb_audio360.pe).
#ifndef USB_MULTI_HUB_XUI_H
#define USB_MULTI_HUB_XUI_H

#include "xtl.h"

typedef PVOID HXUIOBJ;
typedef PVOID HXUICLASS;

typedef struct _D3DXVECTOR2 {
  float x;
  float y;
#ifdef __cplusplus
  _D3DXVECTOR2() : x(0.0f), y(0.0f) {}
  _D3DXVECTOR2(float vx, float vy) : x(vx), y(vy) {}
#endif
} D3DXVECTOR2;

typedef struct _D3DXVECTOR3 {
  float x;
  float y;
  float z;
#ifdef __cplusplus
  _D3DXVECTOR3() : x(0.0f), y(0.0f), z(0.0f) {}
  _D3DXVECTOR3(float vx, float vy, float vz) : x(vx), y(vy), z(vz) {}
#endif
} D3DXVECTOR3;

typedef struct _XUIFigurePoint {
  D3DXVECTOR2 point;
  D3DXVECTOR2 ptCtl1;
  D3DXVECTOR2 ptCtl2;
  DWORD dwFlags;
} XUIFigurePoint;

typedef struct _XUIGradientStop {
  DWORD dwColor;
  float fPosition;
} XUIGradientStop;

typedef enum _XUI_ELEMENT_PROPERTY_TYPE {
  XUI_EPT_NONE = 0,
  XUI_EPT_BOOL = 1,
  XUI_EPT_INTEGER = 2,
  XUI_EPT_UNSIGNED = 3,
  XUI_EPT_FLOAT = 4,
  XUI_EPT_STRING = 5
} XUI_ELEMENT_PROPERTY_TYPE;

typedef struct __attribute__((aligned(16))) _XUIElementPropVal {
  DWORD type;
  union {
    BOOL bVal;
    int nVal;
    unsigned int uVal;
    float fVal;
    LPCWSTR szVal;
    BYTE reserved[28];
  };
} XUIElementPropVal;

typedef struct _XUIMessage {
  DWORD cbSize;
  DWORD dwMessage;
  BOOL bHandled;
  DWORD cbData;
  PVOID pvData;
} XUIMessage;

typedef struct _XUIMessageInit {
  PVOID pvInitData;
} XUIMessageInit;

typedef struct _XUIMessageSetCheckState {
  BOOL bChecked;
} XUIMessageSetCheckState;

typedef struct _XUIMessageGetBackScene {
  HXUIOBJ hBackScene;
} XUIMessageGetBackScene;

typedef struct _XUIMessageTimer {
  DWORD nId;
} XUIMessageTimer;

typedef struct _XUIMessageTransition {
  DWORD dwTransType;
  DWORD dwTransAction;
  DWORD nDuration;
} XUIMessageTransition;

typedef struct _XUINotify {
  DWORD dwNotify;
  HXUIOBJ hObjSource;
  DWORD cbData;
  PVOID pvData;
} XUINotify;

typedef struct _XUINotifyPress {
  BYTE UserIndex;
} XUINotifyPress;

typedef HRESULT (*XUIObjectCreateInstanceFn)(HXUIOBJ obj, PVOID* obj_data);
typedef HRESULT (*XUIObjectDestroyInstanceFn)(PVOID obj_data);
typedef HRESULT (*XUIObjectProcFn)(HXUIOBJ obj, XUIMessage* message,
                                   PVOID obj_data);

typedef struct _XUIClass {
  DWORD cbSize;
  LPCWSTR szClassName;
  LPCWSTR szBaseClassName;
  LPCWSTR szClassFlags;
  struct {
    XUIObjectCreateInstanceFn CreateInstance;
    XUIObjectDestroyInstanceFn DestroyInstance;
    XUIObjectProcFn ObjectProc;
  } Methods;
  DWORD reserved[3];
} XUIClass;

#define XM_SKIN_CHANGED 9u
#define XM_DESTROY 10u
#define XM_NOTIFY 14u
#define XM_INIT 19u
#define XM_GET_BACKSCENE 27u
#define XM_TRANSITION_START 29u
#define XM_TRANSITION_END 30u
#define XM_TIMER 39u
#define XM_SET_CHECKSTATE 2001u

#define XN_PRESS 1u
#define XN_SET_FOCUS 2u
#define XN_KILL_FOCUS 3u
#define XN_VALUE_CHANGED 11u

#define XUI_TRANSITION_TO 1u
#define XUI_TRANSITION_FROM 2u
#define XUI_TRANSITION_BACKTO 3u
#define XUI_TRANSITION_BACKFROM 4u

typedef DWORD XUI_CONTROL_NAVIGATE;
#define XUI_CONTROL_NAVIGATE_UP 0u
#define XUI_CONTROL_NAVIGATE_DOWN 1u

typedef DWORD XUI_FILL_TYPE;
#define XUI_FILL_SOLID 1u

static inline void XuiMessage(XUIMessage* msg, DWORD id) {
  if (!msg) return;
  msg->cbSize = (DWORD)sizeof(XUIMessage);
  msg->dwMessage = id;
  msg->bHandled = FALSE;
  msg->pvData = NULL;
  msg->cbData = 0;
}

static inline void XuiMessageInit(XUIMessage* msg, XUIMessageInit* data,
                                  PVOID init_data) {
  XuiMessage(msg, XM_INIT);
  if (data) {
    data->pvInitData = init_data;
    msg->pvData = data;
    msg->cbData = (DWORD)sizeof(XUIMessageInit);
  }
}

static inline void XuiMessageSetCheckstate(XUIMessage* msg,
                                           XUIMessageSetCheckState* data,
                                           BOOL checked) {
  XuiMessage(msg, XM_SET_CHECKSTATE);
  if (data) {
    data->bChecked = checked;
    msg->pvData = data;
    msg->cbData = (DWORD)sizeof(XUIMessageSetCheckState);
  }
}

static inline void XuiMessageGetBackScene(XUIMessage* msg,
                                          XUIMessageGetBackScene* data) {
  XuiMessage(msg, XM_GET_BACKSCENE);
  if (data) {
    data->hBackScene = NULL;
    msg->pvData = data;
    msg->cbData = (DWORD)sizeof(XUIMessageGetBackScene);
  }
}

#define VK_PAD_A 0x5800u
#define VK_PAD_B_OR_BACK 0x5841u

#define XUSER_INDEX_FOCUS 0xFDu
#define XUSER_INDEX_ANY 0xFFu

#define XUI_CLASS_SCENE L"XuiScene"
#define XUI_CLASS_BUTTON L"XuiButton"
#define XUI_CLASS_CHECKBOX L"XuiCheckbox"
#define XUI_CLASS_SLIDER L"XuiSlider"
#define XUI_CLASS_TEXT L"XuiText"
#define XUI_CLASS_LABEL L"XuiLabel"
#define XUI_CLASS_FIGURE L"XuiFigure"

#ifdef __cplusplus
extern "C" {
#endif

// UI-thread ASM ABI bridges: XAM reads float arguments from f1 while soft-float
// C passes floats in GPRs. Only invoked on XAM UI thread inside Guide handlers.
void xui_propval_set_float(const void* fn, XUIElementPropVal* val,
                           uint32_t float_bits);
HRESULT xui_figure_fill_solid(const void* fn, HXUIOBJ obj, DWORD color,
                              const D3DXVECTOR2* scale,
                              const D3DXVECTOR2* trans);

static inline uint32_t hub_float_to_bits(float v) {
  uint32_t bits = 0;
  __builtin_memcpy(&bits, &v, sizeof(bits));
  return bits;
}

#ifdef __cplusplus
}
#endif

#endif  // USB_MULTI_HUB_XUI_H
