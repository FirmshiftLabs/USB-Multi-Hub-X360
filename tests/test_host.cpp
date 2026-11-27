// SPDX-License-Identifier: GPL-3.0-or-later
#define HUB_HOST_BUILD 1
#include <assert.h>
#include <math.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>

#include "hub_config.h"
#include "downmix_51.h"
#include "isoch_result.h"
#include "mic_packet_policy.h"
#include "mic_pcm.h"
#include "settings_ini.h"
#include "storage_gate.h"
#include "uac_clock.h"
#include "uac_descriptors.h"
#include "capture_profile.h"
#include "uac_setup_policy.h"
#include "boot_recovery_policy.h"
#include "cleanup_lifecycle.h"
#include "transfer_ownership.h"
#include "unified_hooks.h"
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
      // Patched entry jump at target_a[0..3] also uses scratch r0 (upstream parity)
      assert((target_a[0] >> 16) == 0x3C00u);
      assert((target_a[1] >> 16) == 0x6000u);
      assert(target_a[2] == 0x7C0903A6u);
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
    assert(uac::SelectInitialCaptureHardwareVolume(0x0400u) == 0x0000u);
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

    // Official wired Xbox 360 pad already claimed by Wgc must not be reset.
    assert(!usb_boot::ShouldResetBootPort(0x01u, 0x00u, 0, false, false, true, 0x00, true, 0xFF, 0x5D));
    assert(!usb_boot::ShouldResetBootPort(0x01u, 0x00u, 0, true, false, true, 0x00, true, 0xFF, 0x5D));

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
    // Claimed device-level hub (driver!=NULL, ifd==NULL) -> hub candidate;
    // Unclaimed composite node (driver==NULL, ifd==NULL, no unrec) -> NOT a hub candidate;
    // Mass Storage (0x08) and claimed XInput (0xFF) -> NOT a hub candidate;
    // Interface-level hub (0x09) or direct unrecognized child mask -> hub candidate;
    // Active audio -> NEVER a hub candidate.
    assert(usb_boot::IsExternalHubNodeCandidate(false, true, false, 0x00u, false));
    assert(!usb_boot::IsExternalHubNodeCandidate(false, false, false, 0x00u, false));
    assert(!usb_boot::IsExternalHubNodeCandidate(false, true, true, 0x08u, false));
    assert(!usb_boot::IsExternalHubNodeCandidate(false, true, true, 0xFFu, false));
    assert(usb_boot::IsExternalHubNodeCandidate(false, true, true, 0x09u, false));
    assert(usb_boot::IsExternalHubNodeCandidate(false, false, false, 0x00u, true));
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
  printf("ALL_HOST_TESTS_PASSED\n");
  return 0;
}
