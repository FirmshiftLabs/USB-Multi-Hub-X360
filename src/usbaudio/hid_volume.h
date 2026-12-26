// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef USB_AUDIO360_HID_VOLUME_H_
#define USB_AUDIO360_HID_VOLUME_H_

#include <stddef.h>
#include <stdint.h>
#include <string.h>

// Portable USB HID 1.11 Consumer Control volume/mute parser, decoder,
// interface scorer, and hold/debounce policy.
// Pure C++11: no kernel/XDK types, no allocation, no floating point, no STL.
// All structs are POD and zero-initializable for -fno-zero-initialized-in-bss.
namespace hid_volume {

enum ButtonMask {
  kBtnNone = 0x00u,
  kBtnVolUp = 0x01u,    // Usage Page 0x0C, Usage 0xE9 (Volume Increment)
  kBtnVolDown = 0x02u,  // Usage Page 0x0C, Usage 0xEA (Volume Decrement)
  kBtnMute = 0x04u,     // Usage Page 0x0C, Usage 0xE2 (Mute)
};

enum BindingKind {
  kBindingNone = 0u,
  kBindingVariable = 1u,
  kBindingArray = 2u,
};

struct ControlBinding {
  uint8_t kind;
  uint8_t report_id;      // 0 when !has_report_id; 1..255 when has_report_id.
  uint8_t bit_size;       // 1..32
  uint8_t report_count;   // 1 for Variable; 1..16 for Array.
  uint16_t bit_offset;    // Payload bit offset after optional 1B Report ID.
  uint8_t is_signed;      // 1 if logical_min < 0.
  uint8_t is_relative;    // 1 if Variable Input has Relative flag (0x04).
  int32_t target_value;   // Matching integer value for Array bindings.
};

struct ReportMap {
  uint8_t valid;
  uint8_t has_report_id;
  uint8_t uses_array;
  uint8_t control_mask;   // Bitmask of ButtonMask entries bound.
  ControlBinding vol_up;
  ControlBinding vol_down;
  ControlBinding mute;

  void Reset() { memset(this, 0, sizeof(*this)); }
};

struct DecodeResult {
  uint8_t matched;     // 1 if packet Report ID & length matched >=1 binding.
  uint8_t held_mask;   // Non-relative active ButtonMask state.
  uint8_t pulse_mask;  // Relative ButtonMask pulses emitted by this packet.
};

struct StepOutput {
  int8_t volume_delta;   // -5, 0, or +5
  uint8_t toggle_mute;   // 1 to toggle output mute
  uint8_t action_count;  // Number of actions emitted (0..2)
};

namespace detail {

const uint32_t kUsageVolUp = 0x000C00E9u;
const uint32_t kUsageVolDown = 0x000C00EAu;
const uint32_t kUsageMute = 0x000C00E2u;

const size_t kMaxStateStack = 8u;
const size_t kMaxUsageSpans = 64u;
const size_t kMaxReportCursors = 16u;
const size_t kMaxReportBytes = 64u;
const uint32_t kMaxArrayCount = 16u;

struct GlobalState {
  uint16_t usage_page;
  int32_t logical_min;
  int32_t logical_max;
  uint32_t logical_max_u;
  uint32_t report_size;
  uint32_t report_count;
  uint8_t report_id;
};

struct UsageSpan {
  uint32_t min_u;
  uint32_t max_u;
};

struct LocalState {
  UsageSpan spans[kMaxUsageSpans];
  size_t span_count;
  uint8_t has_usage_min;
  uint8_t has_usage_max;
  uint32_t usage_min;
  uint32_t usage_max;

  void Reset() { memset(this, 0, sizeof(*this)); }
};

struct ReportCursor {
  uint8_t report_id;
  uint8_t used;
  uint32_t bit_offset;
};

inline uint32_t DecodeUnsignedLe(const uint8_t* data, size_t len) {
  uint32_t v = 0u;
  for (size_t i = 0u; i < len; ++i) {
    v |= (uint32_t)data[i] << (i * 8u);
  }
  return v;
}

inline int32_t DecodeSignedLe(const uint8_t* data, size_t len) {
  uint32_t u = DecodeUnsignedLe(data, len);
  if (len == 1u && (u & 0x80u)) u |= 0xFFFFFF00u;
  else if (len == 2u && (u & 0x8000u)) u |= 0xFFFF0000u;
  else if (len == 3u && (u & 0x800000u)) u |= 0xFF000000u;
  return (int32_t)u;
}

inline uint32_t ExpandUsage(const GlobalState& g, uint32_t uval, size_t dlen) {
  if (dlen == 4u) return uval;
  return ((uint32_t)g.usage_page << 16) | (uval & 0xFFFFu);
}

inline void AppendSpan(LocalState* local, uint32_t min_u, uint32_t max_u) {
  if (local->span_count >= kMaxUsageSpans) return;
  if (min_u > max_u) return;
  if ((min_u >> 16) != (max_u >> 16)) return;
  local->spans[local->span_count].min_u = min_u;
  local->spans[local->span_count].max_u = max_u;
  ++local->span_count;
}

inline uint32_t ResolveUsageAt(const LocalState& local, uint32_t index,
                               bool* found) {
  if (local.span_count == 0u) {
    *found = false;
    return 0u;
  }
  uint64_t pos = 0u;
  uint32_t last_usage = local.spans[local.span_count - 1u].max_u;
  for (size_t s = 0u; s < local.span_count; ++s) {
    const UsageSpan& sp = local.spans[s];
    uint64_t span_len = (uint64_t)(sp.max_u - sp.min_u) + 1u;
    if ((uint64_t)index < pos + span_len) {
      *found = true;
      return sp.min_u + (uint32_t)((uint64_t)index - pos);
    }
    pos += span_len;
  }
  // Per HID 1.11 section 6.2.2.8: when Report Count exceeds defined usages,
  // the last usage is repeated for remaining fields.
  *found = true;
  return last_usage;
}

inline uint32_t* FindOrCreateCursor(ReportCursor cursors[kMaxReportCursors],
                                    uint8_t report_id) {
  for (size_t i = 0u; i < kMaxReportCursors; ++i) {
    if (cursors[i].used && cursors[i].report_id == report_id) {
      return &cursors[i].bit_offset;
    }
  }
  for (size_t i = 0u; i < kMaxReportCursors; ++i) {
    if (!cursors[i].used) {
      cursors[i].used = 1u;
      cursors[i].report_id = report_id;
      cursors[i].bit_offset = 0u;
      return &cursors[i].bit_offset;
    }
  }
  return 0;
}

inline ControlBinding* BindingForUsage(ReportMap* map, uint32_t usage,
                                       uint8_t* out_mask) {
  if (usage == kUsageVolUp) {
    if (out_mask) *out_mask = kBtnVolUp;
    return &map->vol_up;
  }
  if (usage == kUsageVolDown) {
    if (out_mask) *out_mask = kBtnVolDown;
    return &map->vol_down;
  }
  if (usage == kUsageMute) {
    if (out_mask) *out_mask = kBtnMute;
    return &map->mute;
  }
  return 0;
}

inline bool FitsInBits(int64_t value, uint32_t bit_size, bool is_signed) {
  if (bit_size == 0u || bit_size > 32u) return false;
  if (is_signed) {
    if (bit_size == 32u) {
      return value >= (int64_t)(-2147483647LL - 1LL) &&
             value <= (int64_t)2147483647LL;
    }
    int64_t lo = -(1LL << (bit_size - 1u));
    int64_t hi = (1LL << (bit_size - 1u)) - 1LL;
    return value >= lo && value <= hi;
  } else {
    if (bit_size == 32u) {
      return value >= 0 && value <= (int64_t)0xFFFFFFFFULL;
    }
    int64_t hi = (int64_t)((1ULL << bit_size) - 1ULL);
    return value >= 0 && value <= hi;
  }
}

inline uint32_t ExtractBitsRaw(const uint8_t* payload, size_t payload_len,
                               uint32_t bit_offset, uint32_t bit_size) {
  uint32_t val = 0u;
  for (uint32_t b = 0u; b < bit_size; ++b) {
    uint32_t bit_idx = bit_offset + b;
    size_t byte_idx = (size_t)(bit_idx >> 3);
    if (byte_idx >= payload_len) break;
    uint32_t bit = ((uint32_t)payload[byte_idx] >> (bit_idx & 7u)) & 1u;
    val |= (bit << b);
  }
  return val;
}

inline int32_t SignExtend(uint32_t raw, uint32_t bit_size) {
  if (bit_size == 0u || bit_size >= 32u) return (int32_t)raw;
  uint32_t sign_bit = 1u << (bit_size - 1u);
  if (raw & sign_bit) {
    uint32_t mask = ~((1u << bit_size) - 1u);
    return (int32_t)(raw | mask);
  }
  return (int32_t)raw;
}

inline void RecomputeSummary(ReportMap* map) {
  uint8_t mask = 0u;
  uint8_t arr = 0u;
  if (map->has_report_id) {
    if (map->vol_up.kind != kBindingNone && map->vol_up.report_id == 0u)
      memset(&map->vol_up, 0, sizeof(map->vol_up));
    if (map->vol_down.kind != kBindingNone && map->vol_down.report_id == 0u)
      memset(&map->vol_down, 0, sizeof(map->vol_down));
    if (map->mute.kind != kBindingNone && map->mute.report_id == 0u)
      memset(&map->mute, 0, sizeof(map->mute));
  }
  if (map->vol_up.kind != kBindingNone) {
    mask |= kBtnVolUp;
    if (map->vol_up.kind == kBindingArray) arr = 1u;
  }
  if (map->vol_down.kind != kBindingNone) {
    mask |= kBtnVolDown;
    if (map->vol_down.kind == kBindingArray) arr = 1u;
  }
  if (map->mute.kind != kBindingNone) {
    mask |= kBtnMute;
    if (map->mute.kind == kBindingArray) arr = 1u;
  }
  map->control_mask = mask;
  map->uses_array = arr;
  map->valid = (mask != 0u) ? 1u : 0u;
}

inline size_t RequiredPayloadBytes(const ControlBinding& b) {
  uint32_t total_bits = (uint32_t)b.bit_offset +
                        (uint32_t)b.bit_size * (uint32_t)b.report_count;
  return (size_t)((total_bits + 7u) >> 3);
}

inline bool EvalBinding(const ControlBinding& b, const uint8_t* payload,
                        size_t payload_len) {
  if (b.kind == kBindingVariable) {
    uint32_t raw = ExtractBitsRaw(payload, payload_len, b.bit_offset,
                                  b.bit_size);
    if (b.is_signed && b.bit_size > 1u) {
      return SignExtend(raw, b.bit_size) > 0;
    }
    return raw != 0u;
  }
  if (b.kind == kBindingArray) {
    for (uint32_t i = 0u; i < b.report_count; ++i) {
      uint32_t offset = (uint32_t)b.bit_offset + i * (uint32_t)b.bit_size;
      uint32_t raw = ExtractBitsRaw(payload, payload_len, offset, b.bit_size);
      int32_t val = b.is_signed ? SignExtend(raw, b.bit_size) : (int32_t)raw;
      if (val == b.target_value) return true;
    }
  }
  return false;
}

}  // namespace detail

inline bool ParseReportDescriptor(const uint8_t* desc, size_t len,
                                  ReportMap* out) {
  if (!out) return false;
  out->Reset();
  if (!desc || len == 0u) return false;

  detail::GlobalState global = {};
  detail::GlobalState stack[detail::kMaxStateStack] = {};
  size_t stack_depth = 0u;
  detail::LocalState local = {};
  detail::ReportCursor cursors[detail::kMaxReportCursors] = {};

  size_t pos = 0u;
  while (pos < len) {
    const uint8_t b0 = desc[pos];

    // Long item (HID 1.11 section 6.2.2.3): 0xFE, data_size, tag, data...
    if (b0 == 0xFEu) {
      if (pos + 3u > len) break;
      size_t long_len = desc[pos + 1u];
      if (pos + 3u + long_len > len) break;
      pos += 3u + long_len;
      continue;
    }

    const uint8_t size_code = b0 & 0x03u;
    const size_t data_len = (size_code == 3u) ? 4u : (size_t)size_code;
    if (pos + 1u + data_len > len) break;

    const uint8_t b_type = (b0 >> 2) & 0x03u;
    const uint8_t b_tag = (b0 >> 4) & 0x0Fu;
    const uint8_t* data = desc + pos + 1u;
    const uint32_t uval = detail::DecodeUnsignedLe(data, data_len);
    const int32_t sval = detail::DecodeSignedLe(data, data_len);
    pos += 1u + data_len;

    if (b_type == 1u) {
      // Global items
      switch (b_tag) {
        case 0x00u:  // Usage Page
          if (uval <= 0xFFFFu) global.usage_page = (uint16_t)uval;
          break;
        case 0x01u:  // Logical Minimum
          global.logical_min = sval;
          break;
        case 0x02u:  // Logical Maximum
          global.logical_max = sval;
          global.logical_max_u = uval;
          break;
        case 0x07u:  // Report Size
          global.report_size = uval;
          break;
        case 0x08u:  // Report ID
          if (uval == 0u || uval > 255u) {
            out->Reset();
            return false;
          }
          out->has_report_id = 1u;
          global.report_id = (uint8_t)uval;
          break;
        case 0x09u:  // Report Count
          global.report_count = uval;
          break;
        case 0x0Au:  // Push
          if (stack_depth >= detail::kMaxStateStack) {
            out->Reset();
            return false;
          }
          stack[stack_depth++] = global;
          break;
        case 0x0Bu:  // Pop
          if (stack_depth == 0u) {
            out->Reset();
            return false;
          }
          global = stack[--stack_depth];
          break;
        default:
          break;
      }
    } else if (b_type == 2u) {
      // Local items
      switch (b_tag) {
        case 0x00u: {  // Usage
          uint32_t u = detail::ExpandUsage(global, uval, data_len);
          detail::AppendSpan(&local, u, u);
          break;
        }
        case 0x01u: {  // Usage Minimum
          local.usage_min = detail::ExpandUsage(global, uval, data_len);
          local.has_usage_min = 1u;
          if (local.has_usage_max) {
            detail::AppendSpan(&local, local.usage_min, local.usage_max);
            local.has_usage_min = 0u;
            local.has_usage_max = 0u;
          }
          break;
        }
        case 0x02u: {  // Usage Maximum
          local.usage_max = detail::ExpandUsage(global, uval, data_len);
          local.has_usage_max = 1u;
          if (local.has_usage_min) {
            detail::AppendSpan(&local, local.usage_min, local.usage_max);
            local.has_usage_min = 0u;
            local.has_usage_max = 0u;
          }
          break;
        }
        default:
          break;
      }
    } else if (b_type == 0u) {
      // Main items: Input (0x08), Output (0x09), Collection (0x0A),
      // Feature (0x0B), End Collection (0x0C), etc.
      if (b_tag == 0x08u) {
        // Input item
        if (global.report_size == 0u || global.report_count == 0u) {
          local.Reset();
          continue;
        }
        if (out->has_report_id && global.report_id == 0u) {
          out->Reset();
          return false;
        }
        uint32_t* cursor = detail::FindOrCreateCursor(cursors,
                                                      global.report_id);
        if (!cursor) {
          local.Reset();
          continue;
        }
        const uint32_t base_bit = *cursor;
        const uint64_t item_bits = (uint64_t)global.report_size *
                                   (uint64_t)global.report_count;
        const uint32_t id_overhead = out->has_report_id ? 1u : 0u;
        const bool is_data = (uval & 0x01u) == 0u;
        const bool is_variable = (uval & 0x02u) != 0u;
        const bool is_relative = (uval & 0x04u) != 0u;
        const bool is_signed = global.logical_min < 0;

        if (is_data && local.span_count > 0u &&
            global.report_size <= 32u && global.report_count <= 512u) {
          if (is_variable) {
            for (uint32_t i = 0u; i < global.report_count; ++i) {
              bool found = false;
              uint32_t usage = detail::ResolveUsageAt(local, i, &found);
              if (!found) break;
              uint8_t btn_mask = 0u;
              ControlBinding* binding =
                  detail::BindingForUsage(out, usage, &btn_mask);
              if (!binding || binding->kind != kBindingNone) continue;
              uint64_t field_bit = (uint64_t)base_bit +
                                   (uint64_t)i * (uint64_t)global.report_size;
              uint64_t end_byte = ((field_bit + (uint64_t)global.report_size +
                                    7u) >> 3) +
                                  id_overhead;
              if (end_byte > detail::kMaxReportBytes || field_bit > 0xFFFFu)
                continue;
              binding->kind = kBindingVariable;
              binding->report_id = out->has_report_id ? global.report_id : 0u;
              binding->bit_size = (uint8_t)global.report_size;
              binding->report_count = 1u;
              binding->bit_offset = (uint16_t)field_bit;
              binding->is_signed = is_signed ? 1u : 0u;
              binding->is_relative = is_relative ? 1u : 0u;
              binding->target_value = 0;
              out->control_mask |= btn_mask;
            }
          } else {
            // Array Input item
            const uint32_t arr_count =
                global.report_count <= detail::kMaxArrayCount
                    ? global.report_count
                    : detail::kMaxArrayCount;
            uint64_t end_byte = ((uint64_t)base_bit +
                                 (uint64_t)global.report_size * arr_count +
                                 7u) >> 3;
            const int64_t eff_logical_max =
                (global.logical_min >= 0 && global.logical_max < 0)
                    ? (int64_t)global.logical_max_u
                    : (int64_t)global.logical_max;
            if (end_byte + id_overhead <= detail::kMaxReportBytes &&
                base_bit <= 0xFFFFu &&
                (int64_t)global.logical_min <= eff_logical_max) {
              const uint32_t targets[3] = {
                detail::kUsageVolUp,
                detail::kUsageVolDown,
                detail::kUsageMute,
              };
              uint64_t idx = 0u;
              for (size_t s = 0u; s < local.span_count; ++s) {
                const detail::UsageSpan& sp = local.spans[s];
                for (size_t t = 0u; t < 3u; ++t) {
                  uint32_t target = targets[t];
                  if (sp.min_u <= target && target <= sp.max_u) {
                    uint8_t btn_mask = 0u;
                    ControlBinding* binding =
                        detail::BindingForUsage(out, target, &btn_mask);
                    if (!binding || binding->kind != kBindingNone) continue;
                    int64_t raw = (int64_t)global.logical_min +
                                  (int64_t)(idx + (target - sp.min_u));
                    if (raw == 0 ||
                        raw < (int64_t)global.logical_min ||
                        raw > eff_logical_max) {
                      continue;
                    }
                    if (!detail::FitsInBits(raw, global.report_size,
                                            is_signed)) {
                      continue;
                    }
                    binding->kind = kBindingArray;
                    binding->report_id =
                        out->has_report_id ? global.report_id : 0u;
                    binding->bit_size = (uint8_t)global.report_size;
                    binding->report_count = (uint8_t)arr_count;
                    binding->bit_offset = (uint16_t)base_bit;
                    binding->is_signed = is_signed ? 1u : 0u;
                    binding->is_relative = 0u;
                    binding->target_value = (int32_t)raw;
                    out->control_mask |= btn_mask;
                    out->uses_array = 1u;
                  }
                }
                idx += (uint64_t)(sp.max_u - sp.min_u) + 1u;
              }
            }
          }
        }
        if (item_bits <= 0xFFFFFFFFULL - (uint64_t)*cursor) {
          *cursor += (uint32_t)item_bits;
        } else {
          *cursor = 0xFFFFFFFFu;
        }
      }
      // Every Main item clears local state (HID 1.11 section 6.2.2.8).
      local.Reset();
    }
  }

  detail::RecomputeSummary(out);
  return out->valid != 0u;
}

// OHCI 17559 Interrupt IN may leave UsbTrb.length as bytes_received,
// bytes_remaining (0 on full packet), 0 after single-TD submission, or
// unchanged max_packet. With a pre-zeroed DMA buffer, falling back to
// max_packet when reported_len is 0 or out of bounds handles all cases.
inline size_t ResolveInterruptLength(size_t reported_len, size_t max_packet) {
  if (reported_len > 0u && reported_len <= max_packet) return reported_len;
  return max_packet;
}

inline bool DecodeReport(const ReportMap& map, const uint8_t* packet,
                         size_t packet_len, uint8_t prev_held_mask,
                         DecodeResult* out) {
  if (!out) return false;
  out->matched = 0u;
  out->held_mask = prev_held_mask;
  out->pulse_mask = 0u;

  if (!map.valid || !packet || packet_len == 0u) return false;

  uint8_t pkt_id = 0u;
  const uint8_t* payload = packet;
  size_t payload_len = packet_len;
  if (map.has_report_id) {
    if (packet_len < 2u || packet[0] == 0u) return false;
    pkt_id = packet[0];
    payload = packet + 1u;
    payload_len = packet_len - 1u;
  }

  const ControlBinding* bindings[3] = {
    &map.vol_up,
    &map.vol_down,
    &map.mute,
  };
  const uint8_t masks[3] = {
    kBtnVolUp,
    kBtnVolDown,
    kBtnMute,
  };

  uint8_t report_held_scope = 0u;
  uint8_t active_held = 0u;
  uint8_t pulse_mask = 0u;
  bool any_match = false;

  for (size_t i = 0u; i < 3u; ++i) {
    const ControlBinding& b = *bindings[i];
    if (b.kind == kBindingNone || b.report_id != pkt_id) continue;
    any_match = true;
    size_t req = detail::RequiredPayloadBytes(b);
    if (req > payload_len) return false;
    bool active = detail::EvalBinding(b, payload, payload_len);
    if (b.kind == kBindingVariable && b.is_relative) {
      if (active) pulse_mask |= masks[i];
    } else {
      report_held_scope |= masks[i];
      if (active) active_held |= masks[i];
    }
  }

  if (!any_match) return false;

  out->matched = 1u;
  out->held_mask = (uint8_t)((prev_held_mask & ~report_held_scope) |
                             active_held);
  out->pulse_mask = pulse_mask;
  return true;
}

inline unsigned ScoreCandidateInterface(bool has_interrupt_in,
                                        const ReportMap& map) {
  if (!has_interrupt_in || !map.valid || map.control_mask == 0u) return 0u;
  unsigned score = 1u;
  if (map.control_mask & kBtnVolUp) score += 4u;
  if (map.control_mask & kBtnVolDown) score += 4u;
  if (map.control_mask & kBtnMute) score += 2u;
  return score;
}

class Policy {
 public:
  static const uint32_t kInitialRepeatDelayMs = 500u;
  static const uint32_t kRepeatIntervalMs = 200u;
  static const uint32_t kVolumeDebounceMs = 50u;
  static const uint32_t kMuteDebounceMs = 150u;
  static const uint32_t kMaxContinuousHoldMs = 5000u;
  static const int8_t kVolumeStep = 5;

  void Reset() {
    active_vol_btn_ = 0u;
    hold_timed_out_ = 0u;
    repeated_ = 0u;
    have_vol_time_ = 0u;
    have_mute_time_ = 0u;
    last_vol_btn_ = 0u;
    hold_start_ms_ = 0u;
    last_action_ms_ = 0u;
    last_vol_edge_ms_ = 0u;
    last_mute_edge_ms_ = 0u;
  }

  StepOutput Poll(uint8_t latched_edges, uint8_t held_mask, uint32_t now_ms) {
    StepOutput out = {};

    // Mute: edge-only toggle with debounce, never repeats while held.
    if (latched_edges & kBtnMute) {
      if (!have_mute_time_ ||
          (uint32_t)(now_ms - last_mute_edge_ms_) >= kMuteDebounceMs) {
        have_mute_time_ = 1u;
        last_mute_edge_ms_ = now_ms;
        out.toggle_mute = 1u;
        ++out.action_count;
      }
    }

    const uint8_t vol_edges = (uint8_t)(latched_edges &
                                        (kBtnVolUp | kBtnVolDown));
    const uint8_t vol_held = (uint8_t)(held_mask & (kBtnVolUp | kBtnVolDown));

    // Simultaneous Vol+ and Vol- cancels hold and emits nothing.
    if (vol_edges == (kBtnVolUp | kBtnVolDown) ||
        vol_held == (kBtnVolUp | kBtnVolDown)) {
      active_vol_btn_ = 0u;
      hold_timed_out_ = 0u;
      repeated_ = 0u;
      return out;
    }

    if (vol_edges != 0u) {
      const uint8_t btn = vol_edges;
      const bool bounce =
          have_vol_time_ && last_vol_btn_ == btn &&
          (uint32_t)(now_ms - last_vol_edge_ms_) < kVolumeDebounceMs;
      if (!bounce) {
        have_vol_time_ = 1u;
        last_vol_btn_ = btn;
        last_vol_edge_ms_ = now_ms;
        out.volume_delta = (btn == kBtnVolUp) ? kVolumeStep
                                              : (int8_t)(-kVolumeStep);
        ++out.action_count;
        if (vol_held == btn) {
          active_vol_btn_ = btn;
          hold_start_ms_ = now_ms;
          last_action_ms_ = now_ms;
          repeated_ = 0u;
          hold_timed_out_ = 0u;
        } else {
          // Quick tap released before worker poll.
          active_vol_btn_ = 0u;
          repeated_ = 0u;
          hold_timed_out_ = 0u;
        }
      } else if (vol_held == btn && active_vol_btn_ != btn) {
        // Contact bounce while transitioning into a steady hold: suppress
        // duplicate step, but arm hold-repeat cleanly.
        active_vol_btn_ = btn;
        hold_start_ms_ = now_ms;
        last_action_ms_ = now_ms;
        repeated_ = 0u;
        hold_timed_out_ = 0u;
      }
      return out;
    }

    // No new edge: process steady hold or release.
    if (vol_held == 0u || vol_held != active_vol_btn_) {
      active_vol_btn_ = 0u;
      repeated_ = 0u;
      hold_timed_out_ = 0u;
      return out;
    }

    if (hold_timed_out_) return out;

    if ((uint32_t)(now_ms - hold_start_ms_) >= kMaxContinuousHoldMs) {
      hold_timed_out_ = 1u;
      return out;
    }

    if (!repeated_) {
      if ((uint32_t)(now_ms - hold_start_ms_) >= kInitialRepeatDelayMs) {
        repeated_ = 1u;
        last_action_ms_ = now_ms;
        out.volume_delta = (active_vol_btn_ == kBtnVolUp)
                               ? kVolumeStep
                               : (int8_t)(-kVolumeStep);
        ++out.action_count;
      }
    } else if ((uint32_t)(now_ms - last_action_ms_) >= kRepeatIntervalMs) {
      last_action_ms_ = now_ms;
      out.volume_delta = (active_vol_btn_ == kBtnVolUp)
                             ? kVolumeStep
                             : (int8_t)(-kVolumeStep);
      ++out.action_count;
    }

    return out;
  }

 private:
  uint8_t active_vol_btn_;
  uint8_t hold_timed_out_;
  uint8_t repeated_;
  uint8_t have_vol_time_;
  uint8_t have_mute_time_;
  uint8_t last_vol_btn_;
  uint32_t hold_start_ms_;
  uint32_t last_action_ms_;
  uint32_t last_vol_edge_ms_;
  uint32_t last_mute_edge_ms_;
};

}  // namespace hid_volume

#endif  // USB_AUDIO360_HID_VOLUME_H_
