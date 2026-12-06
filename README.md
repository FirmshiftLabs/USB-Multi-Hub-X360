# USB Multi-Hub X360 (`USB_MULTI_HUB_X360.xex`)

[![License: GPL v3](https://img.shields.io/badge/License-GPLv3-blue.svg)](LICENSE)

**USB Multi-Hub X360** merges three essential open-source Xbox 360 RGH/JTAG DashLaunch plugins into **one single System DLL (`.xex`)**, freeing **2 of the 5** DashLaunch `plugin1..plugin5` slots while coordinating kernel security patches, USB Audio playback/capture, and Xbox One / Series wireless controllers cleanly without hook collisions.

---

## DashLaunch `launch.ini` Slot Comparison

| Setup Mode | DashLaunch `[Plugins]` Usage | Free Slots Left (out of 5) |
| :--- | :--- | :---: |
| **Before (3 separate `.xex` plugins)** | `plugin1 = Hdd:\UsbdSecPatch.xex`<br>`plugin2 = Hdd:\usb_audio360.xex`<br>`plugin3 = Hdd:\xa.xex` | **2 slots** |
| **After (`USB_MULTI_HUB_X360.xex`)** | `plugin1 = Hdd:\USB_MULTI_HUB_X360.xex` | **4 slots** |

---

## Included Features & Architecture

1. **UsbdSecPatch (`InvoxiPlayGames`)** — Executed **first and synchronously** during `DLL_PROCESS_ATTACH` with full PowerPC cache flush (`dcbst / sync / icbi / sync / isync`) on `UsbdIsDeviceAuthenticated` (ordinal `745` on >= 13604, plus legacy kernel addresses) and `WgcAddDevice` / devkit `WgcBindToUser`, ensuring devices plugged in at cold boot are unlocked *before* USB drivers attach. Automatically detects if `XeUnshackle MAX` / `xeBuild` has already patched USB authentication in RAM and skips re-patching cleanly without touching CPU caches.
2. **USB Audio 360 (`TimeoutTim` + Multi-Hub Enhancements)** —
   - **48 kHz UAC1/UAC2 Output & ITU-R BS.775 5.1 -> Stereo Downmix:** Captures all 6 `XAudioRenderCapture` PCM channels and mixes Center (`0.7071x`) + Surround L/R (`0.7071x`) into stereo L/R cleanly in pure IEEE-754 integer soft-float arithmetic so games outputting 5.1 never drop footsteps or center dialogue.
   - **16 kHz Xbox Live/Party USB Microphone Capture:** Supports both 1-channel (`96 B/ms`, e.g., GameSir G7 Pro) and 2-channel (`192/200 B` OHCI `DataUnderrun` `0xc0050003` short reads, e.g., HyperX Cloud II) UAC1 mics, plus automatic playback & capture Feature Unit topology discovery, unmute, and safe initial gain clamping (`0.0 dB` for speaker boost amp `> +1 dB`; bounded `+6.0 dB` cap for mic boost).
   - **Cold-Boot Auto-Attach (RGH & `ABadAvatar` / `XeUnshackle MAX`):** 3-tier non-blocking OHCI boot port recovery once the dashboard settles, preserving `Mass0:` USB storage and `045E:*` receivers while resetting composite UAC interfaces whose kernel configuration cache was overwritten during HID enumeration.
   - **Native Xbox 360 Guide Mixer & Volume OSD (`StorageGate`-Hardened):** Clean ABI-verified `USB Audio` row in Guide -> Media (`Mute`, `Mono output`, `Properties`, live inline volume bar, mic test peak meter, per-device `usb_audio360.ini` persistence with in-place handle reuse, and deferred XUI navigation / storage gating so slow USB drives never stall Guide transitions).
3. **Xbox Wireless Adapter Native (`Jacckii`)** — Kernel USB class driver (`0x045E:0x02FE` / `0x02E6`) supporting up to 4 wireless Xbox One / Series X|S controllers natively. Automatically checks `<plugin_dir>\`, `<plugin_dir>\firmware\`, drive roots (`Usb0:\` / `Hdd:\`), and `Apps\xadapter\` for `xone_dongle_*.bin`, and **stays silent & non-blocking** if no Xbox Wireless Adapter is attached or no `.bin` file is present.
4. **Unified Kernel Dispatcher & Coordinator** — Replaces duplicate inline detour engines with a single 32-slot trampoline pool supporting hook chaining, mutual exclusion for boot USB port re-enumeration (`HubBootUsbLock`), and serialized XAM binding & Guide UI notifications (`HubXamBindDevice` / `HubXamNotifyQueueUI`).

---

## Installation (RGH / JTAG / BadUpdate / ABadAvatar)

> **Target Kernel:** Xbox 360 Dashboard **17559** (`UsbdSecPatch` also supports earlier kernels; `usb_audio360` and `xa` target retail `17559`). Checked on RGH and **Winchester (`ABadAvatar` + `XeUnshackle MAX` + `Aurora`)**.

### Step 1 — Safe USB Test (HDD + USB or USB-Only Without Internal HDD/SSD)
1. Copy `USB_MULTI_HUB_X360.xex` to the root of a **FAT32** USB flash drive (`Usb0:\USB_MULTI_HUB_X360.xex`).
2. Add the plugin entry to `Hdd:\launch.ini` (or `Usb:\launch.ini` on consoles with no internal HDD/SSD), removing or commenting out standalone `UsbdSecPatch.xex`, `usb_audio360.xex`, and `xa.xex`:
   ```ini
   [Plugins]
   plugin1 = Usb:\USB_MULTI_HUB_X360.xex
   ```
   *(On USB-only setups without an HDD/SSD, `0.2.0` performs zero disk I/O at startup and defers all log/INI writes and USB recovery until after the launcher -> Aurora handoff settles and while Xbox Guide / USB Audio UI is closed, opening direct storage paths next to the plugin with no symbolic link creation or persistent write handles.)*
3. **Safety Tip:** If anything ever prevents dashboard boot, power off the console, hold **`RB`** on your controller while powering back on, and DashLaunch will skip all plugins so you can restore `launch.ini`.

### Step 2 — Permanent HDD Installation
Once verified from USB:
1. Copy `USB_MULTI_HUB_X360.xex` to `Hdd:\Plugins\USB_MULTI_HUB_X360.xex` (or `Hdd:\USB_MULTI_HUB_X360.xex`).
2. Update `Hdd:\launch.ini`:
   ```ini
   [Plugins]
   plugin1 = Hdd:\Plugins\USB_MULTI_HUB_X360.xex
   ```
3. Reboot the console.

### Optional: Configuration & Audio Priority (`usb_multi_hub.ini`)
No `.ini` file is required — all modules and 5.1 downmix are **enabled by default**. Place [`config/usb_multi_hub.ini`](config/usb_multi_hub.ini) next to `USB_MULTI_HUB_X360.xex` to customize modules or audio device priority:
```ini
[Modules]
EnableUsbdSecPatch=1
EnableUsbAudio=1
EnableXboxWirelessAdapter=1

[Audio]
# 1 = Mix 5.1 Center & Surround channels into Stereo (ITU-R BS.775)
EnableStereoDownmix=1

# 1 = Ignore composite gamepad USB audio (e.g. G7 Pro 3537:105F/10A9) so a
# dedicated USB headset (e.g. HyperX Cloud II) always claims the audio slot
# even when your controller dongle stays plugged in
IgnoreGamepadUsbAudio=0

# Optional exact hex VID:PID allow/deny filters:
#PreferredAudioVidPid=03f0:0b92
#IgnoredAudioVidPid=3537:105f
```

### Optional: Microsoft Xbox Wireless Adapter Firmware (`get-firmware.cmd`)
If you use an official **Microsoft Xbox Wireless Adapter** (`045E:02FE` slim or `045E:02E6` original) for Xbox One / Series X|S pads:
1. Run `scripts\get-firmware.cmd` on Windows (downloads signed firmware directly from Microsoft Update CABs and checks SHA-256).
2. Copy `xone_dongle_02fe.bin` / `xone_dongle_02e6.bin` directly **next to `USB_MULTI_HUB_X360.xex`** (on either `Usb0:\` or `Hdd:\`, or inside `Apps\xadapter\`).
3. If you do **not** have a Microsoft Wireless Adapter or `.bin` files, `UsbdSecPatch` and `USB Audio` still run 100% normally with zero error popups.

---

## Tested Controllers & Wireless Audio Hardware

Alongside standard wired XInput pads and USB DACs, this unified plugin has been hardware-verified on retail **Xbox 360 E (`Winchester`, 17559, `ABadAvatar` + `XeUnshackle MAX` + `Aurora`)** as well as RGH consoles:

- **GameSir G7 Pro (`3537:105F` ZZZ / `3537:10A9` Wuchang)** (wireless dongle + 3.5 mm CTIA headset): Cold-boot auto-attach, hot-swap recovery, hardware `0..100` volume + capture Feature Unit (`FU 10`) initialization, 48 kHz wireless game audio playback, and 16 kHz voice microphone routing alongside standard controller input. *(Note: requires Xbox 360 dongle firmware mode, available free in **Firmshift**; hardware demo on [`@Karlliyon1`](https://youtu.be/x3IJyrn82KI).)*
- **HyperX Cloud II (`03F0:0B92`)**: Hardware dB-range `0.0 dB` (`0x0000`) unity-gain clamp (prevents `+5.0 dB` clipping), OHCI `0xc0050003` short-packet capture (`192/200 B`) + capture `FU 2` initialization, inline Guide mixer OSD, and live hot-swap stability.
- **Microsoft Xbox Wireless Adapter (`045E:02FE` / `045E:02E6`)** + Xbox One / Series X|S controllers (up to 4 pads simultaneously).

---

## Building from Source (OpenXeChain — 100% Open Source)

No proprietary Microsoft XDK is required. Requires **OpenXeChain** (`clang` / `lld-link` for `ppc-xbox360`) and `SynthXEX` with System DLL `-t sysdll` support:

```bash
export OXC=/opt/openxechain
./build.sh
```

Run host-side portable unit tests (INI config, UAC descriptors/clock, IEEE-754 soft-float helpers, formatting, SHA-256):

```bash
cmake -S . -B build-host -DBUILD_HOST_TESTS=ON
cmake --build build-host -j
ctest --test-dir build-host --output-on-failure
```

---

## License & Credits

Released under the **GNU General Public License v3.0 (GPL-3.0)** — see [LICENSE](LICENSE) and full upstream attributions in [CREDITS.md](CREDITS.md).
