// SPDX-License-Identifier: GPL-3.0-or-later
// Portable wired GIP protocol core (bloxmaster0811/XboxInput v1.4.2, GPL-3.0).
#include "gip_wired.h"

#include <string.h>

static const struct gip_wired_profile kWiredProfiles[] = {
    {0x045Eu, 0x02D1u, 0x81u, 0x01u, GIP_QUIRK_NONE, "Xbox One Controller"},
    {0x045Eu, 0x02DDu, 0x81u, 0x01u, GIP_QUIRK_POWER_BEFORE_ANNOUNCE,
     "Xbox One Controller (2015)"},
    {0x045Eu, 0x02E3u, 0x81u, 0x01u, GIP_QUIRK_POWER_BEFORE_ANNOUNCE,
     "Xbox Elite Wireless Controller"},
    {0x045Eu, 0x02EAu, 0x82u, 0x02u, GIP_QUIRK_POWER_BEFORE_ANNOUNCE,
     "Xbox One S Controller"},
    {0x045Eu, 0x0B00u, 0x82u, 0x02u, GIP_QUIRK_POWER_BEFORE_ANNOUNCE,
     "Xbox Elite Series 2"},
    {0x045Eu, 0x0B12u, 0x82u, 0x02u, GIP_QUIRK_POWER_BEFORE_ANNOUNCE,
     "Xbox Series X|S Controller"},
    {0x24C6u, 0x543Au, 0x82u, 0x02u,
     GIP_QUIRK_POWER_BEFORE_ANNOUNCE | GIP_QUIRK_POWERA_RUMBLE_KICK,
     "PowerA Wired Controller"},
    {0x20D6u, 0x4002u, 0x81u, 0x01u,
     GIP_QUIRK_POWER_BEFORE_ANNOUNCE | GIP_QUIRK_LED_AUTH_BEFORE_INPUT |
         GIP_QUIRK_READ_BEFORE_INIT | GIP_QUIRK_DISABLE_AUDIO_INTERFACE |
         GIP_QUIRK_RUMBLE_SETUP,
     "PowerA Spectra Infinity"},
    /* GameSir G7 Pro wired 250Hz Xbox GIP (Native PID 1 only; never claim dongle PID 2). */
    {0x3537u, 0x1003u, 0x82u, 0x02u,
     GIP_QUIRK_SERIES_POWER_INIT | GIP_QUIRK_LED_AUTH_BEFORE_INPUT,
     "GameSir G7 Pro (White)"},
    {0x3537u, 0x109Bu, 0x82u, 0x02u,
     GIP_QUIRK_SERIES_POWER_INIT | GIP_QUIRK_LED_AUTH_BEFORE_INPUT,
     "GameSir G7 Pro (Shadow Ember)"},
    {0x3537u, 0x105Du, 0x82u, 0x02u,
     GIP_QUIRK_SERIES_POWER_INIT | GIP_QUIRK_LED_AUTH_BEFORE_INPUT,
     "GameSir G7 Pro (ZZZ)"},
    {0x3537u, 0x10A7u, 0x82u, 0x02u,
     GIP_QUIRK_SERIES_POWER_INIT | GIP_QUIRK_LED_AUTH_BEFORE_INPUT,
     "GameSir G7 Pro (Wuchang)"},
    {0x3537u, 0x106Au, 0x82u, 0x02u,
     GIP_QUIRK_SERIES_POWER_INIT | GIP_QUIRK_LED_AUTH_BEFORE_INPUT,
     "GameSir G7 Pro (Dragon's Dogma)"},
    {0x3537u, 0x10BAu, 0x82u, 0x02u,
     GIP_QUIRK_SERIES_POWER_INIT | GIP_QUIRK_LED_AUTH_BEFORE_INPUT,
     "GameSir G7 Pro (Amazon)"},
    {0x3537u, 0x10E2u, 0x82u, 0x02u,
     GIP_QUIRK_SERIES_POWER_INIT | GIP_QUIRK_LED_AUTH_BEFORE_INPUT,
     "GameSir G7 Pro (Gradient Silver)"},
    {0x3537u, 0x1019u, 0x82u, 0x02u,
     GIP_QUIRK_SERIES_POWER_INIT | GIP_QUIRK_LED_AUTH_BEFORE_INPUT,
     "GameSir G7 Pro (Gradient Pink)"},
    {0x3537u, 0x10F6u, 0x82u, 0x02u,
     GIP_QUIRK_SERIES_POWER_INIT | GIP_QUIRK_LED_AUTH_BEFORE_INPUT,
     "GameSir G7 Pro (Silver)"},
    {0x3537u, 0x10F9u, 0x82u, 0x02u,
     GIP_QUIRK_SERIES_POWER_INIT | GIP_QUIRK_LED_AUTH_BEFORE_INPUT,
     "GameSir G7 Pro (Blue)"},
    {0x3537u, 0x10BFu, 0x82u, 0x02u,
     GIP_QUIRK_SERIES_POWER_INIT | GIP_QUIRK_LED_AUTH_BEFORE_INPUT,
     "GameSir G7 Pro (Purple)"},
    {0x3537u, 0x10C2u, 0x82u, 0x02u,
     GIP_QUIRK_SERIES_POWER_INIT | GIP_QUIRK_LED_AUTH_BEFORE_INPUT,
     "GameSir G7 Pro (Orange)"},
    {0x3537u, 0x090Bu, 0x82u, 0x02u,
     GIP_QUIRK_SERIES_POWER_INIT | GIP_QUIRK_LED_AUTH_BEFORE_INPUT,
     "GameSir G7 Pro (Gradient Gray)"},
    {0x3537u, 0x10DEu, 0x82u, 0x02u,
     GIP_QUIRK_SERIES_POWER_INIT | GIP_QUIRK_LED_AUTH_BEFORE_INPUT,
     "GameSir G7 Pro (Aimlabs)"},
    {0x3537u, 0x0923u, 0x82u, 0x02u,
     GIP_QUIRK_SERIES_POWER_INIT | GIP_QUIRK_LED_AUTH_BEFORE_INPUT,
     "GameSir G7 Pro (Sunset Boulevard)"},
    {0x3537u, 0x0925u, 0x82u, 0x02u,
     GIP_QUIRK_SERIES_POWER_INIT | GIP_QUIRK_LED_AUTH_BEFORE_INPUT,
     "GameSir G7 Pro (Ocean Breeze)"},
    {0x3537u, 0x092Eu, 0x82u, 0x02u,
     GIP_QUIRK_SERIES_POWER_INIT | GIP_QUIRK_LED_AUTH_BEFORE_INPUT,
     "GameSir G7 Pro (Black Pink)"},
    {0x3537u, 0x0930u, 0x82u, 0x02u,
     GIP_QUIRK_SERIES_POWER_INIT | GIP_QUIRK_LED_AUTH_BEFORE_INPUT,
     "GameSir G7 Pro (Black Red)"},
    {0x3537u, 0x10CBu, 0x82u, 0x02u,
     GIP_QUIRK_SERIES_POWER_INIT | GIP_QUIRK_LED_AUTH_BEFORE_INPUT,
     "GameSir G7 Pro (Mecha Break)"},
    {0x3537u, 0x091Fu, 0x82u, 0x02u,
     GIP_QUIRK_SERIES_POWER_INIT | GIP_QUIRK_LED_AUTH_BEFORE_INPUT,
     "GameSir G7 Pro (RuLong)"},
};

const struct gip_wired_profile* GipWiredGetProfiles(size_t* out_count) {
  if (out_count) {
    *out_count = sizeof(kWiredProfiles) / sizeof(kWiredProfiles[0]);
  }
  return kWiredProfiles;
}

const struct gip_wired_profile* GipWiredMatchDescriptorEx(
    const uint8_t* ifdesc, const uint8_t* devdesc, uint8_t* out_reason) {
  if (!ifdesc || !devdesc) {
    if (out_reason) *out_reason = (uint8_t)GIP_MATCH_ERR_NULL;
    return NULL;
  }
  if (ifdesc[0] < 9u || ifdesc[1] != 0x04u) {
    if (out_reason) *out_reason = (uint8_t)GIP_MATCH_ERR_BAD_IF_HDR;
    return NULL;
  }
  if (ifdesc[2] != 0u || ifdesc[3] != 0u) {
    if (out_reason) *out_reason = (uint8_t)GIP_MATCH_ERR_NONZERO_IF_ALT;
    return NULL;
  }
  if (ifdesc[4] < 2u) {
    if (out_reason) *out_reason = (uint8_t)GIP_MATCH_ERR_TOO_FEW_EPS;
    return NULL;
  }
  if (ifdesc[5] != 0xFFu || ifdesc[6] != 0x47u || ifdesc[7] != 0xD0u) {
    if (out_reason) *out_reason = (uint8_t)GIP_MATCH_ERR_NOT_GIP_CLASS;
    return NULL;
  }

  uint16_t vid = (uint16_t)devdesc[8] | (uint16_t)((uint16_t)devdesc[9] << 8);
  uint16_t pid = (uint16_t)devdesc[10] | (uint16_t)((uint16_t)devdesc[11] << 8);

  size_t n = sizeof(kWiredProfiles) / sizeof(kWiredProfiles[0]);
  for (size_t i = 0; i < n; ++i) {
    if (kWiredProfiles[i].vid == vid && kWiredProfiles[i].pid == pid) {
      if (out_reason) *out_reason = (uint8_t)GIP_MATCH_OK;
      return &kWiredProfiles[i];
    }
  }
  if (out_reason) *out_reason = (uint8_t)GIP_MATCH_ERR_NO_PROFILE;
  return NULL;
}

const struct gip_wired_profile* GipWiredMatchDescriptor(
    const uint8_t* ifdesc, const uint8_t* devdesc) {
  return GipWiredMatchDescriptorEx(ifdesc, devdesc, NULL);
}

static uint8_t next_seq(uint8_t* counter) {
  uint8_t v = (*counter)++;
  if (v == 0u) {
    v = (*counter)++;
  }
  return v;
}

static void queue_series_power_init(struct gip_wired_session* s) {
  uint8_t pkt[19] = {GIP_CMD_POWER,
                     GIP_OPT_INTERNAL,
                     next_seq(&s->seq_sys),
                     0x0Fu,
                     0x06u,
                     0x00u,
                     0x00u,
                     0x00u,
                     0x00u,
                     0x00u,
                     0x00u,
                     0x55u,
                     0x53u,
                     0x00u,
                     0x00u,
                     0x00u,
                     0x00u,
                     0x00u,
                     0x00u};
  GipWiredQueueProto(&s->out_q, pkt, (uint8_t)sizeof(pkt));
}

static void queue_power_on(struct gip_wired_session* s) {
  uint8_t pkt[5] = {GIP_CMD_POWER, GIP_OPT_INTERNAL, next_seq(&s->seq_sys),
                    0x01u, 0x00u};
  GipWiredQueueProto(&s->out_q, pkt, (uint8_t)sizeof(pkt));
}

static void queue_led_on(struct gip_wired_session* s) {
  uint8_t pkt[7] = {GIP_CMD_LED, GIP_OPT_INTERNAL, next_seq(&s->seq_sys),
                    0x03u, 0x00u, 0x01u, 0x14u};
  GipWiredQueueProto(&s->out_q, pkt, (uint8_t)sizeof(pkt));
}

static void queue_auth_ok(struct gip_wired_session* s) {
  uint8_t pkt[6] = {GIP_CMD_AUTHENTICATE, GIP_OPT_INTERNAL,
                    next_seq(&s->seq_sys), 0x02u, 0x01u, 0x00u};
  GipWiredQueueProto(&s->out_q, pkt, (uint8_t)sizeof(pkt));
}

static void queue_identify_req(struct gip_wired_session* s) {
  uint8_t pkt[4] = {GIP_CMD_IDENTIFY, GIP_OPT_INTERNAL, next_seq(&s->seq_sys),
                    0x00u};
  GipWiredQueueProto(&s->out_q, pkt, (uint8_t)sizeof(pkt));
}

static void queue_rumble_pkt(struct gip_wired_session* s, uint8_t trig_l,
                             uint8_t trig_r, uint8_t left, uint8_t right,
                             uint8_t duration, uint8_t repeat_cnt,
                             uint8_t delay) {
  uint8_t pkt[13] = {GIP_CMD_RUMBLE,
                     0x00u,
                     next_seq(&s->out_q.rumble_seq),
                     0x09u,
                     0x00u,
                     0x0Fu,
                     trig_l,
                     trig_r,
                     left,
                     right,
                     duration,
                     delay,
                     repeat_cnt};
  GipWiredQueueProto(&s->out_q, pkt, (uint8_t)sizeof(pkt));
}

static void queue_ack(struct gip_wired_session* s, uint8_t cmd, uint8_t opts,
                      uint8_t seq, uint16_t progress, uint16_t remaining) {
  uint8_t pkt[13] = {
      GIP_CMD_ACKNOWLEDGE,
      GIP_OPT_INTERNAL,
      seq,
      0x09u,
      0x00u,
      cmd,
      (uint8_t)(opts & GIP_OPT_INTERNAL),
      (uint8_t)(progress & 0xFFu),
      (uint8_t)((progress >> 8) & 0xFFu),
      0x00u,
      0x00u,
      (uint8_t)(remaining & 0xFFu),
      (uint8_t)((remaining >> 8) & 0xFFu),
  };
  GipWiredQueueProto(&s->out_q, pkt, (uint8_t)sizeof(pkt));
}

void GipWiredSessionInit(struct gip_wired_session* s,
                         const struct gip_wired_profile* profile) {
  if (!s) return;
  memset(s, 0, sizeof(*s));
  s->profile = profile;
  s->seq_sys = 1u;
  s->seq_led = 1u;
  s->out_q.rumble_seq = 1u;
  if (!profile) return;

  s->need_disable_audio_if =
      (profile->quirks & GIP_QUIRK_DISABLE_AUDIO_INTERFACE) ? 1u : 0u;
  s->wait_read_before_init =
      (profile->quirks & GIP_QUIRK_READ_BEFORE_INIT) ? 1u : 0u;

  if (!s->wait_read_before_init &&
      (profile->quirks & GIP_QUIRK_POWER_BEFORE_ANNOUNCE)) {
    queue_power_on(s);
    s->init_kick_sent = 1u;
  }
}

void GipWiredSessionOnFirstReadOrTimeout(struct gip_wired_session* s) {
  if (!s || !s->profile) return;
  if (s->wait_read_before_init && !s->init_kick_sent) {
    s->init_kick_sent = 1u;
    if (s->profile->quirks & GIP_QUIRK_POWER_BEFORE_ANNOUNCE) {
      queue_power_on(s);
    }
  }
}

int GipWiredParseGamepadPayload(const uint8_t* payload, size_t len,
                                struct gip_wired_xinput_state* out) {
  if (!payload || !out || len < 14u) return 0;

  uint16_t raw = (uint16_t)payload[0] | (uint16_t)((uint16_t)payload[1] << 8);
  uint16_t xi = 0u;
  if (raw & 0x0004u) xi |= XI_BTN_START;
  if (raw & 0x0008u) xi |= XI_BTN_BACK;
  if (raw & 0x0010u) xi |= XI_BTN_A;
  if (raw & 0x0020u) xi |= XI_BTN_B;
  if (raw & 0x0040u) xi |= XI_BTN_X;
  if (raw & 0x0080u) xi |= XI_BTN_Y;
  if (raw & 0x0100u) xi |= XI_BTN_DPAD_UP;
  if (raw & 0x0200u) xi |= XI_BTN_DPAD_DOWN;
  if (raw & 0x0400u) xi |= XI_BTN_DPAD_LEFT;
  if (raw & 0x0800u) xi |= XI_BTN_DPAD_RIGHT;
  if (raw & 0x1000u) xi |= XI_BTN_SHOULDER_L;
  if (raw & 0x2000u) xi |= XI_BTN_SHOULDER_R;
  if (raw & 0x4000u) xi |= XI_BTN_THUMB_L;
  if (raw & 0x8000u) xi |= XI_BTN_THUMB_R;

  uint32_t lt10 =
      ((uint32_t)payload[2] | ((uint32_t)payload[3] << 8)) & 0x03FFu;
  uint32_t rt10 =
      ((uint32_t)payload[4] | ((uint32_t)payload[5] << 8)) & 0x03FFu;

  out->buttons = xi;
  out->trigger_left = (uint8_t)((lt10 * 255u) / 1023u);
  out->trigger_right = (uint8_t)((rt10 * 255u) / 1023u);
  out->stick_lx =
      (int16_t)((uint16_t)payload[6] | (uint16_t)((uint16_t)payload[7] << 8));
  out->stick_ly =
      (int16_t)((uint16_t)payload[8] | (uint16_t)((uint16_t)payload[9] << 8));
  out->stick_rx =
      (int16_t)((uint16_t)payload[10] | (uint16_t)((uint16_t)payload[11] << 8));
  out->stick_ry =
      (int16_t)((uint16_t)payload[12] | (uint16_t)((uint16_t)payload[13] << 8));
  return 1;
}

static size_t decode_varint(const uint8_t* p, size_t avail, uint32_t* out_val) {
  uint32_t val = 0u;
  for (size_t i = 0u; i < 4u && i < avail; ++i) {
    uint8_t b = p[i];
    val |= (uint32_t)(b & 0x7Fu) << (i * 7u);
    if ((b & 0x80u) == 0u) {
      *out_val = val;
      return i + 1u;
    }
  }
  return 0u;
}

static void complete_identify_handshake(struct gip_wired_session* s) {
  uint32_t quirks = s->profile ? s->profile->quirks : GIP_QUIRK_NONE;
  if (quirks & GIP_QUIRK_SERIES_POWER_INIT) {
    queue_series_power_init(s);
    queue_power_on(s);
    queue_led_on(s);
    if (quirks & GIP_QUIRK_LED_AUTH_BEFORE_INPUT) {
      queue_auth_ok(s);
    }
    queue_rumble_pkt(s, 0u, 0u, 0u, 0u, 0xFFu, 0xEBu, 0x00u);
  } else {
    queue_power_on(s);
    queue_led_on(s);
    if (quirks & GIP_QUIRK_LED_AUTH_BEFORE_INPUT) {
      queue_auth_ok(s);
    }
    if (quirks & GIP_QUIRK_RUMBLE_SETUP) {
      queue_rumble_pkt(s, 0u, 0u, 0u, 0u, 0xFFu, 0xFFu, 0x00u);
    }
    if (quirks & GIP_QUIRK_POWERA_RUMBLE_KICK) {
      queue_rumble_pkt(s, 4u, 4u, 4u, 4u, 0x05u, 0x01u, 0x00u);
      queue_rumble_pkt(s, 0u, 0u, 0u, 0u, 0xFFu, 0xEBu, 0x00u);
    }
  }
  s->identify_completed = 1u;
  s->handshake_ready = 1u;
}

int GipWiredSessionProcessRx(struct gip_wired_session* s, const uint8_t* buf,
                             size_t len) {
  if (!s || !buf || len < 4u) return 0;

  if (!s->read_seen) {
    s->read_seen = 1u;
    GipWiredSessionOnFirstReadOrTimeout(s);
  }

  int frames = 0;
  size_t off = 0u;
  while (off + 4u <= len) {
    uint8_t cmd = buf[off];
    uint8_t opts = buf[off + 1u];
    uint8_t seq = buf[off + 2u];
    if (cmd == 0u && opts == 0u && seq == 0u) {
      break;
    }

    size_t pos = off + 3u;
    uint32_t payload_len = 0u;
    size_t vn = decode_varint(buf + pos, len - pos, &payload_len);
    if (vn == 0u) break;
    pos += vn;

    int is_chunk = (opts & GIP_OPT_CHUNK) != 0u;
    int is_chunk_start = (opts & GIP_OPT_CHUNK_START) != 0u;
    uint32_t chunk_val = 0u;
    if (is_chunk) {
      size_t cn = decode_varint(buf + pos, len - pos, &chunk_val);
      if (cn == 0u) break;
      pos += cn;
    }

    if (pos + payload_len > len) {
      break;
    }

    const uint8_t* payload = buf + pos;
    off = pos + payload_len;
    ++frames;

    uint32_t progress = payload_len;
    uint32_t remaining = 0u;
    if (is_chunk) {
      if (is_chunk_start) {
        s->identify_total_len =
            (chunk_val <= 0xFFFFu) ? (uint16_t)chunk_val : 0xFFFFu;
        progress = payload_len;
      } else if (payload_len > 0u) {
        progress = chunk_val + payload_len;
      } else {
        progress =
            s->identify_total_len ? (uint32_t)s->identify_total_len : chunk_val;
      }
      if (s->identify_total_len > progress) {
        remaining = (uint32_t)s->identify_total_len - progress;
      }
    }

    if (((opts & GIP_OPT_ACK) != 0u) ||
        (is_chunk && payload_len > 0u && remaining == 0u)) {
      uint16_t p16 = (progress <= 0xFFFFu) ? (uint16_t)progress : 0xFFFFu;
      uint16_t r16 = (remaining <= 0xFFFFu) ? (uint16_t)remaining : 0xFFFFu;
      queue_ack(s, cmd, opts, seq, p16, r16);
    }

    if (cmd == GIP_CMD_ANNOUNCE) {
      queue_identify_req(s);
    } else if (cmd == GIP_CMD_STATUS) {
      if (payload_len >= 1u) {
        s->status_connected = (payload[0] & 0x80u) ? 1u : 0u;
        if (s->status_connected && s->identify_completed &&
            !s->post_connect_led_sent) {
          s->post_connect_led_sent = 1u;
          queue_led_on(s);
        }
      }
    } else if (cmd == GIP_CMD_IDENTIFY) {
      if ((!is_chunk || remaining == 0u) && !s->identify_completed) {
        complete_identify_handshake(s);
      }
    } else if (cmd == GIP_CMD_INPUT) {
      if (GipWiredParseGamepadPayload(payload, payload_len, &s->gamepad)) {
        s->input_ready = 1u;
      }
    } else if (cmd == GIP_CMD_VIRTUAL_KEY) {
      if (payload_len >= 2u && payload[1] == 0x5Bu) {
        s->guide_pressed = (payload[0] != 0u) ? 1u : 0u;
        s->input_ready = 1u;
      }
    }
  }
  return frames;
}

int GipWiredQueueProto(struct gip_output_queue* q, const uint8_t* data,
                       uint8_t len) {
  if (!q || !data || len == 0u || len > GIP_OUT_PKT_MAX) return 0;
  if (q->head - q->tail >= GIP_OUT_QUEUE_CAP) {
    ++q->dropped_proto;
    return 0;
  }
  uint32_t idx = q->head % GIP_OUT_QUEUE_CAP;
  memcpy(q->ring[idx].data, data, len);
  q->ring[idx].len = len;
  ++q->head;
  return 1;
}

static uint8_t scale_motor_u16_to_100(uint16_t v) {
  if (v == 0u) return 0u;
  uint32_t pct = ((uint32_t)v * 100u) / 65535u;
  return (uint8_t)(pct == 0u ? 1u : (pct > 100u ? 100u : pct));
}

void GipWiredQueueRumble(struct gip_output_queue* q, uint16_t left_u16,
                         uint16_t right_u16) {
  if (!q) return;
  uint8_t l = scale_motor_u16_to_100(left_u16);
  uint8_t r = scale_motor_u16_to_100(right_u16);
  if (!q->rumble_pending && l == q->sent_left && r == q->sent_right) {
    return;
  }
  q->req_left = l;
  q->req_right = r;
  q->rumble_pending = 1u;
  q->rumble_force = (l == 0u && r == 0u) ? 1u : 0u;
}

uint8_t GipWiredPopNextTx(struct gip_output_queue* q, uint64_t now_ms,
                          uint8_t out_buf[GIP_OUT_PKT_MAX]) {
  if (!q || !out_buf) return 0u;
  if (q->tail != q->head) {
    uint32_t idx = q->tail % GIP_OUT_QUEUE_CAP;
    uint8_t n = q->ring[idx].len;
    memcpy(out_buf, q->ring[idx].data, n);
    ++q->tail;
    return n;
  }

  if (!q->rumble_pending) return 0u;

  uint8_t is_stop = (q->req_left == 0u && q->req_right == 0u) ? 1u : 0u;
  uint32_t min_gap =
      is_stop ? GIP_RUMBLE_STOP_INTERVAL_MS : GIP_RUMBLE_MIN_INTERVAL_MS;
  if (q->last_rumble_ms != 0u &&
      (now_ms < q->last_rumble_ms ||
       (now_ms - q->last_rumble_ms) < (uint64_t)min_gap)) {
    return 0u;
  }

  q->rumble_pending = 0u;
  q->rumble_force = 0u;
  if (q->req_left == q->sent_left && q->req_right == q->sent_right) {
    return 0u;
  }

  q->sent_left = q->req_left;
  q->sent_right = q->req_right;
  q->last_rumble_ms = now_ms ? now_ms : 1u;
  if (q->rumble_seq == 0u) q->rumble_seq = 1u;
  uint8_t seq = q->rumble_seq++;
  if (q->rumble_seq == 0u) q->rumble_seq = 1u;

  static const uint8_t kHdr[8] = {GIP_CMD_RUMBLE, 0x00u, 0x00u, 0x09u,
                                  0x00u,          0x0Fu, 0x00u, 0x00u};
  memcpy(out_buf, kHdr, 8u);
  out_buf[2] = seq;
  out_buf[8] = q->sent_left;
  out_buf[9] = q->sent_right;
  out_buf[10] = 0xFFu;
  out_buf[11] = 0x00u;
  out_buf[12] = 0xEBu;
  return 13u;
}

uint16_t GipWiredUpdateGuideState(uint8_t guide_pressed,
                                  uint64_t now_ms,
                                  uint64_t* down_ms,
                                  uint64_t* last_sent_ms,
                                  uint8_t* hold_sent,
                                  uint8_t* out_fire_short_cb) {
  if (out_fire_short_cb) *out_fire_short_cb = 0u;
  if (!down_ms || !last_sent_ms || !hold_sent) return 0u;

  if (guide_pressed != 0u) {
    if (*down_ms == 0u) {
      *down_ms = now_ms ? now_ms : 1u;
      *hold_sent = 0u;
    }
    uint64_t held = (now_ms >= *down_ms) ? (now_ms - *down_ms) : 0u;
    if (*hold_sent || held >= (uint64_t)XI_GUIDE_HOLD_BIT_MS) {
      *hold_sent = 1u;
      return XI_BTN_GUIDE;
    }
    return 0u;
  }

  if (*down_ms != 0u) {
    uint64_t held = (now_ms >= *down_ms) ? (now_ms - *down_ms) : 0u;
    uint8_t was_hold = *hold_sent;
    *down_ms = 0u;
    *hold_sent = 0u;
    if (!was_hold && held < (uint64_t)XI_GUIDE_HOLD_BIT_MS &&
        (*last_sent_ms == 0u ||
         (now_ms >= *last_sent_ms &&
          (now_ms - *last_sent_ms) >= (uint64_t)XI_GUIDE_DEBOUNCE_MS))) {
      *last_sent_ms = now_ms ? now_ms : 1u;
      if (out_fire_short_cb) *out_fire_short_cb = 1u;
    }
  } else {
    *hold_sent = 0u;
  }
  return 0u;
}
