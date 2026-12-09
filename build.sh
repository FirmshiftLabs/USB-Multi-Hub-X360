#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "$0")" && pwd)"
cd "$ROOT_DIR"

TC="${OXC:-/opt/openxechain}"
unset C_INCLUDE_PATH CPLUS_INCLUDE_PATH LIBRARY_PATH

BUILD_DIR="${BUILD_DIR:-$ROOT_DIR/build}"
DIST_DIR="${DIST_DIR:-$ROOT_DIR/dist}"
mkdir -p "$BUILD_DIR/obj" "$DIST_DIR"

BASE_ADDR="${HUB_BASE:-0x91500000}"

COMMON_FLAGS=(
  -O2
  -Wall
  -Wextra
  -Wno-unused-parameter
  -Wno-missing-field-initializers
  -Wno-unused-function
  -Wno-unused-const-variable
  -msoft-float
  -fno-zero-initialized-in-bss
  -fno-stack-protector
  "-I$ROOT_DIR/include"
  "-I$ROOT_DIR/src/xadapter"
  "-I$ROOT_DIR/src/usbaudio"
  "-I$ROOT_DIR/src/xboxinput"
)

CFLAGS=(
  "${COMMON_FLAGS[@]}"
  -std=gnu11
  -DuECC_SUPPORTS_secp160r1=0
  -DuECC_SUPPORTS_secp192r1=0
  -DuECC_SUPPORTS_secp224r1=0
  -DuECC_SUPPORTS_secp256k1=0
  -DuECC_PLATFORM=uECC_arch_other
  -DXA_HOOK_CAPS=1
  -DXA_HOOK_SET=1
  "-DXA_NAME=\"USB_MULTI_HUB_X360.xex\""
)

CXXFLAGS=(
  "${COMMON_FLAGS[@]}"
  -std=c++11
  -fno-exceptions
  -fno-rtti
  -fno-threadsafe-statics
  -fno-use-cxa-atexit
)

C_SRCS=(
  src/compat/softfp_ppc.c
  src/unified_hooks.c
  src/secpatch/secpatch.c
  src/xboxinput/gip_wired.c
  src/xboxinput/xboxinput_module.c
  src/xadapter/xadapter_module.c
  src/xadapter/platform_360.c
  src/xadapter/xinput_360.c
  src/xadapter/core/mt76.c
  src/xadapter/core/dongle.c
  src/xadapter/core/gip.c
  src/xadapter/core/sha256.c
  src/xadapter/micro-ecc/uECC.c
)

CXX_SRCS=(
  src/hub_main.cpp
  src/hub_config.cpp
  src/hub_coordinator.cpp
  src/compat/xtl_compat.cpp
  src/usbaudio/usbaudio_module.cpp
  src/usbaudio/audio.cpp
  src/usbaudio/xbox_usb_transport.cpp
  src/usbaudio/detour.cpp
  src/usbaudio/guide_ui.cpp
  src/usbaudio/remote_volume.cpp
  src/usbaudio/storage_gate.cpp
  src/usbaudio/settings.cpp
  src/usbaudio/settings_ini.cpp
  src/usbaudio/diagnostics.cpp
  src/usbaudio/uac_clock.cpp
  src/usbaudio/uac_descriptors.cpp
)

OBJS=()

echo "[1/4] Assembling thunks.s..."
"$TC/bin/clang" -c src/asm/thunks.s -o "$BUILD_DIR/obj/thunks.o"
OBJS+=("$BUILD_DIR/obj/thunks.o")

echo "[2/4] Compiling C sources..."
for src in "${C_SRCS[@]}"; do
  obj="$BUILD_DIR/obj/$(echo "$src" | tr '/.' '__').o"
  "$TC/bin/clang" "${CFLAGS[@]}" -c "$src" -o "$obj"
  OBJS+=("$obj")
done

echo "[3/4] Compiling C++ sources..."
for src in "${CXX_SRCS[@]}"; do
  obj="$BUILD_DIR/obj/$(echo "$src" | tr '/.' '__').o"
  "$TC/bin/clang++" "${CXXFLAGS[@]}" -c "$src" -o "$obj"
  OBJS+=("$obj")
done

"$TC/bin/clang" -c src/asm/ctors_end.s -o "$BUILD_DIR/obj/ctors_end.o"
OBJS+=("$BUILD_DIR/obj/ctors_end.o")

echo "[4/4] Linking PE & synthesizing XEX2 System DLL..."
"$TC/bin/clang++" -msoft-float -fno-exceptions -fno-rtti \
  "-Wl,/dll,/entry:DllMain,/align:0x1000,/base:$BASE_ADDR,/map:$BUILD_DIR/hub.map" \
  "${OBJS[@]}" -o "$BUILD_DIR/USB_MULTI_HUB_X360.exe"

SYNTH="${SYNTHXEX:-$TC/bin/synthxex-patched}"
if [ ! -x "$SYNTH" ]; then
  SYNTH="$TC/bin/synthxex"
fi
"$SYNTH" -i "$BUILD_DIR/USB_MULTI_HUB_X360.exe" -o "$DIST_DIR/USB_MULTI_HUB_X360.xex" -t sysdll

python3 tools/check_xex.py --objdump "$TC/bin/llvm-objdump" --map "$BUILD_DIR/hub.map" \
  "$BUILD_DIR/USB_MULTI_HUB_X360.exe" "$DIST_DIR/USB_MULTI_HUB_X360.xex"

python3 tools/inspect_xex2.py "$DIST_DIR/USB_MULTI_HUB_X360.xex"
