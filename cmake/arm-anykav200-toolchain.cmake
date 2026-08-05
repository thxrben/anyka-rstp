# Cross-compilation toolchain file for the Tuya/Anyka AK3918EV331 camera.
#
# Requires the ricardojlrufino/arm-anykav200-crosstool toolchain, unpacked.
# The toolchain's own gcc/g++ are 32-bit x86 binaries - on a 64-bit-only
# Linux host you need multilib/32-bit runtime support installed, or they
# won't execute at all.
#
# Usage:
#   cmake -S . -B build \
#     -DCMAKE_TOOLCHAIN_FILE=cmake/arm-anykav200-toolchain.cmake \
#     -DANYKA_TOOLCHAIN_ROOT=/path/to/arm-anykav200-crosstool/arm-anykav200-crosstool

if(NOT DEFINED ANYKA_TOOLCHAIN_ROOT)
    set(ANYKA_TOOLCHAIN_ROOT "$ENV{ANYKA_TOOLCHAIN_ROOT}")
endif()
if(NOT ANYKA_TOOLCHAIN_ROOT)
    message(FATAL_ERROR
        "ANYKA_TOOLCHAIN_ROOT is not set. Pass -DANYKA_TOOLCHAIN_ROOT=... "
        "pointing at the unpacked arm-anykav200-crosstool/arm-anykav200-crosstool "
        "directory (the one containing usr/bin, usr/lib, ...).")
endif()

set(CMAKE_SYSTEM_NAME Linux)
set(CMAKE_SYSTEM_PROCESSOR arm)

set(_toolchain_bin "${ANYKA_TOOLCHAIN_ROOT}/usr/bin")
set(_toolchain_lib "${ANYKA_TOOLCHAIN_ROOT}/usr/lib")
set(_triplet arm-anykav200-linux-uclibcgnueabi)

set(CMAKE_C_COMPILER "${_toolchain_bin}/${_triplet}-gcc")
set(CMAKE_CXX_COMPILER "${_toolchain_bin}/${_triplet}-g++")
set(CMAKE_AR "${_toolchain_bin}/${_triplet}-ar" CACHE FILEPATH "")
set(CMAKE_RANLIB "${_toolchain_bin}/${_triplet}-ranlib" CACHE FILEPATH "")

set(CMAKE_FIND_ROOT_PATH "${ANYKA_TOOLCHAIN_ROOT}/usr/${_triplet}/sysroot")
set(CMAKE_FIND_ROOT_PATH_MODE_PROGRAM NEVER)
set(CMAKE_FIND_ROOT_PATH_MODE_LIBRARY ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_INCLUDE ONLY)

# The toolchain's gcc/g++ frontends are 32-bit x86 binaries and need their
# own bundled libmpc/libmpfr/libgmp at runtime (not the host's) - callers
# building on the command line must also export:
#   LD_LIBRARY_PATH=${ANYKA_TOOLCHAIN_ROOT}/usr/lib:$LD_LIBRARY_PATH
# CMake invokes the compiler directly (not through a login shell), so we
# bake it into a wrapper-free env hint here for documentation; if `cmake
# --build` fails with "cc1: error while loading shared libraries", export
# that LD_LIBRARY_PATH before invoking cmake/make yourself.
set(ENV{LD_LIBRARY_PATH} "${_toolchain_lib}:$ENV{LD_LIBRARY_PATH}")
