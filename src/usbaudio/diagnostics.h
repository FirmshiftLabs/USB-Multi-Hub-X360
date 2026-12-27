// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <xtl.h>

#include "audio.h"
#include "uac_descriptors.h"

enum UsbAudioDeviceDecision {
  kDeviceRejectedProfile = 1,
  kDeviceSlotBusy = 2,
  kDeviceTransportRejected = 3,
  kDeviceClaimed = 4,
};

struct UsbAudioDeviceObservation {
  WORD vendor_id;
  WORD product_id;
  WORD usb_version;
  WORD device_version;
  BYTE device_class;
  BYTE device_subclass;
  BYTE device_protocol;
  BYTE configuration_count;
  BYTE interface_number;
  BYTE alternate_setting;
  BYTE interface_class;
  BYTE interface_subclass;
  BYTE interface_protocol;
  BYTE endpoint_count;
  BYTE controller;
  BYTE rejection;
  LONG add_status;
  UsbAudioDeviceDecision decision;
};

// Producers only copy into a bounded in-memory queue. DiagnosticsTick performs
// all filesystem and formatting work from the low-priority notification thread.
void DiagnosticsInitialize(HANDLE primary_ldr, HANDLE fallback_ldr,
                           WORD kernel_build);
void DiagnosticsObserveDevice(const UsbAudioDeviceObservation& observation);
void DiagnosticsConfiguration(const BYTE* descriptor, DWORD length);
void DiagnosticsSelected(const AudioProfile& profile,
                         const uac::Format& format);
void DiagnosticsFailure(DWORD error, DWORD stage, DWORD request,
                        DWORD index, LONG status, DWORD received,
                        DWORD clock_error, const AudioProfile& profile,
                        const uac::Format& format);
void DiagnosticsStreaming();
void DiagnosticsMicDiag(DWORD cb_count, DWORD ok_pkts, DWORD zero_pkts,
                        DWORD miss_pkts, DWORD err_pkts, DWORD last_status,
                        DWORD last_len, DWORD raw_peak_l, DWORD raw_peak_r,
                        DWORD decim_peak, DWORD downmix_mode,
                        DWORD relatch_flags, DWORD hid_rx,
                        DWORD hid_vol_events, DWORD hid_last);
void DiagnosticsDisconnected(DWORD hid_init, DWORD hid_rx,
                             DWORD hid_vol_events, DWORD hid_last,
                             DWORD hid_last_len);
void DiagnosticsBootScan(DWORD pass, DWORD tier, DWORD unrec_entries,
                         DWORD detail, DWORD attached);
void DiagnosticsBootStage(const char* tag, DWORD a, DWORD b);
void DiagnosticsFlushBootNow(void);
void DiagnosticsGuideUi(DWORD stage, DWORD status);
// Low-volume Guide UI trace. The notification thread keeps draining this queue
// even if the Guide thread later stalls, so the last entry shows how far the UI
// got before a hang.
void DiagnosticsUi(const char* tag, DWORD a, DWORD b);
// Storage trace: tag names the operation, a is elapsed milliseconds (or the
// device key), b is success/state. Used to correlate a Guide stall with a
// plugin file operation.
void DiagnosticsStorage(const char* tag, DWORD a, DWORD b);
// Notification loop gap, in milliseconds. Logged after the stall ends, so it
// survives even when the log itself was blocked.
void DiagnosticsWorkerGap(DWORD gap_ms);
void DiagnosticsTick();
void DiagnosticsEnsureLogPathReady();
bool DiagnosticsSettingsPath(char* output, DWORD capacity);

extern "C" void HubDiagnosticsXboxInput(uint32_t stage, uint32_t slot,
                                        uint32_t vid_pid, uint32_t ep_open,
                                        uint32_t rx_pkts, uint32_t tx_pkts,
                                        uint32_t gip_frames,
                                        uint32_t state_user,
                                        uint32_t last_rx_hdr,
                                        uint32_t in_errs);
extern "C" void HubDiagnosticsXboxInputMatch(uint32_t call_idx,
                                             uint32_t vid_pid,
                                             uint32_t dev_info,
                                             uint32_t if_hdr0,
                                             uint32_t if_hdr1,
                                             uint32_t match_reason,
                                             uint32_t flags_extra);
extern "C" void HubDiagnosticsBootStage(const char* tag, uint32_t a,
                                        uint32_t b);
extern "C" void HubDiagnosticsFlushNow(void);
