// SPDX-License-Identifier: GPL-3.0-or-later
/*
 * XboxInput: wired GIP driver (Xbox One / Series X|S USB-C & PowerA) as a
 * coordinated module inside USB_MULTI_HUB_X360.xex (retail kernel 17559 only).
 *
 * Adapted from bloxmaster0811/XboxInput (v1.4.2, GPL-3.0) with:
 * - Runtime usbd_class_driver registration & clean async endpoint teardown
 *   (supports unlimited hot-replugs across up to 4 wired pads simultaneously)
 * - Disjoint virtual XAM IDs (0x10000015 / 0xA7553962) serialized through
 *   HubXamBindDevice so it coexists cleanly with Xbox Wireless Adapter (xadapter)
 * - Lazy XInputd/XAM detour installation through UnifiedHooks
 * - Zero ObCreateSymbolicLink (ord 259) and zero CRT file I/O
 */
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include <xecore/xboxkrnl.h>

#include "gip_wired.h"
#include "hub_config.h"
#include "hub_coordinator.h"
#include "unified_hooks.h"
#include "usbd.h"
#include "xboxinput_module.h"

extern void HubDiagnosticsBootStage(const char* tag, uint32_t a, uint32_t b);
extern void HubDiagnosticsFlushNow(void);

#define XI_BARRIER() __asm__ __volatile__("lwsync" ::: "memory")

/* Kernel 17559 signatures (verified at init) */
#define K_DRIVER_LIST            0x801A8048u
#define K_USBD_TIMER_DPC         0x801721D0u
#define K_WGC_DRIVER             0x80172598u
#define K_XAM_INPUT_CALLBACKS    0x80189EA0u
#define K_UNRECOGNIZED           0x801A7FA0u
#define K_UNRECOGNIZED_COUNT     20

#define ADDR_XamUserBind         0x816D9060u
#define ORD_XInputdReadState     486u /* xboxkrnl.exe */
#define ORD_UsbdTitleDriverResetAllUnrecognizedPorts 890u /* xboxkrnl.exe */
#define ORD_XamInputSetState          402u /* xam.xex */
#define ORD_XamInputGetCapabilitiesEx 685u /* xam.xex */

#define XI_DRV_THREAD_FLAGS      (0x2u | ((1u << 2) << 24))
#define XI_DRV_THREAD_STACK      0x8000u
#define XI_THREAD_PRIORITY       9u
#define XI_KTHREAD_PRIORITY_BASE 0xC9u
#define XI_XAM_THREAD_FLAGS      (0x2u | ((1u << 4) << 24))
#define XI_XAM_THREAD_STACK      0x4000u

#define XI_STATUS_CANCELLED      0xC0000120u
#define XI_RX_RING_CAP           16
#define XI_CALL_RING             32u
#define XI_XAM_QUEUE             16u
#define XI_MAX_CONSEC_IN_ERRS    4u

#define XI_GUIDE_LONG_PRESS_MS   2000u
#define XI_GUIDE_DEBOUNCE_MS     700u
#define XI_FALLBACK_POWER_MS     1000u
#define XI_RESCAN_CTX_SIZE       0x1000u
#define XI_RESCAN_EVENT_OFF      0x1Cu

enum { XI_REQ_BIND = 1u, XI_REQ_UNBIND = 2u, XI_REQ_GUIDE = 3u };
enum {
  XI_CALL_IN_SUBMIT = 1u,
  XI_CALL_OUT_SUBMIT = 2u,
  XI_CALL_CTRL_SUBMIT = 3u,
  XI_CALL_RUN = 4u,
};

struct xi_xinput_gamepad {
  uint16_t buttons;
  uint8_t trigger_left;
  uint8_t trigger_right;
  int16_t stick_lx;
  int16_t stick_ly;
  int16_t stick_rx;
  int16_t stick_ry;
};

struct xi_rx_entry {
  uint8_t data[64];
  uint8_t len;
};

struct xi_xfer {
  struct usbd_transfer t;
  volatile uint32_t actual_length;
  uint32_t guard_pad[4];
};

typedef char xi_chk_xfer_t_off[offsetof(struct xi_xfer, t) == 0u ? 1 : -1];
typedef char xi_chk_xfer_act_off[
    offsetof(struct xi_xfer, actual_length) == 0x1Cu ? 1 : -1];
typedef char xi_chk_xfer_size[sizeof(struct xi_xfer) == 48u ? 1 : -1];

struct xi_slot {
  /* DMA buffers in their own cache lines (128B aligned on Xenon) */
  uint8_t in_buf[128] __attribute__((aligned(128)));
  uint8_t out_buf[128] __attribute__((aligned(128)));
  uint8_t ctrl_buf[128] __attribute__((aligned(128)));

  void* volatile node;
  void* volatile removing;
  const struct gip_wired_profile* profile;

  struct usbd_control_transfer ctrl_xfer;
  uint32_t ctrl_guard_pad[2];
  struct xi_xfer in_xfer;
  struct xi_xfer out_xfer;
  struct xi_xfer close_xfers[3];
  int32_t open_status[3]; /* 0: ctrl, 1: in, 2: out */
  uint32_t close_step;

  volatile uint32_t added;
  volatile uint32_t gone;
  volatile uint32_t out_inflight;
  volatile uint32_t ctrl_inflight;
  volatile uint32_t ctrl_done;
  uint32_t consecutive_in_errs;
  uint64_t in_backoff_until_ms;
  uint64_t attach_ms;
  uint64_t first_read_kick_ms;
  uint8_t audio_if_disable_queued;
  uint8_t audio_if_disabled;
  uint8_t in_started;
  uint8_t fallback_power_sent;
  uint8_t ep_in;
  uint8_t ep_out;
  uint8_t diag_attach_logged;
  uint8_t diag_bound_logged;
  uint8_t diag_input_logged;
  uint8_t diag_hook_logged;
  uint8_t diag_io_logged;
  uint8_t boot_sync_done;

  volatile uint32_t rx_usb_pkts;
  volatile uint32_t rx_in_errs;
  volatile uint32_t tx_usb_pkts;
  uint32_t rx_gip_frames;
  uint32_t last_rx_hdr;
  volatile uint32_t last_raw_in_len;
  volatile uint32_t tx_out_errs;
  volatile uint32_t last_in_status;
  volatile uint32_t last_out_status;

  struct xi_rx_entry rx_ring[XI_RX_RING_CAP];
  volatile uint32_t rx_head;
  volatile uint32_t rx_tail;

  struct gip_wired_session sess;

  volatile uint32_t xpad_active;
  volatile uint32_t bind_queued;
  volatile uint32_t bound;
  volatile uint32_t xam_pending;
  volatile uint32_t xam_registered;
  uint32_t context;
  uint32_t user_index;
  volatile uint32_t packet;
  struct xi_xinput_gamepad xstate;
  uint64_t guide_down_ms;
  uint64_t guide_sent_ms;

  volatile uint32_t rumble_pending;
  volatile uint16_t rumble_left_u16;
  volatile uint16_t rumble_right_u16;
};

typedef char xi_chk_in_buf[offsetof(struct xi_slot, in_buf) == 0u ? 1 : -1];
typedef char xi_chk_out_buf[offsetof(struct xi_slot, out_buf) == 128u ? 1 : -1];
typedef char xi_chk_ctrl_buf[offsetof(struct xi_slot, ctrl_buf) == 256u ? 1 : -1];
typedef char xi_chk_node_off[offsetof(struct xi_slot, node) == 384u ? 1 : -1];
typedef char xi_chk_slot_align[(sizeof(struct xi_slot) % 128u) == 0u ? 1 : -1];
typedef char xi_chk_in_out_gap[
    offsetof(struct xi_slot, out_xfer) >=
            offsetof(struct xi_slot, in_xfer) + 48u
        ? 1
        : -1];
typedef char xi_chk_out_close_gap[
    offsetof(struct xi_slot, close_xfers) >=
            offsetof(struct xi_slot, out_xfer) + 48u
        ? 1
        : -1];

struct xi_remove_diag {
  volatile uint32_t pending;
  uint32_t vid_pid;
  uint32_t ep_open;
  uint32_t rx_pkts;
  uint32_t tx_pkts;
  uint32_t gip_frames;
  uint32_t state_user;
  uint32_t last_rx_hdr;
  uint32_t in_errs;
};

#define XI_MATCH_DIAG_RING_CAP 16u
#define XI_MATCH_DIAG_MAX_LOGS 32u

enum {
  XI_MATCH_ERR_NO_SLOT = 7u,
  XI_MATCH_ERR_STOPPING = 8u,
};

struct xi_match_diag {
  volatile uint32_t ready;
  uint32_t call_idx;
  uint32_t vid_pid;      /* (vid_le << 16) | pid_le from devdesc[8..11] */
  uint32_t dev_info;     /* (devdesc[1]<<24)|(devdesc[4]<<16)|(devdesc[5]<<8)|devdesc[6] */
  uint32_t if_hdr0;      /* (ifdesc[0]<<24)|(ifdesc[1]<<16)|(ifdesc[2]<<8)|ifdesc[3] */
  uint32_t if_hdr1;      /* (ifdesc[4]<<24)|(ifdesc[5]<<16)|(ifdesc[6]<<8)|ifdesc[7] */
  uint32_t match_reason; /* (matched << 8) | reason */
  uint32_t flags_self;   /* g_xi_driver.flags */
};

struct xi_usbd_call {
  uint32_t op;
  int slot_idx;
  void* node;
  const void* arg;
  uint16_t len;
  void (*fn)(void*);
};

/* Thunks in src/asm/thunks.s */
void XiLinkDpc(struct kdpc360* dpc, void* context, void* arg1, void* arg2);
void XiCallDpc(struct kdpc360* dpc, void* context, void* arg1, void* arg2);
uint32_t XiMatch(const uint8_t* ifdesc, const uint8_t* devdesc,
                 struct usbd_class_driver* self);
void XiAddDevice(void* node);
void XiRemoveDevice(void* node);
long XiInDone(struct usbd_transfer* t, long status);
long XiOutDone(struct usbd_transfer* t, long status);
long XiCtrlDone(struct usbd_transfer* t, long status);
long XiCloseDone(struct usbd_transfer* t, long status);
uint32_t XiDriverThread(void* context);
uint32_t XiXamThread(void* context);
long XiReadStateHook(uint32_t ctx, uint32_t* packet,
                     struct xi_xinput_gamepad* out, int* unk);
uint32_t XiCapsExHook(uint32_t unk, uint32_t user, uint32_t flags, void* caps);
uint32_t XiSetStateHook(uint32_t user, uint32_t flags, void* state, uint8_t amp,
                        uint8_t freq, uint8_t off);

#define XI_BODY __attribute__((used, noinline))

static struct usbd_api g_xi_usbd;
static struct ke_dpc_api g_xi_dpc;
static struct usbd_class_driver g_xi_driver;
static struct kdpc360 g_xi_link_dpc;
static struct kdpc360 g_xi_call_dpc;
static void (*g_xi_reset_all_unrec)(void* ctx);

static struct xi_slot g_xi_slots[XI_MAX_SLOTS];
static struct xi_remove_diag g_xi_remove_diag[XI_MAX_SLOTS];
static volatile uint32_t g_xi_match_calls;
static struct xi_match_diag g_xi_match_diag[XI_MATCH_DIAG_RING_CAP];
static volatile uint32_t g_xi_match_diag_head;
static volatile uint32_t g_xi_match_diag_tail;
static const struct gip_wired_profile* g_xi_pending_profile;
static int g_xi_pending_slot = -1;

static struct xi_usbd_call g_xi_calls[XI_CALL_RING];
static volatile uint32_t g_xi_call_head;
static volatile uint32_t g_xi_call_tail;
static volatile uint32_t g_xi_drain_busy;

static int (*g_xi_xam_bind)(uint32_t controller_id, uint32_t context,
                            uint8_t category, int disconnect,
                            uint8_t* user_index);
static void (*g_xi_guide_cb)(uint32_t context, uint32_t zero1, uint32_t zero2);
struct xi_xam_q_item {
  volatile uint32_t word;
  volatile uint32_t ready;
};

static struct xi_xam_q_item g_xi_xam_queue[XI_XAM_QUEUE];
static volatile uint32_t g_xi_xam_head;
static volatile uint32_t g_xi_xam_tail;

static volatile uint32_t g_xi_started;
static volatile uint32_t g_xi_stop;
static volatile uint32_t g_xi_driver_linked;
static volatile uint32_t g_xi_driver_running;
static volatile uint32_t g_xi_xam_running;
static volatile uint32_t g_xi_hooks_ready;
static volatile uint32_t g_xi_on[3] = {1u, 1u, 1u};
static uint8_t* g_xi_rescan_ctx;

typedef long (*xi_read_state_t)(uint32_t ctx, uint32_t* packet,
                                struct xi_xinput_gamepad* out, int* unk);
typedef uint32_t (*xi_caps_ex_t)(uint32_t unk, uint32_t user, uint32_t flags,
                                 void* caps);
typedef uint32_t (*xi_set_state_t)(uint32_t user, uint32_t flags, void* state,
                                   uint8_t amp, uint8_t freq, uint8_t off);

static struct hub_detour g_xi_d_read;
static struct hub_detour g_xi_d_caps_ex;
static struct hub_detour g_xi_d_set;

static void xi_sleep_ms(unsigned int ms) {
  int64_t interval = -(int64_t)ms * 10000;
  KeDelayExecutionThread(0, 0, &interval);
}

static uint64_t xi_now_ms(void) {
  int64_t t = 0;
  KeQuerySystemTime(&t);
  return (uint64_t)t / 10000u;
}

static uint8_t* xi_current_kthread(void) {
  uint32_t pcr;
  __asm__ __volatile__("mr %0, 13" : "=r"(pcr));
  return *(uint8_t**)((uintptr_t)pcr + 0x100u);
}

static void xi_raise_priority(void) {
  uint8_t* kt = xi_current_kthread();
  if (!kt) return;
  KeSetBasePriorityThread(
      kt, (uint32_t)(XI_THREAD_PRIORITY - kt[XI_KTHREAD_PRIORITY_BASE]));
}

static uint16_t xi_swap16(uint16_t v) {
  return (uint16_t)((v << 8) | (v >> 8));
}

static void xi_dma_flush_invalidate(const void* ptr, uint32_t bytes) {
  if (!ptr || !bytes) return;
  uintptr_t start = (uintptr_t)ptr & ~(uintptr_t)127u;
  uintptr_t end = ((uintptr_t)ptr + bytes + 127u) & ~(uintptr_t)127u;
  for (uintptr_t a = start; a < end; a += 128u) {
    __asm__ __volatile__("dcbf 0, %0" :: "r"(a) : "memory");
  }
  __asm__ __volatile__("sync" ::: "memory");
}

static uint32_t xi_pack_vid_pid(const struct xi_slot* s) {
  if (!s || !s->profile) return 0u;
  return ((uint32_t)s->profile->vid << 16) | (uint32_t)s->profile->pid;
}

static uint32_t xi_pack_ep_open(const struct xi_slot* s) {
  uint32_t open_mask = 0u;
  if (s->open_status[0] >= 0 && s->ctrl_xfer.t.endpoint != 0u) open_mask |= 0x01u;
  if (s->open_status[1] >= 0 && s->in_xfer.t.endpoint != 0u) open_mask |= 0x02u;
  if (s->open_status[2] >= 0 && s->out_xfer.t.endpoint != 0u) open_mask |= 0x04u;
  return ((uint32_t)s->ep_in << 16) | ((uint32_t)s->ep_out << 8) | open_mask;
}

static uint32_t xi_pack_state_user(const struct xi_slot* s) {
  uint32_t state = 0u;
  if (s->added) state |= 0x01u;
  if (s->sess.handshake_ready) state |= 0x02u;
  if (s->sess.input_ready) state |= 0x04u;
  if (s->sess.status_connected) state |= 0x08u;
  if (s->bind_queued) state |= 0x10u;
  if (s->bound) state |= 0x20u;
  if (s->xpad_active) state |= 0x40u;
  if (s->gone) state |= 0x80u;
  return (state << 8) | (s->user_index & 0xFFu);
}

static void xi_log_slot_event(uint32_t stage, int slot_idx,
                              const struct xi_slot* s) {
  HubDiagnosticsXboxInput(stage, (uint32_t)slot_idx, xi_pack_vid_pid(s),
                          xi_pack_ep_open(s), s->rx_usb_pkts, s->tx_usb_pkts,
                          s->rx_gip_frames, xi_pack_state_user(s),
                          s->last_rx_hdr, s->rx_in_errs);
}

static void xi_flush_dcache(const void* ptr, uint32_t bytes) {
  if (!ptr || !bytes) return;
  uintptr_t start = (uintptr_t)ptr & ~(uintptr_t)127u;
  uintptr_t end = ((uintptr_t)ptr + bytes + 127u) & ~(uintptr_t)127u;
  for (uintptr_t a = start; a < end; a += 128u) {
    __asm__ __volatile__("dcbst 0, %0" :: "r"(a) : "memory");
  }
  __asm__ __volatile__("sync" ::: "memory");
}

static struct xi_slot* xi_slot_by_context(uint32_t ctx) {
  if (ctx < XI_CONTEXT_BASE || ctx >= XI_CONTEXT_BASE + XI_MAX_SLOTS) {
    return NULL;
  }
  struct xi_slot* s = &g_xi_slots[ctx - XI_CONTEXT_BASE];
  return (s->xpad_active && s->context == ctx) ? s : NULL;
}

static struct xi_slot* xi_slot_by_user(uint32_t user) {
  uint32_t idx = user & 0xFFu;
  if (idx == 0xFFu) {
    for (int i = 0; i < XI_MAX_SLOTS; ++i) {
      if (g_xi_slots[i].xpad_active) return &g_xi_slots[i];
    }
    return NULL;
  }
  for (int i = 0; i < XI_MAX_SLOTS; ++i) {
    if (g_xi_slots[i].xpad_active && g_xi_slots[i].user_index == idx) {
      return &g_xi_slots[i];
    }
  }
  return NULL;
}

/* ---- DPC transfer & call ring --------------------------------------------------------- */

static void xi_submit_in_on_dpc(struct xi_slot* s) {
  if (!s || !s->node || s->gone || g_xi_stop) return;
  if (s->in_xfer.t.endpoint == 0u) return;
  memset(s->in_buf, 0, sizeof(s->in_buf));
  xi_dma_flush_invalidate(s->in_buf, sizeof(s->in_buf));
  s->in_xfer.actual_length = 0u;
  s->in_xfer.t.buffer = s->in_buf;
  s->in_xfer.t.length = 64u;
  s->in_xfer.t.flags = 1u;
  s->in_xfer.t.callback = (void*)XiInDone;
  s->in_xfer.t.saved_endpoint = s->in_xfer.t.endpoint;
  XI_BARRIER();
  g_xi_usbd.queue_async_transfer(s->node, &s->in_xfer.t);
}

static void xi_drain_calls_on_dpc(void) {
  if (g_xi_drain_busy) return;
  g_xi_drain_busy = 1u;
  XI_BARRIER();
  while (g_xi_call_tail != g_xi_call_head) {
    struct xi_usbd_call* c = &g_xi_calls[g_xi_call_tail % XI_CALL_RING];
    XI_BARRIER();
    switch (c->op) {
      case XI_CALL_IN_SUBMIT: {
        struct xi_slot* s =
            (c->slot_idx >= 0 && c->slot_idx < XI_MAX_SLOTS)
                ? &g_xi_slots[c->slot_idx]
                : NULL;
        if (s && s->node == c->node && !s->gone && !g_xi_stop) {
          xi_submit_in_on_dpc(s);
        }
        break;
      }
      case XI_CALL_OUT_SUBMIT: {
        struct xi_slot* s =
            (c->slot_idx >= 0 && c->slot_idx < XI_MAX_SLOTS)
                ? &g_xi_slots[c->slot_idx]
                : NULL;
        if (s && s->node == c->node && !s->gone && !g_xi_stop) {
          if (s->out_xfer.t.endpoint == 0u) {
            s->tx_out_errs++;
            s->out_inflight = 0u;
            break;
          }
          xi_dma_flush_invalidate(s->out_buf, sizeof(s->out_buf));
          s->out_xfer.actual_length = 0u;
          s->out_xfer.t.buffer = s->out_buf;
          s->out_xfer.t.length = c->len;
          s->out_xfer.t.flags = 1u;
          s->out_xfer.t.callback = (void*)XiOutDone;
          s->out_xfer.t.saved_endpoint = s->out_xfer.t.endpoint;
          XI_BARRIER();
          g_xi_usbd.queue_async_transfer(s->node, &s->out_xfer.t);
        } else if (s) {
          s->out_inflight = 0u;
        }
        break;
      }
      case XI_CALL_CTRL_SUBMIT: {
        struct xi_slot* s =
            (c->slot_idx >= 0 && c->slot_idx < XI_MAX_SLOTS)
                ? &g_xi_slots[c->slot_idx]
                : NULL;
        if (s && s->node == c->node && !s->gone && !g_xi_stop) {
          if (s->ctrl_xfer.t.endpoint == 0u) {
            s->ctrl_inflight = 0u;
            s->ctrl_done = 1u;
            break;
          }
          s->ctrl_xfer.request_type = 0x01u; /* host-to-dev, standard, if */
          s->ctrl_xfer.request = 0x0Bu;      /* SET_INTERFACE */
          s->ctrl_xfer.value = xi_swap16(0u);
          s->ctrl_xfer.index = xi_swap16(1u);
          s->ctrl_xfer.length = xi_swap16(0u);
          s->ctrl_xfer.t.buffer = NULL;
          s->ctrl_xfer.t.length = 0u;
          s->ctrl_xfer.t.flags = 1u;
          s->ctrl_xfer.t.callback = (void*)XiCtrlDone;
          s->ctrl_xfer.t.saved_endpoint = s->ctrl_xfer.t.endpoint;
          XI_BARRIER();
          g_xi_usbd.queue_async_transfer(s->node, &s->ctrl_xfer);
        } else if (s) {
          s->ctrl_inflight = 0u;
          s->ctrl_done = 1u;
        }
        break;
      }
      case XI_CALL_RUN:
        if (c->fn) c->fn((void*)c->arg);
        break;
    }
    XI_BARRIER();
    g_xi_call_tail++;
  }
  XI_BARRIER();
  g_xi_drain_busy = 0u;
}

XI_BODY void XiCallDpcC(struct kdpc360* dpc, void* context, void* arg1,
                        void* arg2) {
  (void)dpc;
  (void)context;
  (void)arg1;
  (void)arg2;
  xi_drain_calls_on_dpc();
}

static int xi_post_call(uint32_t op, int slot_idx, void* node, const void* arg,
                        uint16_t len, void (*fn)(void*)) {
  if (g_xi_call_head - g_xi_call_tail >= XI_CALL_RING) return 0;
  struct xi_usbd_call* c = &g_xi_calls[g_xi_call_head % XI_CALL_RING];
  c->op = op;
  c->slot_idx = slot_idx;
  c->node = node;
  c->arg = arg;
  c->len = len;
  c->fn = fn;
  XI_BARRIER();
  g_xi_call_head++;
  g_xi_dpc.insert(&g_xi_call_dpc, 0, 0);
  return 1;
}

static int xi_usbd_run(void (*fn)(void*), void* arg) {
  for (int i = 0; i < 100 && g_xi_call_head - g_xi_call_tail >= XI_CALL_RING;
       ++i) {
    xi_sleep_ms(1);
  }
  return xi_post_call(XI_CALL_RUN, -1, NULL, arg, 0u, fn);
}

static struct xi_slot* xi_slot_from_xfer(const struct usbd_transfer* t,
                                         size_t offset_in_slot) {
  uintptr_t addr = (uintptr_t)t;
  for (int i = 0; i < XI_MAX_SLOTS; ++i) {
    if (addr == (uintptr_t)&g_xi_slots[i] + offset_in_slot) {
      return &g_xi_slots[i];
    }
  }
  return NULL;
}

XI_BODY long XiInDoneC(struct usbd_transfer* t, long status) {
  struct xi_slot* s = xi_slot_from_xfer(t, offsetof(struct xi_slot, in_xfer.t));
  if (s && !s->gone) {
    s->last_in_status = (uint32_t)status;
    s->last_raw_in_len =
        ((t->length & 0xFFu) << 8) | (s->in_xfer.actual_length & 0xFFu);
    if (status >= 0) {
      s->consecutive_in_errs = 0u;
      s->rx_usb_pkts++;
      xi_dma_flush_invalidate(s->in_buf, sizeof(s->in_buf));
      if ((s->rx_head - s->rx_tail) < XI_RX_RING_CAP) {
        struct xi_rx_entry* e = &s->rx_ring[s->rx_head % XI_RX_RING_CAP];
        memcpy(e->data, s->in_buf, 64u);
        e->len = 64u;
        XI_BARRIER();
        s->rx_head++;
      }
    } else if ((uint32_t)status != XI_STATUS_CANCELLED) {
      s->consecutive_in_errs++;
      s->rx_in_errs++;
    }

    if ((uint32_t)status != XI_STATUS_CANCELLED && s->node && !s->gone &&
        !g_xi_stop && s->consecutive_in_errs < XI_MAX_CONSEC_IN_ERRS) {
      xi_submit_in_on_dpc(s);
    }
  }
  xi_drain_calls_on_dpc();
  return 0;
}

XI_BODY long XiOutDoneC(struct usbd_transfer* t, long status) {
  struct xi_slot* s = xi_slot_from_xfer(t, offsetof(struct xi_slot, out_xfer.t));
  if (s) {
    s->last_out_status = (uint32_t)status;
    if (status < 0) {
      s->tx_out_errs++;
    }
    XI_BARRIER();
    s->out_inflight = 0u;
  }
  xi_drain_calls_on_dpc();
  return 0;
}

XI_BODY long XiCtrlDoneC(struct usbd_transfer* t, long status) {
  (void)status;
  struct xi_slot* s =
      xi_slot_from_xfer(t, offsetof(struct xi_slot, ctrl_xfer.t));
  if (s) {
    XI_BARRIER();
    s->ctrl_inflight = 0u;
    s->ctrl_done = 1u;
  }
  xi_drain_calls_on_dpc();
  return 0;
}

/* ---- USB class driver callbacks (Usbd DPC) -------------------------------------------- */

XI_BODY void XiLinkDpcC(struct kdpc360* dpc, void* context, void* arg1,
                        void* arg2) {
  struct usbd_class_driver* head = (struct usbd_class_driver*)K_DRIVER_LIST;
  (void)dpc;
  (void)context;
  (void)arg1;
  (void)arg2;
  if (g_xi_driver_linked) return;
  g_xi_driver.flink = head->flink;
  g_xi_driver.blink = head;
  XI_BARRIER();
  head->flink->blink = &g_xi_driver;
  head->flink = &g_xi_driver;
  XI_BARRIER();
  g_xi_driver_linked = 1u;
}

static void unlink_xi_driver(void* arg) {
  (void)arg;
  if (!g_xi_driver_linked) return;
  if (g_xi_driver.blink && g_xi_driver.flink) {
    g_xi_driver.blink->flink = g_xi_driver.flink;
    g_xi_driver.flink->blink = g_xi_driver.blink;
    XI_BARRIER();
  }
  g_xi_driver.flink = NULL;
  g_xi_driver.blink = NULL;
  g_xi_driver_linked = 0u;
}

static void xi_record_match_diag(uint32_t call_idx, const uint8_t* ifdesc,
                                 const uint8_t* devdesc, uint32_t matched,
                                 uint32_t reason, uint32_t flags_self) {
  for (;;) {
    uint32_t head =
        __atomic_load_n(&g_xi_match_diag_head, __ATOMIC_RELAXED);
    uint32_t tail =
        __atomic_load_n(&g_xi_match_diag_tail, __ATOMIC_ACQUIRE);
    if (head >= XI_MATCH_DIAG_MAX_LOGS ||
        (head - tail) >= XI_MATCH_DIAG_RING_CAP) {
      return;
    }
    if (__atomic_compare_exchange_n(&g_xi_match_diag_head, &head, head + 1u, 0,
                                    __ATOMIC_ACQ_REL, __ATOMIC_RELAXED)) {
      struct xi_match_diag* e =
          &g_xi_match_diag[head % XI_MATCH_DIAG_RING_CAP];
      uint32_t vid_pid = 0u;
      uint32_t dev_info = 0u;
      uint32_t if_hdr0 = 0u;
      uint32_t if_hdr1 = 0u;
      if (devdesc) {
        uint32_t vid =
            (uint32_t)devdesc[8] | ((uint32_t)devdesc[9] << 8);
        uint32_t pid =
            (uint32_t)devdesc[10] | ((uint32_t)devdesc[11] << 8);
        vid_pid = (vid << 16) | pid;
        dev_info = ((uint32_t)devdesc[1] << 24) |
                   ((uint32_t)devdesc[4] << 16) |
                   ((uint32_t)devdesc[5] << 8) | (uint32_t)devdesc[6];
      }
      if (ifdesc) {
        if_hdr0 = ((uint32_t)ifdesc[0] << 24) |
                  ((uint32_t)ifdesc[1] << 16) |
                  ((uint32_t)ifdesc[2] << 8) | (uint32_t)ifdesc[3];
        if_hdr1 = ((uint32_t)ifdesc[4] << 24) |
                  ((uint32_t)ifdesc[5] << 16) |
                  ((uint32_t)ifdesc[6] << 8) | (uint32_t)ifdesc[7];
      }
      e->call_idx = call_idx;
      e->vid_pid = vid_pid;
      e->dev_info = dev_info;
      e->if_hdr0 = if_hdr0;
      e->if_hdr1 = if_hdr1;
      e->match_reason = ((matched & 0xFFu) << 8) | (reason & 0xFFu);
      e->flags_self = flags_self;
      XI_BARRIER();
      __atomic_store_n(&e->ready, 1u, __ATOMIC_RELEASE);
      return;
    }
  }
}

XI_BODY uint32_t XiMatchC(const uint8_t* ifdesc, const uint8_t* devdesc,
                          struct usbd_class_driver* self) {
  uint32_t call_idx =
      __atomic_add_fetch(&g_xi_match_calls, 1u, __ATOMIC_RELAXED);
  uint32_t flags_self = self ? self->flags : g_xi_driver.flags;
  g_xi_pending_profile = NULL;
  g_xi_pending_slot = -1;
  if (g_xi_stop) {
    xi_record_match_diag(call_idx, ifdesc, devdesc, 0u, XI_MATCH_ERR_STOPPING,
                         flags_self);
    return 0u;
  }

  uint8_t reason = 0u;
  const struct gip_wired_profile* prof =
      GipWiredMatchDescriptorEx(ifdesc, devdesc, &reason);
  if (!prof) {
    xi_record_match_diag(call_idx, ifdesc, devdesc, 0u, (uint32_t)reason,
                         flags_self);
    return 0u;
  }

  for (int i = 0; i < XI_MAX_SLOTS; ++i) {
    if (!g_xi_slots[i].node && !g_xi_slots[i].removing &&
        !g_xi_slots[i].added &&
        !__atomic_load_n(&g_xi_slots[i].xam_pending, __ATOMIC_ACQUIRE) &&
        !__atomic_load_n(&g_xi_slots[i].xam_registered, __ATOMIC_ACQUIRE)) {
      g_xi_pending_profile = prof;
      g_xi_pending_slot = i;
      XI_BARRIER();
      xi_record_match_diag(call_idx, ifdesc, devdesc, 1u, (uint32_t)GIP_MATCH_OK,
                           flags_self);
      return 1u;
    }
  }
  xi_record_match_diag(call_idx, ifdesc, devdesc, 0u, XI_MATCH_ERR_NO_SLOT,
                       flags_self);
  return 0u;
}

XI_BODY void XiAddDeviceC(void* node) {
  int slot_idx = g_xi_pending_slot;
  const struct gip_wired_profile* prof = g_xi_pending_profile;
  g_xi_pending_slot = -1;
  g_xi_pending_profile = NULL;

  if (slot_idx < 0 || slot_idx >= XI_MAX_SLOTS || !prof || g_xi_stop) {
    g_xi_usbd.add_device_complete(node, -1);
    return;
  }

  struct xi_slot* s = &g_xi_slots[slot_idx];
  memset(s, 0, sizeof(*s));
  s->profile = prof;
  s->ep_in = prof->ep_in;
  s->ep_out = prof->ep_out;
  s->user_index = 0xFFu;
  g_xi_usbd.add_device_complete(node, 0);

  s->open_status[0] = g_xi_usbd.open_default_endpoint(node, &s->ctrl_xfer);
  s->open_status[1] = g_xi_usbd.open_endpoint(
      node, USBD_TYPE_INTERRUPT, s->ep_in, 64, 4, &s->in_xfer.t);
  s->open_status[2] = g_xi_usbd.open_endpoint(
      node, USBD_TYPE_INTERRUPT, s->ep_out, 64, 4, &s->out_xfer.t);

  /* If both preferred endpoints failed, try the alternate GIP pair once. */
  if (s->open_status[1] < 0 && s->open_status[2] < 0) {
    uint8_t alt_in = (s->ep_in == 0x82u) ? 0x81u : 0x82u;
    uint8_t alt_out = (s->ep_out == 0x02u) ? 0x01u : 0x02u;
    int32_t st_in = g_xi_usbd.open_endpoint(
        node, USBD_TYPE_INTERRUPT, alt_in, 64, 4, &s->in_xfer.t);
    int32_t st_out = g_xi_usbd.open_endpoint(
        node, USBD_TYPE_INTERRUPT, alt_out, 64, 4, &s->out_xfer.t);
    if (st_in >= 0 || st_out >= 0) {
      s->ep_in = alt_in;
      s->ep_out = alt_out;
      s->open_status[1] = st_in;
      s->open_status[2] = st_out;
    }
  }

  if (s->open_status[0] < 0 || s->open_status[1] < 0 || s->open_status[2] < 0 ||
      s->ctrl_xfer.t.endpoint == 0u || s->in_xfer.t.endpoint == 0u ||
      s->out_xfer.t.endpoint == 0u) {
    s->gone = 1u;
  }

  GipWiredSessionInit(&s->sess, prof);
  s->attach_ms = xi_now_ms();
  s->context = XI_CONTEXT_BASE + (uint32_t)slot_idx;
  s->node = node;
  XI_BARRIER();
  s->added = 1u;
}

static void xi_close_next(struct xi_slot* s) {
  void* node = s->removing;
  if (!node) return;
  for (;;) {
    uint32_t step = s->close_step++;
    if (step < 2u) {
      int which = (step == 0u) ? 2 : 1; /* close OUT, then IN */
      struct usbd_transfer* x = (which == 2) ? &s->out_xfer.t : &s->in_xfer.t;
      if (s->open_status[which] < 0 || x->endpoint == 0u) continue;
      memset(&s->close_xfers[step], 0, sizeof(s->close_xfers[step]));
      struct usbd_transfer* c = &s->close_xfers[step].t;
      c->saved_endpoint = x->endpoint;
      c->callback = (void*)XiCloseDone;
      g_xi_usbd.queue_close_endpoint(node, c);
      return;
    }
    if (step == 2u) {
      if (s->open_status[0] < 0 || s->ctrl_xfer.t.endpoint == 0u) continue;
      memset(&s->close_xfers[step], 0, sizeof(s->close_xfers[step]));
      struct usbd_transfer* c = &s->close_xfers[step].t;
      c->saved_endpoint = s->ctrl_xfer.t.endpoint;
      c->callback = (void*)XiCloseDone;
      g_xi_usbd.queue_close_default_endpoint(node, c);
      return;
    }
    s->removing = NULL;
    s->added = 0u;
    XI_BARRIER();
    g_xi_usbd.remove_device_complete(node);
    return;
  }
}

XI_BODY long XiCloseDoneC(struct usbd_transfer* t, long status) {
  (void)status;
  for (int i = 0; i < XI_MAX_SLOTS; ++i) {
    struct xi_slot* s = &g_xi_slots[i];
    if (!s->removing) continue;
    for (int k = 0; k < 3; ++k) {
      if (t == &s->close_xfers[k].t) {
        xi_close_next(s);
        return 0;
      }
    }
  }
  return 0;
}

static int xi_xam_request(uint32_t req, int slot_idx) {
  if (slot_idx < 0 || slot_idx >= XI_MAX_SLOTS) return 0;
  for (;;) {
    if (!g_xi_xam_running) return 0;
    uint32_t head = __atomic_load_n(&g_xi_xam_head, __ATOMIC_RELAXED);
    uint32_t tail = __atomic_load_n(&g_xi_xam_tail, __ATOMIC_ACQUIRE);
    if (head - tail >= XI_XAM_QUEUE) return 0;
    if (__atomic_compare_exchange_n(&g_xi_xam_head, &head, head + 1u, 0,
                                    __ATOMIC_ACQ_REL, __ATOMIC_RELAXED)) {
      __atomic_add_fetch(&g_xi_slots[slot_idx].xam_pending, 1u,
                         __ATOMIC_SEQ_CST);
      struct xi_xam_q_item* item = &g_xi_xam_queue[head % XI_XAM_QUEUE];
      item->word = (req << 8) | (uint32_t)(slot_idx & 3);
      XI_BARRIER();
      __atomic_store_n(&item->ready, 1u, __ATOMIC_RELEASE);
      return 1;
    }
  }
}

XI_BODY void XiRemoveDeviceC(void* node) {
  struct xi_slot* target = NULL;
  int slot_idx = -1;
  for (int i = 0; i < XI_MAX_SLOTS; ++i) {
    if (g_xi_slots[i].node == node) {
      target = &g_xi_slots[i];
      slot_idx = i;
      break;
    }
  }
  if (!target) {
    g_xi_usbd.remove_device_complete(node);
    return;
  }

  target->gone = 1u;
  target->xpad_active = 0u;
  {
    struct xi_remove_diag* rd = &g_xi_remove_diag[slot_idx];
    rd->vid_pid = xi_pack_vid_pid(target);
    rd->ep_open = xi_pack_ep_open(target);
    rd->rx_pkts = target->rx_usb_pkts;
    rd->tx_pkts = target->tx_usb_pkts;
    rd->gip_frames = target->rx_gip_frames;
    rd->state_user = xi_pack_state_user(target);
    rd->last_rx_hdr = target->last_rx_hdr;
    rd->in_errs = target->rx_in_errs;
    XI_BARRIER();
    __atomic_store_n(&rd->pending, 1u, __ATOMIC_RELEASE);
  }
  target->node = NULL;
  target->removing = node;
  target->close_step = 0u;
  XI_BARRIER();
  if (target->bound || target->bind_queued || target->xam_registered) {
    target->bound = 0u;
    target->bind_queued = 0u;
    xi_xam_request(XI_REQ_UNBIND, slot_idx);
  }
  xi_close_next(target);
}

/* ---- XInput / XAM hooks (called via NV64 thunks + UnifiedHooks) --------------------- */

XI_BODY long XiReadStateHookC(uint32_t ctx, uint32_t* packet,
                              struct xi_xinput_gamepad* out, int* unk) {
  struct xi_slot* s = xi_slot_by_context(ctx);
  if (!s || !g_xi_on[0] || !g_xi_d_read.trampoline) {
    return ((xi_read_state_t)g_xi_d_read.trampoline)(ctx, packet, out, unk);
  }
  if (!out) return ERROR_INVALID_PARAMETER;
  XI_BARRIER();
  *out = s->xstate;
  if (packet) *packet = ++s->packet;
  if (unk) *unk = 0;
  return ERROR_SUCCESS;
}

XI_BODY uint32_t XiCapsExHookC(uint32_t unk, uint32_t user, uint32_t flags,
                               void* caps) {
  uint32_t status =
      ((xi_caps_ex_t)g_xi_d_caps_ex.trampoline)(unk, user, flags, caps);
  if (status != ERROR_DEVICE_NOT_CONNECTED || !caps || !g_xi_on[1]) {
    return status;
  }
  struct xi_slot* s = xi_slot_by_user(user);
  if (!s) return status;
  uint8_t* c = (uint8_t*)caps;
  memset(c, 0, 20u);
  c[0] = 1u; /* XINPUT_DEVTYPE_GAMEPAD */
  c[1] = 1u; /* XINPUT_DEVSUBTYPE_GAMEPAD */
  return ERROR_SUCCESS;
}

XI_BODY uint32_t XiSetStateHookC(uint32_t user, uint32_t flags, void* state,
                                 uint8_t amp, uint8_t freq, uint8_t off) {
  uint32_t status =
      ((xi_set_state_t)g_xi_d_set.trampoline)(user, flags, state, amp, freq,
                                              off);
  if (!g_xi_on[2]) return status;
  struct xi_slot* s = xi_slot_by_user(user);
  if (!s) return status;
  if (state) {
    const uint8_t* vib = (const uint8_t*)state;
    uint16_t left = (uint16_t)(((uint16_t)vib[0] << 8) | vib[1]);
    uint16_t right = (uint16_t)(((uint16_t)vib[2] << 8) | vib[3]);
    s->rumble_left_u16 = left;
    s->rumble_right_u16 = right;
    XI_BARRIER();
    s->rumble_pending = 1u;
  }
  return ERROR_SUCCESS;
}

/* ---- XAM worker thread (bind / unbind / Guide) ---------------------------------------- */

static void xi_do_bind(int slot_idx) {
  struct xi_slot* s = &g_xi_slots[slot_idx];
  if (!s->bind_queued || s->gone || !s->node || !g_xi_xam_bind) return;
  uint8_t user = 0xFFu;
  HubXamBindDevice(g_xi_xam_bind, XI_CONTROLLER_ID_BASE + (uint32_t)slot_idx,
                   XI_CONTEXT_BASE + (uint32_t)slot_idx, 0u, 0, &user);
  XI_BARRIER();
  if (s->gone || !s->node) {
    HubXamBindDevice(g_xi_xam_bind, XI_CONTROLLER_ID_BASE + (uint32_t)slot_idx,
                     XI_CONTEXT_BASE + (uint32_t)slot_idx, 0u, 1, NULL);
    s->xam_registered = 0u;
    s->bound = 0u;
    s->bind_queued = 0u;
    s->xpad_active = 0u;
    XI_BARRIER();
    return;
  }
  s->user_index = (user == 0xFFu) ? 0u : (uint32_t)user;
  s->context = XI_CONTEXT_BASE + (uint32_t)slot_idx;
  s->xam_registered = 1u;
  s->bound = 1u;
  XI_BARRIER();
  s->xpad_active = 1u;
}

static void xi_do_unbind(int slot_idx) {
  struct xi_slot* s = &g_xi_slots[slot_idx];
  if (s->xam_registered && g_xi_xam_bind) {
    HubXamBindDevice(g_xi_xam_bind, XI_CONTROLLER_ID_BASE + (uint32_t)slot_idx,
                     XI_CONTEXT_BASE + (uint32_t)slot_idx, 0u, 1, NULL);
  }
  XI_BARRIER();
  s->xpad_active = 0u;
  s->bound = 0u;
  s->bind_queued = 0u;
  s->xam_registered = 0u;
  XI_BARRIER();
}

static void xi_dec_xam_pending(int slot_idx) {
  if (slot_idx < 0 || slot_idx >= XI_MAX_SLOTS) return;
  uint32_t cur =
      __atomic_load_n(&g_xi_slots[slot_idx].xam_pending, __ATOMIC_RELAXED);
  while (cur > 0u &&
         !__atomic_compare_exchange_n(&g_xi_slots[slot_idx].xam_pending, &cur,
                                      cur - 1u, 0, __ATOMIC_SEQ_CST,
                                      __ATOMIC_RELAXED)) {
  }
}

XI_BODY uint32_t XiXamThreadC(void* context) {
  (void)context;
  g_xi_xam_running = 1u;
  while (!g_xi_stop && !HubIsUnloading()) {
    while (g_xi_xam_tail !=
           __atomic_load_n(&g_xi_xam_head, __ATOMIC_ACQUIRE)) {
      struct xi_xam_q_item* item =
          &g_xi_xam_queue[g_xi_xam_tail % XI_XAM_QUEUE];
      if (!__atomic_load_n(&item->ready, __ATOMIC_ACQUIRE)) break;
      uint32_t r = item->word;
      int slot = (int)(r & 3u);
      uint32_t op = r >> 8;
      __atomic_store_n(&item->ready, 0u, __ATOMIC_RELEASE);
      __atomic_store_n(&g_xi_xam_tail, g_xi_xam_tail + 1u, __ATOMIC_RELEASE);
      if (op == XI_REQ_BIND) {
        xi_do_bind(slot);
      } else if (op == XI_REQ_UNBIND) {
        xi_do_unbind(slot);
      } else if (op == XI_REQ_GUIDE && g_xi_guide_cb) {
        g_xi_guide_cb(XI_CONTEXT_BASE + (uint32_t)slot, 0u, 0u);
      }
      xi_dec_xam_pending(slot);
    }
    xi_sleep_ms(10u);
  }
  g_xi_xam_running = 0u;
  XI_BARRIER();
  ExTerminateThread(0);
  return 0u;
}

static int xi_ensure_hooks_installed(void) {
  if (g_xi_hooks_ready) return 1;
  HANDLE krnl = NULL;
  HANDLE xam = NULL;
  if (XexGetModuleHandle("xboxkrnl.exe", &krnl) < 0 || !krnl ||
      XexGetModuleHandle("xam.xex", &xam) < 0 || !xam) {
    return 0;
  }

  void* fn_read = NULL;
  void* fn_caps_ex = NULL;
  void* fn_set = NULL;
  XexGetProcedureAddress(krnl, ORD_XInputdReadState, &fn_read);
  XexGetProcedureAddress(xam, ORD_XamInputGetCapabilitiesEx, &fn_caps_ex);
  XexGetProcedureAddress(xam, ORD_XamInputSetState, &fn_set);
  if (!fn_read || !fn_caps_ex || !fn_set) return 0;

  /* Verify 17559 XamUserBindDeviceCallback prologue */
  volatile uint32_t* bind = (volatile uint32_t*)(uintptr_t)ADDR_XamUserBind;
  if (bind[0] != 0x7C8B2378u || bind[1] != 0x7CA42B78u) return 0;
  g_xi_xam_bind = (int (*)(uint32_t, uint32_t, uint8_t, int, uint8_t*))bind;

  uint32_t* cb = (uint32_t*)(uintptr_t)K_XAM_INPUT_CALLBACKS;
  if (cb[4] == ADDR_XamUserBind && (cb[3] >> 24) == 0x81u) {
    g_xi_guide_cb = (void (*)(uint32_t, uint32_t, uint32_t))(uintptr_t)cb[3];
  }

  if (!g_xi_xam_running) {
    HANDLE xam_thread = NULL;
    uint32_t tid = 0u;
    if (ExCreateThread(&xam_thread, XI_XAM_THREAD_STACK, &tid, 0,
                       (void*)XiXamThread, 0, XI_XAM_THREAD_FLAGS) >= 0 &&
        xam_thread) {
      NtClose(xam_thread);
    } else {
      return 0;
    }
    for (int w = 0; w < 50 && !g_xi_xam_running && !g_xi_stop; ++w) {
      xi_sleep_ms(5u);
    }
  }

  if (HubDetourInstall(&g_xi_d_read, "XiReadState", fn_read,
                       (const void*)XiReadStateHook) != 0) {
    return 0;
  }
  if (HubDetourInstall(&g_xi_d_caps_ex, "XiCapsEx", fn_caps_ex,
                       (const void*)XiCapsExHook) != 0) {
    HubDetourRemove(&g_xi_d_read);
    return 0;
  }
  if (HubDetourInstall(&g_xi_d_set, "XiSetState", fn_set,
                       (const void*)XiSetStateHook) != 0) {
    HubDetourRemove(&g_xi_d_caps_ex);
    HubDetourRemove(&g_xi_d_read);
    return 0;
  }

  g_xi_on[0] = g_xi_on[1] = g_xi_on[2] = 1u;
  g_xi_hooks_ready = 1u;
  return 1;
}

/* ---- Boot unrecognized rescan fallback when EnableUsbAudio=0 ------------------------- */

static uint32_t xi_count_unrec_devices(void) {
  uint32_t count = 0u;
  for (int i = 0; i < K_UNRECOGNIZED_COUNT; ++i) {
    void* node = *(void* volatile*)(uintptr_t)(K_UNRECOGNIZED + (uint32_t)i * 8u);
    uint32_t mask =
        *(volatile uint32_t*)(uintptr_t)(K_UNRECOGNIZED + (uint32_t)i * 8u + 4u);
    if (node && mask) ++count;
  }
  return count;
}

static int xi_has_any_unrec_device(void) {
  return xi_count_unrec_devices() != 0u ? 1 : 0;
}

static int xi_any_slot_claimed(void) {
  for (int i = 0; i < XI_MAX_SLOTS; ++i) {
    if (g_xi_slots[i].added || g_xi_slots[i].node) return 1;
  }
  return 0;
}

static void xi_rescan_on_dpc(void* ctx) {
  if (g_xi_reset_all_unrec && ctx) g_xi_reset_all_unrec(ctx);
}

static void xi_try_boot_unrec_rescan(void) {
  if (HubConfigGet()->enable_usb_audio) return;
  if (HubDidBootUnrecRescanComplete() || xi_any_slot_claimed()) return;
  if (!g_xi_reset_all_unrec || !xi_has_any_unrec_device()) return;

  if (!g_xi_rescan_ctx) {
    void* raw = ExAllocatePool(XI_RESCAN_CTX_SIZE + 0x1000u);
    if (!raw) return;
    g_xi_rescan_ctx =
        (uint8_t*)(((uintptr_t)raw + 0xFFFu) & ~(uintptr_t)0xFFFu);
  }

  HubBootUsbLock();
  if (!HubDidBootUnrecRescanComplete() && !xi_any_slot_claimed() &&
      !g_xi_stop && !HubIsUnloading()) {
    memset(g_xi_rescan_ctx, 0, XI_RESCAN_CTX_SIZE);
    KeInitializeEvent((KEVENT*)(void*)(g_xi_rescan_ctx + XI_RESCAN_EVENT_OFF),
                      0, 0);
    xi_flush_dcache(g_xi_rescan_ctx, XI_RESCAN_CTX_SIZE);
    XI_BARRIER();
    if (xi_usbd_run(xi_rescan_on_dpc, g_xi_rescan_ctx)) {
      volatile int32_t* done =
          (volatile int32_t*)(g_xi_rescan_ctx + XI_RESCAN_EVENT_OFF + 4u);
      for (uint32_t waited = 0u;
           waited < 8000u && !g_xi_stop && !HubIsUnloading(); waited += 50u) {
        XI_BARRIER();
        if (*done) {
          HubNoteBootUnrecRescanCompleted();
          break;
        }
        xi_sleep_ms(50u);
      }
    }
  }
  HubBootUsbUnlock();
}

/* ---- Driver polling loop -------------------------------------------------------------- */

static void xi_update_slot_gamepad(int slot_idx, struct xi_slot* s,
                                   uint64_t now_ms) {
  struct xi_xinput_gamepad next_state;
  next_state.buttons = s->sess.gamepad.buttons;
  next_state.trigger_left = s->sess.gamepad.trigger_left;
  next_state.trigger_right = s->sess.gamepad.trigger_right;
  next_state.stick_lx = s->sess.gamepad.stick_lx;
  next_state.stick_ly = s->sess.gamepad.stick_ly;
  next_state.stick_rx = s->sess.gamepad.stick_rx;
  next_state.stick_ry = s->sess.gamepad.stick_ry;
  s->xstate = next_state;
  XI_BARRIER();

  if (s->sess.guide_pressed) {
    if (s->guide_down_ms == 0u) s->guide_down_ms = now_ms ? now_ms : 1u;
  } else if (s->guide_down_ms != 0u) {
    uint64_t held = now_ms - s->guide_down_ms;
    s->guide_down_ms = 0u;
    if (held < XI_GUIDE_LONG_PRESS_MS && g_xi_guide_cb &&
        (now_ms - s->guide_sent_ms) >= XI_GUIDE_DEBOUNCE_MS) {
      s->guide_sent_ms = now_ms ? now_ms : 1u;
      xi_xam_request(XI_REQ_GUIDE, slot_idx);
    }
  }
}

XI_BODY uint32_t XiDriverThreadC(void* context) {
  (void)context;
  g_xi_driver_running = 1u;

  while (!g_xi_stop && !HubIsUnloading() && !HubIsBootStorageSettled()) {
    xi_sleep_ms(50u);
  }
  if (!g_xi_stop && !HubIsUnloading()) {
    xi_raise_priority();
    for (int w = 0;
         w < 20 && !g_xi_driver_linked && !g_xi_stop && !HubIsUnloading();
         ++w) {
      xi_sleep_ms(10u);
    }
    if (!g_xi_stop && !HubIsUnloading()) {
      uint32_t linked = g_xi_driver_linked ? 1u : 0u;
      struct usbd_class_driver* head =
          (struct usbd_class_driver*)(uintptr_t)K_DRIVER_LIST;
      void* head_flink = *(void* volatile*)&head->flink;
      uint32_t is_head = (head_flink == (const void*)&g_xi_driver) ? 1u : 0u;
      uint32_t unrec_cnt = xi_count_unrec_devices();
      uint32_t calls_now =
          __atomic_load_n(&g_xi_match_calls, __ATOMIC_RELAXED);
      uint32_t drv_flags = g_xi_driver.flags;
      HubDiagnosticsXboxInput(
          7u, linked, (is_head << 16) | (unrec_cnt & 0xFFFFu),
          (linked << 16) | (is_head << 8) | (unrec_cnt & 0xFFu), unrec_cnt,
          calls_now, 0u, ((linked | (is_head << 1)) << 8), drv_flags, 0u);
    }
    xi_try_boot_unrec_rescan();
  }

  uint32_t xi_match_logged = 0u;
  int has_last_match = 0;
  struct xi_match_diag last_match;
  memset(&last_match, 0, sizeof(last_match));

  while (!g_xi_stop && !HubIsUnloading()) {
    uint64_t now_ms = xi_now_ms();
    int any_active = 0;

    while (__atomic_load_n(&g_xi_match_diag_tail, __ATOMIC_RELAXED) !=
           __atomic_load_n(&g_xi_match_diag_head, __ATOMIC_ACQUIRE)) {
      uint32_t tail =
          __atomic_load_n(&g_xi_match_diag_tail, __ATOMIC_RELAXED);
      struct xi_match_diag* item =
          &g_xi_match_diag[tail % XI_MATCH_DIAG_RING_CAP];
      if (!__atomic_load_n(&item->ready, __ATOMIC_ACQUIRE)) break;
      struct xi_match_diag snap = *item;
      __atomic_store_n(&item->ready, 0u, __ATOMIC_RELEASE);
      __atomic_store_n(&g_xi_match_diag_tail, tail + 1u, __ATOMIC_RELEASE);
      if (xi_match_logged < XI_MATCH_DIAG_MAX_LOGS) {
        if (has_last_match && snap.vid_pid == last_match.vid_pid &&
            snap.dev_info == last_match.dev_info &&
            snap.if_hdr0 == last_match.if_hdr0 &&
            snap.if_hdr1 == last_match.if_hdr1 &&
            snap.match_reason == last_match.match_reason) {
          continue;
        }
        HubDiagnosticsXboxInputMatch(snap.call_idx, snap.vid_pid,
                                     snap.dev_info, snap.if_hdr0, snap.if_hdr1,
                                     snap.match_reason, snap.flags_self);
        last_match = snap;
        has_last_match = 1;
        ++xi_match_logged;
      }
    }

    for (int i = 0; i < XI_MAX_SLOTS; ++i) {
      struct xi_remove_diag* rd = &g_xi_remove_diag[i];
      if (__atomic_load_n(&rd->pending, __ATOMIC_ACQUIRE)) {
        struct xi_remove_diag snap = *rd;
        __atomic_store_n(&rd->pending, 0u, __ATOMIC_RELEASE);
        HubDiagnosticsXboxInput(6u, (uint32_t)i, snap.vid_pid, snap.ep_open,
                                snap.rx_pkts, snap.tx_pkts, snap.gip_frames,
                                snap.state_user, snap.last_rx_hdr,
                                snap.in_errs);
        HubDiagnosticsFlushNow();
      }
    }

    for (int i = 0; i < XI_MAX_SLOTS; ++i) {
      struct xi_slot* s = &g_xi_slots[i];
      if (!s->added || !s->node) continue;

      if (!s->diag_attach_logged) {
        s->diag_attach_logged = 1u;
        uint32_t st = (s->open_status[0] < 0 || s->open_status[1] < 0 ||
                       s->open_status[2] < 0 || s->ctrl_xfer.t.endpoint == 0u ||
                       s->in_xfer.t.endpoint == 0u ||
                       s->out_xfer.t.endpoint == 0u)
                          ? 2u
                          : 1u;
        xi_log_slot_event(st, i, s);
        HubDiagnosticsFlushNow();
      }
      if (s->gone) continue;
      any_active = 1;

      if (s->open_status[0] < 0 || s->open_status[1] < 0 ||
          s->open_status[2] < 0 || s->ctrl_xfer.t.endpoint == 0u ||
          s->in_xfer.t.endpoint == 0u || s->out_xfer.t.endpoint == 0u) {
        continue;
      }

      if (!s->boot_sync_done) {
        uint64_t sync_start = now_ms;
        HubBootUsbLock();
        HubBootUsbUnlock();
        s->boot_sync_done = 1u;
        if (s->gone || !s->node || g_xi_stop || HubIsUnloading()) continue;
        now_ms = xi_now_ms();
        s->attach_ms = now_ms;
        uint32_t waited_ms =
            (now_ms >= sync_start) ? (uint32_t)(now_ms - sync_start) : 0u;
        HubDiagnosticsBootStage("xi_sync", (uint32_t)i, waited_ms);
        HubDiagnosticsFlushNow();
      }

      /* 1. Optional SET_INTERFACE(1, 0) quirk (e.g. PowerA Spectra) */
      if (s->sess.need_disable_audio_if && !s->audio_if_disabled) {
        if (!s->audio_if_disable_queued) {
          s->audio_if_disable_queued = 1u;
          s->ctrl_inflight = 1u;
          xi_post_call(XI_CALL_CTRL_SUBMIT, i, s->node, NULL, 0u, NULL);
        } else if (s->ctrl_done || (now_ms - s->attach_ms) >= 300u) {
          s->audio_if_disabled = 1u;
        }
        if (!s->audio_if_disabled) continue;
      }

      /* 2. Start Interrupt IN stream (and backoff if read errors hit cap) */
      if (!s->in_started) {
        s->in_started = 1u;
        s->first_read_kick_ms = now_ms;
        xi_post_call(XI_CALL_IN_SUBMIT, i, s->node, NULL, 0u, NULL);
      } else if (s->consecutive_in_errs >= XI_MAX_CONSEC_IN_ERRS) {
        if (s->in_backoff_until_ms == 0u) {
          s->in_backoff_until_ms = now_ms + 50u;
        } else if (now_ms >= s->in_backoff_until_ms) {
          s->consecutive_in_errs = 0u;
          s->in_backoff_until_ms = 0u;
          xi_post_call(XI_CALL_IN_SUBMIT, i, s->node, NULL, 0u, NULL);
        }
      }

      if (s->sess.wait_read_before_init && !s->sess.init_kick_sent &&
          s->first_read_kick_ms != 0u &&
          (now_ms - s->first_read_kick_ms) >= 150u) {
        GipWiredSessionOnFirstReadOrTimeout(&s->sess);
      }

      /* 3. Drain RX packet ring */
      while (s->rx_tail != s->rx_head && !s->gone) {
        struct xi_rx_entry* e = &s->rx_ring[s->rx_tail % XI_RX_RING_CAP];
        uint8_t local[64];
        uint8_t n = e->len;
        if (n > 64u) n = 64u;
        memcpy(local, e->data, n);
        XI_BARRIER();
        s->rx_tail++;
        if (n >= 4u) {
          uint32_t hdr = ((uint32_t)local[0] << 24) |
                         ((uint32_t)local[1] << 16) |
                         ((uint32_t)local[2] << 8) | (uint32_t)local[3];
          if (hdr != 0u) s->last_rx_hdr = hdr;
        }
        int decoded = GipWiredSessionProcessRx(&s->sess, local, n);
        if (decoded > 0) s->rx_gip_frames += (uint32_t)decoded;
      }

      /* 4. Bind in XAM once handshake or input arrives (installing hooks first) */
      if (!s->bind_queued && !s->bound && !s->xpad_active &&
          (s->sess.handshake_ready || s->sess.input_ready ||
           (s->fallback_power_sent && s->sess.status_connected))) {
        int log_hook = !s->diag_hook_logged;
        if (log_hook) {
          s->diag_hook_logged = 1u;
          HubDiagnosticsBootStage("xi_pre_hook", (uint32_t)i,
                                  g_xi_hooks_ready ? 1u : 0u);
          HubDiagnosticsFlushNow();
        }
        int ok = xi_ensure_hooks_installed();
        if (log_hook) {
          HubDiagnosticsBootStage("xi_post_hook", (uint32_t)(ok ? 1u : 0u),
                                  (uint32_t)i);
          HubDiagnosticsFlushNow();
        }
        if (ok) {
          s->bind_queued = 1u;
          XI_BARRIER();
          if (!xi_xam_request(XI_REQ_BIND, i)) {
            s->bind_queued = 0u;
          }
        }
      } else if (!s->bind_queued && !s->bound && !s->fallback_power_sent &&
                 (now_ms - s->attach_ms) >= XI_FALLBACK_POWER_MS) {
        /* Fallback power/LED/(optional auth) kick if an already-awake pad skipped ANNOUNCE */
        static const uint8_t kFallbackSeriesInit[19] = {
            GIP_CMD_POWER, GIP_OPT_INTERNAL, 0x7Cu, 0x0Fu, 0x06u,
            0x00u,         0x00u,            0x00u, 0x00u, 0x00u,
            0x00u,         0x55u,            0x53u, 0x00u, 0x00u,
            0x00u,         0x00u,            0x00u, 0x00u};
        static const uint8_t kFallbackPwr[5] = {GIP_CMD_POWER, GIP_OPT_INTERNAL,
                                                0x7Eu, 0x01u, 0x00u};
        static const uint8_t kFallbackLed[7] = {
            GIP_CMD_LED, GIP_OPT_INTERNAL, 0x7Fu, 0x03u, 0x00u, 0x01u, 0x14u};
        static const uint8_t kFallbackAuth[6] = {
            GIP_CMD_AUTHENTICATE, GIP_OPT_INTERNAL, 0x7Du, 0x02u, 0x01u, 0x00u};
        if (s->profile &&
            (s->profile->quirks & GIP_QUIRK_SERIES_POWER_INIT)) {
          GipWiredQueueProto(&s->sess.out_q, kFallbackSeriesInit, 19u);
        }
        GipWiredQueueProto(&s->sess.out_q, kFallbackPwr, 5u);
        GipWiredQueueProto(&s->sess.out_q, kFallbackLed, 7u);
        if (s->profile &&
            (s->profile->quirks & GIP_QUIRK_LED_AUTH_BEFORE_INPUT)) {
          GipWiredQueueProto(&s->sess.out_q, kFallbackAuth, 6u);
        }
        s->fallback_power_sent = 1u;
        xi_log_slot_event(3u, i, s);
        HubDiagnosticsFlushNow();
      }

      /* 5. Push gamepad + Guide state to lockless read hook struct */
      if (s->xpad_active) {
        if (!s->diag_bound_logged) {
          s->diag_bound_logged = 1u;
          xi_log_slot_event(4u, i, s);
          HubDiagnosticsFlushNow();
        }
        if (s->sess.input_ready && !s->diag_input_logged) {
          s->diag_input_logged = 1u;
          xi_log_slot_event(5u, i, s);
          HubDiagnosticsFlushNow();
        }
        xi_update_slot_gamepad(i, s, now_ms);
        if (s->rumble_pending) {
          uint16_t rl = s->rumble_left_u16;
          uint16_t rr = s->rumble_right_u16;
          s->rumble_pending = 0u;
          GipWiredQueueRumble(&s->sess.out_q, rl, rr);
        }
      }

      /* 6. Transmit next queued OUT protocol or rate-limited rumble packet */
      if (!s->out_inflight) {
        uint8_t tx_buf[GIP_OUT_PKT_MAX];
        uint8_t tx_len = GipWiredPopNextTx(&s->sess.out_q, now_ms, tx_buf);
        if (tx_len > 0u) {
          memset(s->out_buf, 0, GIP_OUT_PKT_MAX);
          memcpy(s->out_buf, tx_buf, tx_len);
          xi_dma_flush_invalidate(s->out_buf, sizeof(s->out_buf));
          s->out_inflight = 1u;
          XI_BARRIER();
          if (xi_post_call(XI_CALL_OUT_SUBMIT, i, s->node, NULL, tx_len,
                           NULL)) {
            s->tx_usb_pkts++;
          } else {
            s->out_inflight = 0u;
          }
        }
      }

      if (!s->diag_io_logged && !s->bound && !s->xpad_active &&
          (now_ms - s->attach_ms) >= 2500u) {
        s->diag_io_logged = 1u;
        HubDiagnosticsBootStage(
            "xi_io",
            (s->last_raw_in_len << 16) | (s->tx_out_errs & 0xFFFFu),
            s->last_in_status);
        HubDiagnosticsBootStage(
            "xi_io2", s->last_out_status,
            ((s->rx_usb_pkts & 0xFFFFu) << 16) | (s->tx_usb_pkts & 0xFFFFu));
        HubDiagnosticsFlushNow();
      }
    }

    xi_sleep_ms(any_active ? 2u : 25u);
  }

  g_xi_driver_running = 0u;
  XI_BARRIER();
  ExTerminateThread(0);
  return 0u;
}

/* ---- Module Lifecycle ----------------------------------------------------------------- */

static int xi_resolve(HANDLE krnl, uint32_t ord, void* out) {
  void* p = NULL;
  XexGetProcedureAddress(krnl, ord, &p);
  if (!p) return 0;
  *(void**)out = p;
  return 1;
}

int XboxInputModuleInit(void* module_handle) {
  (void)module_handle;
  if (g_xi_started) return 1;
  if (!HubIsSupported17559Kernel(HubGetKernelBuild(), HubIsDevkit())) {
    return 0;
  }

  /* Verify 17559 USB & XAM invariants before touching K_DRIVER_LIST */
  if (*(volatile uint32_t*)(uintptr_t)0x800D6184u != 0x3D60801Bu ||
      *(volatile uint32_t*)(uintptr_t)0x800D618Cu != 0x3BCB8048u ||
      *(volatile uint32_t*)(uintptr_t)(K_WGC_DRIVER + 0x0Cu) != 0x800F3400u ||
      *(volatile uint16_t*)(uintptr_t)K_USBD_TIMER_DPC != 0x0013u) {
    return 0;
  }

  HANDLE krnl = NULL;
  if (XexGetModuleHandle("xboxkrnl.exe", &krnl) < 0 || !krnl) return 0;

  if (!xi_resolve(krnl, ORD_KeInitializeDpc, &g_xi_dpc.initialize) ||
      !xi_resolve(krnl, ORD_KeInsertQueueDpc, &g_xi_dpc.insert) ||
      !xi_resolve(krnl, ORD_UsbdResetDevice, &g_xi_usbd.reset_device) ||
      !xi_resolve(krnl, ORD_UsbdCancelAsyncTransfer,
                  &g_xi_usbd.cancel_async_transfer) ||
      !xi_resolve(krnl, ORD_UsbdAddDeviceComplete,
                  &g_xi_usbd.add_device_complete) ||
      !xi_resolve(krnl, ORD_UsbdOpenDefaultEndpoint,
                  &g_xi_usbd.open_default_endpoint) ||
      !xi_resolve(krnl, ORD_UsbdOpenEndpoint, &g_xi_usbd.open_endpoint) ||
      !xi_resolve(krnl, ORD_UsbdQueueAsyncTransfer,
                  &g_xi_usbd.queue_async_transfer) ||
      !xi_resolve(krnl, ORD_UsbdQueueCloseDefaultEndpoint,
                  &g_xi_usbd.queue_close_default_endpoint) ||
      !xi_resolve(krnl, ORD_UsbdQueueCloseEndpoint,
                  &g_xi_usbd.queue_close_endpoint) ||
      !xi_resolve(krnl, ORD_UsbdRemoveDeviceComplete,
                  &g_xi_usbd.remove_device_complete)) {
    return 0;
  }

  {
    void* p = NULL;
    XexGetProcedureAddress(krnl, ORD_UsbdTitleDriverResetAllUnrecognizedPorts,
                           &p);
    if ((uintptr_t)p == 0x800D9BB8u &&
        ((const volatile uint32_t*)p)[0] == 0x7D8802A6u &&
        ((const volatile uint32_t*)p)[1] == 0x4803300Du) {
      g_xi_reset_all_unrec = (void (*)(void*))p;
    }
  }

  memset(g_xi_slots, 0, sizeof(g_xi_slots));
  memset(g_xi_remove_diag, 0, sizeof(g_xi_remove_diag));
  memset(g_xi_match_diag, 0, sizeof(g_xi_match_diag));
  memset(g_xi_calls, 0, sizeof(g_xi_calls));
  memset(g_xi_xam_queue, 0, sizeof(g_xi_xam_queue));
  g_xi_match_calls = 0u;
  g_xi_match_diag_head = 0u;
  g_xi_match_diag_tail = 0u;
  g_xi_call_head = g_xi_call_tail = g_xi_drain_busy = 0u;
  g_xi_xam_head = g_xi_xam_tail = 0u;
  g_xi_stop = 0u;
  g_xi_driver_linked = 0u;
  g_xi_hooks_ready = 0u;

  g_xi_dpc.usbd_processor = *(volatile uint8_t*)(uintptr_t)(K_USBD_TIMER_DPC + 3u);
  g_xi_dpc.initialize(&g_xi_call_dpc, (void*)XiCallDpc, 0);
  g_xi_call_dpc.target_processor = g_xi_dpc.usbd_processor;

  memset(&g_xi_driver, 0, sizeof(g_xi_driver));
  g_xi_driver.flags = *(volatile uint32_t*)(uintptr_t)(K_WGC_DRIVER + 0x08u);
  g_xi_driver.add_device = XiAddDevice;
  g_xi_driver.remove_device = XiRemoveDevice;
  g_xi_driver.match = XiMatch;

  HANDLE drv_thread = NULL;
  uint32_t tid = 0u;
  if (ExCreateThread(&drv_thread, XI_DRV_THREAD_STACK, &tid, 0,
                     (void*)XiDriverThread, 0, XI_DRV_THREAD_FLAGS) < 0 ||
      !drv_thread) {
    return 0;
  }
  NtClose(drv_thread);

  g_xi_dpc.initialize(&g_xi_link_dpc, (void*)XiLinkDpc, 0);
  g_xi_link_dpc.target_processor = g_xi_dpc.usbd_processor;
  g_xi_dpc.insert(&g_xi_link_dpc, 0, 0);

  g_xi_started = 1u;
  return 1;
}

void XboxInputModuleShutdown(void) {
  if (!g_xi_started) return;
  g_xi_started = 0u;
  g_xi_on[0] = g_xi_on[1] = g_xi_on[2] = 0u;

  for (int i = 0; i < XI_MAX_SLOTS; ++i) {
    g_xi_slots[i].xpad_active = 0u;
    g_xi_slots[i].gone = 1u;
    if (g_xi_slots[i].bound || g_xi_slots[i].bind_queued ||
        g_xi_slots[i].xam_registered) {
      g_xi_slots[i].bound = 0u;
      g_xi_slots[i].bind_queued = 0u;
      xi_xam_request(XI_REQ_UNBIND, i);
    }
  }
  XI_BARRIER();
  for (int w = 0;
       w < 20 && g_xi_xam_running &&
       g_xi_xam_tail != __atomic_load_n(&g_xi_xam_head, __ATOMIC_ACQUIRE);
       ++w) {
    xi_sleep_ms(10u);
  }

  g_xi_stop = 1u;
  XI_BARRIER();
  for (int w = 0; w < 30 && (g_xi_driver_running || g_xi_xam_running); ++w) {
    xi_sleep_ms(10u);
  }

  if (g_xi_driver_linked) {
    xi_usbd_run(unlink_xi_driver, NULL);
    for (int w = 0; w < 20 && g_xi_driver_linked; ++w) {
      xi_sleep_ms(5u);
    }
  }

  if (g_xi_hooks_ready) {
    HubDetourRemove(&g_xi_d_set);
    HubDetourRemove(&g_xi_d_caps_ex);
    HubDetourRemove(&g_xi_d_read);
    g_xi_hooks_ready = 0u;
  }
}

int XboxInputIsDriverLinked(void) { return g_xi_driver_linked ? 1 : 0; }

int XboxInputGetConnectedCount(void) {
  int cnt = 0;
  for (int i = 0; i < XI_MAX_SLOTS; ++i) {
    if (g_xi_slots[i].added && !g_xi_slots[i].gone) ++cnt;
  }
  return cnt;
}

int XboxInputOwnsDeviceNode(const void* node) {
  if (!node) return 0;
  for (int i = 0; i < XI_MAX_SLOTS; ++i) {
    if (g_xi_slots[i].node == node || g_xi_slots[i].removing == node) {
      return 1;
    }
  }
  return 0;
}
