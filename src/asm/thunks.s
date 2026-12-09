/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Xbox 360 64-bit <-> 32-bit PPC ABI thunks, kcall9, XUI FPU UI bridges, and
 * shared executable trampoline pool. */

.macro NV64_THUNK name, target
    .globl \name
\name:
    mflr    0
    stwu    1, -256(1)
    std     0, 240(1)
    mfcr    0
    stw     0, 248(1)
    std     14, 96(1)
    std     15, 104(1)
    std     16, 112(1)
    std     17, 120(1)
    std     18, 128(1)
    std     19, 136(1)
    std     20, 144(1)
    std     21, 152(1)
    std     22, 160(1)
    std     23, 168(1)
    std     24, 176(1)
    std     25, 184(1)
    std     26, 192(1)
    std     27, 200(1)
    std     28, 208(1)
    std     29, 216(1)
    std     30, 224(1)
    std     31, 232(1)
    bl      \target
    ld      14, 96(1)
    ld      15, 104(1)
    ld      16, 112(1)
    ld      17, 120(1)
    ld      18, 128(1)
    ld      19, 136(1)
    ld      20, 144(1)
    ld      21, 152(1)
    ld      22, 160(1)
    ld      23, 168(1)
    ld      24, 176(1)
    ld      25, 184(1)
    ld      26, 192(1)
    ld      27, 200(1)
    ld      28, 208(1)
    ld      29, 216(1)
    ld      30, 224(1)
    ld      31, 232(1)
    lwz     0, 248(1)
    mtcr    0
    ld      0, 240(1)
    mtlr    0
    addi    1, 1, 256
    blr
.endm

    .text

/* Entry point from Xbox 360 kernel loader */
NV64_THUNK DllMain, hub_dll_main
NV64_THUNK HubBootstrapThunk, HubBootstrapWorkerC

/* UsbAudio kernel / XAM / USBD / MEC / SMC / XUI callbacks & detours */
NV64_THUNK ua_thunk_add_device_complete,    ua_add_device_complete_hook
NV64_THUNK ua_thunk_remove_device_complete, ua_remove_device_complete_hook
NV64_THUNK ua_thunk_voice_headset_present,  ua_voice_headset_present_hook
NV64_THUNK ua_thunk_voice_submit_packet,    ua_voice_submit_packet_hook
NV64_THUNK ua_thunk_voice_get_battery,      ua_voice_get_battery_hook
NV64_THUNK ua_thunk_settings_worker,        ua_settings_worker
NV64_THUNK ua_thunk_audio_worker,           ua_audio_worker
NV64_THUNK ua_thunk_notify_worker,          ua_notify_worker
NV64_THUNK ua_thunk_control_urb_complete,   ua_control_urb_complete
NV64_THUNK ua_thunk_isoch_urb_complete,     ua_isoch_urb_complete
NV64_THUNK ua_thunk_feedback_urb_complete,  ua_feedback_urb_complete
NV64_THUNK ua_thunk_mic_urb_complete,       ua_mic_urb_complete
NV64_THUNK ua_thunk_hid_urb_complete,       ua_hid_urb_complete
NV64_THUNK ua_thunk_usb_execute,            ua_usb_execute
NV64_THUNK ua_thunk_usb_run_domain,         ua_usb_run_domain
NV64_THUNK ua_thunk_usb_run_unattached,     ua_usb_run_unattached
NV64_THUNK ua_thunk_usb_rearm_domain,       ua_usb_rearm_domain
NV64_THUNK ua_thunk_usb_close_complete,     ua_usb_close_complete
NV64_THUNK ua_thunk_mec_render_capture,     ua_mec_render_capture_callback
NV64_THUNK ua_thunk_smc_notification,       ua_smc_notification_callback
NV64_THUNK ua_thunk_xam_scene_create,       ua_xam_scene_create_hook
NV64_THUNK ua_thunk_volume_create_instance, ua_volume_create_instance
NV64_THUNK ua_thunk_settings_create_instance, ua_settings_create_instance
NV64_THUNK ua_thunk_destroy_scene_state,    ua_destroy_scene_state
NV64_THUNK ua_thunk_volume_object_proc,     ua_volume_object_proc
NV64_THUNK ua_thunk_settings_object_proc,   ua_settings_object_proc

/* Xbox Wireless Adapter callbacks & detours */
NV64_THUNK XaLinkDpc,        XaLinkDpcC
NV64_THUNK XaMatch,          XaMatchC
NV64_THUNK XaAddDevice,      XaAddDeviceC
NV64_THUNK XaRemoveDevice,   XaRemoveDeviceC
NV64_THUNK XaTransferDone,   XaTransferDoneC
NV64_THUNK XaInDone,         XaInDoneC
NV64_THUNK XaCloseDone,      XaCloseDoneC
NV64_THUNK XaThread,         XaThreadC
NV64_THUNK XaCallDpc,        XaCallDpcC
NV64_THUNK XaReadStateHook,  XaReadStateHookC
NV64_THUNK XaCapsHook,       XaCapsHookC
NV64_THUNK XaSetStateHook,   XaSetStateHookC
NV64_THUNK XaXamThread,      XaXamThreadC

/* Wired XboxInput callbacks & detours */
NV64_THUNK XiLinkDpc,        XiLinkDpcC
NV64_THUNK XiCallDpc,        XiCallDpcC
NV64_THUNK XiMatch,          XiMatchC
NV64_THUNK XiAddDevice,      XiAddDeviceC
NV64_THUNK XiRemoveDevice,   XiRemoveDeviceC
NV64_THUNK XiInDone,         XiInDoneC
NV64_THUNK XiOutDone,        XiOutDoneC
NV64_THUNK XiCtrlDone,       XiCtrlDoneC
NV64_THUNK XiCloseDone,      XiCloseDoneC
NV64_THUNK XiDriverThread,   XiDriverThreadC
NV64_THUNK XiXamThread,      XiXamThreadC
NV64_THUNK XiReadStateHook,  XiReadStateHookC
NV64_THUNK XiCapsExHook,     XiCapsExHookC
NV64_THUNK XiCapsHook,       XiCapsHookC
NV64_THUNK XiSetStateHook,   XiSetStateHookC

/* uint32_t xa_kcall9(const void *fn, const uint32_t args[9])
 * Places args[0..7] in r3..r10 and zero-extended args[8] at sp+0x50..0x57. */
    .globl xa_kcall9
xa_kcall9:
    mflr    0
    stwu    1, -144(1)
    stw     0, 136(1)
    mtctr   3
    li      11, 0
    stw     11, 0x50(1)
    lwz     11, 32(4)
    stw     11, 0x54(1)
    lwz     3,  0(4)
    lwz     5,  8(4)
    lwz     6,  12(4)
    lwz     7,  16(4)
    lwz     8,  20(4)
    lwz     9,  24(4)
    lwz     10, 28(4)
    lwz     4,  4(4)
    bctrl
    lwz     0, 136(1)
    mtlr    0
    addi    1, 1, 144
    blr

/* Allowlisted XAM UI-thread FPU ABI bridges (NEVER called from DPC/ISR). */
    .globl hub_fpu_shim_start
hub_fpu_shim_start:

/* void xui_propval_set_float(const void *fn, XUIElementPropVal *val, uint32_t bits) */
    .globl xui_propval_set_float
xui_propval_set_float:
    mflr    0
    stwu    1, -128(1)
    stw     0, 120(1)
    stw     5, 96(1)
    lfs     1, 96(1)
    mtctr   3
    mr      3, 4
    bctrl
    lwz     0, 120(1)
    mtlr    0
    addi    1, 1, 128
    blr

/* HRESULT xui_figure_fill_solid(const void *fn, HXUIOBJ obj, DWORD color,
 *                               const D3DXVECTOR2 *scale, const D3DXVECTOR2 *trans) */
    .globl xui_figure_fill_solid
xui_figure_fill_solid:
    mflr    0
    stwu    1, -128(1)
    stw     0, 120(1)
    li      11, 0
    stw     11, 96(1)
    lfs     1, 96(1)
    mtctr   3
    mr      3, 4
    li      4, 1
    mr      9, 6
    mr      10, 7
    li      6, 0
    li      7, 0
    bctrl
    lwz     0, 120(1)
    mtlr    0
    addi    1, 1, 128
    blr

    .globl hub_fpu_shim_end
hub_fpu_shim_end:

/* Shared 32-slot executable trampoline pool in .text (32 * 32 words = 4 KB). */
    .balign 16
    .globl hub_trampolines
hub_trampolines:
    .space 32 * 32 * 4, 0

    .section .ctors,"dw"
    .balign 4
    .globl g_hub_ctors_start
g_hub_ctors_start:
    .long 0
