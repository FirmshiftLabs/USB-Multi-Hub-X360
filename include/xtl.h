// SPDX-License-Identifier: GPL-3.0-or-later
// Clean-room Xbox 360 System DLL SDK compatibility header for OpenXeChain.
#ifndef USB_MULTI_HUB_XTL_H
#define USB_MULTI_HUB_XTL_H

#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>

#ifndef __cplusplus
#include <stdbool.h>
#endif

#if defined(_WIN32) || defined(__x86_64__) || defined(__i386__)
#define HUB_HOST_BUILD 1
#endif

#ifndef NTAPI
#define NTAPI
#endif
#ifndef WINAPI
#define WINAPI
#endif
#ifndef APIENTRY
#define APIENTRY
#endif
#ifndef CALLBACK
#define CALLBACK
#endif

#ifndef CONST
#define CONST const
#endif

#ifndef FALSE
#define FALSE 0
#endif
#ifndef TRUE
#define TRUE 1
#endif

typedef uint8_t BYTE, UCHAR, BOOLEAN, *PBYTE, *LPBYTE, *PBOOLEAN;
typedef uint16_t WORD, USHORT, *PWORD;
#ifdef __cplusplus
typedef wchar_t WCHAR;
#else
typedef uint16_t WCHAR;
#endif
typedef WCHAR *PWCHAR, *LPWSTR;
typedef const WCHAR *LPCWSTR, *PCWSTR;
typedef char CHAR, *PCHAR, *LPSTR, *PSTR;
typedef const char *LPCSTR, *PCSTR;
typedef int16_t SHORT, *PSHORT;
typedef int32_t LONG, INT, BOOL, NTSTATUS, HRESULT, *PLONG, *LPINT, *PBOOL, *LPBOOL;
typedef uint32_t DWORD, ULONG, UINT, SIZE_T, *PDWORD, *LPDWORD, *PULONG, *PUINT;
typedef int64_t LONGLONG, *PLONGLONG;
typedef uint64_t ULONGLONG, *PULONGLONG;
typedef void VOID, *PVOID, *LPVOID, *HANDLE, *HMODULE, **PHANDLE;
typedef const void *LPCVOID;
typedef LONG (NTAPI *LPTHREAD_START_ROUTINE)(LPVOID);

typedef union _LARGE_INTEGER {
  struct {
    LONG HighPart;
    ULONG LowPart;
  };
  LONGLONG QuadPart;
} LARGE_INTEGER, *PLARGE_INTEGER;

typedef struct _LIST_ENTRY {
  struct _LIST_ENTRY* Flink;
  struct _LIST_ENTRY* Blink;
} LIST_ENTRY, *PLIST_ENTRY;

typedef struct _STRING {
  USHORT Length;
  USHORT MaximumLength;
  PCHAR Buffer;
} STRING, ANSI_STRING, *PSTRING, *PANSI_STRING;

typedef struct _UNICODE_STRING {
  USHORT Length;
  USHORT MaximumLength;
  LPWSTR Buffer;
} UNICODE_STRING, *PUNICODE_STRING;

typedef struct _OBJECT_ATTRIBUTES {
  HANDLE RootDirectory;
  PANSI_STRING ObjectName;
  ULONG Attributes;
} OBJECT_ATTRIBUTES, *POBJECT_ATTRIBUTES;

typedef struct _IO_STATUS_BLOCK {
  union {
    NTSTATUS Status;
    PVOID Pointer;
  };
  ULONG Information;
} IO_STATUS_BLOCK, *PIO_STATUS_BLOCK;

typedef struct _EX_TITLE_TERMINATE_REGISTRATION {
  void (*NotificationRoutine)(PVOID context);
  PVOID Context;
  LIST_ENTRY ListEntry;
} EX_TITLE_TERMINATE_REGISTRATION, *PEX_TITLE_TERMINATE_REGISTRATION;

typedef struct _LDR_DATA_TABLE_ENTRY_MIN {
  LIST_ENTRY InLoadOrderLinks;
  LIST_ENTRY InClosureOrderLinks;
  LIST_ENTRY InInitializationOrderLinks;
  PVOID NtHeadersBase;
  PVOID ImageBase;
  DWORD SizeOfNtImage;
  UNICODE_STRING FullDllName;
  UNICODE_STRING BaseDllName;
} LDR_DATA_TABLE_ENTRY_MIN;

typedef struct _CRITICAL_SECTION {
  DWORD Reserved[7];
} CRITICAL_SECTION, *LPCRITICAL_SECTION, *PRTL_CRITICAL_SECTION;

#define DLL_PROCESS_DETACH 0
#define DLL_PROCESS_ATTACH 1

#define INVALID_HANDLE_VALUE ((HANDLE)(intptr_t)-1)
#define INVALID_FILE_ATTRIBUTES ((DWORD)0xFFFFFFFFu)
#define INVALID_SET_FILE_POINTER ((DWORD)0xFFFFFFFFu)

#define GENERIC_READ 0x80000000u
#define GENERIC_WRITE 0x40000000u
#define DELETE_ACCESS 0x00010000u
#define SYNCHRONIZE_ACCESS 0x00100000u

#define FILE_SHARE_READ 0x00000001u
#define FILE_SHARE_WRITE 0x00000002u
#define FILE_SHARE_DELETE 0x00000004u

#define CREATE_NEW 1u
#define CREATE_ALWAYS 2u
#define OPEN_EXISTING 3u
#define OPEN_ALWAYS 4u
#define TRUNCATE_EXISTING 5u

#define FILE_ATTRIBUTE_DIRECTORY 0x00000010u
#define FILE_ATTRIBUTE_NORMAL 0x00000080u

#define FILE_BEGIN 0u
#define FILE_CURRENT 1u
#define FILE_END 2u

#define WAIT_OBJECT_0 0u
#define INFINITE 0xFFFFFFFFu
#define ERROR_FILE_NOT_FOUND 2u
#define ERROR_PATH_NOT_FOUND 3u
#define ERROR_SUCCESS 0u

#define MAX_PATH 260u
#define THREAD_PRIORITY_BELOW_NORMAL (-1)
#define THREAD_PRIORITY_NORMAL 0
#define THREAD_PRIORITY_ABOVE_NORMAL 1

#ifndef S_OK
#define S_OK ((HRESULT)0x00000000L)
#endif
#ifndef S_FALSE
#define S_FALSE ((HRESULT)0x00000001L)
#endif
#ifndef E_FAIL
#define E_FAIL ((HRESULT)0x80004005L)
#endif
#ifndef E_INVALIDARG
#define E_INVALIDARG ((HRESULT)0x80070057L)
#endif
#ifndef E_OUTOFMEMORY
#define E_OUTOFMEMORY ((HRESULT)0x8007000EL)
#endif

#ifndef _TRUNCATE
#define _TRUNCATE ((size_t)-1)
#endif
#ifndef _countof
#define _countof(arr) (sizeof(arr) / sizeof((arr)[0]))
#endif
#ifndef SUCCEEDED
#define SUCCEEDED(hr) (((HRESULT)(hr)) >= 0)
#endif
#ifndef FAILED
#define FAILED(hr) (((HRESULT)(hr)) < 0)
#endif

#define NT_SUCCESS(Status) (((NTSTATUS)(Status)) >= 0)
#define STATUS_SUCCESS ((NTSTATUS)0x00000000L)

#ifndef __declspec
#if defined(__clang__) && !defined(HUB_HOST_BUILD)
// OpenXeChain supports __declspec(dllimport) and __declspec(align(N)) natively.
#else
#define __declspec(x)
#endif
#endif

#ifdef __cplusplus
extern "C" {
#endif

// Kernel (xboxkrnl.exe) & XAM (xam.xex) imports resolved via import libraries
NTSTATUS ExCreateThread(PHANDLE handle, DWORD stack_size, PDWORD thread_id,
                        PVOID xapi_startup, PVOID start_address,
                        PVOID parameter, DWORD creation_flags);
void ExRegisterTitleTerminateNotification(
    PEX_TITLE_TERMINATE_REGISTRATION registration, BOOL create);
NTSTATUS ExTerminateThread(DWORD exit_code);
PVOID ExAllocatePool(DWORD size);
VOID ExFreePool(PVOID ptr);
NTSTATUS KeDelayExecutionThread(DWORD processor_mode, DWORD alertable,
                                LONGLONG* interval);
NTSTATUS KeSetBasePriorityThread(PVOID thread, int increment);
NTSTATUS KeSetAffinityThread(PVOID thread, DWORD affinity, PDWORD previous);
void KeQuerySystemTime(LONGLONG* system_time);
DWORD KeQueryPerformanceFrequency(void);
void KeInitializeEvent(PVOID event_obj, DWORD type, DWORD initial_state);
NTSTATUS KeSetEvent(PVOID event_obj, int increment, BOOL wait);
NTSTATUS NtResumeThread(HANDLE handle, PDWORD suspend_count);
NTSTATUS NtClose(HANDLE handle);
NTSTATUS ObCreateSymbolicLink(PANSI_STRING link_name, PANSI_STRING dev_path);
void RtlInitAnsiString(PANSI_STRING dest, LPCSTR src);
void RtlInitUnicodeString(PUNICODE_STRING dest, LPCWSTR src);
void RtlInitializeCriticalSection(PRTL_CRITICAL_SECTION cs);
void RtlEnterCriticalSection(PRTL_CRITICAL_SECTION cs);
void RtlLeaveCriticalSection(PRTL_CRITICAL_SECTION cs);
NTSTATUS RtlMultiByteToUnicodeN(LPWSTR unicode_str, ULONG max_bytes,
                                PULONG bytes_written, LPCSTR mb_str,
                                ULONG mb_bytes);
NTSTATUS RtlUnicodeStringToAnsiString(PANSI_STRING dest, PUNICODE_STRING src,
                                     BOOLEAN alloc_dest);
void RtlFreeAnsiString(PANSI_STRING str);
DWORD RtlNtStatusToDosError(NTSTATUS status);
NTSTATUS XexGetModuleHandle(LPCSTR module_name, PHANDLE out_handle);
NTSTATUS XexGetProcedureAddress(HANDLE module, DWORD ordinal, PVOID out_addr);
NTSTATUS ObReferenceObjectByHandle(HANDLE handle, PVOID object_type,
                                   PVOID* out_obj);
void ObDereferenceObject(PVOID obj);
NTSTATUS NtReadFile(HANDLE file, HANDLE event, PVOID apc, PVOID apc_ctx,
                    PIO_STATUS_BLOCK io, PVOID buf, ULONG len,
                    PLARGE_INTEGER offset);
NTSTATUS NtWriteFile(HANDLE file, HANDLE event, PVOID apc, PVOID apc_ctx,
                     PIO_STATUS_BLOCK io, LPCVOID buf, ULONG len,
                     PLARGE_INTEGER offset);
NTSTATUS NtFlushBuffersFile(HANDLE file, PIO_STATUS_BLOCK io);
NTSTATUS NtQueryInformationFile(HANDLE file, PIO_STATUS_BLOCK io, PVOID info,
                                ULONG len, ULONG info_class);
NTSTATUS NtSetInformationFile(HANDLE file, PIO_STATUS_BLOCK io, LPCVOID info,
                              ULONG len, ULONG info_class);
NTSTATUS NtQueryFullAttributesFile(POBJECT_ATTRIBUTES oa, PVOID info);
void XeCryptRandom(PVOID pb, DWORD cb);

DWORD HubXamUserGetSigninState(DWORD user_index);
#ifndef XUserGetSigninState
#define XUserGetSigninState HubXamUserGetSigninState
#endif
#ifndef eXUserSigninState_NotSignedIn
#define eXUserSigninState_NotSignedIn 0u
#endif
#ifndef XUSER_INDEX_FOCUS
#define XUSER_INDEX_FOCUS 0xFDu
#endif
#ifndef XUSER_INDEX_ANY
#define XUSER_INDEX_ANY 0xFFu
#endif
DWORD XNotifyQueueUI(DWORD type, DWORD user_index, DWORD priority,
                     LPCWSTR message, PVOID context);

// 9-argument kernel call shim in src/asm/thunks.s (sp+0x54 safe)
DWORD xa_kcall9(const void* fn, const uint32_t args[9]);
// Kernel NtCreateFile wrapper using xa_kcall9
NTSTATUS HubNtCreateFile(PHANDLE handle_out, DWORD desired_access,
                         POBJECT_ATTRIBUTES object_attrs,
                         PIO_STATUS_BLOCK io_status,
                         PVOID allocation_size, DWORD file_attributes,
                         DWORD share_access, DWORD create_disposition,
                         DWORD create_options);

// Win32 / XTL compatibility shims implemented in src/compat/xtl_compat.cpp
void XapiThreadStartup(void (*start_routine)(void*), void* start_context);
HANDLE GetModuleHandleA(LPCSTR module_name);
DWORD ResumeThread(HANDLE thread);
BOOL SetThreadPriority(HANDLE thread, int priority);
DWORD XSetThreadProcessor(HANDLE thread, DWORD hardware_thread);
int _snwprintf_s(LPWSTR dst, size_t size_in_words, size_t max_count,
                 LPCWSTR wfmt, ...);
int hub_vsnwprintf_w(LPWSTR dst, size_t cap, LPCWSTR wfmt, va_list ap);

HANDLE CreateFileA(LPCSTR filename, DWORD desired_access, DWORD share_mode,
                   PVOID security_attrs, DWORD creation_disposition,
                   DWORD flags_and_attrs, HANDLE template_file);
BOOL ReadFile(HANDLE file, LPVOID buffer, DWORD to_read, LPDWORD bytes_read,
              PVOID overlapped);
BOOL WriteFile(HANDLE file, LPCVOID buffer, DWORD to_write,
               LPDWORD bytes_written, PVOID overlapped);
BOOL FlushFileBuffers(HANDLE file);
DWORD SetFilePointer(HANDLE file, LONG distance, PLONG distance_high,
                     DWORD move_method);
BOOL SetEndOfFile(HANDLE file);
DWORD GetFileSize(HANDLE file, LPDWORD size_high);
DWORD GetFileAttributesA(LPCSTR filename);
BOOL DeleteFileA(LPCSTR filename);
BOOL MoveFileA(LPCSTR existing_name, LPCSTR new_name);
BOOL CloseHandle(HANDLE handle);
DWORD GetLastError(void);
void SetLastError(DWORD err);

void hub_LeaveCriticalSection(LPCRITICAL_SECTION cs);
#define LeaveCriticalSection hub_LeaveCriticalSection
void InitializeCriticalSection(LPCRITICAL_SECTION cs);
void DeleteCriticalSection(LPCRITICAL_SECTION cs);
void EnterCriticalSection(LPCRITICAL_SECTION cs);

void Sleep(DWORD milliseconds);
DWORD GetTickCount(void);
void OutputDebugStringA(LPCSTR msg);

// PowerPC primitives
#if !defined(HUB_HOST_BUILD)
static inline DWORD CurrentIrql(void) {
  BYTE irql;
  __asm__ volatile("lbz %0, 0x18(13)" : "=r"(irql));
  return irql;
}

static inline DWORD GetCurrentProcessorNumber(void) {
  BYTE cpu;
  __asm__ volatile("lbz %0, 0x10C(13)" : "=r"(cpu));
  return cpu;
}

static inline void __sync(void) { __asm__ volatile("sync" ::: "memory"); }
static inline void __lwsync(void) { __asm__ volatile("lwsync" ::: "memory"); }
static inline void __isync(void) { __asm__ volatile("isync" ::: "memory"); }
static inline void __dcbst(const volatile void* addr) {
  __asm__ volatile("dcbst 0, %0" :: "r"(addr) : "memory");
}
static inline void __dcbf(const volatile void* addr) {
  __asm__ volatile("dcbf 0, %0" :: "r"(addr) : "memory");
}
static inline void __icbi(const volatile void* addr) {
  __asm__ volatile("icbi 0, %0" :: "r"(addr) : "memory");
}
#else
static inline DWORD CurrentIrql(void) { return 0; }
static inline DWORD GetCurrentProcessorNumber(void) { return 0; }
static inline void __sync(void) {}
static inline void __lwsync(void) {}
static inline void __isync(void) {}
static inline void __dcbst(const volatile void* addr) { (void)addr; }
static inline void __dcbf(const volatile void* addr) { (void)addr; }
static inline void __icbi(const volatile void* addr) { (void)addr; }
#endif

static inline LONG InterlockedCompareExchange(volatile LONG* dest, LONG exch,
                                              LONG comp) {
  LONG expected = comp;
  __atomic_compare_exchange_n(dest, &expected, exch, false, __ATOMIC_SEQ_CST,
                              __ATOMIC_SEQ_CST);
  return expected;
}

static inline LONG InterlockedExchange(volatile LONG* dest, LONG val) {
  return __atomic_exchange_n(dest, val, __ATOMIC_SEQ_CST);
}

static inline LONG InterlockedIncrement(volatile LONG* dest) {
  return __atomic_add_fetch(dest, 1, __ATOMIC_SEQ_CST);
}

static inline LONG InterlockedDecrement(volatile LONG* dest) {
  return __atomic_sub_fetch(dest, 1, __ATOMIC_SEQ_CST);
}

// Wide & narrow string + safe non-FP formatting helpers
size_t hub_wcslen(LPCWSTR s);
int hub_wcscmp(LPCWSTR a, LPCWSTR b);
LPCWSTR hub_wcschr(LPCWSTR s, WCHAR ch);
int hub_wcscpy_s(LPWSTR dst, size_t cap, LPCWSTR src);
int hub_vsnprintf(char* out, size_t cap, const char* fmt, va_list ap);
int hub_snprintf(char* out, size_t cap, const char* fmt, ...);
int hub_vsnwprintf(WCHAR* out, size_t cap, const char* fmt, va_list ap);
int hub_snwprintf(WCHAR* out, size_t cap, const char* fmt, ...);

// Software IEEE-754 float math (zero hardware FP instructions; safe on any thread)
float hub_powf_bits(float base, float exp_val);
float hub_log10f_bits(float x);

#ifdef __cplusplus
}  // extern "C"

template <size_t N>
inline int wcscpy_s(WCHAR (&dst)[N], LPCWSTR src) {
  return hub_wcscpy_s(dst, N, src);
}

template <size_t N>
inline int sprintf_s(char (&dst)[N], const char* fmt, ...) {
  va_list ap;
  va_start(ap, fmt);
  int r = hub_vsnprintf(dst, N, fmt, ap);
  va_end(ap);
  return r;
}

template <size_t N>
inline int swprintf_s(WCHAR (&dst)[N], const char* fmt, ...) {
  va_list ap;
  va_start(ap, fmt);
  int r = hub_vsnwprintf(dst, N, fmt, ap);
  va_end(ap);
  return r;
}
#endif

#ifndef wcslen
#define wcslen hub_wcslen
#endif
#ifndef wcscmp
#define wcscmp hub_wcscmp
#endif
#ifndef wcschr
#define wcschr hub_wcschr
#endif
#ifndef powf
#define powf hub_powf_bits
#endif
#ifndef log10f
#define log10f hub_log10f_bits
#endif

#endif  // USB_MULTI_HUB_XTL_H
