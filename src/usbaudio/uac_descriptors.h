// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef USB_AUDIO360_UAC_DESCRIPTORS_H
#define USB_AUDIO360_UAC_DESCRIPTORS_H

#include <stddef.h>
#include <stdint.h>

// Portable discovery only: no USB requests, kernel types, allocation or I/O.
// A discovered format is NOT permission to start streaming. UAC2 rates and
// clock selection require control requests; transport limits are separate.
namespace uac {
typedef unsigned char Byte;
enum Result { kOk, kMalformed, kCapacityExceeded };
enum Sync { kNoSync, kAsynchronous, kAdaptive, kSynchronous };
enum Direction { kPlayback, kCapture };

struct Endpoint {
  Byte address;
  Byte interval;
  unsigned short max_packet_bytes;
  Byte transactions;  // 1..3 for high-speed; host must validate bus speed.
};

struct Format {
  Byte configuration;
  Byte control_interface;
  Byte interface_number;
  Byte alternate;
  Byte version;
  Byte terminal;
  Byte clock;  // Entity ID, not necessarily a clock SOURCE.
  Byte channels;
  Byte sample_bytes;
  Byte valid_bits;
  Direction direction;
  Sync sync;
  Endpoint data;
  Endpoint feedback;
  bool endpoint_rate_control;
  bool rate_48000_known;  // UAC2 deliberately leaves rate discovery to controls.
  bool supports_48000;
  bool fixed_48000;
  bool supports_16000;
  bool fixed_16000;
  bool endpoint_layout_supported;
  bool topology_valid;
};

enum ClockKind { kClockSource, kClockSelector, kClockMultiplier };
struct ClockEntity {
  ClockKind kind;
  Byte id;
  Byte attributes;
  Byte controls;
  Byte input_count;
  Byte inputs[255];
};

const unsigned kMaxPlaybackFeatureUnits = 4;
const unsigned kMaxCaptureFeatureUnits = 4;
const unsigned kMaxFeatureChannels = 3;
const unsigned kMaxSiblingHidInterfaces = 4;

struct PlaybackFeatureUnit {
  Byte id;
  Byte mute_mask;    // bit c (0..2): channel c has writable Mute (CS=0x01)
  Byte volume_mask;  // bit c (0..2): channel c has readable+writable Volume (CS=0x02)
};

struct HidInterfaceInfo {
  Byte interface_number;
  unsigned short report_descriptor_length;
  Byte interrupt_in_address;
  unsigned short interrupt_in_max_packet;
  Byte interrupt_in_interval;
};

// Look up UAC2 clock entities in a specific AudioControl interface. Selectors
// retain ALL input IDs: the active pin must be read using GET_CUR, never guessed.
bool FindClock(const Byte* configuration, size_t available,
               Byte control_interface, Byte entity_id, ClockEntity* entity);
unsigned FindPlaybackFeatureUnits(
    const Byte* configuration, size_t available, Byte control_interface,
    Byte version, Byte streaming_input_terminal,
    PlaybackFeatureUnit* out_units, unsigned capacity);
unsigned FindCaptureFeatureUnits(
    const Byte* configuration, size_t available, Byte control_interface,
    Byte version, Byte capture_streaming_output_terminal,
    PlaybackFeatureUnit* out_units, unsigned capacity);
unsigned FindSiblingHidInterfaces(
    const Byte* configuration, size_t available,
    HidInterfaceInfo* out_hids, unsigned capacity,
    bool* out_has_xinput);
bool ControlReadable(Byte controls, unsigned selector);
bool ControlWritable(Byte controls, unsigned selector);

// In UAC1/UAC2 signed 8.8 dB (1/256 dB per LSB), 0x0000 is 0.0 dB unity
// gain and positive values >= +1.0 dB (e.g. 0x0500 = +5.0 dB on HyperX
// Cloud II) apply hardware boost/clipping. Vendor 0..100 / 0..255 scales
// (e.g. 0x0064 on GameSir G7 Pro) and <= 0 dB maxima remain at raw_max.
inline uint16_t SelectInitialHardwareVolume(uint16_t raw_max) {
  if ((int16_t)raw_max > 0x00FF) return 0x0000u;
  return raw_max;
}

// Microphones often advertise signed 8.8 dB preamp ranges (e.g. +12..+24 dB)
// or non-negative vendor scales (e.g. 0..0x0064 on G7 Pro, 0..0x0500 on
// HyperX 41.03). Keep values <= 0x0600 (+6.0 dB) intact and cap signed
// high-gain preamps at +6.0 dB (0x0600) to prevent overdrive.
inline uint16_t SelectInitialCaptureHardwareVolume(uint16_t raw_max) {
  if ((int16_t)raw_max <= 0x0600) return raw_max;
  return 0x0600u;
}

inline uint16_t SelectInitialCaptureHardwareVolumeRange(
    bool have_min, uint16_t raw_min, uint16_t raw_max,
    bool have_cur, uint16_t raw_cur) {
  if ((int16_t)raw_max <= 0x0600) return raw_max;
  if (have_min && (int16_t)raw_min >= 0) {
    if (have_cur && raw_cur > raw_min &&
        (int16_t)raw_cur <= (int16_t)raw_max) {
      return raw_cur;
    }
    return raw_max;
  }
  return 0x0600u;
}

inline unsigned PreferredUac1CaptureRate(const Format& f) {
  if (f.supports_48000) return 48000u;
  if (f.supports_16000) return 16000u;
  return 0u;
}

inline bool IsFixedUac1CaptureRate(const Format& f) {
  return f.supports_48000 ? f.fixed_48000 : f.fixed_16000;
}

// available is the actual received byte count, NOT the allocation size.
// On any error count is zero and callers must discard all output entries.
Result Discover(const Byte* configuration, size_t available,
                Format* formats, size_t capacity, size_t* count);
}  // namespace uac
#endif
