// SPDX-License-Identifier: GPL-3.0-or-later
#define HUB_HOST_BUILD 1
#include <assert.h>
#include <math.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>

#include "hub_config.h"
#include "settings_ini.h"
#include "uac_clock.h"
#include "uac_descriptors.h"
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
    assert(sizeof(XUIMessage) == 20);
    assert(sizeof(XUINotify) == 16);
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

  printf("ALL_HOST_TESTS_PASSED\n");
  return 0;
}
