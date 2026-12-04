// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef USB_AUDIO360_DIAGNOSTICS_PATH_H
#define USB_AUDIO360_DIAGNOSTICS_PATH_H

#include <stddef.h>
#include <stdint.h>
#include <string.h>

inline char DiagnosticsAsciiLower(char c) {
  return (c >= 'A' && c <= 'Z') ? (char)(c + ('a' - 'A')) : c;
}

inline bool DiagnosticsStartsWithIgnoreCase(const char* s, const char* prefix) {
  if (!s || !prefix) return false;
  for (size_t i = 0; prefix[i]; ++i) {
    if (!s[i] || DiagnosticsAsciiLower(s[i]) != DiagnosticsAsciiLower(prefix[i])) {
      return false;
    }
  }
  return true;
}

inline bool DiagnosticsHasDriveColon(const char* p) {
  if (!p) return false;
  for (size_t i = 0; p[i]; ++i) {
    if (p[i] == '\\' || p[i] == '/') return false;
    if (p[i] == ':' && i > 0) return true;
  }
  return false;
}

inline bool DiagnosticsExtractUtf16Path(const uint16_t* buf, size_t byte_len,
                                        char* out, size_t cap) {
  if (out && cap > 0) out[0] = '\0';
  if (!buf || !out || cap <= 1 || byte_len < 2 || (byte_len & 1u) != 0 ||
      byte_len > (cap - 1) * 2u) {
    return false;
  }
  const size_t wlen = byte_len / 2u;
  size_t out_len = 0;
  for (size_t i = 0; i < wlen; ++i) {
    const uint16_t ch = buf[i];
    if (ch == 0) break;
    if (ch < 0x20u || ch > 0x7Eu) {
      out[0] = '\0';
      return false;
    }
    out[out_len++] = (char)ch;
  }
  out[out_len] = '\0';
  return out_len > 0;
}

inline bool DiagnosticsParseVolumePrefix(const char* p, size_t* out_vol_end) {
  if (!p || !p[0]) return false;

  if (DiagnosticsStartsWithIgnoreCase(p, "\\Device\\")) {
    size_t pos = 8;
    while (p[pos] && p[pos] != '\\' && p[pos] != '/') ++pos;
    if (pos <= 8) return false;
    if (DiagnosticsStartsWithIgnoreCase(p, "\\Device\\Harddisk") &&
        (p[pos] == '\\' || p[pos] == '/') &&
        DiagnosticsStartsWithIgnoreCase(p + pos + 1, "Partition")) {
      size_t pos2 = pos + 1;
      while (p[pos2] && p[pos2] != '\\' && p[pos2] != '/') ++pos2;
      if (pos2 > pos + 10) pos = pos2;
    }
    if (out_vol_end) *out_vol_end = pos;
    return true;
  }

  if (DiagnosticsStartsWithIgnoreCase(p, "\\System??\\")) {
    size_t pos = 10;
    while (p[pos] && p[pos] != '\\' && p[pos] != '/') ++pos;
    if (pos <= 10) return false;
    if (out_vol_end) *out_vol_end = pos;
    return true;
  }

  if (strncmp(p, "\\??\\", 4) == 0) {
    size_t pos = 4;
    while (p[pos] && p[pos] != '\\' && p[pos] != '/') ++pos;
    if (pos <= 4) return false;
    if (out_vol_end) *out_vol_end = pos;
    return true;
  }

  if (DiagnosticsHasDriveColon(p)) {
    size_t colon_pos = 0;
    while (p[colon_pos] && p[colon_pos] != ':') ++colon_pos;
    if (colon_pos == 0 || p[colon_pos] != ':') return false;
    const char next = p[colon_pos + 1];
    if (next != '\0' && next != '\\' && next != '/') return false;
    if (out_vol_end) *out_vol_end = colon_pos + 1;
    return true;
  }

  return false;
}

inline bool DiagnosticsIsAbsoluteKernelOrDrivePath(const char* p) {
  size_t vol_end = 0;
  return DiagnosticsParseVolumePrefix(p, &vol_end);
}

inline bool DiagnosticsExtractPluginDir(const char* raw_full_path, char* out,
                                        size_t cap) {
  if (out && cap > 0) out[0] = '\0';
  if (!raw_full_path || !out || cap <= 1) return false;
  size_t vol_end = 0;
  if (!DiagnosticsParseVolumePrefix(raw_full_path, &vol_end)) return false;

  char tmp[260];
  const size_t raw_len = strlen(raw_full_path);
  if (raw_len == 0 || raw_len >= sizeof(tmp)) return false;
  memcpy(tmp, raw_full_path, raw_len + 1);
  for (size_t i = 0; tmp[i]; ++i) {
    if (tmp[i] == '/') tmp[i] = '\\';
  }

  char* slash = 0;
  for (char* cursor = tmp; *cursor; ++cursor) {
    if (*cursor == '\\') slash = cursor;
  }
  if (!slash || (size_t)(slash - tmp) < vol_end) return false;
  *slash = '\0';
  if (!DiagnosticsIsAbsoluteKernelOrDrivePath(tmp)) return false;
  const size_t dir_len = strlen(tmp);
  if (dir_len + 1 > cap) return false;
  memcpy(out, tmp, dir_len + 1);
  return true;
}

inline bool DiagnosticsFormatLogPath(const char* raw, bool has_filename,
                                     char* resolved, size_t capacity) {
  if (!raw || !raw[0] || !resolved || capacity == 0) return false;

  size_t vol_end = 0;
  if (!DiagnosticsParseVolumePrefix(raw, &vol_end)) return false;

  const size_t raw_len = strlen(raw);
  if (raw_len + 2 > capacity) return false;
  memcpy(resolved, raw, raw_len + 1);
  for (size_t i = 0; resolved[i]; ++i) {
    if (resolved[i] == '/') resolved[i] = '\\';
  }

  const char log_name[] = "usb_audio360.log";
  if (has_filename) {
    char* separator = 0;
    for (char* cursor = resolved; *cursor; ++cursor) {
      if (*cursor == '\\') separator = cursor;
    }
    if (!separator || (size_t)(separator - resolved) < vol_end) {
      return false;
    }
    separator[1] = '\0';
  } else {
    size_t cur_len = strlen(resolved);
    if (!cur_len) return false;
    if (resolved[cur_len - 1] != '\\') {
      resolved[cur_len] = '\\';
      resolved[cur_len + 1] = '\0';
    }
  }

  if (strlen(resolved) + sizeof(log_name) > capacity) return false;
  strcat(resolved, log_name);
  return true;
}

inline bool DiagnosticsDeriveSettingsPath(const char* log_path,
                                          bool path_ready,
                                          char* output, size_t capacity) {
  if (!output || !log_path || !path_ready ||
      !DiagnosticsIsAbsoluteKernelOrDrivePath(log_path)) {
    return false;
  }
  size_t length = strlen(log_path);
  // .ini has the same length as .log; reserve suffix room for .bak/.tmp.
  if (length < 4 || length + 5 > capacity) return false;
  if (!DiagnosticsStartsWithIgnoreCase(log_path + length - 4, ".log")) {
    return false;
  }
  memcpy(output, log_path, length + 1);
  strcpy(output + length - 4, ".ini");
  return true;
}

#endif  // USB_AUDIO360_DIAGNOSTICS_PATH_H
