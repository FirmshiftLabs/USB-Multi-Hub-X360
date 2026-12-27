// SPDX-License-Identifier: GPL-3.0-or-later
// Portable wired GIP (Xbox One / Series X|S USB-C & PowerA) protocol core.
// Adapted from bloxmaster0811/XboxInput (GPL-3.0) with multi-slot isolation.
#ifndef USB_MULTI_HUB_GIP_WIRED_H
#define USB_MULTI_HUB_GIP_WIRED_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define XI_MAX_SLOTS          4
#define XI_CONTEXT_BASE       0x10000015u
#define XI_CONTROLLER_ID_BASE 0xA7553962u

#define GIP_QUIRK_NONE                    0u
#define GIP_QUIRK_POWER_BEFORE_ANNOUNCE   (1u << 0)
#define GIP_QUIRK_LED_AUTH_BEFORE_INPUT   (1u << 1)
#define GIP_QUIRK_READ_BEFORE_INIT        (1u << 2)
#define GIP_QUIRK_DISABLE_AUDIO_INTERFACE (1u << 3)
#define GIP_QUIRK_RUMBLE_SETUP            (1u << 4)
#define GIP_QUIRK_POWERA_RUMBLE_KICK      (1u << 5)
#define GIP_QUIRK_SERIES_POWER_INIT       (1u << 6)

#define GIP_CMD_ACKNOWLEDGE  0x01u
#define GIP_CMD_ANNOUNCE     0x02u
#define GIP_CMD_STATUS       0x03u
#define GIP_CMD_IDENTIFY     0x04u
#define GIP_CMD_POWER        0x05u
#define GIP_CMD_AUTHENTICATE 0x06u
#define GIP_CMD_VIRTUAL_KEY  0x07u
#define GIP_CMD_RUMBLE       0x09u
#define GIP_CMD_LED          0x0Au
#define GIP_CMD_SERIAL_NUM   0x1Eu
#define GIP_CMD_INPUT        0x20u

#define GIP_OPT_CHUNK        0x80u
#define GIP_OPT_CHUNK_START  0x40u
#define GIP_OPT_INTERNAL     0x20u
#define GIP_OPT_ACK          0x10u

/* Xbox 360 native big-endian XINPUT button mask constants */
#define XI_BTN_DPAD_UP    0x0001u
#define XI_BTN_DPAD_DOWN  0x0002u
#define XI_BTN_DPAD_LEFT  0x0004u
#define XI_BTN_DPAD_RIGHT 0x0008u
#define XI_BTN_START      0x0010u
#define XI_BTN_BACK       0x0020u
#define XI_BTN_THUMB_L    0x0040u
#define XI_BTN_THUMB_R    0x0080u
#define XI_BTN_SHOULDER_L 0x0100u
#define XI_BTN_SHOULDER_R 0x0200u
#define XI_BTN_GUIDE      0x0400u
#define XI_BTN_A          0x1000u
#define XI_BTN_B          0x2000u
#define XI_BTN_X          0x4000u
#define XI_BTN_Y          0x8000u

#define GIP_OUT_QUEUE_CAP        32u
#define GIP_OUT_PKT_MAX          32u
#define GIP_RUMBLE_MIN_INTERVAL_MS 100u
#define GIP_RUMBLE_STOP_INTERVAL_MS 20u

#define XI_GUIDE_HOLD_BIT_MS      500u
#define XI_GUIDE_DEBOUNCE_MS      700u

struct gip_wired_profile {
  uint16_t vid;
  uint16_t pid;
  uint8_t ep_in;
  uint8_t ep_out;
  uint32_t quirks;
  const char* name;
};

struct gip_wired_xinput_state {
  uint16_t buttons;
  uint8_t trigger_left;
  uint8_t trigger_right;
  int16_t stick_lx;
  int16_t stick_ly;
  int16_t stick_rx;
  int16_t stick_ry;
};

struct gip_output_packet {
  uint8_t data[GIP_OUT_PKT_MAX];
  uint8_t len;
};

struct gip_output_queue {
  struct gip_output_packet ring[GIP_OUT_QUEUE_CAP];
  uint32_t head;
  uint32_t tail;
  uint32_t dropped_proto;

  uint8_t rumble_pending;
  uint8_t rumble_force;
  uint8_t req_left;
  uint8_t req_right;
  uint8_t sent_left;
  uint8_t sent_right;
  uint64_t last_rumble_ms;
  uint8_t rumble_seq;
};

struct gip_wired_session {
  const struct gip_wired_profile* profile;
  uint8_t seq_sys;
  uint8_t seq_led;
  uint16_t identify_total_len;
  uint8_t identify_completed;
  uint8_t handshake_ready;
  uint8_t input_ready;
  uint8_t need_disable_audio_if;
  uint8_t wait_read_before_init;
  uint8_t read_seen;
  uint8_t init_kick_sent;
  uint8_t guide_pressed;
  uint8_t status_connected;
  uint8_t post_connect_led_sent;
  struct gip_wired_xinput_state gamepad;
  struct gip_output_queue out_q;
};

enum gip_match_reason {
  GIP_MATCH_OK = 0,
  GIP_MATCH_ERR_NULL = 1,
  GIP_MATCH_ERR_BAD_IF_HDR = 2,
  GIP_MATCH_ERR_NONZERO_IF_ALT = 3,
  GIP_MATCH_ERR_TOO_FEW_EPS = 4,
  GIP_MATCH_ERR_NOT_GIP_CLASS = 5,
  GIP_MATCH_ERR_NO_PROFILE = 6,
};

// Matches Xbox 360 USB interface & device descriptors against the 28 trusted
// wired GIP controller profiles (Interface 0, 0xFF/0x47/0xD0, >= 2 endpoints),
// optionally writing a gip_match_reason code into out_reason.
const struct gip_wired_profile* GipWiredMatchDescriptorEx(
    const uint8_t* ifdesc, const uint8_t* devdesc, uint8_t* out_reason);

// Matches Xbox 360 USB interface & device descriptors against the 28 trusted
// wired GIP controller profiles (Interface 0, 0xFF/0x47/0xD0, >= 2 endpoints).
const struct gip_wired_profile* GipWiredMatchDescriptor(
    const uint8_t* ifdesc, const uint8_t* devdesc);

// Resolves OHCI interrupt IN transfer length safely when the controller driver
// leaves t->length unchanged at max_len (or reports 0/out-of-bounds).
static inline uint32_t GipWiredResolveInterruptInLength(uint32_t raw_len,
                                                        uint32_t max_len) {
  if (max_len == 0u) return 0u;
  return (raw_len > 0u && raw_len <= max_len) ? raw_len : max_len;
}

// Returns all profiles table (for inspection / unit testing).
const struct gip_wired_profile* GipWiredGetProfiles(size_t* out_count);

void GipWiredSessionInit(struct gip_wired_session* s,
                         const struct gip_wired_profile* profile);

// Called once first IN packet is received (or timeout) so READ_BEFORE_INIT
// devices can dispatch deferred startup packets cleanly.
void GipWiredSessionOnFirstReadOrTimeout(struct gip_wired_session* s);

// Parses one 14+ byte GIP_CMD_INPUT payload into Xbox 360 XINPUT state.
int GipWiredParseGamepadPayload(const uint8_t* payload, size_t len,
                                struct gip_wired_xinput_state* out);

// Processes one USB interrupt IN transfer (may contain multiple GIP frames),
// updating s->gamepad, s->guide_pressed, s->handshake_ready, s->input_ready,
// and queuing ACK / handshake replies into s->out_q.
// Returns count of valid GIP frames decoded (>= 0).
int GipWiredSessionProcessRx(struct gip_wired_session* s, const uint8_t* buf,
                             size_t len);

// Queue a protocol packet (high priority over rumble). Returns 1 if queued.
int GipWiredQueueProto(struct gip_output_queue* q, const uint8_t* data,
                       uint8_t len);

// Queue/update coalesced XInput rumble request (0..65535 per motor).
void GipWiredQueueRumble(struct gip_output_queue* q, uint16_t left_u16,
                         uint16_t right_u16);

// Pops next packet to transmit into out_buf (protocol FIFO first, then
// rate-limited / deduplicated rumble). Returns packet length (0 if idle).
uint8_t GipWiredPopNextTx(struct gip_output_queue* q, uint64_t now_ms,
                          uint8_t out_buf[GIP_OUT_PKT_MAX]);

// Updates Xbox Guide button short-press vs hold state machine.
// Holding continuously >= XI_GUIDE_HOLD_BIT_MS (500 ms) asserts XI_BTN_GUIDE
// (0x0400) and suppresses the short-press callback on release.
// Short press (< 500 ms) sets *out_fire_short_cb = 1 on release (700 ms debounce).
uint16_t GipWiredUpdateGuideState(uint8_t guide_pressed,
                                  uint64_t now_ms,
                                  uint64_t* down_ms,
                                  uint64_t* last_sent_ms,
                                  uint8_t* hold_sent,
                                  uint8_t* out_fire_short_cb);

#ifdef __cplusplus
}
#endif

#endif  // USB_MULTI_HUB_GIP_WIRED_H
