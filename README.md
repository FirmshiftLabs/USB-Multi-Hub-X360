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
2. **USB Audio 360 (`TimeoutTim`)** — 48 kHz stereo game audio output over USB Audio Class 1 & 2 (`UAC1` / `UAC2`), 16 kHz Xbox Live/Party USB microphone input with live peak meter, per-device settings persistence (`usb_audio360.ini`), hardware volume remote support, and native **Xbox 360 Guide mixer UI**.
3. **Xbox Wireless Adapter Native (`Jacckii`)** — Kernel USB class driver (`0x045E:0x02FE` / `0x02E6`) supporting up to 4 wireless Xbox One / Series X|S controllers natively. Automatically checks `<plugin_dir>\`, `<plugin_dir>\firmware\`, drive roots (`Usb0:\` / `Hdd:\`), and `Apps\xadapter\` for `xone_dongle_*.bin`, and **stays silent & non-blocking** if no Xbox Wireless Adapter is attached or no `.bin` file is present.
4. **Unified Kernel Dispatcher & Coordinator** — Replaces duplicate inline detour engines with a single 32-slot trampoline pool supporting hook chaining, mutual exclusion for boot USB port re-enumeration (`HubBootUsbLock`), and serialized XAM binding & Guide UI notifications (`HubXamBindDevice` / `HubXamNotifyQueueUI`).

---

## Installation (RGH / JTAG / BadUpdate)

> **Target Kernel:** Xbox 360 Dashboard **17559** (`UsbdSecPatch` also supports earlier kernels; `usb_audio360` and `xa` target retail `17559`).

### Step 1 — Safe USB Test (Recommended Before Editing HDD Config)
1. Copy `USB_MULTI_HUB_X360.xex` to the root of a **FAT32** USB flash drive (`Usb0:\USB_MULTI_HUB_X360.xex`).
2. Back up your current `Hdd:\launch.ini` and temporarily test with DashLaunch using:
   ```ini
   [Plugins]
   plugin1 = Usb0:\USB_MULTI_HUB_X360.xex
   ```
   *(If you previously loaded `UsbdSecPatch.xex`, `usb_audio360.xex`, or `xa.xex`, comment them out first.)*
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

### Optional: Per-Module Configuration (`usb_multi_hub.ini`)
No `.ini` file is required — all three modules are **enabled by default**. To disable an individual module for diagnostics, copy [`config/usb_multi_hub.ini`](config/usb_multi_hub.ini) next to `USB_MULTI_HUB_X360.xex`:
```ini
[Modules]
EnableUsbdSecPatch=1
EnableUsbAudio=1
EnableXboxWirelessAdapter=1
```

### Optional: Microsoft Xbox Wireless Adapter Firmware (`get-firmware.cmd`)
If you use an official **Microsoft Xbox Wireless Adapter** (`045E:02FE` slim or `045E:02E6` original) for Xbox One / Series X|S pads:
1. Run `scripts\get-firmware.cmd` on Windows (downloads signed firmware directly from Microsoft Update CABs and checks SHA-256).
2. Copy `xone_dongle_02fe.bin` / `xone_dongle_02e6.bin` directly **next to `USB_MULTI_HUB_X360.xex`** (on either `Usb0:\` or `Hdd:\`, or inside `Apps\xadapter\`).
3. If you do **not** have a Microsoft Wireless Adapter or `.bin` files, `UsbdSecPatch` and `USB Audio` still run 100% normally with zero error popups.

---

## Tested Controllers & Wireless Audio Hardware

Alongside standard wired XInput pads and USB DACs, this unified plugin makes it easy to use modern multi-mode controllers and low-latency wireless dongles cleanly from a single slot:

- **GameSir G7 Pro** (with wireless dongle + 3.5 mm CTIA headset): Tested for 48 kHz wireless game audio playback and USB voice microphone routing alongside standard controller input via the `UsbdSecPatch` + `usb-audio-x360` pipeline.
- Microsoft Xbox Wireless Adapter (`045E:02FE` / `045E:02E6`) + Xbox One / Series X|S controllers (up to 4 pads simultaneously).

If you find this project helpful and want to support ongoing RGH homebrew integration & testing: **https://ko-fi.com/hokiet**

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
