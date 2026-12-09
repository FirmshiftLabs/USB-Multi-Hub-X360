# Credits & Acknowledgments

**USB Multi-Hub X360** (`USB_MULTI_HUB_X360.xex`) merges five open-source Xbox 360 RGH/JTAG DashLaunch projects into a single unified System DLL module under GNU GPL v3.0.

All credit for the original reverse engineering, kernel research, drivers, and firmware tooling belongs to their respective authors:

## Merged Upstream Projects

1. **UsbdSecPatch** — by **InvoxiPlayGames**
   - Repository: https://github.com/InvoxiPlayGames/UsbdSecPatch
   - Role in Multi-Hub: Synchronous first-stage patching of `UsbdIsDeviceAuthenticated` (ordinal `745` / legacy kernel addresses) and `WgcAddDevice` / `WgcBindToUser` checks, unlocking third-party USB XInput controllers, USB DACs/headsets, and wireless dongles.

2. **usb-audio-x360** — by **TimeoutTim**
   - Repository: https://github.com/TimeoutTim/usb-audio-x360
   - Role in Multi-Hub: 48 kHz USB Audio Class 1 & 2 (`UAC1` / `UAC2`) game audio output, USB microphone voice capture + live Guide mic level monitor, per-device INI persistence, and integrated Xbox 360 Guide mixer UI (`guide_ui`).

3. **usb-audio-x360 (`exp/mono-downmix`)** — by **kixrr** (GPL-3.0)
   - Repository: https://github.com/kixrr/usb-audio-x360
   - Role in Multi-Hub: Hardware validation of the 6-channel MEC planar order & ITU-R BS.775 5.1 -> stereo downmix (`PR #20`), optional `Mono output` Guide checkbox & fold, and `StorageGate` / XUI scene transition persistence hardening against slow FAT32/FATX Guide stalls.

4. **Xbox360-Series-Controllers-Native (`xa.xex`)** — by **Jacckii**
   - Repository: https://github.com/Jacckii/Xbox360-Series-Controllers-Native
   - Role in Multi-Hub: Native MT76 kernel class driver + GIP protocol stack for the official Microsoft Xbox Wireless Adapter (`0x045E:0x02FE` / `0x02E6`), plus the `get-firmware.cmd` official Microsoft Update CAB downloader.

5. **XInputCapsPatch** — by **dispew** (`MIT License`)
   - Repository: https://github.com/dispew/XInputCapsPatch
   - Role in Multi-Hub: Retail `17559` kernel XInput capability check patch enabling third-party/instrument controllers (e.g. Rock Band / Guitar Hero) to report full capabilities cleanly.
   - MIT Permission Notice: Permission is hereby granted, free of charge, to any person obtaining a copy of the XInputCapsPatch software and associated documentation files, to deal in the Software without restriction, including without limitation the rights to use, copy, modify, merge, publish, distribute, sublicense, and/or sell copies of the Software, provided the copyright notice and permission notice are included in all copies or substantial portions of the Software (provided "AS IS", without warranty of any kind).

6. **XboxInput** — by **bloxmaster0811** (`GPL-3.0`)
   - Repository: https://github.com/bloxmaster0811/XboxInput
   - Role in Multi-Hub: Wired USB GIP protocol support, multi-packet frame parsing, quirk sequences, and rumble rate limiting for wired Xbox One, Xbox Elite, Xbox Series X|S, PowerA Wired (`24C6:543A`), and PowerA Spectra Infinity (`20D6:4002`) controllers.
   - Upstream Acknowledgments from XboxInput: **Durg5** (`riffmaster-rgh360`, initial Riffmaster RGH360 driver architecture) and **EinTim23** (`hiddriver360`, virtual XInput device binding route).

## Underlying Open-Source Libraries & Toolchains

- **xone** (`medusalix`) — Linux GIP and Xbox Wireless Adapter protocol & MT76 firmware reference used by `Xbox360-Series-Controllers-Native`.
- **hiddriver360** (`EinTim23`) — Virtual XInput binding route (`XamUserBindDeviceCallback` / `XInputdReadState` hooks) documented and referenced upstream.
- **micro-ecc** (`kmackay`) — ECDH P-256 authentication support for Series / Xbox One wireless pairing (`BSD-2-Clause`).
- **OpenXeChain** & **SynthXEX** — Clean-room open-source LLVM PowerPC Xenon toolchain used to compile and package `USB_MULTI_HUB_X360.xex` without proprietary XDK dependencies.

## Community Testing

- Special thanks to **Aleksey (BETEPAH)** for real-hardware Xbox 360 RGH testing, Russian localization verification, and wireless controller + audio regression feedback.
