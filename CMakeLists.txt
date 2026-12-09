# SPDX-License-Identifier: GPL-3.0-or-later
cmake_minimum_required(VERSION 3.16)
project(USB_MULTI_HUB_X360 C CXX)

option(BUILD_HOST_TESTS "Build portable host unit tests" ON)
set(OPENXECHAIN_DIR "$ENV{OXC}" CACHE PATH "Path to OpenXeChain sysroot")
if(NOT OPENXECHAIN_DIR)
  set(OPENXECHAIN_DIR "/opt/openxechain")
endif()

add_custom_target(xex
  COMMAND ${CMAKE_COMMAND} -E env OXC=${OPENXECHAIN_DIR} bash "${CMAKE_CURRENT_SOURCE_DIR}/build.sh"
  WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
  COMMENT "Building USB_MULTI_HUB_X360.xex with OpenXeChain + SynthXEX"
)

if(BUILD_HOST_TESTS)
  enable_testing()
  add_executable(hub_host_tests
    tests/test_host.cpp
    src/hub_config.cpp
    src/hub_coordinator.cpp
    src/secpatch/secpatch.c
    src/unified_hooks.c
    src/xboxinput/gip_wired.c
    src/compat/xtl_compat.cpp
    src/compat/softfp_ppc.c
    src/usbaudio/settings_ini.cpp
    src/usbaudio/storage_gate.cpp
    src/usbaudio/uac_descriptors.cpp
    src/usbaudio/uac_clock.cpp
    src/xadapter/core/sha256.c
  )
  target_compile_definitions(hub_host_tests PRIVATE HUB_HOST_BUILD=1)
  target_include_directories(hub_host_tests PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/include"
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/usbaudio"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/xadapter"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/xboxinput"
  )
  set_target_properties(hub_host_tests PROPERTIES CXX_STANDARD 11 C_STANDARD 11)
  add_test(NAME hub_host_tests COMMAND hub_host_tests)
endif()
