cmake_minimum_required(VERSION 3.16)

# This project is built inside the vitasdk Docker image (see scripts/build.sh).
if(NOT DEFINED CMAKE_TOOLCHAIN_FILE)
  if(DEFINED ENV{VITASDK})
    set(CMAKE_TOOLCHAIN_FILE "$ENV{VITASDK}/share/vita.toolchain.cmake"
        CACHE PATH "toolchain file")
  else()
    message(FATAL_ERROR "VITASDK is not set. Build with ./scripts/build.sh")
  endif()
endif()

project(shadowfight2 C CXX)
include("$ENV{VITASDK}/share/vita.cmake" REQUIRED)

set(VITA_APP_NAME  "Supercow")
set(VITA_TITLEID   "SPCW00001")
set(VITA_VERSION "01.04")

# --- tunables --------------------------------------------------------------
# Where the game sends its live UDP log. Passed in by scripts/build.sh so the
# PC's IP can change without editing sources.
set(SF_LOG_HOST "255.255.255.255" CACHE STRING "PC IP that receives debug logs")
set(SF_LOG_PORT "18194"         CACHE STRING "UDP port for debug logs")
option(SF_LOG_UDP "Mirror debug output to UDP" OFF)
option(SF_VERBOSE_LOG "Compile in per-frame LOGV() output" OFF)
option(SF_RELEASE "Public build without loader logs, UDP logging or frame profiling" OFF)

set(CMAKE_C_STANDARD 99)
add_compile_options(
  -Wall -Wextra -Wno-unused-parameter
  -fno-strict-aliasing
  -mtune=cortex-a9 -mfpu=neon
)
# -g keeps the DWARF needed to symbolise psp2core dumps. It never reaches the
# Vita: vita-elf-create strips before packaging.
add_compile_options(-O2 -DNDEBUG)

add_compile_definitions(
  SF_LOG_HOST="${SF_LOG_HOST}"
  SF_LOG_PORT=${SF_LOG_PORT}
)
if(SF_LOG_UDP AND NOT SF_RELEASE)
  add_compile_definitions(SF_LOG_UDP=1)
endif()
if(SF_VERBOSE_LOG)
  add_compile_definitions(SF_VERBOSE_LOG=1)
endif()
if(SF_RELEASE)
  add_compile_definitions(SF_RELEASE=1)
endif()

include_directories(src)

enable_language(ASM)

file(GLOB_RECURSE SF_SOURCES
  ${CMAKE_SOURCE_DIR}/src/*.c
  ${CMAKE_SOURCE_DIR}/src/*.cpp
  ${CMAKE_SOURCE_DIR}/src/*.S
)

add_executable(${PROJECT_NAME} ${SF_SOURCES})

# ui_assets.S .incbin's the PNGs; CMake's dependency scan does not see
# them, so an edited image would otherwise keep shipping the old one.
file(GLOB SF_UI_ASSETS ${CMAKE_SOURCE_DIR}/src/assets/*.png)
set_source_files_properties(${CMAKE_SOURCE_DIR}/src/s3e/ui_assets.S
  PROPERTIES OBJECT_DEPENDS "${SF_UI_ASSETS}")

# FluxGL ships a C++ shader translator, so the final link must go through
# the C++ driver even though the loader is C.
set_target_properties(${PROJECT_NAME} PROPERTIES LINKER_LANGUAGE CXX)

# vita-elf-create appends SCE module and import tables to the first LOAD
# segment. Reserve 16 KiB before the Vita linker aligns the writable one.
target_link_options(${PROJECT_NAME} PRIVATE "-Wl,--defsym=__sce_headroom=0x4000")

# FluxGL keeps the upstream header and archive names. Use only the
# explicitly built archive, even when a separate vitaGL is in VitaSDK.
set(SC_FLUXGL_DIR "" CACHE PATH "Path to a built FluxGL source tree")
if(NOT SC_FLUXGL_DIR)
  set(SC_FLUXGL_DIR "${CMAKE_SOURCE_DIR}/build-flux-deps/FluxGL")
endif()
if(NOT EXISTS "${SC_FLUXGL_DIR}/libvitaGL.a" OR NOT EXISTS "${SC_FLUXGL_DIR}/source/vitaGL.h")
  message(FATAL_ERROR "Run bash scripts/prepare_fluxgl.sh before configuring Supercow")
endif()
file(STRINGS "${SC_FLUXGL_DIR}/source/vitaGL.h" SC_FLUX_API REGEX "vglApplyProfile")
if(NOT SC_FLUX_API)
  message(FATAL_ERROR "Missing FluxGL profile API in ${SC_FLUXGL_DIR}")
endif()
add_library(FluxGL STATIC IMPORTED)
set_target_properties(FluxGL PROPERTIES IMPORTED_LOCATION "${SC_FLUXGL_DIR}/libvitaGL.a")
target_include_directories(${PROJECT_NAME} BEFORE PRIVATE "${SC_FLUXGL_DIR}/source")
message(STATUS "Supercow renderer: FluxGL (${SC_FLUXGL_DIR})")

target_link_libraries(${PROJECT_NAME}
  FluxGL
  vitashark
  SceShaccCgExt
  mathneon
  taihen_stub
  kubridge_stub_weak
  SceShaccCg_stub
  z
  lzma
  m
  pthread
  SceSysmem_stub
  SceGxm_stub
  SceDisplay_stub
  SceSysmodule_stub
  SceCtrl_stub
  SceTouch_stub
  SceMotion_stub
  SceAudio_stub
  SceCommonDialog_stub
  SceKernelDmacMgr_stub
  SceAppMgr_stub
  SceAppUtil_stub
  ScePower_stub
  SceNet_stub
  SceNetCtl_stub
  SceIme_stub
  SceVshBridge_stub
)

vita_create_self(eboot.bin ${PROJECT_NAME} UNSAFE)

# ATTRIBUTE2=12 unlocks the extended memory budget. The 200 MB newlib heap
# (src/main.c) plus the game image and FluxGL's pools do not fit in the
# default one: newlib's heap block fails and the app exits at boot.
set(VITA_MKSFOEX_FLAGS "${VITA_MKSFOEX_FLAGS} -d ATTRIBUTE2=12")

vita_create_vpk(Supercow.vpk ${VITA_TITLEID} eboot.bin
  VERSION ${VITA_VERSION}
  NAME ${VITA_APP_NAME}
  FILE ${CMAKE_SOURCE_DIR}/sce_sys/icon0.png                     sce_sys/icon0.png
  FILE ${CMAKE_SOURCE_DIR}/sce_sys/livearea/contents/bg.png      sce_sys/livearea/contents/bg.png
  FILE ${CMAKE_SOURCE_DIR}/sce_sys/livearea/contents/startup.png sce_sys/livearea/contents/startup.png
  FILE ${CMAKE_SOURCE_DIR}/sce_sys/livearea/contents/template.xml sce_sys/livearea/contents/template.xml
  FILE ${CMAKE_SOURCE_DIR}/LICENSE                licenses/LICENSE.txt
  FILE ${CMAKE_SOURCE_DIR}/licenses/README.txt    licenses/README.txt
  FILE ${CMAKE_SOURCE_DIR}/licenses/GPL-3.0.txt   licenses/GPL-3.0.txt
  FILE ${CMAKE_SOURCE_DIR}/licenses/LGPL-3.0.txt  licenses/LGPL-3.0.txt
  FILE ${CMAKE_SOURCE_DIR}/licenses/LGPL-2.1.txt  licenses/LGPL-2.1.txt
  FILE "${SC_FLUXGL_DIR}/CREDITS.md"                licenses/FluxGL/CREDITS.md
  FILE "${SC_FLUXGL_DIR}/COPYING"                   licenses/FluxGL/COPYING
  FILE "${SC_FLUXGL_DIR}/COPYING.LESSER"            licenses/FluxGL/COPYING.LESSER
  FILE "${SC_FLUXGL_DIR}/VITARENDER-UNLICENSE.txt"  licenses/FluxGL/VITARENDER-UNLICENSE.txt
  FILE ${CMAKE_SOURCE_DIR}/licenses/math-neon.txt licenses/math-neon.txt
)

set_source_files_properties(src/s3e/stb_vorbis.c PROPERTIES COMPILE_FLAGS "-Os -DSTB_VORBIS_NO_PUSHDATA_API")
