// SPDX-License-Identifier: GPL-3.0-or-later
#define HUB_HOST_BUILD 1
#include <assert.h>
#include <math.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>

#include "hub_config.h"
#include "hub_coordinator.h"
#include "diagnostics_path.h"
#include "downmix_51.h"
#include "isoch_result.h"
#include "mic_packet_policy.h"
#include "mic_pcm.h"
#include "settings_ini.h"
#include "storage_gate.h"
#include "uac_clock.h"
#include "uac_descriptors.h"
#include "playback_profile.h"
#include "capture_profile.h"
#include "uac_setup_policy.h"
#include "hid_volume.h"
#include "boot_recovery_policy.h"
#include "cleanup_lifecycle.h"
#include "transfer_ownership.h"
#include "unified_hooks.h"
#include "secpatch.h"
#include "gip_wired.h"
#include "guide_icons.h"
#include "xtl.h"
#include "xui.h"

extern "C" {
struct sha256 {
  uint32_t state[8];
  uint64_t bytes;
  uint8_t buf[64];
};
void sha256_init(struct sha256* ctx);
void sha256_update(struct sha256* ctx, const void* data, size_t len);
void sha256_final(struct sha256* ctx, uint8_t out[32]);

uint32_t hub_sf_addsf3(uint32_t a, uint32_t b);
uint32_t hub_sf_subsf3(uint32_t a, uint32_t b);
uint32_t hub_sf_mulsf3(uint32_t a, uint32_t b);
uint32_t hub_sf_divsf3(uint32_t a, uint32_t b);
int32_t hub_sf_fixsfsi(uint32_t a);
uint32_t hub_sf_floatsisf(int32_t v);
uint32_t hub_sf_floatunsisf(uint32_t u);
int32_t hub_sf_lesf2(uint32_t a, uint32_t b);
int32_t hub_sf_gesf2(uint32_t a, uint32_t b);
const char* HubTranslatePathForTest(const char* path, char* out, size_t cap);
const char* HubFormatUsbFallbackPathForTest(size_t fallback_index,
                                            const char* filename, char* out,
                                            size_t cap);
int HubFormatUsbMovePairForTest(size_t fallback_index,
                                const char* existing_name,
                                const char* new_name, char* out_src,
                                size_t src_cap, char* out_dst, size_t dst_cap);
int HubFormatMassMovePairForTest(size_t root_index, const char* existing_name,
                                 const char* new_name, char* out_src,
                                 size_t src_cap, char* out_dst, size_t dst_cap);
const char* HubSameDirTargetLeafForTest(const char* src_path,
                                        const char* dst_path);
NTSTATUS HubSelectUsbFallbackFailureStatusForTest(NTSTATUS primary_st,
                                                  const NTSTATUS* fb_statuses,
                                                  size_t fb_count);
}

static uint32_t f2u(float v) {
  uint32_t u = 0;
  memcpy(&u, &v, 4);
  return u;
}
static float u2f(uint32_t u) {
  float v = 0;
  memcpy(&v, &u, 4);
  return v;
}

int main(void) {
  // 1. Struct binary ABI layout assertions (verified against Xbox 360 ILP32 disassembly)
  if (sizeof(void*) == 4) {
    assert(sizeof(XUIElementPropVal) == 32);
    assert(offsetof(XUIElementPropVal, uVal) == 4);
    assert(offsetof(XUIElementPropVal, fVal) == 4);
    assert(offsetof(XUIElementPropVal, szVal) == 4);
    assert(sizeof(XUIClass) == 40);
    assert(offsetof(XUIClass, Methods) == 16);
    assert(offsetof(XUIClass, Methods.ObjectProc) == 16);
    assert(offsetof(XUIClass, Methods.CreateInstance) == 20);
    assert(offsetof(XUIClass, Methods.DestroyInstance) == 24);
    assert(sizeof(XUIMessage) == 20);
    assert(offsetof(XUIMessage, cbSize) == 0);
    assert(offsetof(XUIMessage, dwMessage) == 4);
    assert(offsetof(XUIMessage, bHandled) == 8);
    assert(offsetof(XUIMessage, cbData) == 12);
    assert(offsetof(XUIMessage, pvData) == 16);
    assert(sizeof(XUINotify) == 16);
    assert(offsetof(XUINotify, dwNotify) == 0);
    assert(offsetof(XUINotify, hObjSource) == 4);
    assert(offsetof(XUINotify, cbData) == 8);
    assert(offsetof(XUINotify, pvData) == 12);
  }
  // Host-width-independent ABI order & message helper checks
  assert(offsetof(XUIClass, Methods.ObjectProc) <
         offsetof(XUIClass, Methods.CreateInstance));
  assert(offsetof(XUIClass, Methods.CreateInstance) <
         offsetof(XUIClass, Methods.DestroyInstance));
  assert(offsetof(XUIMessage, cbData) < offsetof(XUIMessage, pvData));
  assert(offsetof(XUINotify, cbData) < offsetof(XUINotify, pvData));
  {
    XUIMessage msg;
    XUIMessageInit init_data;
    int sentinel = 0x12345678;
    XuiMessageInit(&msg, &init_data, &sentinel);
    assert(msg.cbSize == sizeof(XUIMessage));
    assert(msg.dwMessage == XM_INIT);
    assert(msg.cbData == sizeof(XUIMessageInit));
    assert(msg.pvData == &init_data);
    assert(init_data.pvInitData == &sentinel);

    XUIMessageSetCheckState chk_data;
    XuiMessageSetCheckstate(&msg, &chk_data, TRUE);
    assert(msg.dwMessage == XM_SET_CHECKSTATE);
    assert(msg.cbData == sizeof(XUIMessageSetCheckState));
    assert(msg.pvData == &chk_data);
    assert(chk_data.bChecked == TRUE);

    XUIMessageGetBackScene back_data;
    XuiMessageGetBackScene(&msg, &back_data);
    assert(msg.dwMessage == XM_GET_BACKSCENE);
    assert(msg.cbData == sizeof(XUIMessageGetBackScene));
    assert(msg.pvData == &back_data);
    assert(back_data.hBackScene == NULL);
  }
  assert(sizeof(XUIFigurePoint) == 28);
  assert(sizeof(CRITICAL_SECTION) == 28);

  // 2. HubConfig INI parsing & defaults
  {
    struct hub_config cfg;
    HubConfigParseBuffer(NULL, 0, &cfg);
    assert(cfg.enable_usbd_sec_patch == 1);
    assert(cfg.enable_usb_audio == 1);
    assert(cfg.enable_xbox_wireless_adapter == 1);

    const char* sample =
        "\xEF\xBB\xBF[Modules]\r\n"
        "EnableUsbdSecPatch = 1\r\n"
        "EnableUsbAudio = off ; inline comment\r\n"
        "EnableXboxWirelessAdapter = false\r\n";
    HubConfigParseBuffer(sample, strlen(sample), &cfg);
    assert(cfg.enable_usbd_sec_patch == 1);
    assert(cfg.enable_usb_audio == 0);
    assert(cfg.enable_xbox_wireless_adapter == 0);

    const char* unshackle_sample =
        "[Modules]\n"
        "EnableUsbdSecPatch = 0 # already built into XeUnshackle MAX\n";
    HubConfigParseBuffer(unshackle_sample, strlen(unshackle_sample), &cfg);
    assert(cfg.enable_usbd_sec_patch == 0);
    assert(cfg.enable_usb_audio == 1);
    assert(cfg.enable_xbox_wireless_adapter == 1);
  }

  // 3. Soft-float IEEE-754 math accuracy (zero PPC FP instructions)
  {
    float p = hub_powf_bits(10.0f, -0.30f);
    float expected_p = powf(10.0f, -0.30f);
    assert(fabsf(p - expected_p) < 1e-4f);

    float l = hub_log10f_bits(0.5f);
    float expected_l = log10f(0.5f);
    assert(fabsf(l - expected_l) < 1e-4f);

    // Test every pure-integer soft-float IEEE-754 operation against host FPU
    float a = -12.375f, b = 3.25f;
    assert(fabsf(u2f(hub_sf_addsf3(f2u(a), f2u(b))) - (a + b)) < 1e-5f);
    assert(fabsf(u2f(hub_sf_subsf3(f2u(a), f2u(b))) - (a - b)) < 1e-5f);
    assert(fabsf(u2f(hub_sf_mulsf3(f2u(a), f2u(b))) - (a * b)) < 1e-5f);
    assert(fabsf(u2f(hub_sf_divsf3(f2u(a), f2u(b))) - (a / b)) < 1e-5f);
    assert(hub_sf_fixsfsi(f2u(a)) == -12);
    assert(fabsf(u2f(hub_sf_floatsisf(-12345)) - (-12345.0f)) == 0.0f);
    assert(fabsf(u2f(hub_sf_floatunsisf(32768u)) - 32768.0f) == 0.0f);
    assert(hub_sf_lesf2(f2u(a), f2u(b)) < 0);
    assert(hub_sf_gesf2(f2u(b), f2u(a)) > 0);
  }

  // 4. Safe non-FP narrow & wide formatting
  {
    char nb[64];
    int n = hub_snprintf(nb, sizeof(nb), "dev=%04X:%04x v=%ld %s", 0x045E, 0x02FE,
                         -42L, "ok");
    assert(n > 0);
    assert(strcmp(nb, "dev=045E:02fe v=-42 ok") == 0);

    WCHAR wb[128];
    const WCHAR wname[] = {'G', '7', ' ', 'P', 'r', 'o', 0};
    const WCHAR wfmt[] = {'%', '.', '3', 's', ':', '%', 'S', ':', '%', 'l', 'u', 0};
    _snwprintf_s(wb, _countof(wb), _TRUNCATE, wfmt, wname, "USB", 48000UL);
    const WCHAR expect[] = {'G', '7', ' ', ':', 'U', 'S', 'B', ':', '4', '8', '0', '0', '0', 0};
    assert(hub_wcscmp(wb, expect) == 0);
  }

  // 5. USB Audio settings INI round-trip
  {
    audio_settings::Table t;
    memset(&t, 0, sizeof(t));
    const char* ini =
        "; Headset\n"
        "[045e:02fe]\n"
        "volume=75\n"
        "microphone_gain=85\n"
        "output_muted=0\n"
        "microphone_muted=1\n";
    assert(audio_settings::Parse(ini, strlen(ini), &t));
    assert(t.count == 1);
    assert(audio_settings::Get(t.entries[0].levels, audio_settings::Volume) == 75);
    assert(audio_settings::Get(t.entries[0].levels, audio_settings::MicGain) == 85);
    assert(audio_settings::Get(t.entries[0].levels, audio_settings::MicMute) == 1);
    assert(audio_settings::Get(t.entries[0].levels, audio_settings::OutputMono) == 0);
    t.entries[0].levels = audio_settings::Set(t.entries[0].levels, audio_settings::OutputMono, 1);
    char fmt_buf[1024];
    size_t fmt_len = 0;
    assert(audio_settings::Format(t, fmt_buf, sizeof(fmt_buf), &fmt_len));
    assert(strstr(fmt_buf, "output_mono=1") != NULL);
    audio_settings::Table t2;
    assert(audio_settings::Parse(fmt_buf, fmt_len, &t2));
    assert(t2.count == 1);
    assert(audio_settings::Get(t2.entries[0].levels, audio_settings::OutputMono) == 1);
  }

  // 6. UAC1 descriptor parsing (48 kHz stereo 16-bit playback)
  {
    const uint8_t cfg_desc[] = {
        9, 2, 0x3F, 0, 2, 1, 0, 0x80, 50,
        9, 4, 0, 0, 0, 1, 1, 0, 0,
        9, 4, 1, 0, 0, 1, 2, 0, 0,
        9, 4, 1, 1, 1, 1, 2, 0, 0,
        7, 0x24, 1, 1, 1, 1, 0,
        11, 0x24, 2, 1, 2, 2, 16, 1, 0x80, 0xBB, 0x00,
        9, 5, 0x01, 0x09, 0xC8, 0, 1, 0, 0,
    };
    uac::Format fmts[8];
    size_t count = 0;
    assert(uac::Discover(cfg_desc, sizeof(cfg_desc), fmts, 8, &count) == uac::kOk);
    assert(count == 1);
    assert(fmts[0].sample_bytes == 2);
    assert(fmts[0].channels == 2);
    assert(fmts[0].supports_48000);
    assert(fmts[0].fixed_48000);
    assert(fmts[0].direction == uac::kPlayback);
    assert(fmts[0].endpoint_layout_supported);
  }

  // 7. SHA-256 test vector ("abc")
  {
    uint8_t digest[32];
    const uint8_t expect_abc[32] = {
        0xBA, 0x78, 0x16, 0xBF, 0x8F, 0x01, 0xCF, 0xEA,
        0x41, 0x41, 0x40, 0xDE, 0x5D, 0xAE, 0x22, 0x23,
        0xB0, 0x03, 0x61, 0xA3, 0x96, 0x17, 0x7A, 0x9C,
        0xB4, 0x10, 0xFF, 0x61, 0xF2, 0x00, 0x15, 0xAD};
    struct sha256 sctx;
    sha256_init(&sctx);
    sha256_update(&sctx, "abc", 3);
    sha256_final(&sctx, digest);
    assert(memcmp(digest, expect_abc, 32) == 0);
  }

  // 8. PowerPC UnifiedDetour relocation & scratch selection
  {
    HubHooksInit();
    uint32_t fake_hook[1] = {0};

    // a) mflr r12 + lwz r11, 0(r3) in saved[0..3] -> selects scratch r0 (4 words)
    {
      uint32_t target_a[4] = {0x7D8802A6u, 0x81630000u, 0x7C641B78u, 0x90610008u};
      struct hub_detour d;
      memset(&d, 0, sizeof(d));
      assert(HubDetourInstall(&d, "scratch_r0", target_a, fake_hook) == 0);
      assert(d.installed == 1);
      assert(d.tramp_words == 8u);
      // Tail jump at words 4..7 must load r0 via lis r0 (0x3C00...), ori r0 (0x6000...), mtctr r0 (0x7C0903A6), bctr (0x4E800420)
      assert((d.trampoline[4] >> 16) == 0x3C00u);
      assert((d.trampoline[5] >> 16) == 0x6000u);
      assert(d.trampoline[6] == 0x7C0903A6u);
      assert(d.trampoline[7] == 0x4E800420u);
      // Patched entry jump at target_a[0..3] uses scratch r12 (upstream parity)
      assert((target_a[0] >> 16) == 0x3D80u);
      assert((target_a[1] >> 16) == 0x618Cu);
      assert(target_a[2] == 0x7D8903A6u);
      assert(target_a[3] == 0x4E800420u);
      HubDetourRemove(&d);
      assert(target_a[0] == 0x7D8802A6u);
    }

    // b) All three {12, 11, 0} used -> falls back to 6-word std/ld r0, -0x30(r1)
    {
      uint32_t target_b[4] = {0x7D8802A6u, 0x81630000u, 0x7C0802A6u, 0x90610008u};
      struct hub_detour d;
      memset(&d, 0, sizeof(d));
      assert(HubDetourInstall(&d, "preserve_r0", target_b, fake_hook) == 0);
      assert(d.installed == 1);
      assert(d.tramp_words == 10u);
      assert(d.trampoline[4] == 0xF801FFD0u);
      assert(d.trampoline[5] >> 16 == 0x3C00u);
      assert(d.trampoline[6] >> 16 == 0x6000u);
      assert(d.trampoline[7] == 0x7C0903A6u);
      assert(d.trampoline[8] == 0xE801FFD0u);
      assert(d.trampoline[9] == 0x4E800420u);
      HubDetourRemove(&d);
      assert(target_b[0] == 0x7D8802A6u);
    }

    // c) Far conditional branch beq +0x20 (0x41820020) relocates via bcctr 12, 2, 0
    {
      uint32_t target_c[4] = {0x41820020u, 0x7C641B78u, 0x90610008u, 0x9081000Cu};
      struct hub_detour d;
      memset(&d, 0, sizeof(d));
      assert(HubDetourInstall(&d, "far_beq", target_c, fake_hook) == 0);
      assert(d.installed == 1);
      // Stack target_c is far from .bss hub_trampolines on 64-bit host, so beq expands to 4 words
      assert(d.tramp_words == 11u);
      assert((d.trampoline[0] >> 21) == ((0x3C00u | (12u << 5)) >> 5));
      assert(d.trampoline[2] == (0x7C0903A6u | (12u << 21)));
      assert(d.trampoline[3] == 0x4D820420u);  // bcctr 12, 2, 0
      HubDetourRemove(&d);
      assert(target_c[0] == 0x41820020u);
    }

    // d) CTR-decrementing bdnz (0x4200FFF0) is rejected with error < 0
    {
      uint32_t target_d[4] = {0x4200FFF0u, 0x7C641B78u, 0x90610008u, 0x9081000Cu};
      struct hub_detour d;
      memset(&d, 0, sizeof(d));
      assert(HubDetourInstall(&d, "reject_bdnz", target_d, fake_hook) < 0);
      assert(d.installed == 0);
      assert(target_d[0] == 0x4200FFF0u);
    }
  }

  // 9. UAC1/UAC2 playback Feature Unit graph discovery (G7 Pro & HyperX Cloud II)
  {
    // a) G7 Pro UAC1 AC topology:
    //    Playback: IT 1 (0x0101) -> FU 9 (master mute+vol 0x03) -> OT 3 (0x0402)
    //    Capture:  IT 2 (0x0402) -> FU 10 (0x03) -> OT 4 (0x0101)
    const uint8_t g7_cfg[] = {
        9, 2, 89, 0, 1, 1, 0, 0x80, 50,
        9, 4, 2, 0, 0, 1, 1, 0, 0,
        10, 0x24, 1, 0x00, 0x01, 45, 0, 2, 3, 4,
        12, 0x24, 2, 1, 0x01, 0x01, 0, 2, 0x03, 0x00, 0, 0,
        10, 0x24, 6, 9, 1, 1, 0x03, 0x00, 0x00, 0,
        9, 0x24, 3, 3, 0x02, 0x04, 0, 9, 0,
        12, 0x24, 2, 2, 0x02, 0x04, 0, 1, 0x00, 0x00, 0, 0,
        9, 0x24, 6, 10, 2, 1, 0x03, 0x00, 0,
        9, 0x24, 3, 4, 0x01, 0x01, 0, 10, 0,
    };
    uac::PlaybackFeatureUnit out_g7[uac::kMaxPlaybackFeatureUnits];
    unsigned cnt_g7 = uac::FindPlaybackFeatureUnits(g7_cfg, sizeof(g7_cfg), 2, 1, 1, out_g7, 4);
    assert(cnt_g7 == 1);
    assert(out_g7[0].id == 9);
    assert(out_g7[0].mute_mask == 0x01);
    assert(out_g7[0].volume_mask == 0x01);

    // b) HyperX Cloud II / C-Media sidetone mixer topology:
    //    Playback: IT 1 (0x0101) -> Mixer 8 [1, 7] -> FU 9 (ch0=0x01, ch1=0x02, ch2=0x02) -> OT 3 (0x0302)
    //    Sidetone: IT 2 (0x0201) -> FU 7 (0x03) -> Mixer 8 (must NOT be touched)
    //    Capture:  IT 2 (0x0201) -> FU 10 (0x03) -> OT 4 (0x0101) (must NOT be touched)
    const uint8_t hyperx_cfg[] = {
        9, 2, 110, 0, 1, 1, 0, 0x80, 50,
        9, 4, 0, 0, 0, 1, 1, 0, 0,
        10, 0x24, 1, 0x00, 0x01, 92, 0, 2, 1, 2,
        12, 0x24, 2, 1, 0x01, 0x01, 0, 2, 0x03, 0x00, 0, 0,
        12, 0x24, 2, 2, 0x01, 0x02, 0, 1, 0x01, 0x00, 0, 0,
        9, 0x24, 6, 7, 2, 1, 0x03, 0x00, 0,
        12, 0x24, 4, 8, 2, 1, 7, 2, 0x03, 0x00, 0x00, 0,
        10, 0x24, 6, 9, 8, 1, 0x01, 0x02, 0x02, 0,
        9, 0x24, 3, 3, 0x02, 0x03, 0, 9, 0,
        9, 0x24, 6, 10, 2, 1, 0x03, 0x00, 0,
        9, 0x24, 3, 4, 0x01, 0x01, 0, 10, 0,
    };
    uac::PlaybackFeatureUnit out_hx[uac::kMaxPlaybackFeatureUnits];
    unsigned cnt_hx = uac::FindPlaybackFeatureUnits(hyperx_cfg, sizeof(hyperx_cfg), 0, 1, 1, out_hx, 4);
    assert(cnt_hx == 1);
    assert(out_hx[0].id == 9);
    assert(out_hx[0].mute_mask == 0x01);
    assert(out_hx[0].volume_mask == 0x06);

    // c) Chained DSP topology: IT 1 -> FU 13 (ch0 vol=0x02) -> Processing 6 -> FU 9 (0x03) -> OT 3
    const uint8_t chain_cfg[] = {
        9, 2, 81, 0, 1, 1, 0, 0x80, 50,
        9, 4, 0, 0, 0, 1, 1, 0, 0,
        9, 0x24, 1, 0x00, 0x01, 63, 0, 1, 1,
        12, 0x24, 2, 1, 0x01, 0x01, 0, 2, 0x03, 0x00, 0, 0,
        8, 0x24, 6, 13, 1, 1, 0x02, 0,
        15, 0x24, 7, 6, 0x01, 0x00, 1, 13, 2, 0x03, 0x00, 0x00, 0x00, 0x00, 0,
        10, 0x24, 6, 9, 6, 1, 0x03, 0x00, 0x00, 0,
        9, 0x24, 3, 3, 0x02, 0x03, 0, 9, 0,
    };
    uac::PlaybackFeatureUnit out_ch[uac::kMaxPlaybackFeatureUnits];
    unsigned cnt_ch = uac::FindPlaybackFeatureUnits(chain_cfg, sizeof(chain_cfg), 0, 1, 1, out_ch, 4);
    assert(cnt_ch == 2);
    assert(out_ch[0].id == 13 && out_ch[0].mute_mask == 0x00 && out_ch[0].volume_mask == 0x01);
    assert(out_ch[1].id == 9 && out_ch[1].mute_mask == 0x01 && out_ch[1].volume_mask == 0x01);

    // d) UAC2 Feature Unit with master Mute+Vol (0x0F) and L/R Vol (0x0C)
    const uint8_t uac2_cfg[] = {
        9, 2, 74, 0, 1, 1, 0, 0x80, 50,
        9, 4, 0, 0, 0, 1, 1, 0x20, 0,
        9, 0x24, 1, 0x00, 0x02, 0x08, 56, 0, 0,
        17, 0x24, 2, 1, 0x01, 0x01, 0, 10, 2, 0x03, 0x00, 0x00, 0x00, 0, 0, 0, 0,
        18, 0x24, 6, 9, 1, 0x0F, 0, 0, 0, 0x0C, 0, 0, 0, 0x0C, 0, 0, 0, 0,
        12, 0x24, 3, 3, 0x02, 0x03, 0, 9, 10, 0, 0, 0,
    };
    uac::PlaybackFeatureUnit out_u2[uac::kMaxPlaybackFeatureUnits];
    unsigned cnt_u2 = uac::FindPlaybackFeatureUnits(uac2_cfg, sizeof(uac2_cfg), 0, 2, 1, out_u2, 4);
    assert(cnt_u2 == 1);
    assert(out_u2[0].id == 9 && out_u2[0].mute_mask == 0x01 && out_u2[0].volume_mask == 0x07);
  }

  // 10. Initial hardware Feature Unit volume clamping (8.8 dB boost vs 0..100 scale)
  {
    assert(uac::SelectInitialHardwareVolume(0x0064u) == 0x0064u);
    assert(uac::SelectInitialHardwareVolume(0x00FFu) == 0x00FFu);
    assert(uac::SelectInitialHardwareVolume(0x0100u) == 0x0000u);
    assert(uac::SelectInitialHardwareVolume(0x0500u) == 0x0000u);
    assert(uac::SelectInitialHardwareVolume(0x0000u) == 0x0000u);
    assert(uac::SelectInitialHardwareVolume(0xFE00u) == 0xFE00u);

    assert(uac::SelectInitialCaptureHardwareVolume(0x0064u) == 0x0064u);
    assert(uac::SelectInitialCaptureHardwareVolume(0x0400u) == 0x0400u);
    assert(uac::SelectInitialCaptureHardwareVolume(0x0500u) == 0x0500u);
    assert(uac::SelectInitialCaptureHardwareVolume(0x0600u) == 0x0600u);
    assert(uac::SelectInitialCaptureHardwareVolume(0x1700u) == 0x0600u);
    assert(uac::SelectInitialCaptureHardwareVolume(0xFE00u) == 0xFE00u);
  }

  // 11. UAC1/UAC2 capture Feature Unit graph discovery (G7 Pro, HyperX Cloud II, UAC2)
  {
    // G7 Pro UAC1: IT 2 (0x0402) -> FU 10 (0x03) -> OT 4 (0x0101)
    const uint8_t g7_cfg[] = {
        9, 2, 89, 0, 1, 1, 0, 0x80, 50,
        9, 4, 2, 0, 0, 1, 1, 0, 0,
        10, 0x24, 1, 0x00, 0x01, 45, 0, 2, 3, 4,
        12, 0x24, 2, 1, 0x01, 0x01, 0, 2, 0x03, 0x00, 0, 0,
        10, 0x24, 6, 9, 1, 1, 0x03, 0x00, 0x00, 0,
        9, 0x24, 3, 3, 0x02, 0x04, 0, 9, 0,
        12, 0x24, 2, 2, 0x02, 0x04, 0, 1, 0x00, 0x00, 0, 0,
        9, 0x24, 6, 10, 2, 1, 0x03, 0x00, 0,
        9, 0x24, 3, 4, 0x01, 0x01, 0, 10, 0,
    };
    uac::PlaybackFeatureUnit cap_g7[uac::kMaxCaptureFeatureUnits];
    unsigned cnt_g7 = uac::FindCaptureFeatureUnits(g7_cfg, sizeof(g7_cfg), 2, 1, 4, cap_g7, 4);
    assert(cnt_g7 == 1);
    assert(cap_g7[0].id == 10 && cap_g7[0].mute_mask == 0x01 && cap_g7[0].volume_mask == 0x01);

    // Real HyperX Cloud II (03f0:0b92) AC topology:
    //   Capture:  IT 1 (0x0402) -> FU 2 (ch0=0x01 Mute, ch1=0x02 Vol, ch2=0x02 Vol) -> OT 3 (0x0101)
    //   Playback: IT 4 (0x0101) -> FU 5 (0x01,0x02,0x02) -> OT 6 (0x0402)
    const uint8_t hyperx_real[] = {
        9, 2, 90, 0, 1, 1, 0, 0xa0, 50,
        9, 4, 0, 0, 0, 1, 1, 0, 0,
        10, 0x24, 1, 0x00, 0x01, 0x48, 0, 2, 1, 2,
        12, 0x24, 2, 1, 0x02, 0x04, 0, 2, 0x03, 0x00, 0, 0,
        10, 0x24, 6, 2, 1, 1, 0x01, 0x02, 0x02, 0,
        9, 0x24, 3, 3, 0x01, 0x01, 0, 2, 0,
        12, 0x24, 2, 4, 0x01, 0x01, 0, 2, 0x03, 0x00, 0, 0,
        10, 0x24, 6, 5, 4, 1, 0x01, 0x02, 0x02, 0,
        9, 0x24, 3, 6, 0x02, 0x04, 0, 5, 0,
    };
    uac::PlaybackFeatureUnit cap_hx[uac::kMaxCaptureFeatureUnits];
    unsigned cnt_hx = uac::FindCaptureFeatureUnits(hyperx_real, sizeof(hyperx_real), 0, 1, 3, cap_hx, 4);
    assert(cnt_hx == 1);
    assert(cap_hx[0].id == 2 && cap_hx[0].mute_mask == 0x01 && cap_hx[0].volume_mask == 0x06);

    // C-Media sidetone mixer topology: capture must include FU 10 only, excluding sidetone FU 7 and playback FU 9
    const uint8_t sidetone_cfg[] = {
        9, 2, 110, 0, 1, 1, 0, 0x80, 50,
        9, 4, 0, 0, 0, 1, 1, 0, 0,
        10, 0x24, 1, 0x00, 0x01, 92, 0, 2, 1, 2,
        12, 0x24, 2, 1, 0x01, 0x01, 0, 2, 0x03, 0x00, 0, 0,
        12, 0x24, 2, 2, 0x01, 0x02, 0, 1, 0x01, 0x00, 0, 0,
        9, 0x24, 6, 7, 2, 1, 0x03, 0x00, 0,
        12, 0x24, 4, 8, 2, 1, 7, 2, 0x03, 0x00, 0x00, 0,
        10, 0x24, 6, 9, 8, 1, 0x01, 0x02, 0x02, 0,
        9, 0x24, 3, 3, 0x02, 0x03, 0, 9, 0,
        9, 0x24, 6, 10, 2, 1, 0x03, 0x00, 0,
        9, 0x24, 3, 4, 0x01, 0x01, 0, 10, 0,
    };
    uac::PlaybackFeatureUnit cap_st[uac::kMaxCaptureFeatureUnits];
    unsigned cnt_st = uac::FindCaptureFeatureUnits(sidetone_cfg, sizeof(sidetone_cfg), 0, 1, 4, cap_st, 4);
    assert(cnt_st == 1 && cap_st[0].id == 10);

    // UAC2 capture: IT 2 (0x0201) -> FU 11 (master 0x0F) -> OT 4 (0x0101)
    const uint8_t uac2_cap[] = {
        9, 2, 66, 0, 1, 1, 0, 0x80, 50,
        9, 4, 0, 0, 0, 1, 1, 0x20, 0,
        9, 0x24, 1, 0x00, 0x02, 0x08, 48, 0, 0,
        17, 0x24, 2, 2, 0x01, 0x02, 0, 10, 1, 0x01, 0x00, 0x00, 0x00, 0, 0, 0, 0,
        10, 0x24, 6, 11, 2, 0x0F, 0, 0, 0, 0,
        12, 0x24, 3, 4, 0x01, 0x01, 0, 11, 10, 0, 0, 0,
    };
    uac::PlaybackFeatureUnit cap_u2[uac::kMaxCaptureFeatureUnits];
    unsigned cnt_u2 = uac::FindCaptureFeatureUnits(uac2_cap, sizeof(uac2_cap), 0, 2, 4, cap_u2, 4);
    assert(cnt_u2 == 1 && cap_u2[0].id == 11 && cap_u2[0].mute_mask == 0x01 && cap_u2[0].volume_mask == 0x01);
  }

  // 12. OHCI short-packet (DataUnderrun 0xc0050003) acceptance for HyperX 192/200 mic transfers
  {
    assert(usb_transport::IsochInSucceeded(0xc0050003UL, 192, 200));
    assert(usb_transport::IsochInSucceeded(0xc0050003UL, 0, 200));
    assert(usb_transport::IsochInSucceeded(0, 96, 96));
    assert(!usb_transport::IsochInSucceeded(0xc0050003UL, 204, 200));
    assert(!usb_transport::IsochInSucceeded(0xc005100eUL, 0, 200));
  }

  // 13. ITU-R BS.775 5.1 -> Stereo downmix & NaN/Inf/silent safety
  {
    float buf[6 * 256];
    memset(buf, 0, sizeof(buf));
    buf[0] = 0.25f;
    buf[256] = -0.35f;
    float l = 0.0f, r = 0.0f;
    uac::Downmix51SampleToStereo(buf, 0, true, &l, &r);
    assert(fabsf(l - 0.25f) < 1e-6f && fabsf(r - (-0.35f)) < 1e-6f);

    // 5.1 content: Center + Surround L/R mixed; LFE excluded
    buf[0] = 0.1f;
    buf[256] = -0.1f;
    buf[512] = 0.4f;   // Center
    buf[768] = 0.9f;   // LFE (must not muddy headphones)
    buf[1024] = 0.2f;  // LS
    buf[1280] = -0.2f; // RS
    uac::Downmix51SampleToStereo(buf, 0, true, &l, &r);
    float expected_l = 0.1f + 0.4f * 0.70710678f + 0.2f * 0.70710678f;
    float expected_r = -0.1f + 0.4f * 0.70710678f - 0.2f * 0.70710678f;
    assert(fabsf(l - expected_l) < 1e-5f && fabsf(r - expected_r) < 1e-5f);
    assert(fabsf(uac::FoldStereoToMono(l, r) - 0.5f * (expected_l + expected_r)) < 1e-5f);

    // Downmix disabled passes L/R only
    uac::Downmix51SampleToStereo(buf, 0, false, &l, &r);
    assert(fabsf(l - 0.1f) < 1e-6f && fabsf(r - (-0.1f)) < 1e-6f);

    // NaN / Inf / out-of-range garbage in C/LS must not poison stereo output
    uint32_t nan_bits = 0x7FC00000u, inf_bits = 0x7F800000u;
    memcpy(&buf[512], &nan_bits, 4);
    memcpy(&buf[1024], &inf_bits, 4);
    buf[1280] = 500.0f;
    uac::Downmix51SampleToStereo(buf, 0, true, &l, &r);
    assert(fabsf(l - 0.1f) < 1e-6f && fabsf(r - (-0.1f)) < 1e-6f);
  }

  // 14. Audio INI options & VID:PID filtering
  {
    struct hub_config cfg;
    HubConfigParseBuffer(NULL, 0, &cfg);
    assert(cfg.enable_stereo_downmix == 1);
    assert(cfg.ignore_gamepad_usb_audio == 0);
    assert(HubConfigShouldClaimAudioDevice(0x3537, 0x105F, &cfg) == 1);
    assert(HubConfigShouldClaimAudioDevice(0x03F0, 0x0B92, &cfg) == 1);

    const char* ini_ext =
        "[Audio]\n"
        "EnableStereoDownmix=0\n"
        "IgnoreGamepadUsbAudio=1\n";
    HubConfigParseBuffer(ini_ext, strlen(ini_ext), &cfg);
    assert(cfg.enable_stereo_downmix == 0);
    assert(cfg.ignore_gamepad_usb_audio == 1);
    assert(HubConfigShouldClaimAudioDevice(0x3537, 0x105F, &cfg) == 0);
    assert(HubConfigShouldClaimAudioDevice(0x3537, 0x10A9, &cfg) == 0);
    assert(HubConfigShouldClaimAudioDevice(0x03F0, 0x0B92, &cfg) == 1);

    const char* ini_pref =
        "PreferredAudioVidPid = 03f0:0b92 ; HyperX only\n"
        "IgnoredAudioVidPid = 045e:02fe\n";
    HubConfigParseBuffer(ini_pref, strlen(ini_pref), &cfg);
    assert(cfg.preferred_audio_vid == 0x03F0u && cfg.preferred_audio_pid == 0x0B92u);
    assert(HubConfigShouldClaimAudioDevice(0x03F0, 0x0B92, &cfg) == 1);
    assert(HubConfigShouldClaimAudioDevice(0x3537, 0x105F, &cfg) == 0);

    const char* ini_ign = "IgnoredAudioVidPid = 0x3537:0x105f\n";
    HubConfigParseBuffer(ini_ign, strlen(ini_ign), &cfg);
    assert(HubConfigShouldClaimAudioDevice(0x3537, 0x105F, &cfg) == 0);
    assert(HubConfigShouldClaimAudioDevice(0x03F0, 0x0B92, &cfg) == 1);
  }

  // 15. StorageGate lock & UI lifetime gating
  {
    StorageInitialize();
    assert(StorageTryLock());
    assert(!StorageTryLock());
    StorageUnlock();
    assert(StorageTryLock());
    StorageUnlock();

    assert(!StorageIsGuideOpen() && !StorageIsPanelOpen() && !StorageIsUiActive());
    StorageGuideEnter();
    assert(StorageIsGuideOpen() && StorageIsUiActive());
    StoragePanelEnter();
    assert(StorageIsPanelOpen() && StorageIsUiActive());
    StorageGuideLeave();
    assert(!StorageIsGuideOpen() && StorageIsPanelOpen() && StorageIsUiActive());
    StoragePanelLeave();
    assert(!StorageIsGuideOpen() && !StorageIsPanelOpen() && !StorageIsUiActive());
    // Clamped extra leaves never go negative.
    StorageGuideLeave();
    StoragePanelLeave();
    assert(!StorageIsUiActive());
  }

  // 16. Stereo-to-mono microphone downmix & UAC1 capture fallback policy
  {
    auto pack_frames = [](unsigned char* dst, size_t n, short l, short r) {
      for (size_t i = 0; i < n; ++i) {
        unsigned short ul = (unsigned short)l;
        unsigned short ur = (unsigned short)r;
        dst[i * 4 + 0] = (unsigned char)(ul & 0xFFu);
        dst[i * 4 + 1] = (unsigned char)(ul >> 8);
        dst[i * 4 + 2] = (unsigned char)(ur & 0xFFu);
        dst[i * 4 + 3] = (unsigned char)(ur >> 8);
      }
    };
    unsigned char raw[48 * 4];
    short mono[48];
    usb_mic::StereoToMonoDownmixer downmixer;

    // Duplicated in-phase stereo L == R -> bit-exact L
    downmixer.Reset();
    pack_frames(raw, 48, 2500, 2500);
    downmixer.Downmix(raw, 48, mono);
    assert(downmixer.mode() == 0);
    assert(mono[0] == 2500 && mono[47] == 2500);

    // Differential anti-phase L == -R -> recovers +4000 instead of 0
    downmixer.Reset();
    pack_frames(raw, 48, 4000, -4000);
    downmixer.Downmix(raw, 48, mono);
    assert(downmixer.mode() == 1);
    assert(mono[0] == 4000 && mono[47] == 4000);

    // Full-scale anti-phase (32767, -32768) -> saturates cleanly to 32767
    pack_frames(raw, 48, 32767, -32768);
    downmixer.Downmix(raw, 48, mono);
    assert(mono[0] == 32767);

    // Left-only mic -> preserves full 3000 without -6 dB attenuation
    downmixer.Reset();
    pack_frames(raw, 48, 3000, 0);
    downmixer.Downmix(raw, 48, mono);
    assert(downmixer.mode() == 2);
    assert(mono[0] == 3000);

    // Right-only mic -> preserves full -3000 without -6 dB attenuation
    downmixer.Reset();
    pack_frames(raw, 48, 0, -3000);
    downmixer.Downmix(raw, 48, mono);
    assert(downmixer.mode() == 3);
    assert(mono[0] == -3000);

    // UAC1 capture setup & inactive-rate fallback transitions
    assert(uac::ActionAfterActive(1, true, false, false) == uac::kProgramEndpointRate);
    assert(uac::ActionAfterActive(1, true, false, true) == uac::kVerifyStreamingInterface);
    assert(uac::ActionAfterActive(1, false, true, false) == uac::kVerifyStreamingInterface);
    assert(uac::AllowRateBeforeInterfaceFallback(1, false, false));
    assert(!uac::AllowRateBeforeInterfaceFallback(1, false, true));
    assert(!uac::AllowRateBeforeInterfaceFallback(1, true, false));
  }

  // 17. Boot port & external USB hub recovery policy
  {
    // Mass storage (0x08) and hubs (0x09) are never direct-reset (by interface OR device class).
    assert(!usb_boot::ShouldResetBootPort(0x01u, 0x00u, 0, false, false, false, 0x08, true, 0x08, 0x06));
    assert(!usb_boot::ShouldResetBootPort(0x01u, 0x00u, 0, false, false, false, 0x09, false, 0x00, 0x00));
    assert(!usb_boot::ShouldResetBootPort(0x01u, 0x00u, 0, false, false, false, 0x00, true, 0x09, 0x00));

    // Active playback device (HyperX) is never direct-reset.
    assert(!usb_boot::ShouldResetBootPort(0x02u, 0x00u, 1, true, true, false, 0x00, false, 0x00, 0x00));

    // Official Xbox 360 pad already claimed by Wgc (interface-level OR composite parent)
    // must never be reset even if an extra security/expansion child left saved_unrec_mask set.
    assert(!usb_boot::ShouldResetBootPort(0x01u, 0x00u, 0, false, false, true, 0x00, true, 0xFF, 0x5D));
    assert(!usb_boot::ShouldResetBootPort(0x01u, 0x00u, 0, true, false, true, 0x00, true, 0xFF, 0x5D));
    assert(!usb_boot::ShouldResetBootPort(0x01u, 0x00u, 0, false, false, true, 0x00, false, 0x00, 0x00));
    assert(!usb_boot::ShouldResetBootPort(0x01u, 0x00u, 0, true, false, true, 0x00, false, 0x00, 0x00));

    // G7 Pro (unauthenticated FF/5D, driver == NULL) alone at boot: must reset,
    // even if a title switch cleared saved_unrec_mask.
    assert(usb_boot::ShouldResetBootPort(0x04u, 0x00u, 2, false, false, false, 0x00, true, 0xFF, 0x5D));
    assert(usb_boot::ShouldResetBootPort(0x00u, 0x00u, 2, false, false, false, 0x00, true, 0xFF, 0x5D));

    // Warm reboot with HyperX DAC already claimed Playback (has_active_playback == true)
    // and G7 Pro parked on port 2 (or its unrecognized composite parent with has_if_desc == false):
    // HyperX audio port stays untouched, G7 Pro FF/5D resets.
    assert(!usb_boot::ShouldResetBootPort(0x06u, 0x00u, 1, true, true, false, 0x00, true, 0x01, 0x01));
    assert(usb_boot::ShouldResetBootPort(0x06u, 0x00u, 2, true, false, false, 0x00, true, 0xFF, 0x5D));
    assert(usb_boot::ShouldResetBootPort(0x04u, 0x00u, 2, true, false, false, 0x00, false, 0x00, 0x00));

    // Once reset_done_mask records port 2, it is never reset a second time.
    assert(!usb_boot::ShouldResetBootPort(0x06u, 0x04u, 2, true, false, false, 0x00, true, 0xFF, 0x5D));
    assert(!usb_boot::ShouldResetBootPort(0x06u, 0x04u, 2, false, false, false, 0x00, true, 0xFF, 0x5D));

    // External USB Hub (e.g. G7 Pro Charging Dock class=0x09) containing unclaimed FF/5D OR
    // an unrecognized child when child interface descriptor is unavailable: reset cleanly unless
    // mass-storage (unsafe) or active audio shares the same hub.
    assert(usb_boot::ShouldResetBootHubPort(0x00u, 1, false, false, false, true, false));
    assert(usb_boot::ShouldResetBootHubPort(0x00u, 1, true, false, false, true, false));
    assert(usb_boot::ShouldResetBootHubPort(0x00u, 1, true, false, false, false, true));
    assert(!usb_boot::ShouldResetBootHubPort(0x00u, 1, true, true, false, true, true));
    assert(!usb_boot::ShouldResetBootHubPort(0x00u, 1, true, false, true, true, true));
    assert(!usb_boot::ShouldResetBootHubPort(0x02u, 1, false, false, false, true, true));
    assert(!usb_boot::ShouldResetBootHubPort(0x00u, 1, false, false, false, false, false));

    // Descriptor-independent hub node classification (since UsbdGetDeviceDescriptor ignores node):
    // Interface-level hub (0x09, driver!=NULL) -> hub candidate;
    // Claimed node with direct unrecognized child mask -> hub candidate;
    // Claimed non-hub composite node (driver!=NULL, ifd==NULL, no unrec) -> NOT a hub candidate;
    // Unclaimed node (driver==NULL), Mass Storage (0x08), claimed XInput (0xFF),
    // and active audio -> NEVER a hub candidate.
    assert(!usb_boot::IsExternalHubNodeCandidate(false, true, false, 0x00u, false));
    assert(!usb_boot::IsExternalHubNodeCandidate(false, false, false, 0x00u, false));
    assert(!usb_boot::IsExternalHubNodeCandidate(false, true, true, 0x08u, false));
    assert(!usb_boot::IsExternalHubNodeCandidate(false, true, true, 0xFFu, false));
    assert(usb_boot::IsExternalHubNodeCandidate(false, true, true, 0x09u, false));
    assert(!usb_boot::IsExternalHubNodeCandidate(false, false, false, 0x00u, true));
    assert(usb_boot::IsExternalHubNodeCandidate(false, true, false, 0x00u, true));
    assert(!usb_boot::IsExternalHubNodeCandidate(true, true, false, 0x00u, true));

    // Hub downstream child candidate detection:
    // - Unclaimed composite child (has_if_desc == false) -> true
    // - Unclaimed FF/5D child -> true
    // - Claimed child, active audio child, or non-XInput single-interface child -> false
    assert(usb_boot::IsUnclaimedHubChildCandidate(false, false, false, 0x00u, 0x00u));
    assert(usb_boot::IsUnclaimedHubChildCandidate(false, false, true, 0xFFu, 0x5Du));
    assert(!usb_boot::IsUnclaimedHubChildCandidate(true, false, false, 0x00u, 0x00u));
    assert(!usb_boot::IsUnclaimedHubChildCandidate(false, true, true, 0x01u, 0x02u));
    assert(!usb_boot::IsUnclaimedHubChildCandidate(false, false, true, 0x08u, 0x06u));

    // Pre-programming capture rate applies only to multi-rate UAC1 capture endpoints.
    assert(uac::ShouldPreProgramCaptureRate(1, true, false));
    assert(!uac::ShouldPreProgramCaptureRate(1, true, true));
    assert(!uac::ShouldPreProgramCaptureRate(1, false, false));
    assert(!uac::ShouldPreProgramCaptureRate(2, true, false));
  }

  // 18. Windows-matched sibling HID headset init & fixed-gain FU write skip
  {
    // Real HyperX Cloud II (03f0:0b92) 249-byte configuration descriptor from Wire/USBPcap:
    // Interfaces: 0 (AC), 1 (AS In), 2 (AS Out), 3 (HID 03/00/00, wDescriptorLength=0x00B4=180, EP 0x84 Interrupt IN 37B @ 1ms)
    const uint8_t hyperx_249[] = {
      0x09,0x02,0xf9,0x00,0x04,0x01,0x00,0xa0,0x32,0x09,0x04,0x00,0x00,0x00,0x01,0x01,
      0x00,0x00,0x0a,0x24,0x01,0x00,0x01,0x48,0x00,0x02,0x01,0x02,0x0c,0x24,0x02,0x01,
      0x02,0x04,0x06,0x02,0x03,0x00,0x00,0x00,0x0a,0x24,0x06,0x02,0x01,0x01,0x01,0x02,
      0x02,0x00,0x09,0x24,0x03,0x03,0x01,0x01,0x00,0x02,0x00,0x0c,0x24,0x02,0x04,0x01,
      0x01,0x00,0x02,0x03,0x00,0x00,0x00,0x0a,0x24,0x06,0x05,0x04,0x01,0x01,0x02,0x02,
      0x00,0x09,0x24,0x03,0x06,0x02,0x04,0x01,0x05,0x00,0x09,0x04,0x01,0x00,0x00,0x01,
      0x02,0x00,0x00,0x09,0x04,0x01,0x01,0x01,0x01,0x02,0x00,0x00,0x07,0x24,0x01,0x03,
      0x01,0x01,0x00,0x1a,0x24,0x02,0x01,0x02,0x02,0x10,0x06,0x40,0x1f,0x00,0x80,0x3e,
      0x00,0xc0,0x5d,0x00,0x00,0x7d,0x00,0x44,0xac,0x00,0x80,0xbb,0x00,0x09,0x05,0x81,
      0x05,0xc8,0x00,0x01,0x00,0x00,0x07,0x25,0x01,0x01,0x00,0x00,0x00,0x09,0x04,0x02,
      0x00,0x00,0x01,0x02,0x00,0x00,0x09,0x04,0x02,0x01,0x01,0x01,0x02,0x00,0x00,0x07,
      0x24,0x01,0x04,0x03,0x01,0x00,0x1a,0x24,0x02,0x01,0x02,0x02,0x10,0x06,0x40,0x1f,
      0x00,0x80,0x3e,0x00,0xc0,0x5d,0x00,0x00,0x7d,0x00,0x44,0xac,0x00,0x80,0xbb,0x00,
      0x09,0x05,0x01,0x09,0xc0,0x00,0x01,0x00,0x00,0x07,0x25,0x01,0x01,0x01,0x04,0x00,
      0x09,0x04,0x03,0x00,0x01,0x03,0x00,0x00,0x00,0x09,0x21,0x11,0x01,0x00,0x01,0x22,
      0xb4,0x00,0x07,0x05,0x84,0x03,0x25,0x00,0x01
    };
    uac::HidInterfaceInfo hx_hids[uac::kMaxSiblingHidInterfaces];
    bool hx_has_xinput = true;
    unsigned hx_hid_count = uac::FindSiblingHidInterfaces(
        hyperx_249, sizeof(hyperx_249), hx_hids, uac::kMaxSiblingHidInterfaces,
        &hx_has_xinput);
    assert(!hx_has_xinput);
    assert(hx_hid_count == 1);
    assert(hx_hids[0].interface_number == 3);
    assert(hx_hids[0].report_descriptor_length == 180);
    assert(hx_hids[0].interrupt_in_address == 0x84);
    assert(hx_hids[0].interrupt_in_max_packet == 0x0025);
    assert(hx_hids[0].interrupt_in_interval == 1);
    assert(uac::HidReportRequestLength(180) == 244);  // 0x00F4 matches Windows

    // Real GameSir G7 Pro (3537:105f) 264-byte config has XInput FF/5D + HID interface 1
    const uint8_t g7_264[] = {
      0x09,0x02,0x08,0x01,0x05,0x01,0x00,0x80,0xfa,0x09,0x04,0x00,0x00,0x02,0xff,0x5d,
      0x01,0x00,0x10,0x21,0x10,0x01,0x01,0x24,0x82,0x14,0x03,0x00,0x03,0x13,0x02,0x00,
      0x03,0x00,0x07,0x05,0x82,0x03,0x20,0x00,0x01,0x07,0x05,0x02,0x03,0x20,0x00,0x08,
      0x09,0x04,0x01,0x00,0x02,0x03,0x00,0x00,0x00,0x09,0x21,0x10,0x01,0x00,0x01,0x22,
      0xd6,0x00,0x07,0x05,0x84,0x03,0x40,0x00,0x01,0x07,0x05,0x04,0x03,0x40,0x00,0x05,
      0x09,0x04,0x02,0x00,0x00,0x01,0x01,0x00,0x00,0x0a,0x24,0x01,0x00,0x01,0x47,0x00,
      0x02,0x03,0x04,0x0c,0x24,0x02,0x01,0x01,0x01,0x06,0x02,0x03,0x00,0x00,0x00,0x0a,
      0x24,0x06,0x09,0x01,0x01,0x03,0x00,0x00,0x00,0x09,0x24,0x03,0x03,0x02,0x04,0x04,
      0x09,0x00,0x0c,0x24,0x02,0x02,0x02,0x04,0x03,0x01,0x00,0x00,0x00,0x00,0x09,0x24,
      0x06,0x0a,0x02,0x01,0x03,0x00,0x00,0x09,0x24,0x03,0x04,0x01,0x01,0x01,0x0a,0x00,
      0x09,0x04,0x03,0x00,0x00,0x01,0x02,0x00,0x00,0x09,0x04,0x03,0x01,0x01,0x01,0x02,
      0x00,0x00,0x07,0x24,0x01,0x01,0x01,0x01,0x00,0x0b,0x24,0x02,0x01,0x02,0x02,0x10,
      0x01,0x80,0xbb,0x00,0x09,0x05,0x03,0x09,0xc0,0x00,0x01,0x00,0x00,0x07,0x25,0x01,
      0x00,0x00,0x00,0x00,0x09,0x04,0x04,0x00,0x00,0x01,0x02,0x00,0x00,0x09,0x04,0x04,
      0x01,0x01,0x01,0x02,0x00,0x00,0x07,0x24,0x01,0x04,0x01,0x01,0x00,0x0b,0x24,0x02,
      0x01,0x01,0x02,0x10,0x01,0x80,0xbb,0x00,0x09,0x05,0x83,0x09,0x60,0x00,0x01,0x00,
      0x00,0x07,0x25,0x01,0x00,0x00,0x00,0x00
    };
    uac::HidInterfaceInfo g7_hids[uac::kMaxSiblingHidInterfaces];
    bool g7_has_xinput = false;
    unsigned g7_hid_count = uac::FindSiblingHidInterfaces(
        g7_264, sizeof(g7_264), g7_hids, uac::kMaxSiblingHidInterfaces,
        &g7_has_xinput);
    assert(g7_has_xinput);
    assert(g7_hid_count == 1 && g7_hids[0].interface_number == 1);

    // Feature Unit fixed-gain skipping vs warm-reboot variable-gain SET_CUR
    assert(!uac::ShouldWriteInitialFeatureVolume(true, 0x0000u, 0x0000u, true, 0x0000u, 0x0000u));
    assert(uac::ShouldWriteInitialFeatureVolume(true, 0xBA00u, 0x0500u, true, 0xEC00u, 0x0000u));
    assert(uac::ShouldWriteInitialFeatureVolume(true, 0xBA00u, 0x0500u, true, 0x0000u, 0x0000u));
    assert(uac::ShouldWriteInitialFeatureVolume(true, 0x0000u, 0x0064u, true, 0x0032u, 0x0064u));
    assert(uac::ShouldWriteInitialFeatureVolume(true, 0x0000u, 0x0064u, true, 0x0064u, 0x0064u));
  }

  // 19. Multi-endpoint CleanupLifecycle (up to 5 endpoints) & Ownership (12 keys)
  {
    usb_transport::CleanupLifecycle cl;
    assert(!cl.Begin(6));
    assert(cl.Begin(5));
    assert(cl.pending() == 5);
    assert(!cl.Ready(0));
    for (unsigned i = 0; i < 5; ++i) assert(cl.Complete(i));
    assert(!cl.Complete(5));
    assert(cl.pending() == 0);
    assert(cl.Finalize(0));
    assert(cl.Rearm());

    usb_transport::Ownership own;
    int keys[13];
    for (int i = 0; i < 12; ++i) assert(own.Submit(&keys[i], own.generation()));
    assert(!own.Submit(&keys[12], own.generation()));
    assert(own.pending() == 12);
    for (int i = 0; i < 12; ++i) assert(own.Complete(&keys[i]));
    assert(own.pending() == 0);
  }

  {
    using usb_audio360::ShouldRelatchZeroPacketStall;
    // Test 20: Continuous mid-session zero-packet stall relatch policy.
    assert(!ShouldRelatchZeroPacketStall(349, 0, 1500, 2));
    assert(!ShouldRelatchZeroPacketStall(350, 1, 1500, 2));
    assert(!ShouldRelatchZeroPacketStall(350, 0, 1499, 2));
    assert(!ShouldRelatchZeroPacketStall(350, 0, 1500, 10));
    assert(ShouldRelatchZeroPacketStall(350, 0, 1500, 2));
    assert(ShouldRelatchZeroPacketStall(700, 0, 2000, 9));
  }

  // 21. 16 kHz fixed UAC1 capture fallback (stock G7 Pro 6.0.9) + 48 kHz priority
  {
    const uint8_t g7_stock_16k_264[] = {
      0x09,0x02,0x08,0x01,0x05,0x01,0x00,0x80,0xfa,0x09,0x04,0x00,0x00,0x02,0xff,0x5d,
      0x01,0x00,0x10,0x21,0x10,0x01,0x01,0x24,0x82,0x14,0x03,0x00,0x03,0x13,0x02,0x00,
      0x03,0x00,0x07,0x05,0x82,0x03,0x20,0x00,0x01,0x07,0x05,0x02,0x03,0x20,0x00,0x08,
      0x09,0x04,0x01,0x00,0x02,0x03,0x00,0x00,0x00,0x09,0x21,0x10,0x01,0x00,0x01,0x22,
      0xd6,0x00,0x07,0x05,0x84,0x03,0x40,0x00,0x01,0x07,0x05,0x04,0x03,0x40,0x00,0x05,
      0x09,0x04,0x02,0x00,0x00,0x01,0x01,0x00,0x00,0x0a,0x24,0x01,0x00,0x01,0x47,0x00,
      0x02,0x03,0x04,0x0c,0x24,0x02,0x01,0x01,0x01,0x06,0x02,0x03,0x00,0x00,0x00,0x0a,
      0x24,0x06,0x09,0x01,0x01,0x03,0x00,0x00,0x00,0x09,0x24,0x03,0x03,0x02,0x04,0x04,
      0x09,0x00,0x0c,0x24,0x02,0x02,0x02,0x04,0x03,0x01,0x00,0x00,0x00,0x00,0x09,0x24,
      0x06,0x0a,0x02,0x01,0x03,0x00,0x00,0x09,0x24,0x03,0x04,0x01,0x01,0x01,0x0a,0x00,
      0x09,0x04,0x03,0x00,0x00,0x01,0x02,0x00,0x00,0x09,0x04,0x03,0x01,0x01,0x01,0x02,
      0x00,0x00,0x07,0x24,0x01,0x01,0x01,0x01,0x00,0x0b,0x24,0x02,0x01,0x02,0x02,0x10,
      0x01,0x80,0xbb,0x00,0x09,0x05,0x03,0x09,0xc0,0x00,0x01,0x00,0x00,0x07,0x25,0x01,
      0x00,0x00,0x00,0x00,0x09,0x04,0x04,0x00,0x00,0x01,0x02,0x00,0x00,0x09,0x04,0x04,
      0x01,0x01,0x01,0x02,0x00,0x00,0x07,0x24,0x01,0x04,0x01,0x01,0x00,0x0b,0x24,0x02,
      0x01,0x01,0x02,0x10,0x01,0x80,0x3e,0x00,0x09,0x05,0x83,0x09,0x20,0x00,0x01,0x00,
      0x00,0x07,0x25,0x01,0x00,0x00,0x00,0x00
    };
    uac::Format g7_formats[8];
    size_t g7_count = 0;
    assert(uac::Discover(g7_stock_16k_264, sizeof(g7_stock_16k_264),
                         g7_formats, 8, &g7_count) == uac::kOk);
    assert(g7_count == 2);
    size_t g7_cap_idx = 99;
    assert(uac::SelectFullSpeedCapture(g7_formats, g7_count, &g7_cap_idx));
    assert(g7_cap_idx == 1);
    assert(!g7_formats[1].supports_48000);
    assert(g7_formats[1].supports_16000 && g7_formats[1].fixed_16000);
    assert(uac::SupportedFullSpeedCapture(g7_formats[1]));
    assert(uac::PreferredUac1CaptureRate(g7_formats[1]) == 16000u);
    assert(uac::IsFixedUac1CaptureRate(g7_formats[1]));

    const uint8_t hx_multi_249[] = {
      0x09,0x02,0xf9,0x00,0x04,0x01,0x00,0xa0,0x32,0x09,0x04,0x00,0x00,0x00,0x01,0x01,
      0x00,0x00,0x0a,0x24,0x01,0x00,0x01,0x48,0x00,0x02,0x01,0x02,0x0c,0x24,0x02,0x01,
      0x02,0x04,0x06,0x02,0x03,0x00,0x00,0x00,0x0a,0x24,0x06,0x02,0x01,0x01,0x01,0x02,
      0x02,0x00,0x09,0x24,0x03,0x03,0x01,0x01,0x00,0x02,0x00,0x0c,0x24,0x02,0x04,0x01,
      0x01,0x00,0x02,0x03,0x00,0x00,0x00,0x0a,0x24,0x06,0x05,0x04,0x01,0x01,0x02,0x02,
      0x00,0x09,0x24,0x03,0x06,0x02,0x04,0x01,0x05,0x00,0x09,0x04,0x01,0x00,0x00,0x01,
      0x02,0x00,0x00,0x09,0x04,0x01,0x01,0x01,0x01,0x02,0x00,0x00,0x07,0x24,0x01,0x03,
      0x01,0x01,0x00,0x1a,0x24,0x02,0x01,0x02,0x02,0x10,0x06,0x40,0x1f,0x00,0x80,0x3e,
      0x00,0xc0,0x5d,0x00,0x00,0x7d,0x00,0x44,0xac,0x00,0x80,0xbb,0x00,0x09,0x05,0x81,
      0x05,0xc8,0x00,0x01,0x00,0x00,0x07,0x25,0x01,0x01,0x00,0x00,0x00,0x09,0x04,0x02,
      0x00,0x00,0x01,0x02,0x00,0x00,0x09,0x04,0x02,0x01,0x01,0x01,0x02,0x00,0x00,0x07,
      0x24,0x01,0x04,0x03,0x01,0x00,0x1a,0x24,0x02,0x01,0x02,0x02,0x10,0x06,0x40,0x1f,
      0x00,0x80,0x3e,0x00,0xc0,0x5d,0x00,0x00,0x7d,0x00,0x44,0xac,0x00,0x80,0xbb,0x00,
      0x09,0x05,0x01,0x09,0xc0,0x00,0x01,0x00,0x00,0x07,0x25,0x01,0x01,0x01,0x04,0x00,
      0x09,0x04,0x03,0x00,0x01,0x03,0x00,0x00,0x00,0x09,0x21,0x11,0x01,0x00,0x01,0x22,
      0xb4,0x00,0x07,0x05,0x84,0x03,0x25,0x00,0x01
    };
    uac::Format hx_formats[8];
    size_t hx_count = 0;
    assert(uac::Discover(hx_multi_249, sizeof(hx_multi_249),
                         hx_formats, 8, &hx_count) == uac::kOk);
    assert(hx_count == 2);
    size_t hx_cap_idx = 99;
    assert(uac::SelectFullSpeedCapture(hx_formats, hx_count, &hx_cap_idx));
    assert(hx_cap_idx == 0);
    assert(hx_formats[0].supports_16000 && hx_formats[0].supports_48000);
    assert(uac::PreferredUac1CaptureRate(hx_formats[0]) == 48000u);
    assert(!uac::IsFixedUac1CaptureRate(hx_formats[0]));
  }

  // 22. Boot storage settle gate, NTP jump resilience & HDD-less USB-only routing
  {
    assert(strcmp(HUB_VERSION_STRING, "0.3.1-rc9") == 0);
    struct HubBootSettleState st;
    HubBootSettleInit(&st, 1000u, 0x82000000u);
    // Blocked before 8000ms attach window
    assert(HubBootSettlePoll(&st, 5000u, 0x82000000u, 8000u, 3000u, 12000u) == 0);
    // Title switch at 8500ms resets post-title timer
    assert(HubBootSettlePoll(&st, 8500u, 0x90000000u, 8000u, 3000u, 12000u) == 0);
    assert(HubBootSettlePoll(&st, 11499u, 0x90000000u, 8000u, 3000u, 12000u) == 0);
    assert(HubBootSettlePoll(&st, 11500u, 0x90000000u, 8000u, 3000u, 12000u) == 1);

    // No-title-switch fallback requires 12000ms accumulated across normal polls
    HubBootSettleInit(&st, 1000u, 0x82000000u);
    uint32_t sim_tick = 1000u;
    for (int step = 0; step < 5; ++step) {
      sim_tick += 2000u;
      assert(HubBootSettlePoll(&st, sim_tick, 0x82000000u, 8000u, 3000u, 12000u) == 0);
    }
    assert(HubBootSettlePoll(&st, sim_tick + 1999u, 0x82000000u, 8000u, 3000u, 12000u) == 0);
    assert(HubBootSettlePoll(&st, sim_tick + 2000u, 0x82000000u, 8000u, 3000u, 12000u) == 1);

    // NTP clock jump (+0x40000000ms forward and backward wrap) does not prematurely settle
    HubBootSettleInit(&st, 1000u, 0x82000000u);
    assert(HubBootSettlePoll(&st, 1000u + 0x40000000u, 0x82000000u, 8000u, 3000u, 12000u) == 0);
    assert(st.accum_ms == 100u);
    assert(HubBootSettlePoll(&st, 500u, 0x82000000u, 8000u, 3000u, 12000u) == 0);
    assert(st.accum_ms == 200u);

    char nt[260];
    // Preserve DashLaunch/XeUnshackle Usb: and OnBoardMU: DOS paths directly
    assert(HubTranslatePathForTest("Usb:\\launch.ini", nt, sizeof(nt)) != NULL);
    assert(strcmp(nt, "Usb:\\launch.ini") == 0);
    assert(HubTranslatePathForTest("OnBoardMU:\\usb_audio360.log", nt, sizeof(nt)) != NULL);
    assert(strcmp(nt, "OnBoardMU:\\usb_audio360.log") == 0);

    HubConfigInit(NULL, NULL);
    HubSetHasInternalHddForTest(1);
    assert(HubHasInternalHdd() == 1);
    assert(HubTranslatePathForTest("HubRoot:\\usb_audio360.log", nt, sizeof(nt)) != NULL);
    assert(strcmp(nt, "\\Device\\Harddisk0\\Partition1\\usb_audio360.log") == 0);

    HubSetHasInternalHddForTest(0);
    assert(HubHasInternalHdd() == 0);
    assert(HubTranslatePathForTest("HubRoot:\\usb_audio360.log", nt, sizeof(nt)) != NULL);
    assert(strcmp(nt, "\\Device\\Mass0\\usb_audio360.log") == 0);
    assert(HubTranslatePathForTest("Game:\\usb_multi_hub.ini", nt, sizeof(nt)) != NULL);
    assert(strcmp(nt, "\\Device\\Mass0\\usb_multi_hub.ini") == 0);
    HubSetHasInternalHddForTest(1);
  }

  // 23. Dongle ZZZ 6.13 v6.18 Patch 4 compatibility (Speaker FU 9 = 0x00, Mic FU 10 = 0x03)
  {
    const uint8_t g7_v618_264[] = {
      0x09,0x02,0x08,0x01,0x05,0x01,0x00,0x80,0xfa,0x09,0x04,0x00,0x00,0x02,0xff,0x5d,
      0x01,0x00,0x10,0x21,0x10,0x01,0x01,0x24,0x82,0x14,0x03,0x00,0x03,0x13,0x02,0x00,
      0x03,0x00,0x07,0x05,0x82,0x03,0x20,0x00,0x01,0x07,0x05,0x02,0x03,0x20,0x00,0x08,
      0x09,0x04,0x01,0x00,0x02,0x03,0x00,0x00,0x00,0x09,0x21,0x10,0x01,0x00,0x01,0x22,
      0xd6,0x00,0x07,0x05,0x84,0x03,0x40,0x00,0x01,0x07,0x05,0x04,0x03,0x40,0x00,0x05,
      0x09,0x04,0x02,0x00,0x00,0x01,0x01,0x00,0x00,0x0a,0x24,0x01,0x00,0x01,0x47,0x00,
      0x02,0x03,0x04,0x0c,0x24,0x02,0x01,0x01,0x01,0x06,0x02,0x03,0x00,0x00,0x00,0x0a,
      0x24,0x06,0x09,0x01,0x01,0x00,0x00,0x00,0x00,0x09,0x24,0x03,0x03,0x02,0x04,0x04,
      0x09,0x00,0x0c,0x24,0x02,0x02,0x02,0x04,0x03,0x01,0x00,0x00,0x00,0x00,0x09,0x24,
      0x06,0x0a,0x02,0x01,0x03,0x00,0x00,0x09,0x24,0x03,0x04,0x01,0x01,0x01,0x0a,0x00,
      0x09,0x04,0x03,0x00,0x00,0x01,0x02,0x00,0x00,0x09,0x04,0x03,0x01,0x01,0x01,0x02,
      0x00,0x00,0x07,0x24,0x01,0x01,0x01,0x01,0x00,0x0b,0x24,0x02,0x01,0x02,0x02,0x10,
      0x01,0x80,0xbb,0x00,0x09,0x05,0x03,0x09,0xc0,0x00,0x01,0x00,0x00,0x07,0x25,0x01,
      0x00,0x00,0x00,0x00,0x09,0x04,0x04,0x00,0x00,0x01,0x02,0x00,0x00,0x09,0x04,0x04,
      0x01,0x01,0x01,0x02,0x00,0x00,0x07,0x24,0x01,0x04,0x01,0x01,0x00,0x0b,0x24,0x02,
      0x01,0x01,0x02,0x10,0x01,0x80,0xbb,0x00,0x09,0x05,0x83,0x09,0x60,0x00,0x01,0x00,
      0x00,0x07,0x25,0x01,0x00,0x00,0x00,0x00
    };
    uac::Format formats[8];
    size_t count = 0;
    assert(uac::Discover(g7_v618_264, sizeof(g7_v618_264), formats, 8, &count) == uac::kOk);
    assert(count == 2);

    size_t play_idx = 99;
    size_t cap_idx = 99;
    assert(uac::SelectFullSpeedPlayback(formats, count, 3, &play_idx));
    assert(play_idx == 0);
    assert(formats[play_idx].direction == uac::kPlayback);
    assert(formats[play_idx].control_interface == 2);
    assert(formats[play_idx].interface_number == 3);
    assert(formats[play_idx].alternate == 1);
    assert(formats[play_idx].terminal == 1);
    assert(formats[play_idx].topology_valid);
    assert(formats[play_idx].supports_48000 && formats[play_idx].fixed_48000);

    assert(uac::SelectFullSpeedCapture(formats, count, &cap_idx));
    assert(cap_idx == 1);
    assert(formats[cap_idx].direction == uac::kCapture);
    assert(formats[cap_idx].control_interface == 2);
    assert(formats[cap_idx].interface_number == 4);
    assert(formats[cap_idx].alternate == 1);
    assert(formats[cap_idx].terminal == 4);
    assert(formats[cap_idx].topology_valid);
    assert(formats[cap_idx].supports_48000 && formats[cap_idx].fixed_48000);

    uac::PlaybackFeatureUnit play_fus[uac::kMaxPlaybackFeatureUnits];
    unsigned play_fu_count = uac::FindPlaybackFeatureUnits(
        g7_v618_264, sizeof(g7_v618_264), 2, 1, 1, play_fus,
        uac::kMaxPlaybackFeatureUnits);
    assert(play_fu_count == 0);

    uac::PlaybackFeatureUnit cap_fus[uac::kMaxCaptureFeatureUnits];
    unsigned cap_fu_count = uac::FindCaptureFeatureUnits(
        g7_v618_264, sizeof(g7_v618_264), 2, 1, 4, cap_fus,
        uac::kMaxCaptureFeatureUnits);
    assert(cap_fu_count == 1);
    assert(cap_fus[0].id == 10);
    assert(cap_fus[0].mute_mask == 0x01);
    assert(cap_fus[0].volume_mask == 0x01);

    // Software volume attenuation curve and settings work without playback FU
    LONG packed = audio_settings::kDefault;
    packed = audio_settings::Set(packed, audio_settings::Volume, 50);
    assert(audio_settings::Get(packed, audio_settings::Volume) == 50);
    float gain50 = hub_powf_bits(10.0f, ((float)50 - 100.0f) * 0.03f);
    assert(fabsf(gain50 - powf(10.0f, -1.5f)) < 1e-4f);
    float gain100 = hub_powf_bits(10.0f, ((float)100 - 100.0f) * 0.03f);
    assert(fabsf(gain100 - 1.0f) < 1e-5f);
  }

  // 24. Symlink-free NT path translation, log/settings resolution & Mass0..2 MoveFile pair
  {
    char nt[260];
    assert(HubTranslatePathForTest("\\Device\\Mass0\\Plugins\\usb_audio360.log", nt, sizeof(nt)) != NULL);
    assert(strcmp(nt, "\\Device\\Mass0\\Plugins\\usb_audio360.log") == 0);
    assert(HubTranslatePathForTest("\\Device\\Harddisk0\\Partition1\\Plugins\\usb_audio360.log", nt, sizeof(nt)) != NULL);
    assert(strcmp(nt, "\\Device\\Harddisk0\\Partition1\\Plugins\\usb_audio360.log") == 0);
    assert(HubTranslatePathForTest("Usb0:\\usb_audio360.log", nt, sizeof(nt)) != NULL);
    assert(strcmp(nt, "\\Device\\Mass0\\usb_audio360.log") == 0);
    assert(HubTranslatePathForTest("Usb1:\\Plugins\\usb_audio360.log", nt, sizeof(nt)) != NULL);
    assert(strcmp(nt, "\\Device\\Mass1\\Plugins\\usb_audio360.log") == 0);
    assert(HubTranslatePathForTest("Usb2:\\Plugins\\usb_audio360.log", nt, sizeof(nt)) != NULL);
    assert(strcmp(nt, "\\Device\\Mass2\\Plugins\\usb_audio360.log") == 0);
    assert(HubTranslatePathForTest("Usb3:\\Plugins\\usb_audio360.log", nt, sizeof(nt)) != NULL);
    assert(strcmp(nt, "\\Device\\Mass3\\Plugins\\usb_audio360.log") == 0);
    assert(HubTranslatePathForTest("Hdd:\\Plugins\\usb_audio360.log", nt, sizeof(nt)) != NULL);
    assert(strcmp(nt, "\\Device\\Harddisk0\\Partition1\\Plugins\\usb_audio360.log") == 0);

    char log_path[260];
    char ini_path[260];
    assert(DiagnosticsFormatLogPath("\\Device\\Mass0\\USB_MULTI_HUB_X360.xex", true, log_path, sizeof(log_path)));
    assert(strcmp(log_path, "\\Device\\Mass0\\usb_audio360.log") == 0);
    assert(DiagnosticsDeriveSettingsPath(log_path, true, ini_path, sizeof(ini_path)));
    assert(strcmp(ini_path, "\\Device\\Mass0\\usb_audio360.ini") == 0);

    assert(DiagnosticsFormatLogPath("\\Device\\Mass0\\Plugins\\USB_MULTI_HUB_X360.xex", true, log_path, sizeof(log_path)));
    assert(strcmp(log_path, "\\Device\\Mass0\\Plugins\\usb_audio360.log") == 0);
    assert(DiagnosticsDeriveSettingsPath(log_path, true, ini_path, sizeof(ini_path)));
    assert(strcmp(ini_path, "\\Device\\Mass0\\Plugins\\usb_audio360.ini") == 0);

    assert(DiagnosticsFormatLogPath("\\Device\\Harddisk0\\Partition1\\Plugins\\USB_MULTI_HUB_X360.xex", true, log_path, sizeof(log_path)));
    assert(strcmp(log_path, "\\Device\\Harddisk0\\Partition1\\Plugins\\usb_audio360.log") == 0);
    assert(DiagnosticsDeriveSettingsPath(log_path, true, ini_path, sizeof(ini_path)));
    assert(strcmp(ini_path, "\\Device\\Harddisk0\\Partition1\\Plugins\\usb_audio360.ini") == 0);

    assert(DiagnosticsFormatLogPath("\\Device\\Mass0", false, log_path, sizeof(log_path)));
    assert(strcmp(log_path, "\\Device\\Mass0\\usb_audio360.log") == 0);
    assert(DiagnosticsFormatLogPath("\\Device\\Mass2\\Plugins", false, log_path, sizeof(log_path)));
    assert(strcmp(log_path, "\\Device\\Mass2\\Plugins\\usb_audio360.log") == 0);
    assert(DiagnosticsFormatLogPath("Usb:\\Plugins\\USB_MULTI_HUB_X360.xex", true, log_path, sizeof(log_path)));
    assert(strcmp(log_path, "Usb:\\Plugins\\usb_audio360.log") == 0);
    assert(DiagnosticsDeriveSettingsPath(log_path, true, ini_path, sizeof(ini_path)));
    assert(strcmp(ini_path, "Usb:\\Plugins\\usb_audio360.ini") == 0);

    assert(!DiagnosticsFormatLogPath("\\Device\\", false, log_path, sizeof(log_path)));
    assert(!DiagnosticsFormatLogPath("\\Device\\Mass0", true, log_path, sizeof(log_path)));
    assert(!DiagnosticsDeriveSettingsPath(log_path, false, ini_path, sizeof(ini_path)));

    // Ensure MoveFileA Usb:\ fallback maps both src and dst to the exact same Mass0/1/2 volume
    char mv_src[260], mv_dst[260];
    assert(HubFormatMassMovePairForTest(0, "Usb:\\Plugins\\usb_audio360.log", "Usb:\\Plugins\\usb_audio360.log.old", mv_src, sizeof(mv_src), mv_dst, sizeof(mv_dst)));
    assert(strcmp(mv_src, "\\Device\\Mass0\\Plugins\\usb_audio360.log") == 0);
    assert(strcmp(mv_dst, "\\Device\\Mass0\\Plugins\\usb_audio360.log.old") == 0);
    assert(HubFormatMassMovePairForTest(1, "Usb:\\usb_audio360.log", "Usb:\\usb_audio360.log.old", mv_src, sizeof(mv_src), mv_dst, sizeof(mv_dst)));
    assert(strcmp(mv_src, "\\Device\\Mass1\\usb_audio360.log") == 0);
    assert(strcmp(mv_dst, "\\Device\\Mass1\\usb_audio360.log.old") == 0);
    assert(HubFormatMassMovePairForTest(2, "Usb:\\usb_audio360.log", "Usb:\\usb_audio360.log.old", mv_src, sizeof(mv_src), mv_dst, sizeof(mv_dst)));
    assert(strcmp(mv_src, "\\Device\\Mass2\\usb_audio360.log") == 0);
    assert(strcmp(mv_dst, "\\Device\\Mass2\\usb_audio360.log.old") == 0);
    assert(HubFormatMassMovePairForTest(3, "Usb:\\usb_audio360.log", "Usb:\\usb_audio360.log.old", mv_src, sizeof(mv_src), mv_dst, sizeof(mv_dst)));
    assert(strcmp(mv_src, "\\Device\\Mass3\\usb_audio360.log") == 0);
    assert(strcmp(mv_dst, "\\Device\\Mass3\\usb_audio360.log.old") == 0);
    assert(!HubFormatMassMovePairForTest(4, "Usb:\\usb_audio360.log", "Usb:\\usb_audio360.log.old", mv_src, sizeof(mv_src), mv_dst, sizeof(mv_dst)));

    const char* leaf = HubSameDirTargetLeafForTest(
        "\\Device\\Mass0\\Plugins\\usb_audio360.log",
        "\\device\\mass0\\plugins\\usb_audio360.log.old");
    assert(leaf != NULL && strcmp(leaf, "usb_audio360.log.old") == 0);
    assert(HubSameDirTargetLeafForTest(
        "\\Device\\Mass0\\usb_audio360.log",
        "\\Device\\Mass0\\Plugins\\usb_audio360.log.old") == NULL);
  }

  // 25. Beta 18 FullDllName UTF-16 extraction, kernel/DOS prefixes, Usb:\ fallback chain & safe .ini derivation
  {
    auto to_u16 = [](const char* ascii, uint16_t* out, size_t max_words, bool add_trailing_nul) -> size_t {
      size_t n = strlen(ascii);
      assert(n + (add_trailing_nul ? 1u : 0u) <= max_words);
      for (size_t i = 0; i < n; ++i) out[i] = (uint16_t)(unsigned char)ascii[i];
      if (add_trailing_nul) {
        out[n] = 0;
        return (n + 1u) * 2u;
      }
      return n * 2u;
    };

    uint16_t wbuf[260];
    char extracted[260];
    char dir_out[260];
    char log_out[260];
    char ini_out[260];
    char nt[260];
    char mv_src[260];
    char mv_dst[260];

    const char* valid_paths[] = {
        "\\Device\\Harddisk0\\Partition1\\Plugins\\USB_MULTI_HUB_X360.xex",
        "\\??\\Hdd:\\Plugins\\USB_MULTI_HUB_X360.xex",
        "\\System??\\Usb:\\Plugins\\USB_MULTI_HUB_X360.xex",
        "\\device\\mass0\\Plugins\\USB_MULTI_HUB_X360.xex",
        "\\system??\\usb:\\Plugins\\USB_MULTI_HUB_X360.xex",
    };
    const char* expect_dirs[] = {
        "\\Device\\Harddisk0\\Partition1\\Plugins",
        "\\??\\Hdd:\\Plugins",
        "\\System??\\Usb:\\Plugins",
        "\\device\\mass0\\Plugins",
        "\\system??\\usb:\\Plugins",
    };
    const char* expect_logs[] = {
        "\\Device\\Harddisk0\\Partition1\\Plugins\\usb_audio360.log",
        "\\??\\Hdd:\\Plugins\\usb_audio360.log",
        "\\System??\\Usb:\\Plugins\\usb_audio360.log",
        "\\device\\mass0\\Plugins\\usb_audio360.log",
        "\\system??\\usb:\\Plugins\\usb_audio360.log",
    };
    const char* expect_inis[] = {
        "\\Device\\Harddisk0\\Partition1\\Plugins\\usb_audio360.ini",
        "\\??\\Hdd:\\Plugins\\usb_audio360.ini",
        "\\System??\\Usb:\\Plugins\\usb_audio360.ini",
        "\\device\\mass0\\Plugins\\usb_audio360.ini",
        "\\system??\\usb:\\Plugins\\usb_audio360.ini",
    };

    for (size_t i = 0; i < sizeof(valid_paths) / sizeof(valid_paths[0]); ++i) {
      size_t bytes = to_u16(valid_paths[i], wbuf, 260, (i & 1u) != 0);
      assert(DiagnosticsExtractUtf16Path(wbuf, bytes, extracted, sizeof(extracted)));
      assert(strcmp(extracted, valid_paths[i]) == 0);
      assert(DiagnosticsIsAbsoluteKernelOrDrivePath(extracted));
      assert(DiagnosticsExtractPluginDir(extracted, dir_out, sizeof(dir_out)));
      assert(strcmp(dir_out, expect_dirs[i]) == 0);
      assert(DiagnosticsFormatLogPath(extracted, true, log_out, sizeof(log_out)));
      assert(strcmp(log_out, expect_logs[i]) == 0);
      assert(DiagnosticsDeriveSettingsPath(log_out, true, ini_out, sizeof(ini_out)));
      assert(strcmp(ini_out, expect_inis[i]) == 0);
    }

    // Trailing NUL inside byte_len stops cleanly even if garbage follows the NUL.
    size_t nul_bytes = to_u16("\\??\\Usb:\\Plugins\\USB_MULTI_HUB_X360.xex", wbuf, 260, true);
    wbuf[nul_bytes / 2u] = 0x0007u;
    assert(DiagnosticsExtractUtf16Path(wbuf, nul_bytes + 2u, extracted, sizeof(extracted)));
    assert(strcmp(extracted, "\\??\\Usb:\\Plugins\\USB_MULTI_HUB_X360.xex") == 0);

    // Reject empty/NUL-only, odd byte_len, control char (< 0x20), and > 0x7E.
    wbuf[0] = 0;
    assert(!DiagnosticsExtractUtf16Path(wbuf, 2u, extracted, sizeof(extracted)));
    assert(!DiagnosticsExtractUtf16Path(wbuf, 3u, extracted, sizeof(extracted)));
    to_u16("Usb:\\Plugins\\bad.xex", wbuf, 260, false);
    wbuf[4] = 0x0007u;
    assert(!DiagnosticsExtractUtf16Path(wbuf, 40u, extracted, sizeof(extracted)));
    wbuf[4] = 0x00FFu;
    assert(!DiagnosticsExtractUtf16Path(wbuf, 40u, extracted, sizeof(extracted)));

    // Volume-root protection when has_filename=true and dir formatting when has_filename=false.
    assert(!DiagnosticsFormatLogPath("\\Device\\Harddisk0\\Partition1", true, log_out, sizeof(log_out)));
    assert(!DiagnosticsFormatLogPath("\\??\\Usb:", true, log_out, sizeof(log_out)));
    assert(!DiagnosticsFormatLogPath("\\System??\\Usb:", true, log_out, sizeof(log_out)));
    assert(!DiagnosticsFormatLogPath("Usb:", true, log_out, sizeof(log_out)));
    assert(DiagnosticsFormatLogPath("\\??\\Usb:", false, log_out, sizeof(log_out)));
    assert(strcmp(log_out, "\\??\\Usb:\\usb_audio360.log") == 0);
    assert(DiagnosticsFormatLogPath("\\System??\\Usb:\\Plugins", false, log_out, sizeof(log_out)));
    assert(strcmp(log_out, "\\System??\\Usb:\\Plugins\\usb_audio360.log") == 0);

    // Strictly reject relative / title-relative paths in FormatLogPath & DeriveSettingsPath.
    assert(!DiagnosticsFormatLogPath("usb_audio360.log", true, log_out, sizeof(log_out)));
    assert(!DiagnosticsFormatLogPath("Plugins\\usb_audio360.log", false, log_out, sizeof(log_out)));
    assert(!DiagnosticsDeriveSettingsPath("usb_audio360.log", true, ini_out, sizeof(ini_out)));
    assert(!DiagnosticsDeriveSettingsPath("Plugins\\usb_audio360.log", true, ini_out, sizeof(ini_out)));
    assert(!DiagnosticsDeriveSettingsPath("\\usb_audio360.log", true, ini_out, sizeof(ini_out)));
    assert(!DiagnosticsDeriveSettingsPath("Usb:\\Plugins\\usb_audio360.log", false, ini_out, sizeof(ini_out)));

    // Verify full 6-entry Usb:\ fallback order and same-root MoveFileA pairs.
    const char* expect_fb[6] = {
        "\\System??\\Usb:\\Plugins\\usb_audio360.log",
        "\\??\\Usb:\\Plugins\\usb_audio360.log",
        "\\Device\\Mass0\\Plugins\\usb_audio360.log",
        "\\Device\\Mass1\\Plugins\\usb_audio360.log",
        "\\Device\\Mass2\\Plugins\\usb_audio360.log",
        "\\Device\\Mass3\\Plugins\\usb_audio360.log",
    };
    const char* expect_fb_old[6] = {
        "\\System??\\Usb:\\Plugins\\usb_audio360.log.old",
        "\\??\\Usb:\\Plugins\\usb_audio360.log.old",
        "\\Device\\Mass0\\Plugins\\usb_audio360.log.old",
        "\\Device\\Mass1\\Plugins\\usb_audio360.log.old",
        "\\Device\\Mass2\\Plugins\\usb_audio360.log.old",
        "\\Device\\Mass3\\Plugins\\usb_audio360.log.old",
    };
    for (size_t i = 0; i < 6; ++i) {
      assert(HubFormatUsbFallbackPathForTest(i, "Usb:\\Plugins\\usb_audio360.log", nt, sizeof(nt)) != NULL);
      assert(strcmp(nt, expect_fb[i]) == 0);
      assert(HubFormatUsbMovePairForTest(i, "Usb:\\Plugins\\usb_audio360.log", "Usb:\\Plugins\\usb_audio360.log.old", mv_src, sizeof(mv_src), mv_dst, sizeof(mv_dst)));
      assert(strcmp(mv_src, expect_fb[i]) == 0);
      assert(strcmp(mv_dst, expect_fb_old[i]) == 0);
    }
    assert(HubFormatUsbFallbackPathForTest(6, "Usb:\\Plugins\\usb_audio360.log", nt, sizeof(nt)) == NULL);
    assert(!HubFormatUsbMovePairForTest(6, "Usb:\\Plugins\\usb_audio360.log", "Usb:\\Plugins\\usb_audio360.log.old", mv_src, sizeof(mv_src), mv_dst, sizeof(mv_dst)));
    assert(HubGetLastNtStatus() == 0);

    // Strip \??\ prefix cleanly when translating / deriving Usb fallback paths, and preserve STATUS_OBJECT_NAME_NOT_FOUND
    assert(HubTranslatePathForTest("\\??\\Hdd:\\Plugins\\usb_audio360.log", nt, sizeof(nt)) != NULL);
    assert(strcmp(nt, "\\Device\\Harddisk0\\Partition1\\Plugins\\usb_audio360.log") == 0);
    assert(HubTranslatePathForTest("\\??\\Usb0:\\Plugins\\usb_audio360.log", nt, sizeof(nt)) != NULL);
    assert(strcmp(nt, "\\Device\\Mass0\\Plugins\\usb_audio360.log") == 0);
    assert(HubTranslatePathForTest("\\??\\Usb:\\Plugins\\usb_audio360.log", nt, sizeof(nt)) != NULL);
    assert(strcmp(nt, "Usb:\\Plugins\\usb_audio360.log") == 0);
    assert(HubFormatUsbFallbackPathForTest(2, "\\??\\Usb:\\Plugins\\usb_audio360.ini", nt, sizeof(nt)) != NULL);
    assert(strcmp(nt, "\\Device\\Mass0\\Plugins\\usb_audio360.ini") == 0);
    assert(HubFormatUsbFallbackPathForTest(2, "\\System??\\Usb:\\Plugins\\usb_audio360.ini", nt, sizeof(nt)) != NULL);
    assert(strcmp(nt, "\\Device\\Mass0\\Plugins\\usb_audio360.ini") == 0);

    const NTSTATUS fb_one_stick[6] = {
        (NTSTATUS)0xC000003AL, (NTSTATUS)0xC000003AL, (NTSTATUS)0xC0000034L,
        (NTSTATUS)0xC000003AL, (NTSTATUS)0xC000003AL, (NTSTATUS)0xC000003AL,
    };
    assert(HubSelectUsbFallbackFailureStatusForTest((NTSTATUS)0xC000003AL, fb_one_stick, 6) == (NTSTATUS)0xC0000034L);

    const NTSTATUS fb_all_missing[6] = {
        (NTSTATUS)0xC000003AL, (NTSTATUS)0xC000003AL, (NTSTATUS)0xC000003AL,
        (NTSTATUS)0xC000003AL, (NTSTATUS)0xC000003AL, (NTSTATUS)0xC000003AL,
    };
    assert(HubSelectUsbFallbackFailureStatusForTest((NTSTATUS)0xC0000022L, fb_all_missing, 6) == (NTSTATUS)0xC0000022L);
  }

  // 26. Unified UI quiet-window storage gate + kGuideVolumeMutedPng invariants
  {
    StorageUiDeferState ui = {0, 0, false, false};
    bool forced = false;

    // Never active -> allow I/O
    assert(!StorageShouldDeferForUi(&ui, false, 100u, &forced));
    assert(!forced);

    // Active (even Guide-only) -> defer until 600,000 ms
    assert(StorageShouldDeferForUi(&ui, true, 1000u, &forced));
    assert(!forced);
    assert(StorageShouldDeferForUi(&ui, true, 5000u, &forced));
    assert(!forced);
    assert(StorageShouldDeferForUi(&ui, true, 600999u, &forced));
    assert(!forced);

    // Guide closes at t=60100 (via fresh cycle): enforce 500 ms quiet window
    StorageUiDeferState qw = {0, 0, false, false};
    assert(StorageShouldDeferForUi(&qw, true, 59000u, &forced));
    assert(StorageShouldDeferForUi(&qw, true, 60000u, &forced));
    assert(StorageShouldDeferForUi(&qw, false, 60000u, &forced));
    assert(StorageShouldDeferForUi(&qw, false, 60100u, &forced));
    assert(StorageShouldDeferForUi(&qw, false, 60499u, &forced));
    assert(!StorageShouldDeferForUi(&qw, false, 60500u, &forced));

    // Tick wraparound safety across 0xFFFFFFFF -> 0x00000100
    StorageUiDeferState wrap = {0, 0, false, false};
    assert(StorageShouldDeferForUi(&wrap, true, 0u, &forced));
    assert(StorageShouldDeferForUi(&wrap, false, 100u, &forced));
    assert(!StorageShouldDeferForUi(&wrap, false, 500u, &forced));
    assert(StorageShouldDeferForUi(&wrap, true, 0xFFFFFF00u, &forced));
    assert(StorageShouldDeferForUi(&wrap, false, 0xFFFFFF00u, &forced));
    assert(StorageShouldDeferForUi(&wrap, false, 0xFFFFFF00u + 499u, &forced));
    assert(!StorageShouldDeferForUi(&wrap, false, 0xFFFFFF00u + 500u, &forced));

    // Stuck-UI escape hatch >= 600,000 ms and clean reset on release
    StorageUiDeferState stuck = {0, 0, false, false};
    assert(StorageShouldDeferForUi(&stuck, true, 1000u, &forced));
    assert(!forced);
    assert(!StorageShouldDeferForUi(&stuck, true, 601000u, &forced));
    assert(forced);
    // Closing resets active latch cleanly, then runs 500 ms quiet window
    assert(StorageShouldDeferForUi(&stuck, false, 601100u, &forced));
    assert(!forced);
    assert(!StorageShouldDeferForUi(&stuck, false, 601600u, &forced));
    assert(!forced);
    assert(StorageShouldDeferForUi(&stuck, true, 602000u, &forced));
    assert(!forced);

    // kGuideVolumeMutedPng 32x32 8-bit RGBA PNG magic, IHDR, and IEND checks
    const size_t png_len = sizeof(kGuideVolumeMutedPng);
    assert(png_len > 100u && png_len < 1024u);
    const BYTE magic[8] = {0x89, 0x50, 0x4E, 0x47, 0x0D, 0x0A, 0x1A, 0x0A};
    assert(memcmp(kGuideVolumeMutedPng, magic, 8) == 0);
    // IHDR length (13) at +8..+11, "IHDR" at +12..+15, width=32 (+16..19), height=32 (+20..23), bit=8 (+24), colortype=6 (+25)
    assert(kGuideVolumeMutedPng[12] == 'I' && kGuideVolumeMutedPng[13] == 'H' &&
           kGuideVolumeMutedPng[14] == 'D' && kGuideVolumeMutedPng[15] == 'R');
    assert(kGuideVolumeMutedPng[19] == 32 && kGuideVolumeMutedPng[23] == 32);
    assert(kGuideVolumeMutedPng[24] == 8 && kGuideVolumeMutedPng[25] == 6);
    const BYTE iend[12] = {0x00, 0x00, 0x00, 0x00, 0x49, 0x45, 0x4E, 0x44, 0xAE, 0x42, 0x60, 0x82};
    assert(memcmp(kGuideVolumeMutedPng + png_len - 12u, iend, 12) == 0);
  }

  // 27. Official pad safety, RearmSchedule under boot delay, & shared boot rescan flag
  {
    // 1) Official Xbox 360 Controller composite node (primary_if_claimed=true,
    // has_if_desc=false, saved_unrec_mask=0x01u from security child):
    assert(!usb_boot::IsExternalHubNodeCandidate(false, true, false, 0x00u, false));
    assert(!usb_boot::ShouldResetBootPort(0x01u, 0x00u, 0, false, false, true, 0x00u, false, 0x00u, 0x00u));
    assert(!usb_boot::ShouldResetBootPort(0x01u, 0x00u, 0, true, false, true, 0x00u, false, 0x00u, 0x00u));

    // 2) Claimed vs unclaimed hub with saved unrecognized child mask:
    assert(usb_boot::IsExternalHubNodeCandidate(false, true, false, 0x00u, true));
    assert(!usb_boot::IsExternalHubNodeCandidate(false, false, false, 0x00u, true));

    // 3) RearmSchedule normal removal:
    usb_transport::RearmSchedule sched = {0u, 0u, 0u, false};
    sched.Reset(1000u);
    assert(sched.Poll(1999u, 1000u, 250u, 5000u) == usb_transport::kRearmWait);
    assert(sched.Poll(2000u, 1000u, 250u, 5000u) == usb_transport::kRearmTryNow);
    assert(sched.Poll(2249u, 1000u, 250u, 5000u) == usb_transport::kRearmWait);
    assert(sched.Poll(2250u, 1000u, 250u, 5000u) == usb_transport::kRearmTryNow);

    // 4) RearmSchedule Boot D exact reproduction (removed_at=1762072826u, first poll +32,351ms):
    usb_transport::RearmSchedule boot_d = {0u, 0u, 0u, false};
    boot_d.Reset(1762072826u);
    assert(boot_d.Poll(1762105177u, 1000u, 250u, 5000u) == usb_transport::kRearmTryNow);
    assert(boot_d.Poll(1762105177u + 249u, 1000u, 250u, 5000u) == usb_transport::kRearmWait);
    assert(boot_d.Poll(1762105177u + 250u, 1000u, 250u, 5000u) == usb_transport::kRearmTryNow);
    assert(boot_d.Poll(1762105177u + 5000u, 1000u, 250u, 5000u) == usb_transport::kRearmDeadlineExpired);

    // 5) 32-bit unsigned wraparound across 0xFFFFFF00u -> 0x00000400u:
    usb_transport::RearmSchedule wrap = {0u, 0u, 0u, false};
    wrap.Reset(0xFFFFFF00u);
    assert(wrap.Poll(0xFFFFFF00u + 999u, 1000u, 250u, 5000u) == usb_transport::kRearmWait);
    assert(wrap.Poll(0x00000300u, 1000u, 250u, 5000u) == usb_transport::kRearmTryNow);
    assert(wrap.Poll(0x00000300u + 250u, 1000u, 250u, 5000u) == usb_transport::kRearmTryNow);
    assert(wrap.Poll(0x00000300u + 5000u, 1000u, 250u, 5000u) == usb_transport::kRearmDeadlineExpired);

    // 6) Shared boot unrecognized-port rescan coordinator flag:
    HubCoordinatorInit();
    HubResetBootUnrecRescanForTest();
    assert(!HubDidBootUnrecRescanComplete());
    HubNoteBootUnrecRescanCompleted();
    assert(HubDidBootUnrecRescanComplete());
    HubCoordinatorInit();
    assert(HubDidBootUnrecRescanComplete());
    HubResetBootUnrecRescanForTest();
    assert(!HubDidBootUnrecRescanComplete());
  }

  // 28. XAdapter boot-grab gating & Capture Feature Unit volume range policy
  {
    // 1) HubShouldRunXAdapterBootGrab combinations:
    // AudioWorker handles boot rescan whenever EnableUsbAudio=1:
    assert(!HubShouldRunXAdapterBootGrab(1, 0, 1, 1, 0));
    assert(!HubShouldRunXAdapterBootGrab(1, 0, 1, 0, 1));
    assert(!HubShouldRunXAdapterBootGrab(1, 0, 1, 0, 0));
    // EnableUsbAudio=0 without firmware or without unrecognized device -> skip:
    assert(!HubShouldRunXAdapterBootGrab(0, 0, 1, 0, 0));
    assert(!HubShouldRunXAdapterBootGrab(0, 0, 0, 1, 0));
    // EnableUsbAudio=0 + firmware present + unrecognized device + not done -> run:
    assert(HubShouldRunXAdapterBootGrab(0, 0, 1, 1, 0));
    assert(HubShouldRunXAdapterBootGrab(0, 0, 1, 0, 1));
    // Already completed -> skip:
    assert(!HubShouldRunXAdapterBootGrab(0, 1, 1, 1, 1));

    // 2) SelectInitialCaptureHardwareVolumeRange:
    // G7 Pro (0..0x0064) -> 0x0064:
    assert(uac::SelectInitialCaptureHardwareVolumeRange(
               true, 0x0000u, 0x0064u, true, 0x0032u) == 0x0064u);
    // HyperX 41.03 unsigned scale (0..0x0500, cur=0x0400) -> 0x0500:
    assert(uac::SelectInitialCaptureHardwareVolumeRange(
               true, 0x0000u, 0x0500u, true, 0x0400u) == 0x0500u);
    // HyperX 41.03 signed dB scale (-32 dB..+5 dB) -> 0x0500:
    assert(uac::SelectInitialCaptureHardwareVolumeRange(
               true, 0xE000u, 0x0500u, true, 0x0000u) == 0x0500u);
    // Signed +24 dB preamp (-32 dB..+24 dB) -> capped at +6 dB (0x0600):
    assert(uac::SelectInitialCaptureHardwareVolumeRange(
               true, 0xE000u, 0x1800u, true, 0x0000u) == 0x0600u);
    // Wide unsigned vendor scale (0..0x1000, cur=0x0800) -> preserves 0x0800:
    assert(uac::SelectInitialCaptureHardwareVolumeRange(
               true, 0x0000u, 0x1000u, true, 0x0800u) == 0x0800u);
    // Wide unsigned vendor scale (0..0x1000, cur=0x0000 == min) -> 0x1000:
    assert(uac::SelectInitialCaptureHardwareVolumeRange(
               true, 0x0000u, 0x1000u, true, 0x0000u) == 0x1000u);
  }

  // 29. Tier 3 OHCI boot recovery gating on empty USB vs unrecognized devices/hubs
  {
    // Empty external USB ports (0 unrec_entries, no saved mask, no saved hub) -> skip Tier 3:
    assert(!usb_boot::ShouldRunTier3OhciScan(0u, false, false));

    // Any unrecognized entry, saved root-hub mask, or saved hub entry -> run Tier 3:
    assert(usb_boot::ShouldRunTier3OhciScan(1u, false, false));
    assert(usb_boot::ShouldRunTier3OhciScan(20u, false, false));
    assert(usb_boot::ShouldRunTier3OhciScan(0u, true, false));
    assert(usb_boot::ShouldRunTier3OhciScan(0u, false, true));
    assert(usb_boot::ShouldRunTier3OhciScan(0u, true, true));
    assert(usb_boot::ShouldRunTier3OhciScan(1u, true, true));

    // Combined policy: empty USB console with only internal claimed RF/pad node skips Tier 3,
    // while G7 Pro / composite hub in K_UNRECOGNIZED or saved masks preserves full recovery.
    assert(!usb_boot::ShouldRunTier3OhciScan(0u, false, false));
    assert(!usb_boot::ShouldResetBootPort(0x00u, 0x00u, 0, false, false, true, 0x00u, false, 0x00u, 0x00u));
    assert(usb_boot::ShouldRunTier3OhciScan(0u, true, true));
    assert(usb_boot::ShouldResetBootPort(0x04u, 0x00u, 2, false, false, false, 0x00u, true, 0xFFu, 0x5Du));
    assert(usb_boot::ShouldResetBootHubPort(0x00u, 1, false, false, false, true, true));
  }

  // 30. v0.3.0 INI options, Kernel 17559 Guard, & XInputCapsPatch validator
  {
    assert(strcmp(HUB_VERSION_STRING, "0.3.1-rc9") == 0);

    struct hub_config cfg;
    memset(&cfg, 0, sizeof(cfg));
    cfg.kernel_build = 17559u;
    cfg.is_devkit = 0;
    HubConfigParseBuffer(NULL, 0, &cfg);
    assert(cfg.enable_xinput_caps_patch == 1);
    assert(cfg.enable_xbox_input == 1);
    assert(cfg.enable_guide_ui == 1);
    // HubConfigParseBuffer preserves runtime kernel identity fields.
    assert(cfg.kernel_build == 17559u && cfg.is_devkit == 0);

    const char* toggle_ini =
        "[Modules]\n"
        "EnableXInputCapsPatch=0\n"
        "EnableXboxInput=false\n"
        "[Audio]\n"
        "EnableGuideUi=off\n";
    HubConfigParseBuffer(toggle_ini, strlen(toggle_ini), &cfg);
    assert(cfg.enable_xinput_caps_patch == 0);
    assert(cfg.enable_xbox_input == 0);
    assert(cfg.enable_guide_ui == 0);
    assert(cfg.enable_usb_audio == 1);
    assert(cfg.enable_xbox_wireless_adapter == 1);

    // Kernel 17559 Guard matrix (BetoPy1986 17526 RROD prevention)
    assert(HubIsSupported17559Kernel(17559u, 0) == 1);
    assert(HubIsSupported17559Kernel(17526u, 0) == 0);
    assert(HubIsSupported17559Kernel(17489u, 0) == 0);
    assert(HubIsSupported17559Kernel(17489u, 1) == 0);
    assert(HubIsSupported17559Kernel(17559u, 1) == 0);
    assert(HubIsSupported17559Kernel(0u, 0) == 0);

    // XInputCapsPatch opcode validator
    assert(SecPatchCheckXInputCapsWords(
               XINPUT_CAPS_BAIL_ORIG_17559,
               XINPUT_CAPS_FLAGS_ORIG_17559) == 1);
    assert(SecPatchCheckXInputCapsWords(
               XINPUT_CAPS_BAIL_PATCH_17559,
               XINPUT_CAPS_FLAGS_PATCH_17559) == 2);
    assert(SecPatchCheckXInputCapsWords(
               XINPUT_CAPS_BAIL_PATCH_17559,
               XINPUT_CAPS_FLAGS_ORIG_17559) == 1);
    assert(SecPatchCheckXInputCapsWords(0x418200D8u,
                                         XINPUT_CAPS_FLAGS_ORIG_17559) == 0);
    assert(SecPatchCheckXInputCapsWords(XINPUT_CAPS_BAIL_ORIG_17559,
                                         0x38600001u) == 0);
  }

  // 31. XboxInput 8-profile USB descriptor matching & isolation
  {
    const uint8_t gip_if0[9] = {9, 4, 0, 0, 2, 0xFF, 0x47, 0xD0, 0};
    const uint8_t gip_if1_audio[9] = {9, 4, 1, 0, 2, 0xFF, 0x47, 0xD0, 0};
    const uint8_t xinput_360_if[9] = {9, 4, 0, 0, 2, 0xFF, 0x5D, 0x01, 0};

    auto make_dev = [](uint16_t vid, uint16_t pid, uint8_t out[18]) {
      memset(out, 0, 18);
      out[0] = 18;
      out[1] = 1;
      out[8] = (uint8_t)(vid & 0xFFu);
      out[9] = (uint8_t)(vid >> 8);
      out[10] = (uint8_t)(pid & 0xFFu);
      out[11] = (uint8_t)(pid >> 8);
    };

    uint8_t dev[18];
    const uint16_t pids[8] = {0x02D1u, 0x02DDu, 0x02E3u, 0x02EAu,
                              0x0B00u, 0x0B12u, 0x543Au, 0x4002u};
    const uint16_t vids[8] = {0x045Eu, 0x045Eu, 0x045Eu, 0x045Eu,
                              0x045Eu, 0x045Eu, 0x24C6u, 0x20D6u};
    size_t prof_count = 0;
    assert(GipWiredGetProfiles(&prof_count) != NULL && prof_count == 28u);
    for (int i = 0; i < 8; ++i) {
      make_dev(vids[i], pids[i], dev);
      const struct gip_wired_profile* p = GipWiredMatchDescriptor(gip_if0, dev);
      assert(p != NULL && p->vid == vids[i] && p->pid == pids[i]);
      // Interface 1 / audio expansion is always rejected
      assert(GipWiredMatchDescriptor(gip_if1_audio, dev) == NULL);
      assert(GipWiredMatchDescriptor(xinput_360_if, dev) == NULL);
    }

    // Xbox Wireless Adapter VID:PIDs must NEVER be claimed by XboxInput
    make_dev(0x045Eu, 0x02FEu, dev);
    assert(GipWiredMatchDescriptor(gip_if0, dev) == NULL);
    make_dev(0x045Eu, 0x02E6u, dev);
    assert(GipWiredMatchDescriptor(gip_if0, dev) == NULL);
    // Wired Xbox 360 pad also must not match wired GIP
    make_dev(0x045Eu, 0x028Eu, dev);
    assert(GipWiredMatchDescriptor(gip_if0, dev) == NULL);
  }

  // 32. GIP chunked IDENTIFY & multi-frame packet parsing (per-session state)
  {
    const uint8_t dev_series[18] = {18, 1, 0, 2, 0xFF, 0xFF, 0xFF, 64,
                                    0x5E, 0x04, 0x12, 0x0B, 0, 5, 1, 2, 3, 1};
    const uint8_t dev_elite2[18] = {18, 1, 0, 2, 0xFF, 0xFF, 0xFF, 64,
                                    0x5E, 0x04, 0x00, 0x0B, 0, 5, 1, 2, 3, 1};
    const uint8_t gip_if0[9] = {9, 4, 0, 0, 2, 0xFF, 0x47, 0xD0, 0};

    struct gip_wired_session s0, s1;
    GipWiredSessionInit(&s0, GipWiredMatchDescriptor(gip_if0, dev_series));
    GipWiredSessionInit(&s1, GipWiredMatchDescriptor(gip_if0, dev_elite2));

    // Drain POWER_BEFORE_ANNOUNCE packets cleanly
    uint8_t tx[GIP_OUT_PKT_MAX];
    assert(GipWiredPopNextTx(&s0.out_q, 10u, tx) == 5u &&
           tx[0] == GIP_CMD_POWER && tx[4] == 0x00u);
    assert(GipWiredPopNextTx(&s1.out_q, 10u, tx) == 5u);

    // Concurrent chunk_start on s0 (total=20, payload=12 -> rem=8) & s1 (total=10, payload=4 -> rem=6)
    // Wire GIP bits: CHUNK=0x80 | CHUNK_START=0x40 | INTERNAL=0x20 | ACK=0x10
    uint8_t id0_a[17] = {GIP_CMD_IDENTIFY, 0xF0u,
                         0x07u, 12u, 20u};
    uint8_t id1_a[9]  = {GIP_CMD_IDENTIFY, 0xF0u, 0x03u, 4u, 10u};
    assert(GipWiredSessionProcessRx(&s0, id0_a, sizeof(id0_a)) == 1);
    assert(GipWiredSessionProcessRx(&s1, id1_a, sizeof(id1_a)) == 1);
    assert(!s0.handshake_ready && !s1.handshake_ready);

    assert(GipWiredPopNextTx(&s0.out_q, 11u, tx) == 13u);
    assert(tx[0] == GIP_CMD_ACKNOWLEDGE && tx[2] == 0x07u && tx[5] == GIP_CMD_IDENTIFY);
    assert(tx[7] == 12u && tx[8] == 0u && tx[11] == 8u && tx[12] == 0u);

    assert(GipWiredPopNextTx(&s1.out_q, 11u, tx) == 13u);
    assert(tx[0] == GIP_CMD_ACKNOWLEDGE && tx[2] == 0x03u);
    assert(tx[7] == 4u && tx[8] == 0u && tx[11] == 6u && tx[12] == 0u);

    // Finish s1 first with empty terminator chunk (CHUNK|INTERNAL|ACK=0xB0, len=0, offset=10)
    // while s0 stays untouched (no global chunk_total bleedover)
    uint8_t id1_end[5] = {GIP_CMD_IDENTIFY, 0xB0u, 0x04u, 0u, 10u};
    assert(GipWiredSessionProcessRx(&s1, id1_end, sizeof(id1_end)) == 1);
    assert(s1.handshake_ready == 1u && s0.handshake_ready == 0u);

    // Finish s0 with second chunk (offset=12, len=8) + back-to-back INPUT packet in same RX!
    uint8_t id0_b_and_input[32];
    memset(id0_b_and_input, 0, sizeof(id0_b_and_input));
    id0_b_and_input[0] = GIP_CMD_IDENTIFY;
    id0_b_and_input[1] = 0xB0u;
    id0_b_and_input[2] = 0x08u;
    id0_b_and_input[3] = 8u;
    id0_b_and_input[4] = 12u;
    // Frame 2 starts at offset 13: GIP_CMD_INPUT len 14
    id0_b_and_input[13] = GIP_CMD_INPUT;
    id0_b_and_input[14] = 0x00u;
    id0_b_and_input[15] = 0x09u;
    id0_b_and_input[16] = 14u;
    // Buttons: A (0x0010) | DPAD_UP (0x0100) = 0x0110 -> LE {0x10, 0x01}
    id0_b_and_input[17] = 0x10u;
    id0_b_and_input[18] = 0x01u;
    // LT = 1023 (0x03FF), RT = 512 (0x0200)
    id0_b_and_input[19] = 0xFFu;
    id0_b_and_input[20] = 0x03u;
    id0_b_and_input[21] = 0x00u;
    id0_b_and_input[22] = 0x02u;
    // LX = 12345 (0x3039)
    id0_b_and_input[23] = 0x39u;
    id0_b_and_input[24] = 0x30u;
    assert(GipWiredSessionProcessRx(&s0, id0_b_and_input, 31u) == 2);
    assert(s0.handshake_ready == 1u && s0.input_ready == 1u);
    assert(s0.gamepad.buttons == (XI_BTN_A | XI_BTN_DPAD_UP));
    assert(s0.gamepad.trigger_left == 255u && s0.gamepad.trigger_right == 127u);
    assert(s0.gamepad.stick_lx == 12345);
  }

  // 33. GIP Guide key 0x5B, PowerA/Spectra quirks, & output rumble rate-limit
  {
    const uint8_t gip_if0[9] = {9, 4, 0, 0, 2, 0xFF, 0x47, 0xD0, 0};
    const uint8_t dev_spectra[18] = {18, 1, 0, 2, 0xFF, 0xFF, 0xFF, 64,
                                     0xD6, 0x20, 0x02, 0x40, 0, 1, 1, 2, 3, 1};
    struct gip_wired_session sp;
    GipWiredSessionInit(&sp, GipWiredMatchDescriptor(gip_if0, dev_spectra));
    assert(sp.need_disable_audio_if == 1u);
    assert(sp.wait_read_before_init == 1u);
    uint8_t tx[GIP_OUT_PKT_MAX];
    // No power packet until first read / timeout arrives
    assert(GipWiredPopNextTx(&sp.out_q, 10u, tx) == 0u);

    // Virtual Key Guide down then up
    const uint8_t guide_down[6] = {GIP_CMD_VIRTUAL_KEY, 0x20u, 0x01u, 0x02u,
                                   0x01u, 0x5Bu};
    assert(GipWiredSessionProcessRx(&sp, guide_down, sizeof(guide_down)) == 1);
    assert(sp.init_kick_sent == 1u && sp.guide_pressed == 1u);
    const uint8_t guide_up[6] = {GIP_CMD_VIRTUAL_KEY, 0x20u, 0x02u, 0x02u,
                                 0x00u, 0x5Bu};
    assert(GipWiredSessionProcessRx(&sp, guide_up, sizeof(guide_up)) == 1);
    assert(sp.guide_pressed == 0u);

    // Unchunked IDENTIFY triggers POWER + LED + AUTH + RUMBLE_SETUP for Spectra
    const uint8_t id_spectra[4] = {GIP_CMD_IDENTIFY, 0x20u, 0x03u, 0x00u};
    assert(GipWiredSessionProcessRx(&sp, id_spectra, sizeof(id_spectra)) == 1);
    assert(sp.handshake_ready == 1u);
    assert(GipWiredPopNextTx(&sp.out_q, 20u, tx) == 5u && tx[0] == GIP_CMD_POWER);
    assert(GipWiredPopNextTx(&sp.out_q, 20u, tx) == 5u && tx[0] == GIP_CMD_POWER);
    assert(GipWiredPopNextTx(&sp.out_q, 20u, tx) == 7u && tx[0] == GIP_CMD_LED);
    assert(GipWiredPopNextTx(&sp.out_q, 20u, tx) == 6u && tx[0] == GIP_CMD_AUTHENTICATE);
    assert(GipWiredPopNextTx(&sp.out_q, 20u, tx) == 13u && tx[0] == GIP_CMD_RUMBLE);
    assert(GipWiredPopNextTx(&sp.out_q, 20u, tx) == 0u);

    // Rumble queue rate-limit (100ms), deduplication, proto priority, and zero-stop
    GipWiredQueueRumble(&sp.out_q, 0xFFFFu, 0x8000u);
    assert(GipWiredPopNextTx(&sp.out_q, 100u, tx) == 13u);
    assert(tx[0] == GIP_CMD_RUMBLE && tx[8] == 100u && tx[9] == 50u);
    // Identical rumble within 100ms -> dropped / rate-limited
    GipWiredQueueRumble(&sp.out_q, 0x4000u, 0x4000u);
    assert(GipWiredPopNextTx(&sp.out_q, 150u, tx) == 0u);
    // Protocol ACK preempts pending rumble immediately
    const uint8_t prio[4] = {GIP_CMD_IDENTIFY, 0x20u, 0x09u, 0x00u};
    assert(GipWiredQueueProto(&sp.out_q, prio, 4u) == 1);
    assert(GipWiredPopNextTx(&sp.out_q, 160u, tx) == 4u && tx[0] == GIP_CMD_IDENTIFY);
    // Stop rumble (0, 0) honored after 20ms stop interval even within 100ms window
    GipWiredQueueRumble(&sp.out_q, 0u, 0u);
    assert(GipWiredPopNextTx(&sp.out_q, 160u, tx) == 13u && tx[8] == 0u && tx[9] == 0u);
  }

  // 34. UnifiedHooks multi-module chaining & disjoint context isolation
  {
    HubHooksInit();
    uint32_t target_read[4] = {0x7D8802A6u, 0x81630000u, 0x7C641B78u, 0x90610008u};
    uint32_t hook_xa[1] = {0x11111111u};
    uint32_t hook_xi[1] = {0x22222222u};
    struct hub_detour d_xa, d_xi;
    memset(&d_xa, 0, sizeof(d_xa));
    memset(&d_xi, 0, sizeof(d_xi));

    assert(HubDetourInstall(&d_xa, "XaRead", target_read, hook_xa) == 0);
    assert(HubDetourInstall(&d_xi, "XiRead", target_read, hook_xi) == 0);
    assert(d_xa.installed == 1 && d_xi.installed == 1);
    assert((target_read[0] >> 16) == 0x3D80u);  // entry jump uses r12
    assert(target_read[2] == 0x7D8903A6u);
    // Disjoint XAM context / controller ID ranges between XAdapter and XboxInput
    assert(0x10000005u + 4u <= XI_CONTEXT_BASE);
    assert(0xA7553952u + 4u <= XI_CONTROLLER_ID_BASE);

    HubDetoursRemoveAll();
    assert(d_xa.installed == 0 && d_xi.installed == 0);
    assert(target_read[0] == 0x7D8802A6u);
    assert(target_read[3] == 0x90610008u);
  }

  // 35. Cold-boot multi-device K_UNRECOGNIZED handoff & GIP 0xFF/0x47 exclusion
  {
    assert(usb_boot::IsUnclaimedControllerInterface(true, 0xFFu, 0x5Du));
    assert(!usb_boot::IsUnclaimedControllerInterface(true, 0xFFu, 0x47u));
    assert(!usb_boot::IsUnclaimedControllerInterface(false, 0xFFu, 0x47u));
    assert(!usb_boot::IsUnclaimedControllerInterface(true, 0x01u, 0x02u));

    // Tier 3 MUST NEVER reset a GIP 0xFF/0x47 port (including residual G7 Pro
    // IF 1 0 EPs left in K_UNRECOGNIZED after Tier 2), regardless of
    // saved_unrec_mask, has_active_playback, or primary_if_claimed.
    for (int saved = 0; saved <= 1; ++saved) {
      const unsigned mask = saved ? 0x04u : 0x00u;
      for (int playback = 0; playback <= 1; ++playback) {
        for (int claimed = 0; claimed <= 1; ++claimed) {
          assert(!usb_boot::ShouldResetBootPort(
              mask, 0x00u, 2, playback != 0, false, claimed != 0,
              0x00u, true, 0xFFu, 0x47u));
        }
      }
    }
    assert(!usb_boot::ShouldResetBootPort(0x04u, 0x00u, 2, true, true, false,
                                          0x00u, true, 0xFFu, 0x47u));
    assert(!usb_boot::IsUnclaimedHubChildCandidate(false, false, true, 0xFFu,
                                                   0x47u));
    assert(usb_boot::IsUnclaimedHubChildCandidate(false, false, true, 0xFFu,
                                                  0x5Du));
    assert(usb_boot::IsUnclaimedHubChildCandidate(false, false, false, 0x00u,
                                                  0x00u));

    // Preserve HyperX/UAC1 (0x01/*) and legacy 3rd-party XInput 360 (FF/5D).
    assert(usb_boot::ShouldResetBootPort(0x02u, 0x00u, 1, false, false, false,
                                         0x00u, true, 0x01u, 0x01u));
    assert(usb_boot::ShouldResetBootPort(0x02u, 0x00u, 1, false, false, false,
                                         0x00u, true, 0x01u, 0x02u));
    assert(usb_boot::ShouldResetBootPort(0x04u, 0x00u, 2, false, false, false,
                                         0x00u, true, 0xFFu, 0x5Du));
    assert(usb_boot::ShouldResetBootPort(0x04u, 0x00u, 2, true, false, false,
                                         0x00u, true, 0xFFu, 0x5Du));

    // HasOtherUnrecognizedHubOrPort:
    const unsigned long long kOhciRoot = 0x80201000ull;
    const unsigned long long kEhciRoot = 0x80302000ull;
    unsigned long long hubs[20] = {0};
    unsigned bits[20] = {0};

    // a) Empty table -> false
    assert(!usb_boot::HasOtherUnrecognizedHubOrPort(kOhciRoot, 1u, hubs, bits,
                                                   20u));

    // b) Single OHCI DAC only on port 1 -> false (Tier 1 safe to reset alone)
    hubs[0] = kOhciRoot;
    bits[0] = (1u << 1);
    assert(!usb_boot::HasOtherUnrecognizedHubOrPort(kOhciRoot, 1u, hubs, bits,
                                                   20u));

    // c) Sibling unrecognized port on the same OHCI root hub -> true (yield to Tier 2)
    bits[0] = (1u << 1) | (1u << 3);
    assert(usb_boot::HasOtherUnrecognizedHubOrPort(kOhciRoot, 1u, hubs, bits,
                                                  20u));

    // d) OHCI DAC on port 1 + EHCI Xbox Wireless Adapter (045E:02FE) -> true
    bits[0] = (1u << 1);
    hubs[1] = kEhciRoot;
    bits[1] = (1u << 0);
    assert(usb_boot::HasOtherUnrecognizedHubOrPort(kOhciRoot, 1u, hubs, bits,
                                                  20u));
  }

  // 36. v0.3.0-rc2 node ownership guard & PASSIVE_LEVEL playback config check
  {
    // IsNodeClaimedByAnyDriver across all 8 truth-table combinations
    assert(!usb_boot::IsNodeClaimedByAnyDriver(false, false, false));
    assert(usb_boot::IsNodeClaimedByAnyDriver(true, false, false));
    assert(usb_boot::IsNodeClaimedByAnyDriver(false, true, false));
    assert(usb_boot::IsNodeClaimedByAnyDriver(false, false, true));
    assert(usb_boot::IsNodeClaimedByAnyDriver(true, true, false));
    assert(usb_boot::IsNodeClaimedByAnyDriver(true, false, true));
    assert(usb_boot::IsNodeClaimedByAnyDriver(false, true, true));
    assert(usb_boot::IsNodeClaimedByAnyDriver(true, true, true));

    // XboxInput-owned OHCI GIP 0xFF/0x47 node (node->driver == NULL) is
    // protected from Tier 3 direct port reset and hub child reset.
    const bool claimed_by_xi =
        usb_boot::IsNodeClaimedByAnyDriver(false, true, false);
    assert(claimed_by_xi);
    assert(!usb_boot::ShouldResetBootPort(0x04u, 0x00u, 2, false, false,
                                          claimed_by_xi, 0x00u, true, 0xFFu,
                                          0x47u));
    assert(!usb_boot::IsUnclaimedHubChildCandidate(claimed_by_xi, false, true,
                                                   0xFFu, 0x47u));

    // HasSupportedPlaybackConfig boundary & descriptor validation
    const uint8_t valid_uac1_cfg[] = {
        9, 2, 0x3F, 0, 2, 1, 0, 0x80, 50,
        9, 4, 0, 0, 0, 1, 1, 0, 0,
        9, 4, 1, 0, 0, 1, 2, 0, 0,
        9, 4, 1, 1, 1, 1, 2, 0, 0,
        7, 0x24, 1, 1, 1, 1, 0,
        11, 0x24, 2, 1, 2, 2, 16, 1, 0x80, 0xBB, 0x00,
        9, 5, 0x01, 0x09, 0xC8, 0, 1, 0, 0,
    };
    assert(uac::HasSupportedPlaybackConfig(valid_uac1_cfg,
                                           sizeof(valid_uac1_cfg)));
    // Truncated buffer (< wTotalLength) -> false
    assert(!uac::HasSupportedPlaybackConfig(valid_uac1_cfg,
                                            sizeof(valid_uac1_cfg) - 1u));
    // Wrong descriptor type (not CONFIGURATION = 2) -> false
    uint8_t bad_type[64];
    memcpy(bad_type, valid_uac1_cfg, sizeof(valid_uac1_cfg));
    bad_type[1] = 4u;
    assert(!uac::HasSupportedPlaybackConfig(bad_type, sizeof(valid_uac1_cfg)));
    // wTotalLength > 0x400 -> false
    uint8_t oversized[64];
    memcpy(oversized, valid_uac1_cfg, sizeof(valid_uac1_cfg));
    oversized[2] = 0x01u;
    oversized[3] = 0x04u;  // 0x0401 = 1025
    assert(!uac::HasSupportedPlaybackConfig(oversized, 0x401u));
    // Non-audio HID/gamepad descriptor -> false
    const uint8_t non_audio[18] = {9, 2, 18, 0, 1, 1, 0, 0x80, 50,
                                   9, 4, 0, 0, 2, 0xFF, 0x47, 0xD0, 0};
    assert(!uac::HasSupportedPlaybackConfig(non_audio, sizeof(non_audio)));
    assert(!uac::HasSupportedPlaybackConfig(NULL, 64u));
  }

  // 37. USB HID Consumer Control volume/mute parser, decoder, scorer, & policy
  {
    // a) Exact 180-byte HyperX Cloud II (03F0:0B92) style composite descriptor:
    //    - Report ID 1: Consumer Control (Vol+ 0xE9, Vol- 0xEA, Mute 0xE2, 5 const pad)
    //    - Push/Pop around Telephony (0x0B:0x2F) & LED Output (must not collide or leak)
    //    - Long item (0xFE) skipped safely
    //    - Report ID 3: 37-byte Vendor Input/Output/Feature (padded to exactly 180 bytes)
    uint8_t hx_hid_180[180];
    size_t pos = 0;
    const uint8_t hx_consumer[] = {
        0x05, 0x0C,        // Usage Page (Consumer)
        0x09, 0x01,        // Usage (Consumer Control)
        0xA1, 0x01,        // Collection (Application)
        0x85, 0x01,        //   Report ID (1)
        0x15, 0x00,        //   Logical Minimum (0)
        0x25, 0x01,        //   Logical Maximum (1)
        0x75, 0x01,        //   Report Size (1)
        0x95, 0x03,        //   Report Count (3)
        0x09, 0xE9,        //   Usage (Volume Increment)
        0x09, 0xEA,        //   Usage (Volume Decrement)
        0x09, 0xE2,        //   Usage (Mute)
        0x81, 0x02,        //   Input (Data, Variable, Absolute)
        0x95, 0x05,        //   Report Count (5)
        0x81, 0x01,        //   Input (Constant)
        0xA4,              //   Push
        0x05, 0x0B,        //   Usage Page (Telephony)
        0x09, 0x2F,        //   Usage (Phone Mute)
        0x85, 0x02,        //   Report ID (2)
        0x75, 0x01,        //   Report Size (1)
        0x95, 0x01,        //   Report Count (1)
        0x81, 0x02,        //   Input (Data, Variable, Absolute)
        0x95, 0x07,        //   Report Count (7)
        0x81, 0x01,        //   Input (Constant)
        0x05, 0x08,        //   Usage Page (LEDs)
        0x09, 0x09,        //   Usage (Mute LED)
        0x95, 0x01,        //   Report Count (1)
        0x91, 0x02,        //   Output (Data, Variable, Absolute)
        0xB4,              //   Pop
        0xC0,              // End Collection
        0xFE, 0x04, 0x01, 0xAA, 0xBB, 0xCC, 0xDD,  // Long item (7 bytes)
        0x06, 0xA0, 0xFF,  // Usage Page (Vendor 0xFFA0)
        0x09, 0x01,        // Usage (0x01)
        0xA1, 0x01,        // Collection (Application)
        0x85, 0x03,        //   Report ID (3)
        0x15, 0x00,        //   Logical Minimum (0)
        0x26, 0xFF, 0x00,  //   Logical Maximum (255)
        0x75, 0x08,        //   Report Size (8)
        0x95, 0x24,        //   Report Count (36) -> 1 + 36 = 37 bytes
        0x09, 0x02,        //   Usage (0x02)
        0x81, 0x02,        //   Input (Data, Variable, Absolute)
        0x09, 0x03,        //   Usage (0x03)
        0x91, 0x02,        //   Output (Data, Variable, Absolute)
        0x09, 0x04,        //   Usage (0x04)
        0xB1, 0x02,        //   Feature (Data, Variable, Absolute)
    };
    assert(sizeof(hx_consumer) < sizeof(hx_hid_180));
    memcpy(hx_hid_180, hx_consumer, sizeof(hx_consumer));
    pos = sizeof(hx_consumer);
    // Fill remaining bytes with valid vendor usages + Output/Feature items ending in End Collection (0xC0).
    // Note: trailing 0x00 items are valid short items (Main? No, tag=0 size=0 -> reserved main),
    // so use NOP-safe Global Usage Page 0xFF01 pairs up to 179, then 0xC0.
    while (pos + 3u < sizeof(hx_hid_180)) {
      hx_hid_180[pos++] = 0x06;
      hx_hid_180[pos++] = 0x01;
      hx_hid_180[pos++] = 0xFF;
    }
    while (pos + 1u < sizeof(hx_hid_180)) {
      hx_hid_180[pos++] = 0xA4;  // Push (1 byte)
      if (pos + 1u < sizeof(hx_hid_180)) hx_hid_180[pos++] = 0xB4;  // Pop
    }
    if (pos < sizeof(hx_hid_180)) hx_hid_180[pos++] = 0xC0;
    assert(pos == 180u);

    hid_volume::ReportMap hx_map = {};
    assert(hid_volume::ParseReportDescriptor(hx_hid_180, sizeof(hx_hid_180), &hx_map));
    assert(hx_map.valid == 1u);
    assert(hx_map.has_report_id == 1u);
    assert(hx_map.uses_array == 0u);
    assert(hx_map.control_mask == (hid_volume::kBtnVolUp | hid_volume::kBtnVolDown | hid_volume::kBtnMute));
    assert(hx_map.vol_up.kind == hid_volume::kBindingVariable && hx_map.vol_up.report_id == 1u && hx_map.vol_up.bit_offset == 0u);
    assert(hx_map.vol_down.kind == hid_volume::kBindingVariable && hx_map.vol_down.report_id == 1u && hx_map.vol_down.bit_offset == 1u);
    assert(hx_map.mute.kind == hid_volume::kBindingVariable && hx_map.mute.report_id == 1u && hx_map.mute.bit_offset == 2u);

    // Exact HyperX PCAP packets: 01 01 (Vol+), 01 02 (Vol-), 01 04 (Mute), 01 00 (release)
    hid_volume::DecodeResult dec = {};
    const uint8_t pkt_vu[2] = {0x01, 0x01};
    const uint8_t pkt_vd[2] = {0x01, 0x02};
    const uint8_t pkt_mu[2] = {0x01, 0x04};
    const uint8_t pkt_rel[2] = {0x01, 0x00};
    assert(hid_volume::DecodeReport(hx_map, pkt_vu, sizeof(pkt_vu), 0u, &dec));
    assert(dec.matched && dec.held_mask == hid_volume::kBtnVolUp && dec.pulse_mask == 0u);
    assert(hid_volume::DecodeReport(hx_map, pkt_rel, sizeof(pkt_rel), dec.held_mask, &dec));
    assert(dec.matched && dec.held_mask == 0u);
    assert(hid_volume::DecodeReport(hx_map, pkt_vd, sizeof(pkt_vd), 0u, &dec));
    assert(dec.matched && dec.held_mask == hid_volume::kBtnVolDown);
    assert(hid_volume::DecodeReport(hx_map, pkt_mu, sizeof(pkt_mu), 0u, &dec));
    assert(dec.matched && dec.held_mask == hid_volume::kBtnMute);
    assert(hid_volume::DecodeReport(hx_map, pkt_rel, sizeof(pkt_rel), dec.held_mask, &dec));
    assert(dec.matched && dec.held_mask == 0u);

    // b) No-Report-ID headset with non-zero bit offset Variable controls
    const uint8_t no_id_desc[] = {
        0x05, 0x0C, 0x09, 0x01, 0xA1, 0x01,
        0x15, 0x00, 0x25, 0x01,
        0x75, 0x01, 0x95, 0x03,
        0x81, 0x01,              // 3 constant pad bits at offsets 0..2
        0x09, 0xE2,              // Mute at bit 3
        0x09, 0xEA,              // Vol- at bit 4
        0x09, 0xE9,              // Vol+ at bit 5
        0x81, 0x02,              // Input (Data, Variable)
        0x95, 0x02, 0x81, 0x01,  // 2 pad bits
        0xC0,
    };
    hid_volume::ReportMap no_id_map = {};
    assert(hid_volume::ParseReportDescriptor(no_id_desc, sizeof(no_id_desc), &no_id_map));
    assert(no_id_map.has_report_id == 0u);
    assert(no_id_map.mute.bit_offset == 3u && no_id_map.vol_down.bit_offset == 4u && no_id_map.vol_up.bit_offset == 5u);
    const uint8_t no_id_pkt[1] = {0x28};  // bit 5 (Vol+) | bit 3 (Mute)
    assert(hid_volume::DecodeReport(no_id_map, no_id_pkt, sizeof(no_id_pkt), 0u, &dec));
    assert(dec.held_mask == (hid_volume::kBtnVolUp | hid_volume::kBtnMute));

    // c) Input (Data, Array): 16-bit Range-based with Report ID 2 + 8-bit List-based without Report ID
    const uint8_t arr16_desc[] = {
        0x05, 0x0C, 0x09, 0x01, 0xA1, 0x01,
        0x85, 0x02,              // Report ID 2
        0x15, 0x00,              // Logical Minimum (0)
        0x26, 0x9C, 0x02,        // Logical Maximum (0x029C)
        0x19, 0x00,              // Usage Minimum (0)
        0x2A, 0x9C, 0x02,        // Usage Maximum (0x029C)
        0x75, 0x10,              // Report Size (16)
        0x95, 0x01,              // Report Count (1)
        0x81, 0x00,              // Input (Data, Array)
        0xC0,
    };
    hid_volume::ReportMap arr16_map = {};
    assert(hid_volume::ParseReportDescriptor(arr16_desc, sizeof(arr16_desc), &arr16_map));
    assert(arr16_map.has_report_id == 1u && arr16_map.uses_array == 1u);
    const uint8_t arr16_vu[3] = {0x02, 0xE9, 0x00};
    const uint8_t arr16_vd[3] = {0x02, 0xEA, 0x00};
    const uint8_t arr16_mu[3] = {0x02, 0xE2, 0x00};
    const uint8_t arr16_rel[3] = {0x02, 0x00, 0x00};
    assert(hid_volume::DecodeReport(arr16_map, arr16_vu, sizeof(arr16_vu), 0u, &dec) && dec.held_mask == hid_volume::kBtnVolUp);
    assert(hid_volume::DecodeReport(arr16_map, arr16_vd, sizeof(arr16_vd), dec.held_mask, &dec) && dec.held_mask == hid_volume::kBtnVolDown);
    assert(hid_volume::DecodeReport(arr16_map, arr16_mu, sizeof(arr16_mu), dec.held_mask, &dec) && dec.held_mask == hid_volume::kBtnMute);
    assert(hid_volume::DecodeReport(arr16_map, arr16_rel, sizeof(arr16_rel), dec.held_mask, &dec) && dec.held_mask == 0u);

    const uint8_t arr8_desc[] = {
        0x05, 0x0C, 0x09, 0x01, 0xA1, 0x01,
        0x15, 0x01,              // Logical Minimum (1)
        0x25, 0x03,              // Logical Maximum (3)
        0x09, 0xE9,              // idx 0 -> value 1 (Vol+)
        0x09, 0xEA,              // idx 1 -> value 2 (Vol-)
        0x09, 0xE2,              // idx 2 -> value 3 (Mute)
        0x75, 0x08,              // Report Size (8)
        0x95, 0x02,              // Report Count (2) -> 2-key rollover
        0x81, 0x00,              // Input (Data, Array)
        0xC0,
    };
    hid_volume::ReportMap arr8_map = {};
    assert(hid_volume::ParseReportDescriptor(arr8_desc, sizeof(arr8_desc), &arr8_map));
    assert(arr8_map.has_report_id == 0u && arr8_map.uses_array == 1u);
    const uint8_t arr8_two[2] = {0x01, 0x03};  // Vol+ and Mute simultaneously
    assert(hid_volume::DecodeReport(arr8_map, arr8_two, sizeof(arr8_two), 0u, &dec));
    assert(dec.held_mask == (hid_volume::kBtnVolUp | hid_volume::kBtnMute));

    // d) Relative rotary volume wheel (0x81, 0x06): emits pulse_mask, held_mask stays 0
    const uint8_t rel_desc[] = {
        0x05, 0x0C, 0x09, 0x01, 0xA1, 0x01,
        0x15, 0x00, 0x25, 0x01,
        0x75, 0x01, 0x95, 0x02,
        0x09, 0xE9, 0x09, 0xEA,
        0x81, 0x06,              // Input (Data, Variable, Relative)
        0x95, 0x06, 0x81, 0x01,
        0xC0,
    };
    hid_volume::ReportMap rel_map = {};
    assert(hid_volume::ParseReportDescriptor(rel_desc, sizeof(rel_desc), &rel_map));
    const uint8_t rel_pkt[1] = {0x01};
    assert(hid_volume::DecodeReport(rel_map, rel_pkt, sizeof(rel_pkt), 0u, &dec));
    assert(dec.matched && dec.held_mask == 0u && dec.pulse_mask == hid_volume::kBtnVolUp);
    assert(hid_volume::DecodeReport(rel_map, rel_pkt, sizeof(rel_pkt), 0u, &dec));
    assert(dec.matched && dec.held_mask == 0u && dec.pulse_mask == hid_volume::kBtnVolUp);

    // e) Multi-HID-interface composite headset selection (2 HID interfaces)
    const uint8_t dual_hid_cfg[] = {
        9, 2, 59, 0, 2, 1, 0, 0x80, 50,
        // HID IF 0: vendor interface
        9, 4, 0, 0, 1, 0x03, 0x00, 0x00, 0,
        9, 0x21, 0x11, 0x01, 0, 1, 0x22, 24, 0,
        7, 5, 0x81, 0x03, 64, 0, 1,
        // HID IF 1: Consumer Control interface
        9, 4, 1, 0, 1, 0x03, 0x00, 0x00, 0,
        9, 0x21, 0x11, 0x01, 0, 1, 0x22, 28, 0,
        7, 5, 0x82, 0x03, 37, 0, 1,
    };
    uac::HidInterfaceInfo dual_hids[uac::kMaxSiblingHidInterfaces];
    bool dual_xinput = true;
    unsigned dual_cnt = uac::FindSiblingHidInterfaces(
        dual_hid_cfg, sizeof(dual_hid_cfg), dual_hids,
        uac::kMaxSiblingHidInterfaces, &dual_xinput);
    assert(!dual_xinput && dual_cnt == 2u);
    const uint8_t vendor_only_desc[] = {
        0x06, 0x00, 0xFF, 0x09, 0x01, 0xA1, 0x01,
        0x15, 0x00, 0x26, 0xFF, 0x00, 0x75, 0x08, 0x95, 0x08,
        0x09, 0x02, 0x81, 0x02, 0xC0,
    };
    hid_volume::ReportMap map_if0 = {}, map_if1 = {};
    assert(!hid_volume::ParseReportDescriptor(vendor_only_desc, sizeof(vendor_only_desc), &map_if0));
    assert(hid_volume::ParseReportDescriptor(no_id_desc, sizeof(no_id_desc), &map_if1));
    unsigned s0 = hid_volume::ScoreCandidateInterface(dual_hids[0].interrupt_in_address != 0, map_if0);
    unsigned s1 = hid_volume::ScoreCandidateInterface(dual_hids[1].interrupt_in_address != 0, map_if1);
    unsigned best_idx = 0u, best_score = 0u;
    if (s0 > best_score) { best_score = s0; best_idx = 0u; }
    if (s1 > best_score) { best_score = s1; best_idx = 1u; }
    assert(best_idx == 1u && best_score > 0u);
    // Fallback keeps index 0 if neither has Consumer Control
    assert(hid_volume::ScoreCandidateInterface(true, map_if0) == 0u);
    // Interface with Consumer Control but NO Interrupt IN endpoint is skipped
    assert(hid_volume::ScoreCandidateInterface(false, map_if1) == 0u);

    // f) Stale DMA & garbage (0xFF / 0xCC) torture tests on mps=37 buffer
    uint8_t dma_buf[37];
    memset(dma_buf, 0xFF, sizeof(dma_buf));
    // Vendor packet (Report ID 3) must not disturb currently held Vol+
    dma_buf[0] = 0x03;
    assert(!hid_volume::DecodeReport(hx_map, dma_buf, sizeof(dma_buf), hid_volume::kBtnVolUp, &dec));
    assert(!dec.matched && dec.held_mask == hid_volume::kBtnVolUp);
    // ZLP / Report ID 0 rejected
    memset(dma_buf, 0xCC, sizeof(dma_buf));
    dma_buf[0] = 0x00;
    assert(!hid_volume::DecodeReport(hx_map, dma_buf, sizeof(dma_buf), hid_volume::kBtnVolUp, &dec));
    // Truncated 1-byte packet rejected
    dma_buf[0] = 0x01;
    assert(!hid_volume::DecodeReport(hx_map, dma_buf, 1u, hid_volume::kBtnVolUp, &dec));
    // Dirty tail [2..36] = 0xFF and 0xCC with BOTH len=2 and len=37
    memset(dma_buf, 0xFF, sizeof(dma_buf));
    dma_buf[0] = 0x01; dma_buf[1] = 0x01;
    assert(hid_volume::DecodeReport(hx_map, dma_buf, 2u, 0u, &dec) && dec.held_mask == hid_volume::kBtnVolUp);
    assert(hid_volume::DecodeReport(hx_map, dma_buf, 37u, 0u, &dec) && dec.held_mask == hid_volume::kBtnVolUp);
    memset(dma_buf, 0xCC, sizeof(dma_buf));
    dma_buf[0] = 0x01; dma_buf[1] = 0x02;
    assert(hid_volume::DecodeReport(hx_map, dma_buf, 2u, 0u, &dec) && dec.held_mask == hid_volume::kBtnVolDown);
    assert(hid_volume::DecodeReport(hx_map, dma_buf, 37u, 0u, &dec) && dec.held_mask == hid_volume::kBtnVolDown);
    dma_buf[0] = 0x01; dma_buf[1] = 0x00;
    assert(hid_volume::DecodeReport(hx_map, dma_buf, 2u, hid_volume::kBtnVolDown, &dec) && dec.held_mask == 0u);
    assert(hid_volume::DecodeReport(hx_map, dma_buf, 37u, hid_volume::kBtnVolDown, &dec) && dec.held_mask == 0u);
    // Pre-zeroed tail [2..36] = 0x00 with len=37
    memset(dma_buf, 0x00, sizeof(dma_buf));
    dma_buf[0] = 0x01; dma_buf[1] = 0x01;
    assert(hid_volume::DecodeReport(hx_map, dma_buf, 37u, 0u, &dec) && dec.held_mask == hid_volume::kBtnVolUp);

    // g) Truncated 256B & malformed / 0xFF / 0xCC descriptors
    hid_volume::ReportMap bad_map = {};
    uint8_t garbage_ff[256], garbage_cc[256];
    memset(garbage_ff, 0xFF, sizeof(garbage_ff));
    memset(garbage_cc, 0xCC, sizeof(garbage_cc));
    assert(!hid_volume::ParseReportDescriptor(NULL, 10u, &bad_map));
    assert(!hid_volume::ParseReportDescriptor(garbage_ff, 0u, &bad_map));
    assert(!hid_volume::ParseReportDescriptor(garbage_ff, sizeof(garbage_ff), &bad_map));
    assert(!hid_volume::ParseReportDescriptor(garbage_cc, sizeof(garbage_cc), &bad_map));
    // Pop underflow
    const uint8_t bad_pop[] = {0xB4};
    assert(!hid_volume::ParseReportDescriptor(bad_pop, sizeof(bad_pop), &bad_map));
    // Push overflow (> 8)
    const uint8_t bad_push[9] = {0xA4, 0xA4, 0xA4, 0xA4, 0xA4, 0xA4, 0xA4, 0xA4, 0xA4};
    assert(!hid_volume::ParseReportDescriptor(bad_push, sizeof(bad_push), &bad_map));
    // Report ID 0
    const uint8_t bad_rid0[] = {0x85, 0x00, 0x05, 0x0C, 0x09, 0xE9, 0x75, 0x01, 0x95, 0x01, 0x81, 0x02};
    assert(!hid_volume::ParseReportDescriptor(bad_rid0, sizeof(bad_rid0), &bad_map));
    // Truncated Long Item
    const uint8_t bad_long[] = {0xFE, 0x10, 0x01, 0xAA, 0xBB};
    assert(!hid_volume::ParseReportDescriptor(bad_long, sizeof(bad_long), &bad_map));
    // Huge Report Size * Report Count overflow
    const uint8_t bad_overflow[] = {0x05, 0x0C, 0x09, 0xE9, 0x75, 0x20, 0x97, 0xFF, 0xFF, 0xFF, 0x7F, 0x81, 0x02};
    assert(!hid_volume::ParseReportDescriptor(bad_overflow, sizeof(bad_overflow), &bad_map));
    // Truncated mid-item before Consumer Input
    assert(!hid_volume::ParseReportDescriptor(hx_consumer, 12u, &bad_map));
    // 300B composite descriptor truncated at 256B after valid Consumer Control Report ID 1
    uint8_t desc_300[300];
    memcpy(desc_300, hx_consumer, sizeof(hx_consumer));
    for (size_t k = sizeof(hx_consumer); k < sizeof(desc_300); k += 2u) {
      desc_300[k] = 0x09u;      // Usage (1-byte data)
      if (k + 1u < sizeof(desc_300)) desc_300[k + 1u] = 0x02u;
    }
    hid_volume::ReportMap trunc256_map = {};
    assert(hid_volume::ParseReportDescriptor(desc_300, 256u, &trunc256_map));
    assert(trunc256_map.control_mask == (hid_volume::kBtnVolUp | hid_volume::kBtnVolDown | hid_volume::kBtnMute));

    // h) Hold-repeat, debounce, wraparound, wedged-hold timeout, & hot-unplug Reset()
    hid_volume::Policy pol = {};
    pol.Reset();
    hid_volume::StepOutput st = {};
    // Quick tap: latched Vol+, already released (held == 0)
    st = pol.Poll(hid_volume::kBtnVolUp, 0u, 1000u);
    assert(st.volume_delta == 5 && st.toggle_mute == 0u && st.action_count == 1u);
    // Bounce < 50ms suppressed
    st = pol.Poll(hid_volume::kBtnVolUp, 0u, 1030u);
    assert(st.volume_delta == 0 && st.action_count == 0u);
    // Bounce transition into steady hold suppresses duplicate step, then repeats at +500ms
    st = pol.Poll(hid_volume::kBtnVolUp, hid_volume::kBtnVolUp, 1040u);
    assert(st.volume_delta == 0 && st.action_count == 0u);
    st = pol.Poll(0u, hid_volume::kBtnVolUp, 1539u);
    assert(st.volume_delta == 0);
    st = pol.Poll(0u, hid_volume::kBtnVolUp, 1540u);
    assert(st.volume_delta == 5);
    st = pol.Poll(0u, hid_volume::kBtnVolUp, 1739u);
    assert(st.volume_delta == 0);
    st = pol.Poll(0u, hid_volume::kBtnVolUp, 1740u);
    assert(st.volume_delta == 5);
    // Hot-unplug mid-hold: Reset() stops repeat immediately
    pol.Reset();
    st = pol.Poll(0u, hid_volume::kBtnVolUp, 2000u);
    assert(st.volume_delta == 0 && st.action_count == 0u);
    // Simultaneous Vol+ | Vol- cancels hold and emits nothing
    st = pol.Poll(hid_volume::kBtnVolUp, hid_volume::kBtnVolUp, 3000u);
    assert(st.volume_delta == 5);
    st = pol.Poll(hid_volume::kBtnVolDown, hid_volume::kBtnVolUp | hid_volume::kBtnVolDown, 3100u);
    assert(st.volume_delta == 0);
    st = pol.Poll(0u, hid_volume::kBtnVolUp, 3800u);
    assert(st.volume_delta == 0);
    // Mute: edge-only, 150ms debounce, never repeats on 2s hold
    st = pol.Poll(hid_volume::kBtnMute, hid_volume::kBtnMute, 4000u);
    assert(st.toggle_mute == 1u && st.volume_delta == 0);
    st = pol.Poll(hid_volume::kBtnMute, hid_volume::kBtnMute, 4100u);
    assert(st.toggle_mute == 0u);
    st = pol.Poll(0u, hid_volume::kBtnMute, 6000u);
    assert(st.toggle_mute == 0u);
    st = pol.Poll(hid_volume::kBtnMute, 0u, 6050u);
    assert(st.toggle_mute == 1u);
    // Wedged-hold safety timeout at 5000ms
    pol.Reset();
    st = pol.Poll(hid_volume::kBtnVolDown, hid_volume::kBtnVolDown, 10000u);
    assert(st.volume_delta == -5);
    st = pol.Poll(0u, hid_volume::kBtnVolDown, 10500u);
    assert(st.volume_delta == -5);
    st = pol.Poll(0u, hid_volume::kBtnVolDown, 15000u);
    assert(st.volume_delta == 0);
    st = pol.Poll(0u, hid_volume::kBtnVolDown, 16000u);
    assert(st.volume_delta == 0);
    // Tick wraparound across 0xFFFFFFFF -> 0x00000200
    pol.Reset();
    st = pol.Poll(hid_volume::kBtnVolUp, hid_volume::kBtnVolUp, 0xFFFFFF00u);
    assert(st.volume_delta == 5);
    st = pol.Poll(0u, hid_volume::kBtnVolUp, 0xFFFFFF00u + 499u);
    assert(st.volume_delta == 0);
    st = pol.Poll(0u, hid_volume::kBtnVolUp, 0xFFFFFF00u + 500u);
    assert(st.volume_delta == 5);
    st = pol.Poll(0u, hid_volume::kBtnVolUp, 0xFFFFFF00u + 700u);
    assert(st.volume_delta == 5);

    // i) Audit Round-2 regression tests (B1, M1, M2, m1, m2)
    // B1: ResolveInterruptLength fallback on 0 / out-of-bounds length
    assert(hid_volume::ResolveInterruptLength(2u, 37u) == 2u);
    assert(hid_volume::ResolveInterruptLength(35u, 37u) == 35u);
    assert(hid_volume::ResolveInterruptLength(37u, 37u) == 37u);
    assert(hid_volume::ResolveInterruptLength(0u, 37u) == 37u);
    assert(hid_volume::ResolveInterruptLength(999u, 37u) == 37u);
    assert(hid_volume::ResolveInterruptLength(0u, 0u) == 0u);
    {
      uint8_t zeroed_buf[37];
      memset(zeroed_buf, 0, sizeof(zeroed_buf));
      zeroed_buf[0] = 0x01u;
      zeroed_buf[1] = 0x01u;
      size_t eff_len = hid_volume::ResolveInterruptLength(0u, sizeof(zeroed_buf));
      assert(hid_volume::DecodeReport(hx_map, zeroed_buf, eff_len, 0u, &dec));
      assert(dec.matched && dec.held_mask == hid_volume::kBtnVolUp);
      memset(zeroed_buf, 0, sizeof(zeroed_buf));
      assert(!hid_volume::DecodeReport(hx_map, zeroed_buf, eff_len,
                                       hid_volume::kBtnVolUp, &dec));
      assert(!dec.matched);
    }

    // M1: Signed Relative -1 (0xFF) on 0xE9 must NOT emit kBtnVolUp
    {
      const uint8_t srel_desc[] = {
          0x05, 0x0C, 0x09, 0x01, 0xA1, 0x01,
          0x15, 0xFF,        // Logical Minimum (-1)
          0x25, 0x01,        // Logical Maximum (+1)
          0x75, 0x08,        // Report Size (8)
          0x95, 0x02,        // Report Count (2)
          0x09, 0xE9,        // Vol+
          0x09, 0xEA,        // Vol-
          0x81, 0x06,        // Input (Data, Variable, Relative)
          0xC0,
      };
      hid_volume::ReportMap srel_map = {};
      assert(hid_volume::ParseReportDescriptor(srel_desc, sizeof(srel_desc), &srel_map));
      const uint8_t p_neg_vu[2] = {0xFF, 0x00};
      const uint8_t p_pos_vu[2] = {0x01, 0x00};
      const uint8_t p_pos_vd[2] = {0x00, 0x01};
      const uint8_t p_neg_vd[2] = {0x00, 0xFF};
      assert(hid_volume::DecodeReport(srel_map, p_neg_vu, 2u, 0u, &dec));
      assert(dec.matched && dec.pulse_mask == 0u && dec.held_mask == 0u);
      assert(hid_volume::DecodeReport(srel_map, p_pos_vu, 2u, 0u, &dec));
      assert(dec.matched && dec.pulse_mask == hid_volume::kBtnVolUp);
      assert(hid_volume::DecodeReport(srel_map, p_pos_vd, 2u, 0u, &dec));
      assert(dec.matched && dec.pulse_mask == hid_volume::kBtnVolDown);
      assert(hid_volume::DecodeReport(srel_map, p_neg_vd, 2u, 0u, &dec));
      assert(dec.matched && dec.pulse_mask == 0u);
    }

    // M2a: 1-byte Logical Maximum 0x25 0xFF (255) on 8-bit unsigned Array
    {
      const uint8_t arr_lmax_ff[] = {
          0x05, 0x0C, 0x09, 0x01, 0xA1, 0x01,
          0x15, 0x00, 0x25, 0xFF,
          0x19, 0x00, 0x29, 0xFF,
          0x75, 0x08, 0x95, 0x01,
          0x81, 0x00,
          0xC0,
      };
      hid_volume::ReportMap lmax_map = {};
      assert(hid_volume::ParseReportDescriptor(arr_lmax_ff, sizeof(arr_lmax_ff), &lmax_map));
      assert(lmax_map.uses_array == 1u);
      assert(lmax_map.control_mask == (hid_volume::kBtnVolUp | hid_volume::kBtnVolDown | hid_volume::kBtnMute));
      const uint8_t p_e9[1] = {0xE9};
      const uint8_t p_ea[1] = {0xEA};
      const uint8_t p_e2[1] = {0xE2};
      const uint8_t p_00[1] = {0x00};
      assert(hid_volume::DecodeReport(lmax_map, p_e9, 1u, 0u, &dec) && dec.held_mask == hid_volume::kBtnVolUp);
      assert(hid_volume::DecodeReport(lmax_map, p_ea, 1u, 0u, &dec) && dec.held_mask == hid_volume::kBtnVolDown);
      assert(hid_volume::DecodeReport(lmax_map, p_e2, 1u, 0u, &dec) && dec.held_mask == hid_volume::kBtnMute);
      assert(hid_volume::DecodeReport(lmax_map, p_00, 1u, hid_volume::kBtnVolUp, &dec) && dec.held_mask == 0u);
    }

    // M2b: Array must reject target_value == 0 so zero packet never triggers phantom Vol+
    {
      const uint8_t arr_zero[] = {
          0x05, 0x0C, 0x09, 0x01, 0xA1, 0x01,
          0x15, 0x00, 0x25, 0x02,
          0x09, 0xE9, 0x09, 0xEA, 0x09, 0xE2,
          0x75, 0x08, 0x95, 0x01,
          0x81, 0x00,
          0xC0,
      };
      hid_volume::ReportMap zero_map = {};
      assert(hid_volume::ParseReportDescriptor(arr_zero, sizeof(arr_zero), &zero_map));
      assert(zero_map.vol_up.kind == hid_volume::kBindingNone);
      assert(zero_map.vol_down.kind == hid_volume::kBindingArray && zero_map.vol_down.target_value == 1);
      assert(zero_map.mute.kind == hid_volume::kBindingArray && zero_map.mute.target_value == 2);
      const uint8_t p_zero[1] = {0x00};
      assert(hid_volume::DecodeReport(zero_map, p_zero, 1u, 0u, &dec) && dec.held_mask == 0u);
    }

    // m1: Report Size = 64 prefix advances bit cursor in same Report ID
    {
      const uint8_t rs64_desc[] = {
          0x05, 0x0C, 0x09, 0x01, 0xA1, 0x01,
          0x85, 0x01,
          0x75, 0x40, 0x95, 0x01, 0x81, 0x01,
          0x15, 0x00, 0x25, 0x01,
          0x75, 0x01, 0x95, 0x02,
          0x09, 0xE9, 0x09, 0xEA,
          0x81, 0x02,
          0xC0,
      };
      hid_volume::ReportMap rs64_map = {};
      assert(hid_volume::ParseReportDescriptor(rs64_desc, sizeof(rs64_desc), &rs64_map));
      assert(rs64_map.vol_up.bit_offset == 64u && rs64_map.vol_down.bit_offset == 65u);
      const uint8_t p_rs64[10] = {0x01, 0, 0, 0, 0, 0, 0, 0, 0, 0x01};
      assert(hid_volume::DecodeReport(rs64_map, p_rs64, sizeof(p_rs64), 0u, &dec));
      assert(dec.matched && dec.held_mask == hid_volume::kBtnVolUp);
    }

    // m2: > 24 individual usages before 0xE9/0xEA
    {
      uint8_t d28[128];
      size_t dp = 0u;
      const uint8_t dhdr[] = {0x05, 0x0C, 0x09, 0x01, 0xA1, 0x01,
                              0x15, 0x00, 0x25, 0x01, 0x75, 0x01, 0x95, 27u};
      memcpy(d28 + dp, dhdr, sizeof(dhdr));
      dp += sizeof(dhdr);
      for (uint8_t k = 0u; k < 25u; ++k) {
        d28[dp++] = 0x09u;
        d28[dp++] = (uint8_t)(0x30u + k);
      }
      d28[dp++] = 0x09u; d28[dp++] = 0xE9u;  // bit 25
      d28[dp++] = 0x09u; d28[dp++] = 0xEAu;  // bit 26
      d28[dp++] = 0x81u; d28[dp++] = 0x02u;
      d28[dp++] = 0xC0u;
      hid_volume::ReportMap m28 = {};
      assert(hid_volume::ParseReportDescriptor(d28, dp, &m28));
      assert(m28.vol_up.bit_offset == 25u && m28.vol_down.bit_offset == 26u);
      const uint8_t p_m28[4] = {0x00, 0x00, 0x00, 0x02};
      assert(hid_volume::DecodeReport(m28, p_m28, sizeof(p_m28), 0u, &dec));
      assert(dec.matched && dec.held_mask == hid_volume::kBtnVolUp);
    }
  }

  // 38. GameSir G7 Pro 250Hz wired GIP, dongle PID2 negative guard, & 64B OHCI Interrupt IN
  {
    const uint8_t gip_if0[9] = {9, 4, 0, 0, 2, 0xFF, 0x47, 0xD0, 0};
    const uint8_t gip_if1_audio[9] = {9, 4, 1, 0, 2, 0xFF, 0x47, 0xD0, 0};
    const uint8_t xinput_360_if[9] = {9, 4, 0, 0, 2, 0xFF, 0x5D, 0x01, 0};

    auto make_dev = [](uint16_t vid, uint16_t pid, uint8_t out[18]) {
      memset(out, 0, 18);
      out[0] = 18;
      out[1] = 1;
      out[8] = (uint8_t)(vid & 0xFFu);
      out[9] = (uint8_t)(vid >> 8);
      out[10] = (uint8_t)(pid & 0xFFu);
      out[11] = (uint8_t)(pid >> 8);
    };

    static const uint16_t kG7WiredPids[20] = {
        0x1003u, 0x109Bu, 0x105Du, 0x10A7u, 0x106Au,
        0x10BAu, 0x10E2u, 0x1019u, 0x10F6u, 0x10F9u,
        0x10BFu, 0x10C2u, 0x090Bu, 0x10DEu, 0x0923u,
        0x0925u, 0x092Eu, 0x0930u, 0x10CBu, 0x091Fu,
    };
    static const uint16_t kG7DonglePids[20] = {
        0x1004u, 0x109Cu, 0x105Eu, 0x10A8u, 0x106Bu,
        0x10BBu, 0x10E3u, 0x1021u, 0x10F7u, 0x10FAu,
        0x10C1u, 0x10C3u, 0x090Cu, 0x10DFu, 0x0924u,
        0x0926u, 0x092Fu, 0x0931u, 0x10CCu, 0x0920u,
    };
    static const uint16_t kG7RejectedMiscPids[] = {
        // 5 XInput fallback PIDs
        0x100Au, 0x109Du, 0x105Fu, 0x10A9u, 0x106Cu,
        // PC HID / XInputHID / Bootloader / PS4/Android PIDs
        0x1022u, 0x5437u, 0x0575u, 0x6700u, 0x6701u, 0x0157u, 0x0158u, 0x015Au,
        // 19 G7ProCE (8K PC-only) PIDs
        0x10B7u, 0x10B8u, 0x10B9u, 0x10CDu, 0x10CEu, 0x10C5u, 0x10C6u,
        0x10FDu, 0x10FEu, 0x10C7u, 0x10C8u, 0x10C9u, 0x10CAu, 0x1032u,
        0x1033u, 0x1034u, 0x1035u, 0x10FBu, 0x10FCu,
    };

    uint8_t dev[18];
    for (size_t i = 0; i < 20u; ++i) {
      make_dev(0x3537u, kG7WiredPids[i], dev);
      const struct gip_wired_profile* p = GipWiredMatchDescriptor(gip_if0, dev);
      assert(p != NULL);
      assert(p->vid == 0x3537u && p->pid == kG7WiredPids[i]);
      assert(p->ep_in == 0x82u && p->ep_out == 0x02u);
      assert(p->quirks == (GIP_QUIRK_SERIES_POWER_INIT |
                           GIP_QUIRK_LED_AUTH_BEFORE_INPUT));
      // Audio expansion IF 1 and Xbox 360 IF must never match
      assert(GipWiredMatchDescriptor(gip_if1_audio, dev) == NULL);
      assert(GipWiredMatchDescriptor(xinput_360_if, dev) == NULL);
    }

    // Negative guard: ALL 20 dongle PID 2 entries (incl. 109C/105E/10A8/1004)
    // must be rejected even if they present FF/47/D0 on IF 0.
    for (size_t i = 0; i < 20u; ++i) {
      make_dev(0x3537u, kG7DonglePids[i], dev);
      assert(GipWiredMatchDescriptor(gip_if0, dev) == NULL);
    }
    for (size_t i = 0;
         i < sizeof(kG7RejectedMiscPids) / sizeof(kG7RejectedMiscPids[0]); ++i) {
      make_dev(0x3537u, kG7RejectedMiscPids[i], dev);
      assert(GipWiredMatchDescriptor(gip_if0, dev) == NULL);
    }

    // OHCI 17559 Interrupt IN length resolution contract
    assert(GipWiredResolveInterruptInLength(0u, 64u) == 64u);
    assert(GipWiredResolveInterruptInLength(18u, 64u) == 18u);
    assert(GipWiredResolveInterruptInLength(64u, 64u) == 64u);
    assert(GipWiredResolveInterruptInLength(999u, 64u) == 64u);
    assert(GipWiredResolveInterruptInLength(10u, 0u) == 0u);

    // Wire GIP option bit constants match xone / G7 Pro firmware
    assert(GIP_OPT_CHUNK == 0x80u);
    assert(GIP_OPT_CHUNK_START == 0x40u);
    assert(GIP_OPT_INTERNAL == 0x20u);
    assert(GIP_OPT_ACK == 0x10u);

    // Full G7 Pro wired session using 64B zero-padded buffers (OHCI t->length=64)
    make_dev(0x3537u, 0x109Bu, dev);
    const struct gip_wired_profile* g7p = GipWiredMatchDescriptor(gip_if0, dev);
    assert(g7p != NULL);
    struct gip_wired_session gs;
    GipWiredSessionInit(&gs, g7p);

    uint8_t tx[GIP_OUT_PKT_MAX];
    assert(GipWiredPopNextTx(&gs.out_q, 1u, tx) == 0u);

    uint8_t rx64[64];
    // Real G7 Pro status packet from vm0259_white_baseline_01.pcap: 03 20 0f 04 97 00 00 00
    memset(rx64, 0, sizeof(rx64));
    rx64[0] = 0x03u; rx64[1] = 0x20u; rx64[2] = 0x0Fu; rx64[3] = 0x04u;
    rx64[4] = 0x97u;
    assert(GipWiredSessionProcessRx(&gs, rx64, 64u) == 1);
    assert(gs.status_connected == 1u);

    // ANNOUNCE (28 B) in 64B zero-padded buffer queues IDENTIFY request
    memset(rx64, 0, sizeof(rx64));
    rx64[0] = GIP_CMD_ANNOUNCE; rx64[1] = GIP_OPT_INTERNAL; rx64[2] = 0x01u;
    rx64[3] = 28u;
    assert(GipWiredSessionProcessRx(&gs, rx64, 64u) == 1);
    assert(GipWiredPopNextTx(&gs.out_q, 2u, tx) == 4u &&
           tx[0] == GIP_CMD_IDENTIFY && tx[1] == GIP_OPT_INTERNAL);

    // 260-byte IDENTIFY split into 5 real-wire chunks (0xF0 start, 0xA0 mid, 0xB0 last, empty end)
    // Chunk 1: CHUNK|CHUNK_START|INTERNAL|ACK (0xF0), len=58, total=260 (varint 0x84 0x02)
    memset(rx64, 0, sizeof(rx64));
    rx64[0] = GIP_CMD_IDENTIFY; rx64[1] = 0xF0u; rx64[2] = 0x02u;
    rx64[3] = 58u; rx64[4] = 0x84u; rx64[5] = 0x02u;
    assert(GipWiredSessionProcessRx(&gs, rx64, 64u) == 1);
    assert(!gs.handshake_ready);
    assert(GipWiredPopNextTx(&gs.out_q, 3u, tx) == 13u &&
           tx[0] == GIP_CMD_ACKNOWLEDGE && tx[7] == 58u && tx[8] == 0u &&
           tx[11] == 202u && tx[12] == 0u);

    // Chunk 2: CHUNK|INTERNAL (0xA0), len=58, off=58
    memset(rx64, 0, sizeof(rx64));
    rx64[0] = GIP_CMD_IDENTIFY; rx64[1] = 0xA0u; rx64[2] = 0x02u;
    rx64[3] = 58u; rx64[4] = 58u;
    assert(GipWiredSessionProcessRx(&gs, rx64, 64u) == 1);
    assert(!gs.handshake_ready);

    // Chunk 3: CHUNK|INTERNAL (0xA0), len=58, off=116
    memset(rx64, 0, sizeof(rx64));
    rx64[0] = GIP_CMD_IDENTIFY; rx64[1] = 0xA0u; rx64[2] = 0x02u;
    rx64[3] = 58u; rx64[4] = 116u;
    assert(GipWiredSessionProcessRx(&gs, rx64, 64u) == 1);
    assert(!gs.handshake_ready);

    // Chunk 4: CHUNK|INTERNAL (0xA0), len=58, off=174 (varint 0xAE 0x01)
    memset(rx64, 0, sizeof(rx64));
    rx64[0] = GIP_CMD_IDENTIFY; rx64[1] = 0xA0u; rx64[2] = 0x02u;
    rx64[3] = 58u; rx64[4] = 0xAEu; rx64[5] = 0x01u;
    assert(GipWiredSessionProcessRx(&gs, rx64, 64u) == 1);
    assert(!gs.handshake_ready);

    // Chunk 5: CHUNK|INTERNAL|ACK (0xB0), len=28, off=232 (varint 0xE8 0x01) -> completes!
    memset(rx64, 0, sizeof(rx64));
    rx64[0] = GIP_CMD_IDENTIFY; rx64[1] = 0xB0u; rx64[2] = 0x02u;
    rx64[3] = 28u; rx64[4] = 0xE8u; rx64[5] = 0x01u;
    assert(GipWiredSessionProcessRx(&gs, rx64, 64u) == 1);
    assert(gs.handshake_ready == 1u);
    assert(GipWiredPopNextTx(&gs.out_q, 4u, tx) == 13u &&
           tx[0] == GIP_CMD_ACKNOWLEDGE && tx[7] == 4u && tx[8] == 1u &&
           tx[11] == 0u && tx[12] == 0u);
    assert(GipWiredPopNextTx(&gs.out_q, 4u, tx) == 19u &&
           tx[0] == GIP_CMD_POWER && tx[3] == 0x0Fu && tx[4] == 0x06u &&
           tx[11] == 0x55u && tx[12] == 0x53u);
    assert(GipWiredPopNextTx(&gs.out_q, 4u, tx) == 5u && tx[0] == GIP_CMD_POWER);
    assert(GipWiredPopNextTx(&gs.out_q, 4u, tx) == 7u && tx[0] == GIP_CMD_LED);
    // Auth shortcut packet for G7 Pro RAM 0x2578..0x25A6
    assert(GipWiredPopNextTx(&gs.out_q, 4u, tx) == 6u &&
           tx[0] == GIP_CMD_AUTHENTICATE && tx[1] == GIP_OPT_INTERNAL &&
           tx[3] == 0x02u && tx[4] == 0x01u && tx[5] == 0x00u);
    assert(GipWiredPopNextTx(&gs.out_q, 4u, tx) == 13u &&
           tx[0] == GIP_CMD_RUMBLE && tx[10] == 0xFFu && tx[12] == 0xEBu);

    // GIP_CMD_INPUT in 64B zero-padded buffer: all 14 buttons, triggers, +/- sticks
    memset(rx64, 0, sizeof(rx64));
    rx64[0] = GIP_CMD_INPUT; rx64[1] = 0x00u; rx64[2] = 0x05u; rx64[3] = 14u;
    rx64[4] = 0xFCu; rx64[5] = 0xFFu; // all 14 mapped buttons
    rx64[6] = 0xFFu; rx64[7] = 0x03u; // LT = 1023 -> 255
    rx64[8] = 0x00u; rx64[9] = 0x00u; // RT = 0 -> 0
    rx64[10] = 0x00u; rx64[11] = 0x80u; // LX = -32768
    rx64[12] = 0xFFu; rx64[13] = 0x7Fu; // LY = 32767
    rx64[14] = 0x12u; rx64[15] = 0x34u; // RX = 0x3412
    rx64[16] = 0xFEu; rx64[17] = 0xCAu; // RY = -13570
    assert(GipWiredSessionProcessRx(&gs, rx64, 64u) == 1);
    assert(gs.input_ready == 1u);
    assert(gs.gamepad.buttons == 0xF3FFu);
    assert(gs.gamepad.trigger_left == 255u && gs.gamepad.trigger_right == 0u);
    assert(gs.gamepad.stick_lx == -32768 && gs.gamepad.stick_ly == 32767);
    assert(gs.gamepad.stick_rx == 0x3412 && gs.gamepad.stick_ry == (int16_t)0xCAFE);

    // Guide virtual key down/up in 64B zero-padded buffer
    memset(rx64, 0, sizeof(rx64));
    rx64[0] = GIP_CMD_VIRTUAL_KEY; rx64[1] = GIP_OPT_INTERNAL; rx64[2] = 0x06u;
    rx64[3] = 0x02u; rx64[4] = 0x01u; rx64[5] = 0x5Bu;
    assert(GipWiredSessionProcessRx(&gs, rx64, 64u) == 1);
    assert(gs.guide_pressed == 1u);
    rx64[4] = 0x00u;
    assert(GipWiredSessionProcessRx(&gs, rx64, 64u) == 1);
    assert(gs.guide_pressed == 0u);

    // Rumble queue & disconnected status
    GipWiredQueueRumble(&gs.out_q, 0xFFFFu, 0x4000u);
    assert(GipWiredPopNextTx(&gs.out_q, 100u, tx) == 13u &&
           tx[0] == GIP_CMD_RUMBLE && tx[8] == 100u && tx[9] == 25u);
    GipWiredQueueRumble(&gs.out_q, 0u, 0u);
    assert(GipWiredPopNextTx(&gs.out_q, 120u, tx) == 13u &&
           tx[0] == GIP_CMD_RUMBLE && tx[8] == 0u && tx[9] == 0u);
    memset(rx64, 0, sizeof(rx64));
    rx64[0] = GIP_CMD_STATUS; rx64[1] = GIP_OPT_INTERNAL; rx64[2] = 0x07u;
    rx64[3] = 0x04u; rx64[4] = 0x00u;
    assert(GipWiredSessionProcessRx(&gs, rx64, 64u) == 1);
    assert(gs.status_connected == 0u);
  }

  // 39. v0.3.1-rc3 GipWiredMatchDescriptorEx reason codes (0..6) & xi_match format parity
  {
    auto make_dev = [](uint16_t vid, uint16_t pid, uint8_t out[18]) {
      memset(out, 0xCC, 18);
      out[0] = 18;
      out[1] = 1;
      out[4] = 0xFF;
      out[5] = 0x47;
      out[6] = 0xD0;
      out[8] = (uint8_t)(vid & 0xFFu);
      out[9] = (uint8_t)(vid >> 8);
      out[10] = (uint8_t)(pid & 0xFFu);
      out[11] = (uint8_t)(pid >> 8);
    };

    const uint8_t gip_if0[9] = {9, 4, 0, 0, 2, 0xFF, 0x47, 0xD0, 0};
    const uint8_t gip_if0_3ep[9] = {9, 4, 0, 0, 3, 0xFF, 0x47, 0xD0, 0xFF};
    uint8_t dev_wuchang[18];
    uint8_t dev_series[18];
    uint8_t dev_other[18];
    make_dev(0x3537u, 0x10A7u, dev_wuchang);
    make_dev(0x045Eu, 0x0B12u, dev_series);

    // Reason 1: NULL pointers (with and without out_reason)
    uint8_t reason = 0xAAu;
    assert(GipWiredMatchDescriptorEx(NULL, dev_wuchang, &reason) == NULL &&
           reason == GIP_MATCH_ERR_NULL);
    reason = 0xAAu;
    assert(GipWiredMatchDescriptorEx(gip_if0, NULL, &reason) == NULL &&
           reason == GIP_MATCH_ERR_NULL);
    reason = 0xAAu;
    assert(GipWiredMatchDescriptorEx(NULL, NULL, &reason) == NULL &&
           reason == GIP_MATCH_ERR_NULL);
    assert(GipWiredMatchDescriptorEx(NULL, NULL, NULL) == NULL);

    // Reason 2: bad interface header (bLength < 9 or bDescriptorType != 0x04)
    const uint8_t bad_len[9] = {8, 4, 0, 0, 2, 0xFF, 0x47, 0xD0, 0};
    const uint8_t bad_type[9] = {9, 2, 0, 0, 2, 0xFF, 0x47, 0xD0, 0};
    assert(GipWiredMatchDescriptorEx(bad_len, dev_wuchang, &reason) == NULL &&
           reason == GIP_MATCH_ERR_BAD_IF_HDR);
    assert(GipWiredMatchDescriptorEx(bad_type, dev_wuchang, &reason) == NULL &&
           reason == GIP_MATCH_ERR_BAD_IF_HDR);

    // Reason 3: non-zero IF# or Alt
    const uint8_t bad_if[9] = {9, 4, 1, 0, 2, 0xFF, 0x47, 0xD0, 0};
    const uint8_t bad_alt[9] = {9, 4, 0, 1, 2, 0xFF, 0x47, 0xD0, 0};
    assert(GipWiredMatchDescriptorEx(bad_if, dev_wuchang, &reason) == NULL &&
           reason == GIP_MATCH_ERR_NONZERO_IF_ALT);
    assert(GipWiredMatchDescriptorEx(bad_alt, dev_wuchang, &reason) == NULL &&
           reason == GIP_MATCH_ERR_NONZERO_IF_ALT);

    // Reason 4: fewer than 2 endpoints
    const uint8_t ep0[9] = {9, 4, 0, 0, 0, 0xFF, 0x47, 0xD0, 0};
    const uint8_t ep1[9] = {9, 4, 0, 0, 1, 0xFF, 0x47, 0xD0, 0};
    assert(GipWiredMatchDescriptorEx(ep0, dev_wuchang, &reason) == NULL &&
           reason == GIP_MATCH_ERR_TOO_FEW_EPS);
    assert(GipWiredMatchDescriptorEx(ep1, dev_wuchang, &reason) == NULL &&
           reason == GIP_MATCH_ERR_TOO_FEW_EPS);

    // Reason 5: not FF/47/D0
    const uint8_t non_gip[5][9] = {
        {9, 4, 0, 0, 2, 0xFF, 0x5D, 0x01, 0},
        {9, 4, 0, 0, 2, 0x01, 0x02, 0x00, 0},
        {9, 4, 0, 0, 2, 0xFF, 0x47, 0x00, 0},
        {9, 4, 0, 0, 2, 0xFF, 0x48, 0xD0, 0},
        {9, 4, 0, 0, 2, 0x03, 0x00, 0x00, 0},
    };
    for (size_t i = 0; i < 5u; ++i) {
      reason = 0xAAu;
      assert(GipWiredMatchDescriptorEx(non_gip[i], dev_wuchang, &reason) == NULL &&
             reason == GIP_MATCH_ERR_NOT_GIP_CLASS);
    }

    // Reason 6: VID/PID not in kWiredProfiles[] (dongle PID2, fallback, PC HID, MS adapters/360)
    static const uint32_t kNoProfileVidPid[] = {
        0x12345678u,
        0x045E02FEu, 0x045E028Eu,
        0x353710A8u, 0x3537109Cu, 0x3537105Eu, 0x35371004u,
        0x353710A9u, 0x3537105Fu, 0x35371022u,
    };
    for (size_t i = 0; i < sizeof(kNoProfileVidPid) / sizeof(kNoProfileVidPid[0]);
         ++i) {
      uint16_t vid = (uint16_t)(kNoProfileVidPid[i] >> 16);
      uint16_t pid = (uint16_t)(kNoProfileVidPid[i] & 0xFFFFu);
      make_dev(vid, pid, dev_other);
      reason = 0xAAu;
      assert(GipWiredMatchDescriptorEx(gip_if0, dev_other, &reason) == NULL &&
             reason == GIP_MATCH_ERR_NO_PROFILE);
    }

    // Reason 0: match Wuchang 3537:10A7 and Series X|S 045E:0B12
    reason = 0xAAu;
    const struct gip_wired_profile* pw =
        GipWiredMatchDescriptorEx(gip_if0, dev_wuchang, &reason);
    assert(pw != NULL && pw->vid == 0x3537u && pw->pid == 0x10A7u &&
           reason == GIP_MATCH_OK);
    assert(GipWiredMatchDescriptorEx(gip_if0_3ep, dev_wuchang, &reason) == pw &&
           reason == GIP_MATCH_OK);
    assert(GipWiredMatchDescriptorEx(gip_if0, dev_wuchang, NULL) == pw);
    const struct gip_wired_profile* ps =
        GipWiredMatchDescriptorEx(gip_if0, dev_series, &reason);
    assert(ps != NULL && ps->vid == 0x045Eu && ps->pid == 0x0B12u &&
           reason == GIP_MATCH_OK);

    // Format parity check matching Diagnostics WriteEvent for kEventXboxInputMatch
    char line[256];
    uint32_t tick = 12345u;
    uint32_t call_idx = 1u;
    uint32_t vid_pid = 0x353710A7u;
    uint32_t dev_info = 0x01FF47D0u;
    uint32_t if_hdr0 = 0x09040000u;
    uint32_t if_hdr1 = 0x02FF47D0u;
    uint32_t match_reason = (1u << 8) | (uint32_t)GIP_MATCH_OK;
    uint32_t flags_extra = 0x00000001u;
    int len = hub_snprintf(
        line, sizeof(line),
        "tick=%lu event=xi_match call=%lu vid=%04lx pid=%04lx "
        "dev=0x%08lx if0=0x%08lx if1=0x%08lx match=%lu reason=%lu "
        "flags=0x%08lx\n",
        (unsigned long)tick, (unsigned long)call_idx,
        (unsigned long)((vid_pid >> 16) & 0xFFFFu),
        (unsigned long)(vid_pid & 0xFFFFu), (unsigned long)dev_info,
        (unsigned long)if_hdr0, (unsigned long)if_hdr1,
        (unsigned long)((match_reason >> 8) & 0xFFu),
        (unsigned long)(match_reason & 0xFFu), (unsigned long)flags_extra);
    assert(len > 0);
    assert(strcmp(
               line,
               "tick=12345 event=xi_match call=1 vid=3537 pid=10a7 "
               "dev=0x01ff47d0 if0=0x09040000 if1=0x02ff47d0 match=1 reason=0 "
               "flags=0x00000001\n") == 0);
  }

  // 40. v0.3.1-rc5 active 0x3537 claim restoration, G7 Pro 3537:109B replay,
  //     20/20 PID1 vs 20/20 PID2, and boot_stage format parity
  {
    auto make_dev_bcd = [](uint16_t vid, uint16_t pid, uint16_t bcd,
                           uint8_t out[18]) {
      memset(out, 0, 18);
      out[0] = 18;
      out[1] = 1;
      out[4] = 0xFF;
      out[5] = 0xFF;
      out[6] = 0xFF;
      out[8] = (uint8_t)(vid & 0xFFu);
      out[9] = (uint8_t)(vid >> 8);
      out[10] = (uint8_t)(pid & 0xFFu);
      out[11] = (uint8_t)(pid >> 8);
      out[12] = (uint8_t)(bcd & 0xFFu);
      out[13] = (uint8_t)(bcd >> 8);
    };

    const uint8_t gip_if0[9] = {9, 4, 0, 0, 2, 0xFF, 0x47, 0xD0, 0};
    const uint8_t gip_if1_0ep[9] = {9, 4, 1, 0, 0, 0xFF, 0x47, 0xD0, 0};
    size_t prof_count = 0u;
    const struct gip_wired_profile* profs = GipWiredGetProfiles(&prof_count);
    assert(profs != NULL && prof_count == 28u);

    size_t gamesir_count = 0u;
    size_t other_count = 0u;
    uint8_t dev[18];
    uint8_t reason = 0xAAu;

    for (size_t i = 0u; i < prof_count; ++i) {
      make_dev_bcd(profs[i].vid, profs[i].pid, 0x0631u, dev);
      reason = 0xAAu;
      const struct gip_wired_profile* p =
          GipWiredMatchDescriptorEx(gip_if0, dev, &reason);
      assert(p == &profs[i] && reason == GIP_MATCH_OK && reason != 9u);
      if (profs[i].vid == 0x3537u) {
        ++gamesir_count;
      } else {
        ++other_count;
      }
    }
    assert(gamesir_count == 20u && other_count == 8u);

    // Exact replay of Aleksey's GameSir G7 Pro Shadow Ember (3537:109B, bcd=0x0631)
    make_dev_bcd(0x3537u, 0x109Bu, 0x0631u, dev);
    reason = 0xAAu;
    const struct gip_wired_profile* p_109b =
        GipWiredMatchDescriptorEx(gip_if0, dev, &reason);
    assert(p_109b != NULL && p_109b->vid == 0x3537u &&
           p_109b->pid == 0x109Bu && reason == GIP_MATCH_OK);
    reason = 0xAAu;
    assert(GipWiredMatchDescriptorEx(gip_if1_0ep, dev, &reason) == NULL &&
           reason == GIP_MATCH_ERR_NONZERO_IF_ALT);

    // Explicit 0x3537:10A7 (Wuchang wired PID 1) claim check
    make_dev_bcd(0x3537u, 0x10A7u, 0x0631u, dev);
    reason = 0xAAu;
    const struct gip_wired_profile* p_10a7 =
        GipWiredMatchDescriptorEx(gip_if0, dev, &reason);
    assert(p_10a7 != NULL && p_10a7->vid == 0x3537u &&
           p_10a7->pid == 0x10A7u && reason == GIP_MATCH_OK);

    // All 20 GameSir Dongle PID 2 entries must be rejected with reason=6
    static const uint16_t kRc5DonglePids[20] = {
        0x1004u, 0x109Cu, 0x105Eu, 0x10A8u, 0x106Bu,
        0x10BBu, 0x10E3u, 0x1021u, 0x10F7u, 0x10FAu,
        0x10C1u, 0x10C3u, 0x090Cu, 0x10DFu, 0x0924u,
        0x0926u, 0x092Fu, 0x0931u, 0x10CCu, 0x0920u,
    };
    for (size_t i = 0u; i < 20u; ++i) {
      make_dev_bcd(0x3537u, kRc5DonglePids[i], 0x0631u, dev);
      reason = 0xAAu;
      assert(GipWiredMatchDescriptorEx(gip_if0, dev, &reason) == NULL &&
             reason == GIP_MATCH_ERR_NO_PROFILE);
    }

    // Format parity for rc5 boot_stage breadcrumbs
    char line[160];
    static const char* const kTags[4] = {"xi_pre_hook", "xi_post_hook",
                                         "t3_enter", "t3_done"};
    for (size_t i = 0u; i < 4u; ++i) {
      int len = hub_snprintf(line, sizeof(line),
                             "tick=%lu event=boot_stage tag=%s a=%lu b=%lu\n",
                             (unsigned long)(1000u + i), kTags[i],
                             (unsigned long)1u, (unsigned long)0u);
      assert(len > 0 && strstr(line, kTags[i]) != NULL);
    }
  }

  // 41. v0.3.1-rc6 exact G7pro.pcapng replay on 3537:109B & OHCI truncation guard
  {
    auto pad64 = [](const uint8_t* raw, size_t raw_len, uint8_t out64[64]) {
      memset(out64, 0, 64u);
      memcpy(out64, raw, raw_len);
    };

    const uint8_t gip_if0[9] = {9, 4, 0, 0, 2, 0xFF, 0x47, 0xD0, 0};
    uint8_t dev[18];
    memset(dev, 0, sizeof(dev));
    dev[0] = 18;
    dev[1] = 1;
    dev[4] = 0xFF;
    dev[5] = 0xFF;
    dev[6] = 0xFF;
    dev[8] = 0x37;
    dev[9] = 0x35;
    dev[10] = 0x9B;
    dev[11] = 0x10;
    dev[12] = 0x31;
    dev[13] = 0x06;

    const struct gip_wired_profile* p_109b =
        GipWiredMatchDescriptor(gip_if0, dev);
    assert(p_109b != NULL && p_109b->vid == 0x3537u &&
           p_109b->pid == 0x109Bu);
    assert(p_109b->quirks == (GIP_QUIRK_SERIES_POWER_INIT |
                              GIP_QUIRK_LED_AUTH_BEFORE_INPUT));

    struct gip_wired_session s;
    GipWiredSessionInit(&s, p_109b);

    uint8_t tx[GIP_OUT_PKT_MAX];
    // 0 TX packets before #37 ANNOUNCE
    assert(GipWiredPopNextTx(&s.out_q, 0u, tx) == 0u);

    uint8_t rx64[64];

    // #37 IN (32 B) ANNOUNCE
    static const uint8_t kPkt37[32] = {
        0x02, 0x20, 0x01, 0x1c, 0x16, 0x28, 0xf1, 0x26,
        0x42, 0xe4, 0x00, 0x00, 0x37, 0x35, 0x9b, 0x10,
        0x01, 0x00, 0x02, 0x00, 0x31, 0x06, 0x02, 0x00,
        0x02, 0x0e, 0x01, 0x00, 0x01, 0x00, 0x01, 0x00,
    };
    pad64(kPkt37, sizeof(kPkt37), rx64);
    assert(GipWiredSessionProcessRx(&s, rx64, 64u) == 1);
    static const uint8_t kExpect39[4] = {0x04, 0x20, 0x01, 0x00};
    assert(GipWiredPopNextTx(&s.out_q, 1u, tx) == sizeof(kExpect39));
    assert(memcmp(tx, kExpect39, sizeof(kExpect39)) == 0);
    assert(GipWiredPopNextTx(&s.out_q, 1u, tx) == 0u);

    // #41 IN (64 B) IDENTIFY chunk 1/5
    static const uint8_t kPkt41[64] = {
        0x04, 0xf0, 0x01, 0x3a, 0x84, 0x02, 0x10, 0x00,
        0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
        0x00, 0x00, 0x00, 0x00, 0x04, 0x01, 0x97, 0x00,
        0x16, 0x00, 0x1b, 0x00, 0x1c, 0x00, 0x23, 0x00,
        0x29, 0x00, 0x46, 0x00, 0x00, 0x00, 0x00, 0x00,
        0x00, 0x00, 0x00, 0x00, 0x01, 0x01, 0x00, 0x02,
        0x00, 0x00, 0x06, 0x01, 0x02, 0x03, 0x04, 0x06,
        0x07, 0x05, 0x01, 0x04, 0x05, 0x06, 0x0a, 0x01,
    };
    assert(GipWiredSessionProcessRx(&s, kPkt41, 64u) == 1);
    assert(!s.handshake_ready);
    static const uint8_t kExpect42[13] = {
        0x01, 0x20, 0x01, 0x09, 0x00, 0x04, 0x20,
        0x3a, 0x00, 0x00, 0x00, 0xca, 0x00,
    };
    assert(GipWiredPopNextTx(&s.out_q, 2u, tx) == sizeof(kExpect42));
    assert(memcmp(tx, kExpect42, sizeof(kExpect42)) == 0);
    assert(GipWiredPopNextTx(&s.out_q, 2u, tx) == 0u);

    // #45 IN (64 B) IDENTIFY chunk 2/5
    static const uint8_t kPkt45[64] = {
        0x04, 0xa0, 0x01, 0xba, 0x00, 0x3a, 0x1a, 0x00,
        0x57, 0x69, 0x6e, 0x64, 0x6f, 0x77, 0x73, 0x2e,
        0x58, 0x62, 0x6f, 0x78, 0x2e, 0x49, 0x6e, 0x70,
        0x75, 0x74, 0x2e, 0x47, 0x61, 0x6d, 0x65, 0x70,
        0x61, 0x64, 0x05, 0x56, 0xff, 0x76, 0x97, 0xfd,
        0x9b, 0x81, 0x45, 0xad, 0x45, 0xb6, 0x45, 0xbb,
        0xa5, 0x26, 0xd6, 0x2c, 0x40, 0x2e, 0x08, 0xdf,
        0x07, 0xe1, 0x45, 0xa5, 0xab, 0xa3, 0x12, 0x7a,
    };
    assert(GipWiredSessionProcessRx(&s, kPkt45, 64u) == 1);
    assert(!s.handshake_ready);
    assert(GipWiredPopNextTx(&s.out_q, 3u, tx) == 0u);

    // #47 IN (64 B) IDENTIFY chunk 3/5
    static const uint8_t kPkt47[64] = {
        0x04, 0xa0, 0x01, 0xba, 0x00, 0x74, 0xf1, 0x97,
        0xb5, 0xe7, 0x1f, 0xf3, 0xb8, 0x86, 0x73, 0xe9,
        0x40, 0xa9, 0xf8, 0x2f, 0x21, 0x26, 0x3a, 0xcf,
        0xb7, 0xfe, 0xd2, 0xdd, 0xec, 0x87, 0xd3, 0x94,
        0x42, 0xbd, 0x96, 0x1a, 0x71, 0x2e, 0x3d, 0xc7,
        0x7d, 0x7e, 0xf4, 0x2b, 0x82, 0xe8, 0x89, 0x04,
        0x4c, 0x81, 0x82, 0x01, 0x87, 0xa7, 0x58, 0x87,
        0x85, 0x04, 0x17, 0x00, 0x20, 0x20, 0x00, 0x01,
    };
    assert(GipWiredSessionProcessRx(&s, kPkt47, 64u) == 1);
    assert(!s.handshake_ready);
    assert(GipWiredPopNextTx(&s.out_q, 4u, tx) == 0u);

    // #49 IN (64 B) IDENTIFY chunk 4/5
    static const uint8_t kPkt49[64] = {
        0x04, 0xa0, 0x01, 0x3a, 0xae, 0x01, 0x00, 0x10,
        0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
        0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x17,
        0x00, 0x09, 0x09, 0x00, 0x01, 0x00, 0x08, 0x00,
        0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
        0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x17, 0x00,
        0x10, 0x3c, 0x00, 0x01, 0x00, 0x10, 0x00, 0x00,
        0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    };
    assert(GipWiredSessionProcessRx(&s, kPkt49, 64u) == 1);
    assert(!s.handshake_ready);
    assert(GipWiredPopNextTx(&s.out_q, 5u, tx) == 0u);

    // #51 IN (34 B) IDENTIFY chunk 5/5 (zero-padded to 64 B)
    static const uint8_t kPkt51[34] = {
        0x04, 0xb0, 0x01, 0x1c, 0xe8, 0x01, 0x00, 0x00,
        0x00, 0x00, 0x00, 0x17, 0x00, 0x0f, 0x3c, 0x00,
        0x01, 0x00, 0x08, 0x00, 0x00, 0x00, 0x00, 0x00,
        0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
        0x00, 0x00,
    };
    uint8_t pkt51_64[64];
    pad64(kPkt51, sizeof(kPkt51), pkt51_64);

    // Negative check: OHCI bytes_remaining truncation (64 - 34 = 30 B) drops #51
    struct gip_wired_session s_trunc = s;
    assert(GipWiredSessionProcessRx(&s_trunc, pkt51_64, 30u) == 0);
    assert(s_trunc.identify_completed == 0u);
    assert(s_trunc.handshake_ready == 0u);
    assert(GipWiredPopNextTx(&s_trunc.out_q, 10u, tx) == 0u);

    // Full 64 B zero-padded #51 completes handshake with exact TX sequence
    assert(GipWiredSessionProcessRx(&s, pkt51_64, 64u) == 1);
    assert(s.identify_completed == 1u);
    assert(s.handshake_ready == 1u);

    static const uint8_t kExpect52[13] = {
        0x01, 0x20, 0x01, 0x09, 0x00, 0x04, 0x20,
        0x04, 0x01, 0x00, 0x00, 0x00, 0x00,
    };
    static const uint8_t kExpect57[19] = {
        0x05, 0x20, 0x02, 0x0f, 0x06, 0x00, 0x00,
        0x00, 0x00, 0x00, 0x00, 0x55, 0x53, 0x00,
        0x00, 0x00, 0x00, 0x00, 0x00,
    };
    static const uint8_t kExpect59[5] = {0x05, 0x20, 0x03, 0x01, 0x00};
    static const uint8_t kExpect61[7] = {
        0x0a, 0x20, 0x04, 0x03, 0x00, 0x01, 0x14,
    };
    static const uint8_t kExpect175[6] = {
        0x06, 0x20, 0x05, 0x02, 0x01, 0x00,
    };
    static const uint8_t kExpect177[13] = {
        0x09, 0x00, 0x01, 0x09, 0x00, 0x0f, 0x00,
        0x00, 0x00, 0x00, 0xff, 0x00, 0xeb,
    };
    assert(GipWiredPopNextTx(&s.out_q, 10u, tx) == sizeof(kExpect52));
    assert(memcmp(tx, kExpect52, sizeof(kExpect52)) == 0);
    assert(GipWiredPopNextTx(&s.out_q, 10u, tx) == sizeof(kExpect57));
    assert(memcmp(tx, kExpect57, sizeof(kExpect57)) == 0);
    assert(GipWiredPopNextTx(&s.out_q, 10u, tx) == sizeof(kExpect59));
    assert(memcmp(tx, kExpect59, sizeof(kExpect59)) == 0);
    assert(GipWiredPopNextTx(&s.out_q, 10u, tx) == sizeof(kExpect61));
    assert(memcmp(tx, kExpect61, sizeof(kExpect61)) == 0);
    assert(GipWiredPopNextTx(&s.out_q, 10u, tx) == sizeof(kExpect175));
    assert(memcmp(tx, kExpect175, sizeof(kExpect175)) == 0);
    assert(GipWiredPopNextTx(&s.out_q, 10u, tx) == sizeof(kExpect177));
    assert(memcmp(tx, kExpect177, sizeof(kExpect177)) == 0);
    assert(GipWiredPopNextTx(&s.out_q, 10u, tx) == 0u);

    // #55 IN (6 B) trailing empty chunk (no duplicate ACK/handshake)
    static const uint8_t kPkt55[6] = {0x04, 0xa0, 0x01, 0x00, 0x84, 0x02};
    pad64(kPkt55, sizeof(kPkt55), rx64);
    assert(GipWiredSessionProcessRx(&s, rx64, 64u) == 1);
    assert(GipWiredPopNextTx(&s.out_q, 11u, tx) == 0u);

    // #63 IN (8 B) STATUS connected -> triggers one-shot post-connect LED (seq=0x06)
    static const uint8_t kPkt63[8] = {
        0x03, 0x20, 0x01, 0x04, 0x97, 0x00, 0x00, 0x00,
    };
    pad64(kPkt63, sizeof(kPkt63), rx64);
    assert(GipWiredSessionProcessRx(&s, rx64, 64u) == 1);
    assert(s.status_connected == 1u);
    assert(s.post_connect_led_sent == 1u);
    static const uint8_t kExpectPostLed[7] = {
        0x0a, 0x20, 0x06, 0x03, 0x00, 0x01, 0x14,
    };
    assert(GipWiredPopNextTx(&s.out_q, 12u, tx) == sizeof(kExpectPostLed));
    assert(memcmp(tx, kExpectPostLed, sizeof(kExpectPostLed)) == 0);
    assert(GipWiredPopNextTx(&s.out_q, 12u, tx) == 0u);

    // Second STATUS connected must NOT enqueue a duplicate LED packet
    static const uint8_t kPkt63Dup[8] = {
        0x03, 0x20, 0x02, 0x04, 0x97, 0x00, 0x00, 0x00,
    };
    pad64(kPkt63Dup, sizeof(kPkt63Dup), rx64);
    assert(GipWiredSessionProcessRx(&s, rx64, 64u) == 1);
    assert(s.status_connected == 1u);
    assert(GipWiredPopNextTx(&s.out_q, 13u, tx) == 0u);

    // #65 IN (36 B) INPUT
    static const uint8_t kPkt65[36] = {
        0x20, 0x00, 0x01, 0x20, 0x00, 0x00, 0x00, 0x00, 0x00,
        0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
        0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
        0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    };
    pad64(kPkt65, sizeof(kPkt65), rx64);
    assert(GipWiredSessionProcessRx(&s, rx64, 64u) == 1);
    assert(s.handshake_ready == 1u);
    assert(s.status_connected == 1u);
    assert(s.input_ready == 1u);
    assert(s.gamepad.buttons == 0u);
  }

  // 42. v0.3.1-rc9 Guide short-press vs long-hold (0x0400) state machine
  {
    assert(XI_BTN_GUIDE == 0x0400u);
    uint64_t down_ms = 0u;
    uint64_t last_sent_ms = 0u;
    uint8_t hold_sent = 0u;
    uint8_t fire_short = 0xAAu;

    // Short press 120 ms: returns 0 throughout press, fires callback on release
    assert(GipWiredUpdateGuideState(1u, 1000u, &down_ms, &last_sent_ms,
                                    &hold_sent, &fire_short) == 0u);
    assert(fire_short == 0u && hold_sent == 0u && down_ms == 1000u);
    assert(GipWiredUpdateGuideState(1u, 1060u, &down_ms, &last_sent_ms,
                                    &hold_sent, &fire_short) == 0u);
    assert(fire_short == 0u && hold_sent == 0u);
    assert(GipWiredUpdateGuideState(0u, 1120u, &down_ms, &last_sent_ms,
                                    &hold_sent, &fire_short) == 0u);
    assert(fire_short == 1u && hold_sent == 0u && down_ms == 0u &&
           last_sent_ms == 1120u);

    // Debounce 700 ms: 2nd short press 200 ms later is suppressed
    assert(GipWiredUpdateGuideState(1u, 1250u, &down_ms, &last_sent_ms,
                                    &hold_sent, &fire_short) == 0u);
    assert(fire_short == 0u);
    assert(GipWiredUpdateGuideState(0u, 1320u, &down_ms, &last_sent_ms,
                                    &hold_sent, &fire_short) == 0u);
    assert(fire_short == 0u && down_ms == 0u && last_sent_ms == 1120u);

    // 3rd short press 800 ms after 1st fires cleanly
    assert(GipWiredUpdateGuideState(1u, 1850u, &down_ms, &last_sent_ms,
                                    &hold_sent, &fire_short) == 0u);
    assert(fire_short == 0u);
    assert(GipWiredUpdateGuideState(0u, 1920u, &down_ms, &last_sent_ms,
                                    &hold_sent, &fire_short) == 0u);
    assert(fire_short == 1u && down_ms == 0u && last_sent_ms == 1920u);

    // Long hold 2200 ms: 0 at 0..499 ms, XI_BTN_GUIDE at 500..2200 ms, no cb on release
    assert(GipWiredUpdateGuideState(1u, 3000u, &down_ms, &last_sent_ms,
                                    &hold_sent, &fire_short) == 0u);
    assert(fire_short == 0u && hold_sent == 0u);
    assert(GipWiredUpdateGuideState(1u, 3250u, &down_ms, &last_sent_ms,
                                    &hold_sent, &fire_short) == 0u);
    assert(fire_short == 0u && hold_sent == 0u);
    assert(GipWiredUpdateGuideState(1u, 3499u, &down_ms, &last_sent_ms,
                                    &hold_sent, &fire_short) == 0u);
    assert(fire_short == 0u && hold_sent == 0u);
    assert(GipWiredUpdateGuideState(1u, 3500u, &down_ms, &last_sent_ms,
                                    &hold_sent, &fire_short) == XI_BTN_GUIDE);
    assert(fire_short == 0u && hold_sent == 1u);
    assert(GipWiredUpdateGuideState(1u, 4000u, &down_ms, &last_sent_ms,
                                    &hold_sent, &fire_short) == XI_BTN_GUIDE);
    assert(fire_short == 0u && hold_sent == 1u);
    assert(GipWiredUpdateGuideState(1u, 5200u, &down_ms, &last_sent_ms,
                                    &hold_sent, &fire_short) == XI_BTN_GUIDE);
    assert(fire_short == 0u && hold_sent == 1u);
    assert(GipWiredUpdateGuideState(0u, 5210u, &down_ms, &last_sent_ms,
                                    &hold_sent, &fire_short) == 0u);
    assert(fire_short == 0u && hold_sent == 0u && down_ms == 0u);
    assert(GipWiredUpdateGuideState(0u, 5250u, &down_ms, &last_sent_ms,
                                    &hold_sent, &fire_short) == 0u);
    assert(fire_short == 0u && hold_sent == 0u);
  }
  printf("ALL_HOST_TESTS_PASSED\n");
  return 0;
}
