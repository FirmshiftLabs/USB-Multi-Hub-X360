// SPDX-License-Identifier: GPL-3.0-or-later
#include "xtl.h"

#include <string.h>

#include "hub_config.h"

static volatile DWORD g_last_error = 0;
static volatile DWORD g_last_nt_status = 0;

DWORD GetLastError(void) { return g_last_error; }
void SetLastError(DWORD err) { g_last_error = err; }
DWORD HubGetLastNtStatus(void) { return g_last_nt_status; }

#if !defined(HUB_HOST_BUILD)

// Provide C++ ABI stubs so -fno-exceptions -fno-use-cxa-atexit builds never
// pull in Newlib lock/crt0 symbols.
extern "C" void* __dso_handle = 0;
extern "C" int __cxa_atexit(void (*func)(void*), void* arg, void* dso) {
  (void)func;
  (void)arg;
  (void)dso;
  return 0;
}

extern "C" void XapiThreadStartup(void (*start_routine)(void*),
                                  void* start_context) {
  if (start_routine) start_routine(start_context);
  ExTerminateThread(0);
}

extern "C" NTSTATUS HubNtCreateFile(PHANDLE handle_out, DWORD desired_access,
                                    POBJECT_ATTRIBUTES object_attrs,
                                    PIO_STATUS_BLOCK io_status,
                                    PVOID allocation_size,
                                    DWORD file_attributes, DWORD share_access,
                                    DWORD create_disposition,
                                    DWORD create_options) {
  extern NTSTATUS NtCreateFile(
      PHANDLE, DWORD, POBJECT_ATTRIBUTES, PIO_STATUS_BLOCK, PVOID, DWORD, DWORD,
      DWORD, DWORD);
  const uint32_t args[9] = {
      (uint32_t)(uintptr_t)handle_out,
      (uint32_t)desired_access,
      (uint32_t)(uintptr_t)object_attrs,
      (uint32_t)(uintptr_t)io_status,
      (uint32_t)(uintptr_t)allocation_size,
      (uint32_t)file_attributes,
      (uint32_t)share_access,
      (uint32_t)create_disposition,
      (uint32_t)create_options,
  };
  NTSTATUS st = (NTSTATUS)xa_kcall9((const void*)&NtCreateFile, args);
  g_last_nt_status = (DWORD)st;
  return st;
}

#endif  // !HUB_HOST_BUILD

int hub_snprintf(char* out, size_t cap, const char* fmt, ...);

static int ascii_ci_starts_with(const char* s, const char* prefix,
                                size_t* out_len) {
  size_t i = 0;
  while (prefix[i]) {
    char a = s[i];
    char b = prefix[i];
    if (a >= 'A' && a <= 'Z') a = (char)(a + ('a' - 'A'));
    if (b >= 'A' && b <= 'Z') b = (char)(b + ('a' - 'A'));
    if (a != b) return 0;
    ++i;
  }
  if (out_len) *out_len = i;
  return 1;
}

static const char* translate_to_nt_path(const char* path, char* out,
                                        size_t cap) {
  if (!path || !*path || !out || cap == 0) return NULL;
  if (strncmp(path, "\\??\\", 4) == 0) {
    path += 4;
    if (!*path) return NULL;
  }
  if (path[0] == '\\') {
    size_t len = strlen(path);
    if (len >= cap) return NULL;
    memcpy(out, path, len + 1);
    return out;
  }

  size_t prefix_len = 0;
  const char* nt_prefix = NULL;
  if (ascii_ci_starts_with(path, "HubRoot:\\", &prefix_len) ||
      ascii_ci_starts_with(path, "HubRoot:/", &prefix_len)) {
    nt_prefix = HubGetPluginDirNt();
    if (!nt_prefix || !nt_prefix[0]) {
      nt_prefix = HubHasInternalHdd() ? "\\Device\\Harddisk0\\Partition1"
                                      : "\\Device\\Mass0";
    }
  } else if (ascii_ci_starts_with(path, "Hdd:\\", &prefix_len) ||
             ascii_ci_starts_with(path, "Hdd:/", &prefix_len)) {
    nt_prefix = "\\Device\\Harddisk0\\Partition1";
  } else if (ascii_ci_starts_with(path, "Usb0:\\", &prefix_len) ||
             ascii_ci_starts_with(path, "Usb0:/", &prefix_len)) {
    nt_prefix = "\\Device\\Mass0";
  } else if (ascii_ci_starts_with(path, "Usb1:\\", &prefix_len) ||
             ascii_ci_starts_with(path, "Usb1:/", &prefix_len)) {
    nt_prefix = "\\Device\\Mass1";
  } else if (ascii_ci_starts_with(path, "Usb2:\\", &prefix_len) ||
             ascii_ci_starts_with(path, "Usb2:/", &prefix_len)) {
    nt_prefix = "\\Device\\Mass2";
  } else if (ascii_ci_starts_with(path, "Usb3:\\", &prefix_len) ||
             ascii_ci_starts_with(path, "Usb3:/", &prefix_len)) {
    nt_prefix = "\\Device\\Mass3";
  } else if (ascii_ci_starts_with(path, "Game:\\", &prefix_len) ||
             ascii_ci_starts_with(path, "Game:/", &prefix_len)) {
    nt_prefix = HubGetPluginDirNt();
    if (!nt_prefix || !nt_prefix[0]) {
      nt_prefix = HubHasInternalHdd() ? "\\Device\\Harddisk0\\Partition1"
                                      : "\\Device\\Mass0";
    }
  } else {
    // Unknown drive/bare filename: keep as-is with \??\ or fallback
    size_t len = strlen(path);
    if (len >= cap) return NULL;
    memcpy(out, path, len + 1);
    for (size_t i = 0; i < len; ++i) {
      if (out[i] == '/') out[i] = '\\';
    }
    return out;
  }

  const char* rest = path + prefix_len;
  while (*rest == '\\' || *rest == '/') ++rest;
  size_t nt_len = strlen(nt_prefix);
  while (nt_len > 0 &&
         (nt_prefix[nt_len - 1] == '\\' || nt_prefix[nt_len - 1] == '/')) {
    --nt_len;
  }
  int r = hub_snprintf(out, cap, "%.*s\\%s", (int)nt_len, nt_prefix, rest);
  if (r < 0 || (size_t)r >= cap) return NULL;
  for (size_t i = 0; out[i]; ++i) {
    if (out[i] == '/') out[i] = '\\';
  }
  return out;
}

static const char* const kUsbFallbackRoots[] = {
    "\\System??\\Usb:",
    "\\??\\Usb:",
    "\\Device\\Mass0",
    "\\Device\\Mass1",
    "\\Device\\Mass2",
    "\\Device\\Mass3",
};
static const size_t kUsbFallbackRootCount =
    sizeof(kUsbFallbackRoots) / sizeof(kUsbFallbackRoots[0]);

static const char* usb_dos_rest(LPCSTR filename) {
  if (!filename) return NULL;
  const char* p = filename;
  size_t sys_len = 0;
  if (strncmp(p, "\\??\\", 4) == 0) {
    p += 4;
  } else if (ascii_ci_starts_with(p, "\\System??\\", &sys_len)) {
    p += sys_len;
  }
  size_t prefix_len = 0;
  if (ascii_ci_starts_with(p, "Usb:\\", &prefix_len) ||
      ascii_ci_starts_with(p, "Usb:/", &prefix_len)) {
    const char* rest = p + prefix_len;
    while (*rest == '\\' || *rest == '/') ++rest;
    return rest;
  }
  return NULL;
}

static NTSTATUS select_usb_fallback_failure_status(NTSTATUS primary_st,
                                                   int saw_name_not_found,
                                                   NTSTATUS last_fb_st) {
  if (primary_st == (NTSTATUS)0xC0000034L || saw_name_not_found) {
    return (NTSTATUS)0xC0000034L;  // STATUS_OBJECT_NAME_NOT_FOUND
  }
  return primary_st != 0 ? primary_st : last_fb_st;
}

static const char* build_usb_fallback_path(size_t root_index, const char* rest,
                                           char* out, size_t cap) {
  if (root_index >= kUsbFallbackRootCount || !rest || !out || cap == 0) {
    return NULL;
  }
  int n = hub_snprintf(out, cap, "%s\\%s", kUsbFallbackRoots[root_index], rest);
  if (n <= 0 || (size_t)n >= cap) return NULL;
  for (int k = 0; out[k]; ++k) {
    if (out[k] == '/') out[k] = '\\';
  }
  return out;
}

static char ascii_lower_ch(char c) {
  return (c >= 'A' && c <= 'Z') ? (char)(c + ('a' - 'A')) : c;
}

static const char* same_dir_target_leaf(const char* src_path,
                                        const char* dst_path) {
  if (!src_path || !dst_path) return NULL;
  const char* src_slash = strrchr(src_path, '\\');
  const char* dst_slash = strrchr(dst_path, '\\');
  if (!src_slash || !dst_slash || dst_slash[1] == '\0') return NULL;
  size_t src_dir_len = (size_t)(src_slash - src_path);
  size_t dst_dir_len = (size_t)(dst_slash - dst_path);
  if (src_dir_len != dst_dir_len) return NULL;
  for (size_t i = 0; i < src_dir_len; ++i) {
    if (ascii_lower_ch(src_path[i]) != ascii_lower_ch(dst_path[i])) {
      return NULL;
    }
  }
  return dst_slash + 1;
}

#ifdef HUB_HOST_BUILD
extern "C" const char* HubTranslatePathForTest(const char* path, char* out,
                                               size_t cap) {
  return translate_to_nt_path(path, out, cap);
}

extern "C" const char* HubFormatUsbFallbackPathForTest(size_t fallback_index,
                                                       const char* filename,
                                                       char* out, size_t cap) {
  const char* rest = usb_dos_rest(filename);
  if (!rest) return NULL;
  return build_usb_fallback_path(fallback_index, rest, out, cap);
}

extern "C" int HubFormatUsbMovePairForTest(size_t fallback_index,
                                            const char* existing_name,
                                            const char* new_name,
                                            char* out_src, size_t src_cap,
                                            char* out_dst, size_t dst_cap) {
  const char* src_rest = usb_dos_rest(existing_name);
  if (!src_rest ||
      !build_usb_fallback_path(fallback_index, src_rest, out_src, src_cap)) {
    return 0;
  }
  const char* dst_rest = usb_dos_rest(new_name);
  if (dst_rest) {
    return build_usb_fallback_path(fallback_index, dst_rest, out_dst, dst_cap) !=
           NULL;
  }
  return translate_to_nt_path(new_name, out_dst, dst_cap) != NULL;
}

extern "C" int HubFormatMassMovePairForTest(size_t root_index,
                                            const char* existing_name,
                                            const char* new_name,
                                            char* out_src, size_t src_cap,
                                            char* out_dst, size_t dst_cap) {
  if (root_index >= 4u) return 0;
  return HubFormatUsbMovePairForTest(2u + root_index, existing_name, new_name,
                                     out_src, src_cap, out_dst, dst_cap);
}

extern "C" const char* HubSameDirTargetLeafForTest(const char* src_path,
                                                   const char* dst_path) {
  return same_dir_target_leaf(src_path, dst_path);
}

extern "C" NTSTATUS HubSelectUsbFallbackFailureStatusForTest(
    NTSTATUS primary_st, const NTSTATUS* fb_statuses, size_t fb_count) {
  int saw_not_found = (primary_st == (NTSTATUS)0xC0000034L) ? 1 : 0;
  NTSTATUS last_st = primary_st;
  for (size_t i = 0; i < fb_count; ++i) {
    last_st = fb_statuses[i];
    if (fb_statuses[i] == (NTSTATUS)0xC0000034L) saw_not_found = 1;
  }
  return select_usb_fallback_failure_status(primary_st, saw_not_found, last_st);
}
#endif

#if !defined(HUB_HOST_BUILD)

static NTSTATUS create_nt_file_with_share_retry(PHANDLE out_h, DWORD access,
                                                POBJECT_ATTRIBUTES oa,
                                                PIO_STATUS_BLOCK io,
                                                DWORD share_mode, DWORD disp,
                                                DWORD create_options) {
  *out_h = INVALID_HANDLE_VALUE;
  NTSTATUS st = HubNtCreateFile(out_h, access, oa, io, NULL,
                                FILE_ATTRIBUTE_NORMAL, share_mode, disp,
                                create_options);
  if ((st == (NTSTATUS)0xC000000DL || st == (NTSTATUS)0xC0000022L) &&
      (share_mode & FILE_SHARE_DELETE) != 0u) {
    *out_h = INVALID_HANDLE_VALUE;
    st = HubNtCreateFile(out_h, access, oa, io, NULL, FILE_ATTRIBUTE_NORMAL,
                         share_mode & (FILE_SHARE_READ | FILE_SHARE_WRITE),
                         disp, create_options);
  }
  return st;
}

static NTSTATUS open_nt_file_once(const char* nt_path, DWORD access,
                                  DWORD share_mode, DWORD disp, HANDLE* out_h) {
  if (strncmp(nt_path, "\\??\\", 4) == 0) nt_path += 4;
  ANSI_STRING as;
  RtlInitAnsiString(&as, nt_path);
  OBJECT_ATTRIBUTES oa;
  oa.RootDirectory = (nt_path[0] == '\\') ? NULL : (HANDLE)(intptr_t)-3;
  oa.ObjectName = &as;
  oa.Attributes = 0x40u;  // OBJ_CASE_INSENSITIVE

  IO_STATUS_BLOCK io = {};
  return create_nt_file_with_share_retry(
      out_h, access, &oa, &io, share_mode, disp,
      0x00000060u /* SYNCHRONOUS_IO_NONALERT | NON_DIRECTORY_FILE */);
}

HANDLE CreateFileA(LPCSTR filename, DWORD desired_access, DWORD share_mode,
                   PVOID security_attrs, DWORD creation_disposition,
                   DWORD flags_and_attrs, HANDLE template_file) {
  (void)security_attrs;
  (void)flags_and_attrs;
  (void)template_file;

  char nt_buf[260];
  const char* nt_path = translate_to_nt_path(filename, nt_buf, sizeof(nt_buf));
  if (!nt_path) {
    SetLastError(ERROR_PATH_NOT_FOUND);
    return INVALID_HANDLE_VALUE;
  }

  DWORD disp = 1u;  // FILE_OPEN
  switch (creation_disposition) {
    case CREATE_NEW:
      disp = 2u;  // FILE_CREATE
      break;
    case CREATE_ALWAYS:
      disp = 5u;  // FILE_OVERWRITE_IF
      break;
    case OPEN_EXISTING:
      disp = 1u;  // FILE_OPEN
      break;
    case OPEN_ALWAYS:
      disp = 3u;  // FILE_OPEN_IF
      break;
    case TRUNCATE_EXISTING:
      disp = 4u;  // FILE_OVERWRITE
      break;
    default:
      SetLastError(87u);
      return INVALID_HANDLE_VALUE;
  }

  DWORD access = desired_access | SYNCHRONIZE_ACCESS | 0x00000080u;

  HANDLE h = INVALID_HANDLE_VALUE;
  NTSTATUS primary_st = open_nt_file_once(nt_path, access, share_mode, disp, &h);
  NTSTATUS st = primary_st;
  if (!NT_SUCCESS(st)) {
    int saw_not_found = (primary_st == (NTSTATUS)0xC0000034L) ? 1 : 0;
    const char* rest = usb_dos_rest(filename);
    if (rest) {
      for (size_t i = 0; i < kUsbFallbackRootCount; ++i) {
        char fb_buf[260];
        if (build_usb_fallback_path(i, rest, fb_buf, sizeof(fb_buf))) {
          st = open_nt_file_once(fb_buf, access, share_mode, disp, &h);
          if (NT_SUCCESS(st)) break;
          if (st == (NTSTATUS)0xC0000034L) saw_not_found = 1;
        }
      }
    }
    if (!NT_SUCCESS(st)) {
      st = select_usb_fallback_failure_status(primary_st, saw_not_found, st);
      g_last_nt_status = (DWORD)st;
    }
  }
  if (!NT_SUCCESS(st)) {
    SetLastError(RtlNtStatusToDosError(st));
    return INVALID_HANDLE_VALUE;
  }
  SetLastError(0);
  return h;
}

BOOL ReadFile(HANDLE file, LPVOID buffer, DWORD to_read, LPDWORD bytes_read,
              PVOID overlapped) {
  (void)overlapped;
  if (bytes_read) *bytes_read = 0;
  if (file == INVALID_HANDLE_VALUE || !buffer) {
    SetLastError(6u);
    return FALSE;
  }
  IO_STATUS_BLOCK io = {};
  NTSTATUS st = NtReadFile(file, NULL, NULL, NULL, &io, buffer, to_read, NULL);
  if (st == (NTSTATUS)0xC0000011L) {  // STATUS_END_OF_FILE
    if (bytes_read) *bytes_read = 0;
    SetLastError(0);
    return TRUE;
  }
  if (!NT_SUCCESS(st)) {
    SetLastError(RtlNtStatusToDosError(st));
    return FALSE;
  }
  if (bytes_read) *bytes_read = io.Information;
  SetLastError(0);
  return TRUE;
}

BOOL WriteFile(HANDLE file, LPCVOID buffer, DWORD to_write,
               LPDWORD bytes_written, PVOID overlapped) {
  (void)overlapped;
  if (bytes_written) *bytes_written = 0;
  if (file == INVALID_HANDLE_VALUE || !buffer) {
    SetLastError(6u);
    return FALSE;
  }
  IO_STATUS_BLOCK io = {};
  NTSTATUS st =
      NtWriteFile(file, NULL, NULL, NULL, &io, buffer, to_write, NULL);
  if (!NT_SUCCESS(st)) {
    SetLastError(RtlNtStatusToDosError(st));
    return FALSE;
  }
  if (bytes_written) *bytes_written = io.Information;
  SetLastError(0);
  return TRUE;
}

BOOL FlushFileBuffers(HANDLE file) {
  if (file == INVALID_HANDLE_VALUE) {
    SetLastError(6u);
    return FALSE;
  }
  IO_STATUS_BLOCK io = {};
  NTSTATUS st = NtFlushBuffersFile(file, &io);
  if (!NT_SUCCESS(st)) {
    SetLastError(RtlNtStatusToDosError(st));
    return FALSE;
  }
  return TRUE;
}

static NTSTATUS QueryFileEndOfFile(HANDLE file, LARGE_INTEGER* eof) {
  IO_STATUS_BLOCK io = {};
  __declspec(align(8)) BYTE net_info[56] = {};
  NTSTATUS st = NtQueryInformationFile(file, &io, net_info, sizeof(net_info),
                                       34u /* FileNetworkOpenInformation */);
  if (NT_SUCCESS(st)) {
    memcpy(eof, net_info + 40, sizeof(*eof));
    return st;
  }
  __declspec(align(8)) BYTE std_info[24] = {};
  st = NtQueryInformationFile(file, &io, std_info, sizeof(std_info),
                              5u /* FileStandardInformation */);
  if (NT_SUCCESS(st)) memcpy(eof, std_info + 8, sizeof(*eof));
  return st;
}

DWORD SetFilePointer(HANDLE file, LONG distance, PLONG distance_high,
                     DWORD move_method) {
  if (file == INVALID_HANDLE_VALUE) {
    SetLastError(6u);
    return INVALID_SET_FILE_POINTER;
  }
  LONGLONG offset =
      ((LONGLONG)(distance_high ? *distance_high : (distance < 0 ? -1 : 0)) << 32) |
      (DWORD)distance;
  IO_STATUS_BLOCK io = {};
  LONGLONG target_pos = 0;

  if (move_method == FILE_BEGIN) {
    target_pos = offset;
  } else if (move_method == FILE_CURRENT) {
    __declspec(align(8)) BYTE pos_info[8] = {};
    NTSTATUS st = NtQueryInformationFile(file, &io, pos_info, sizeof(pos_info),
                                         14u /* FilePositionInformation */);
    if (!NT_SUCCESS(st)) {
      SetLastError(RtlNtStatusToDosError(st));
      return INVALID_SET_FILE_POINTER;
    }
    LARGE_INTEGER cur;
    memcpy(&cur, pos_info, sizeof(cur));
    target_pos = cur.QuadPart + offset;
  } else if (move_method == FILE_END) {
    LARGE_INTEGER eof;
    NTSTATUS st = QueryFileEndOfFile(file, &eof);
    if (!NT_SUCCESS(st)) {
      SetLastError(RtlNtStatusToDosError(st));
      return INVALID_SET_FILE_POINTER;
    }
    target_pos = eof.QuadPart + offset;
  } else {
    SetLastError(87u);
    return INVALID_SET_FILE_POINTER;
  }

  LARGE_INTEGER new_pos;
  new_pos.QuadPart = target_pos;
  NTSTATUS st = NtSetInformationFile(file, &io, &new_pos, sizeof(new_pos),
                                     14u /* FilePositionInformation */);
  if (!NT_SUCCESS(st)) {
    SetLastError(RtlNtStatusToDosError(st));
    return INVALID_SET_FILE_POINTER;
  }
  if (distance_high) *distance_high = new_pos.HighPart;
  return new_pos.LowPart;
}

BOOL SetEndOfFile(HANDLE file) {
  if (file == INVALID_HANDLE_VALUE) {
    SetLastError(6u);
    return FALSE;
  }
  IO_STATUS_BLOCK io = {};
  __declspec(align(8)) BYTE pos_info[8] = {};
  NTSTATUS st = NtQueryInformationFile(file, &io, pos_info, sizeof(pos_info),
                                       14u /* FilePositionInformation */);
  if (!NT_SUCCESS(st)) {
    SetLastError(RtlNtStatusToDosError(st));
    return FALSE;
  }
  st = NtSetInformationFile(file, &io, pos_info, sizeof(pos_info),
                            20u /* FileEndOfFileInformation */);
  if (!NT_SUCCESS(st)) {
    SetLastError(RtlNtStatusToDosError(st));
    return FALSE;
  }
  SetLastError(0);
  return TRUE;
}

DWORD GetFileSize(HANDLE file, LPDWORD size_high) {
  if (file == INVALID_HANDLE_VALUE) {
    SetLastError(6u);
    return INVALID_SET_FILE_POINTER;
  }
  LARGE_INTEGER eof;
  NTSTATUS st = QueryFileEndOfFile(file, &eof);
  if (!NT_SUCCESS(st)) {
    SetLastError(RtlNtStatusToDosError(st));
    return INVALID_SET_FILE_POINTER;
  }
  if (size_high) *size_high = (DWORD)eof.HighPart;
  SetLastError(0);
  return eof.LowPart;
}

static NTSTATUS query_nt_attrs_once(const char* nt_path, BYTE net_info[56]) {
  if (strncmp(nt_path, "\\??\\", 4) == 0) nt_path += 4;
  ANSI_STRING as;
  RtlInitAnsiString(&as, nt_path);
  OBJECT_ATTRIBUTES oa;
  oa.RootDirectory = (nt_path[0] == '\\') ? NULL : (HANDLE)(intptr_t)-3;
  oa.ObjectName = &as;
  oa.Attributes = 0x40u;
  return NtQueryFullAttributesFile(&oa, net_info);
}

DWORD GetFileAttributesA(LPCSTR filename) {
  char nt_buf[260];
  const char* nt_path = translate_to_nt_path(filename, nt_buf, sizeof(nt_buf));
  if (!nt_path) return INVALID_FILE_ATTRIBUTES;

  __declspec(align(8)) BYTE net_info[56] = {};
  NTSTATUS primary_st = query_nt_attrs_once(nt_path, net_info);
  NTSTATUS st = primary_st;
  if (!NT_SUCCESS(st)) {
    int saw_not_found = (primary_st == (NTSTATUS)0xC0000034L) ? 1 : 0;
    const char* rest = usb_dos_rest(filename);
    if (rest) {
      for (size_t i = 0; i < kUsbFallbackRootCount; ++i) {
        char fb_buf[260];
        if (build_usb_fallback_path(i, rest, fb_buf, sizeof(fb_buf))) {
          st = query_nt_attrs_once(fb_buf, net_info);
          if (NT_SUCCESS(st)) break;
          if (st == (NTSTATUS)0xC0000034L) saw_not_found = 1;
        }
      }
    }
    if (!NT_SUCCESS(st)) {
      st = select_usb_fallback_failure_status(primary_st, saw_not_found, st);
    }
  }
  if (!NT_SUCCESS(st)) {
    SetLastError(RtlNtStatusToDosError(st));
    return INVALID_FILE_ATTRIBUTES;
  }
  DWORD attrs = 0;
  memcpy(&attrs, net_info + 48, sizeof(attrs));
  SetLastError(0);
  return attrs;
}

static NTSTATUS delete_nt_file_once(const char* nt_path) {
  if (strncmp(nt_path, "\\??\\", 4) == 0) nt_path += 4;
  ANSI_STRING as;
  RtlInitAnsiString(&as, nt_path);
  OBJECT_ATTRIBUTES oa;
  oa.RootDirectory = (nt_path[0] == '\\') ? NULL : (HANDLE)(intptr_t)-3;
  oa.ObjectName = &as;
  oa.Attributes = 0x40u;

  HANDLE h = INVALID_HANDLE_VALUE;
  IO_STATUS_BLOCK io = {};
  NTSTATUS st = create_nt_file_with_share_retry(
      &h, DELETE_ACCESS | SYNCHRONIZE_ACCESS, &oa, &io, 7u, 1u, 0x00004040u);
  if (!NT_SUCCESS(st)) return st;
  BYTE disp = 1;
  st = NtSetInformationFile(h, &io, &disp, sizeof(disp),
                            13u /* FileDispositionInformation */);
  NtClose(h);
  return st;
}

BOOL DeleteFileA(LPCSTR filename) {
  char nt_buf[260];
  const char* nt_path = translate_to_nt_path(filename, nt_buf, sizeof(nt_buf));
  if (!nt_path) {
    SetLastError(ERROR_PATH_NOT_FOUND);
    return FALSE;
  }

  NTSTATUS primary_st = delete_nt_file_once(nt_path);
  NTSTATUS st = primary_st;
  if (!NT_SUCCESS(st)) {
    int saw_not_found = (primary_st == (NTSTATUS)0xC0000034L) ? 1 : 0;
    const char* rest = usb_dos_rest(filename);
    if (rest) {
      for (size_t i = 0; i < kUsbFallbackRootCount; ++i) {
        char fb_buf[260];
        if (build_usb_fallback_path(i, rest, fb_buf, sizeof(fb_buf))) {
          st = delete_nt_file_once(fb_buf);
          if (NT_SUCCESS(st)) break;
          if (st == (NTSTATUS)0xC0000034L) saw_not_found = 1;
        }
      }
    }
    if (!NT_SUCCESS(st)) {
      st = select_usb_fallback_failure_status(primary_st, saw_not_found, st);
      g_last_nt_status = (DWORD)st;
    }
  }
  if (!NT_SUCCESS(st)) {
    SetLastError(RtlNtStatusToDosError(st));
    return FALSE;
  }
  SetLastError(0);
  return TRUE;
}

// Binary-verified against Xbox 360 kernel FileRenameInformation layout:
// 16-byte struct with ANSI_STRING at +8 (not WCHAR).
struct xbox_file_rename_info {
  BOOLEAN ReplaceIfExists;
  BYTE Reserved[3];
  HANDLE RootDirectory;
  ANSI_STRING FileName;
};

static NTSTATUS move_nt_file_once(const char* src_path, const char* dst_path) {
  if (strncmp(src_path, "\\??\\", 4) == 0) src_path += 4;
  if (strncmp(dst_path, "\\??\\", 4) == 0) dst_path += 4;
  ANSI_STRING src_as;
  RtlInitAnsiString(&src_as, src_path);
  OBJECT_ATTRIBUTES oa;
  oa.RootDirectory = (src_path[0] == '\\') ? NULL : (HANDLE)(intptr_t)-3;
  oa.ObjectName = &src_as;
  oa.Attributes = 0x40u;

  HANDLE h = INVALID_HANDLE_VALUE;
  IO_STATUS_BLOCK io = {};
  NTSTATUS st = create_nt_file_with_share_retry(
      &h, DELETE_ACCESS | SYNCHRONIZE_ACCESS, &oa, &io, 7u, 1u, 0x00004020u);
  if (!NT_SUCCESS(st)) return st;

  struct xbox_file_rename_info rename_info;
  memset(&rename_info, 0, sizeof(rename_info));
  rename_info.ReplaceIfExists = FALSE;
  rename_info.RootDirectory = (dst_path[0] == '\\') ? NULL : (HANDLE)(intptr_t)-3;
  RtlInitAnsiString(&rename_info.FileName, dst_path);

  st = NtSetInformationFile(h, &io, &rename_info, sizeof(rename_info),
                            10u /* FileRenameInformation */);
  if (!NT_SUCCESS(st) && st != (NTSTATUS)0xC0000035L /* STATUS_OBJECT_NAME_COLLISION */) {
    const char* leaf = same_dir_target_leaf(src_path, dst_path);
    if (leaf) {
      memset(&rename_info, 0, sizeof(rename_info));
      rename_info.ReplaceIfExists = FALSE;
      rename_info.RootDirectory = NULL;
      RtlInitAnsiString(&rename_info.FileName, leaf);
      st = NtSetInformationFile(h, &io, &rename_info, sizeof(rename_info),
                                10u /* FileRenameInformation */);
    }
  }
  NtClose(h);
  return st;
}

BOOL MoveFileA(LPCSTR existing_name, LPCSTR new_name) {
  char nt_src[260];
  char nt_dst[260];
  const char* src_path = translate_to_nt_path(existing_name, nt_src, sizeof(nt_src));
  const char* dst_path = translate_to_nt_path(new_name, nt_dst, sizeof(nt_dst));
  if (!src_path || !dst_path) {
    SetLastError(ERROR_PATH_NOT_FOUND);
    return FALSE;
  }

  NTSTATUS primary_st = move_nt_file_once(src_path, dst_path);
  NTSTATUS st = primary_st;
  if (!NT_SUCCESS(st)) {
    int saw_not_found = (primary_st == (NTSTATUS)0xC0000034L) ? 1 : 0;
    const char* src_rest = usb_dos_rest(existing_name);
    if (src_rest) {
      const char* dst_rest = usb_dos_rest(new_name);
      for (size_t i = 0; i < kUsbFallbackRootCount; ++i) {
        char fb_src[260];
        char fb_dst[260];
        if (!build_usb_fallback_path(i, src_rest, fb_src, sizeof(fb_src))) {
          continue;
        }
        const char* eff_dst = dst_path;
        if (dst_rest) {
          if (!build_usb_fallback_path(i, dst_rest, fb_dst, sizeof(fb_dst))) {
            continue;
          }
          eff_dst = fb_dst;
        }
        st = move_nt_file_once(fb_src, eff_dst);
        if (NT_SUCCESS(st)) break;
        if (st == (NTSTATUS)0xC0000034L) saw_not_found = 1;
      }
    }
    if (!NT_SUCCESS(st)) {
      st = select_usb_fallback_failure_status(primary_st, saw_not_found, st);
      g_last_nt_status = (DWORD)st;
    }
  }
  if (!NT_SUCCESS(st)) {
    SetLastError(RtlNtStatusToDosError(st));
    return FALSE;
  }
  SetLastError(0);
  return TRUE;
}

BOOL CloseHandle(HANDLE handle) {
  if (!handle || handle == INVALID_HANDLE_VALUE) return FALSE;
  return NT_SUCCESS(NtClose(handle)) ? TRUE : FALSE;
}

void InitializeCriticalSection(LPCRITICAL_SECTION cs) {
  if (cs) RtlInitializeCriticalSection(cs);
}

void DeleteCriticalSection(LPCRITICAL_SECTION cs) { (void)cs; }

void EnterCriticalSection(LPCRITICAL_SECTION cs) {
  if (cs) RtlEnterCriticalSection(cs);
}

void hub_LeaveCriticalSection(LPCRITICAL_SECTION cs) {
  if (cs) RtlLeaveCriticalSection(cs);
}

void Sleep(DWORD milliseconds) {
  LONGLONG interval = -((LONGLONG)milliseconds) * 10000LL;
  KeDelayExecutionThread(1u, FALSE, &interval);
}

DWORD GetTickCount(void) {
  LONGLONG now = 0;
  KeQuerySystemTime(&now);
  // 100ns units -> ms (wrapped to 32 bits, identical to Windows GetTickCount)
  return (DWORD)((uint64_t)now / 10000ULL);
}

void OutputDebugStringA(LPCSTR msg) { (void)msg; }

HANDLE GetModuleHandleA(LPCSTR module_name) {
  HANDLE h = NULL;
  if (!module_name) return NULL;
  if (!NT_SUCCESS(XexGetModuleHandle(module_name, &h))) return NULL;
  return h;
}

DWORD ResumeThread(HANDLE thread) {
  DWORD prev_suspend = 0;
  if (!thread || thread == INVALID_HANDLE_VALUE) return (DWORD)-1;
  NTSTATUS st = NtResumeThread(thread, &prev_suspend);
  if (!NT_SUCCESS(st)) {
    SetLastError(RtlNtStatusToDosError(st));
    return (DWORD)-1;
  }
  return prev_suspend;
}

static PVOID get_thread_object_type(void) {
  static PVOID s_thread_type = NULL;
  if (!s_thread_type) {
    HANDLE kernel = GetModuleHandleA("xboxkrnl.exe");
    if (kernel) {
      PVOID resolved = NULL;
      if (NT_SUCCESS(XexGetProcedureAddress(kernel, 27u, &resolved))) {
        s_thread_type = resolved;
      }
    }
  }
  return s_thread_type;
}

BOOL SetThreadPriority(HANDLE thread, int priority) {
  PVOID obj_type = get_thread_object_type();
  PVOID kthread = NULL;
  if (!obj_type || !thread) return FALSE;
  if (!NT_SUCCESS(ObReferenceObjectByHandle(thread, obj_type, &kthread)) ||
      !kthread) {
    return FALSE;
  }
  if (priority >= 15) {
    priority = 16;
  } else if (priority <= -15) {
    priority = -16;
  }
  NTSTATUS st = KeSetBasePriorityThread(kthread, priority);
  ObDereferenceObject(kthread);
  return NT_SUCCESS(st) ? TRUE : FALSE;
}

DWORD XSetThreadProcessor(HANDLE thread, DWORD hardware_thread) {
  PVOID obj_type = get_thread_object_type();
  PVOID kthread = NULL;
  DWORD prev = 0;
  if (!obj_type || !thread || hardware_thread >= 6u) return (DWORD)-1;
  if (!NT_SUCCESS(ObReferenceObjectByHandle(thread, obj_type, &kthread)) ||
      !kthread) {
    return (DWORD)-1;
  }
  NTSTATUS st = KeSetAffinityThread(kthread, 1u << hardware_thread, &prev);
  ObDereferenceObject(kthread);
  return NT_SUCCESS(st) ? prev : (DWORD)-1;
}

typedef DWORD (*HubXamUserGetSigninStateFn)(DWORD user_index);

DWORD HubXamUserGetSigninState(DWORD user_index) {
  static HubXamUserGetSigninStateFn s_fn = NULL;
  if (!s_fn) {
    HANDLE xam = GetModuleHandleA("xam.xex");
    if (xam) {
      PVOID resolved = NULL;
      if (NT_SUCCESS(XexGetProcedureAddress(xam, 528u, &resolved)) &&
          resolved) {
        s_fn = (HubXamUserGetSigninStateFn)resolved;
      }
    }
  }
  if (!s_fn) return eXUserSigninState_NotSignedIn;
  return s_fn(user_index);
}

#else

void InitializeCriticalSection(LPCRITICAL_SECTION cs) { (void)cs; }
void DeleteCriticalSection(LPCRITICAL_SECTION cs) { (void)cs; }
void EnterCriticalSection(LPCRITICAL_SECTION cs) { (void)cs; }
void hub_LeaveCriticalSection(LPCRITICAL_SECTION cs) { (void)cs; }

DWORD HubXamUserGetSigninState(DWORD user_index) {
  (void)user_index;
  return eXUserSigninState_NotSignedIn;
}

BOOL SetEndOfFile(HANDLE file) {
  (void)file;
  return FALSE;
}

#endif  // !HUB_HOST_BUILD

// ---------------------------------------------------------------------------
// Portable wide-string helpers, non-FP printf formatters, and soft-float math
// ---------------------------------------------------------------------------

size_t hub_wcslen(LPCWSTR s) {
  if (!s) return 0;
  size_t n = 0;
  while (s[n] != 0) ++n;
  return n;
}

int hub_wcscmp(LPCWSTR a, LPCWSTR b) {
  if (!a || !b) return a == b ? 0 : (a ? 1 : -1);
  while (*a && (*a == *b)) {
    ++a;
    ++b;
  }
  return (int)*a - (int)*b;
}

LPCWSTR hub_wcschr(LPCWSTR s, WCHAR ch) {
  if (!s) return NULL;
  for (; *s; ++s) {
    if (*s == ch) return s;
  }
  return ch == 0 ? s : NULL;
}

int hub_wcscpy_s(LPWSTR dst, size_t cap, LPCWSTR src) {
  if (!dst || cap == 0) return 22;
  if (!src) {
    dst[0] = 0;
    return 22;
  }
  size_t i = 0;
  while (src[i] != 0 && i + 1 < cap) {
    dst[i] = src[i];
    ++i;
  }
  dst[i] = 0;
  return src[i] == 0 ? 0 : 34;
}

struct fmt_sink {
  char* narrow;
  WCHAR* wide;
  size_t cap;
  size_t len;
};

static void sink_put(struct fmt_sink* s, WCHAR ch) {
  if (s->len + 1 < s->cap) {
    if (s->narrow) s->narrow[s->len] = (char)(ch & 0x7Fu);
    if (s->wide) s->wide[s->len] = ch;
  }
  ++s->len;
}

static void sink_put_ascii(struct fmt_sink* s, const char* str, int width,
                           int precision) {
  const char* p = str ? str : "(null)";
  int slen = 0;
  while (p[slen] && (precision < 0 || slen < precision)) ++slen;
  for (int pad = slen; pad < width; ++pad) sink_put(s, ' ');
  for (int i = 0; i < slen; ++i) sink_put(s, (unsigned char)p[i]);
}

static void sink_put_wide(struct fmt_sink* s, const WCHAR* str, int width,
                          int precision) {
  if (!str) {
    sink_put_ascii(s, "(null)", width, precision);
    return;
  }
  int slen = 0;
  while (str[slen] && (precision < 0 || slen < precision)) ++slen;
  for (int pad = slen; pad < width; ++pad) sink_put(s, ' ');
  for (int i = 0; i < slen; ++i) sink_put(s, str[i]);
}

static void sink_put_uint(struct fmt_sink* s, uint64_t val, int base, int upper,
                          int neg, int width, char pad_char) {
  char digits[32];
  int dlen = 0;
  if (val == 0) {
    digits[dlen++] = '0';
  } else {
    const char* alpha = upper ? "0123456789ABCDEF" : "0123456789abcdef";
    while (val > 0 && dlen < (int)sizeof(digits)) {
      digits[dlen++] = alpha[val % (uint64_t)base];
      val /= (uint64_t)base;
    }
  }
  int total = dlen + (neg ? 1 : 0);
  if (neg && pad_char == '0') sink_put(s, '-');
  for (int i = total; i < width; ++i) sink_put(s, (WCHAR)pad_char);
  if (neg && pad_char != '0') sink_put(s, '-');
  for (int i = dlen - 1; i >= 0; --i) sink_put(s, (WCHAR)(unsigned char)digits[i]);
}

static int format_core(struct fmt_sink* s, const char* nfmt, LPCWSTR wfmt,
                       va_list ap) {
  if (!nfmt && !wfmt) {
    if (s->cap > 0) {
      if (s->narrow) s->narrow[0] = '\0';
      if (s->wide) s->wide[0] = 0;
    }
    return 0;
  }

  for (size_t i = 0;; ++i) {
    WCHAR ch = nfmt ? (WCHAR)(unsigned char)nfmt[i] : wfmt[i];
    if (ch == 0) break;
    if (ch != '%') {
      sink_put(s, ch);
      continue;
    }
    ++i;
    ch = nfmt ? (WCHAR)(unsigned char)nfmt[i] : wfmt[i];
    if (ch == 0) break;
    if (ch == '%') {
      sink_put(s, '%');
      continue;
    }

    char pad_char = ' ';
    if (ch == '0') {
      pad_char = '0';
      ++i;
      ch = nfmt ? (WCHAR)(unsigned char)nfmt[i] : wfmt[i];
    }
    int width = 0;
    while (ch >= '0' && ch <= '9') {
      width = width * 10 + (int)(ch - '0');
      ++i;
      ch = nfmt ? (WCHAR)(unsigned char)nfmt[i] : wfmt[i];
    }
    int precision = -1;
    if (ch == '.') {
      ++i;
      ch = nfmt ? (WCHAR)(unsigned char)nfmt[i] : wfmt[i];
      precision = 0;
      if (ch == '*') {
        precision = va_arg(ap, int);
        ++i;
        ch = nfmt ? (WCHAR)(unsigned char)nfmt[i] : wfmt[i];
      } else {
        while (ch >= '0' && ch <= '9') {
          precision = precision * 10 + (int)(ch - '0');
          ++i;
          ch = nfmt ? (WCHAR)(unsigned char)nfmt[i] : wfmt[i];
        }
      }
    }

    int is_long = 0;
    int is_short = 0;
    int is_llong = 0;
    while (ch == 'l' || ch == 'z' || ch == 'h') {
      if (ch == 'l') {
        if (is_long) is_llong = 1;
        is_long = 1;
      } else if (ch == 'h') {
        is_short = 1;
      }
      ++i;
      ch = nfmt ? (WCHAR)(unsigned char)nfmt[i] : wfmt[i];
    }

    WCHAR spec = ch;
    if (!spec) break;

    switch (spec) {
      case 'd':
      case 'i': {
        long long v = is_llong ? va_arg(ap, long long)
                               : (is_long ? va_arg(ap, long)
                                          : va_arg(ap, int));
        int neg = v < 0;
        uint64_t uv = neg ? (uint64_t)(-(v + 1)) + 1ULL : (uint64_t)v;
        sink_put_uint(s, uv, 10, 0, neg, width, pad_char);
        break;
      }
      case 'u':
      case 'x':
      case 'X': {
        uint64_t uv =
            is_llong ? va_arg(ap, unsigned long long)
                     : (is_long ? va_arg(ap, unsigned long)
                                : va_arg(ap, unsigned int));
        int base = (spec == 'u') ? 10 : 16;
        sink_put_uint(s, uv, base, spec == 'X', 0, width, pad_char);
        break;
      }
      case 'p': {
        uintptr_t p = (uintptr_t)va_arg(ap, void*);
        sink_put_uint(s, (uint64_t)p, 16, 0, 0, width > 0 ? width : 8, '0');
        break;
      }
      case 's': {
        // MSVC / XDK convention:
        //   narrow printf: %s -> char*, %ls / %S -> WCHAR*
        //   wide printf:   %s / %ls -> WCHAR*, %S / %hs -> char*
        int take_wide = wfmt ? !is_short : is_long;
        if (take_wide) {
          sink_put_wide(s, va_arg(ap, const WCHAR*), width, precision);
        } else {
          sink_put_ascii(s, va_arg(ap, const char*), width, precision);
        }
        break;
      }
      case 'S': {
        int take_wide = wfmt ? 0 : 1;
        if (take_wide) {
          sink_put_wide(s, va_arg(ap, const WCHAR*), width, precision);
        } else {
          sink_put_ascii(s, va_arg(ap, const char*), width, precision);
        }
        break;
      }
      case 'c': {
        int c = va_arg(ap, int);
        sink_put(s, (WCHAR)(unsigned int)c);
        break;
      }
      default:
        sink_put(s, '%');
        sink_put(s, spec);
        break;
    }
  }

  if (s->cap > 0) {
    size_t nul = (s->len < s->cap) ? s->len : (s->cap - 1);
    if (s->narrow) s->narrow[nul] = '\0';
    if (s->wide) s->wide[nul] = 0;
  }
  return (int)s->len;
}

int hub_vsnprintf(char* out, size_t cap, const char* fmt, va_list ap) {
  struct fmt_sink s = {out, NULL, cap, 0};
  return format_core(&s, fmt, NULL, ap);
}

int hub_snprintf(char* out, size_t cap, const char* fmt, ...) {
  va_list ap;
  va_start(ap, fmt);
  int r = hub_vsnprintf(out, cap, fmt, ap);
  va_end(ap);
  return r;
}

int hub_vsnwprintf(WCHAR* out, size_t cap, const char* fmt, va_list ap) {
  struct fmt_sink s = {NULL, out, cap, 0};
  return format_core(&s, fmt, NULL, ap);
}

int hub_snwprintf(WCHAR* out, size_t cap, const char* fmt, ...) {
  va_list ap;
  va_start(ap, fmt);
  int r = hub_vsnwprintf(out, cap, fmt, ap);
  va_end(ap);
  return r;
}

int hub_vsnwprintf_w(LPWSTR dst, size_t cap, LPCWSTR wfmt, va_list ap) {
  struct fmt_sink s = {NULL, dst, cap, 0};
  return format_core(&s, NULL, wfmt, ap);
}

int _snwprintf_s(LPWSTR dst, size_t size_in_words, size_t max_count,
                 LPCWSTR wfmt, ...) {
  (void)max_count;
  if (!dst || size_in_words == 0) return -1;
  va_list ap;
  va_start(ap, wfmt);
  int r = hub_vsnwprintf_w(dst, size_in_words, wfmt, ap);
  va_end(ap);
  return r;
}

// ---------------------------------------------------------------------------
// Software IEEE-754 single-precision math (zero PPC hardware FP opcodes)
// ---------------------------------------------------------------------------

static float hub_exp2f_soft(float x) {
  // Range reduce x = k + f, f in [-0.5, 0.5]
  if (x <= -126.0f) return 0.0f;
  if (x >= 127.0f) {
    uint32_t inf = 0x7F800000u;
    float r;
    memcpy(&r, &inf, sizeof(r));
    return r;
  }
  int k = (x >= 0.0f) ? (int)(x + 0.5f) : (int)(x - 0.5f);
  float f = x - (float)k;
  // Degree-5 minimax polynomial for 2^f on [-0.5, 0.5]
  float p = 0.0001525f;
  p = p * f + 0.0013398f;
  p = p * f + 0.0096181f;
  p = p * f + 0.0555041f;
  p = p * f + 0.2402265f;
  p = p * f + 0.6931472f;
  p = 1.0f + p * f;

  uint32_t scale_bits = (uint32_t)(k + 127) << 23;
  float scale;
  memcpy(&scale, &scale_bits, sizeof(scale));
  return p * scale;
}

static float hub_log2f_soft(float x) {
  if (x <= 0.0f) return -127.0f;
  uint32_t bits = 0;
  memcpy(&bits, &x, sizeof(bits));
  int exp = (int)((bits >> 23) & 0xFFu) - 127;
  uint32_t mant_bits = (bits & 0x007FFFFFu) | 0x3F800000u;
  float m = 1.0f;
  memcpy(&m, &mant_bits, sizeof(m));
  if (m > 1.41421356f) {
    m *= 0.5f;
    ++exp;
  }
  // m in [0.7071, 1.4142]; u = (m - 1) / (m + 1), ln(m) = 2*(u + u^3/3 + u^5/5 + u^7/7)
  float u = (m - 1.0f) / (m + 1.0f);
  float u2 = u * u;
  float ln_m = 2.0f * u * (1.0f + u2 * (0.3333333f + u2 * (0.2f + u2 * 0.1428571f)));
  return (float)exp + ln_m * 1.44269504f;
}

float hub_log10f_bits(float x) {
  return hub_log2f_soft(x) * 0.301029996f;
}

float hub_powf_bits(float base, float exp_val) {
  if (exp_val == 0.0f) return 1.0f;
  if (base <= 0.0f) return 0.0f;
  if (base == 1.0f) return 1.0f;
  return hub_exp2f_soft(exp_val * hub_log2f_soft(base));
}
