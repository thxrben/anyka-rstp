cmake_minimum_required(VERSION 3.16)
project(anyka_rtsp_poc LANGUAGES C)

set(CMAKE_C_STANDARD 99)
set(CMAKE_C_STANDARD_REQUIRED ON)

# ---------------------------------------------------------------------------
# SmolRTSP (OpenIPC), pinned to the commit this POC was built/tested against.
# Only H.264 is needed - the other codecs (H265/H266/AV1/JPEG/JPEGXS) are
# disabled to shrink the binary for this embedded target.
# ---------------------------------------------------------------------------
set(SMOLRTSP_WITH_H264 ON CACHE BOOL "" FORCE)
set(SMOLRTSP_WITH_H265 OFF CACHE BOOL "" FORCE)
set(SMOLRTSP_WITH_H266 OFF CACHE BOOL "" FORCE)
set(SMOLRTSP_WITH_AV1 OFF CACHE BOOL "" FORCE)
set(SMOLRTSP_WITH_JPEG OFF CACHE BOOL "" FORCE)
set(SMOLRTSP_WITH_JPEGXS OFF CACHE BOOL "" FORCE)
set(SMOLRTSP_SHARED OFF CACHE BOOL "" FORCE)

include(FetchContent)
FetchContent_Declare(
    smolrtsp
    GIT_REPOSITORY https://github.com/OpenIPC/smolrtsp.git
    GIT_TAG 18c3758b68c6afb5304474f683f9849bc813c695
)
FetchContent_MakeAvailable(smolrtsp)

# ---------------------------------------------------------------------------
# The real Anyka SDK shared libraries this depends on at link+run time. Point
# ANYKA_LIBS_DIR at a directory containing the *.so files copied straight
# from the camera's appfs/lib/ (see ../appfs/lib relative to the tuya/
# checkout this POC folder lives in, or deploy/fetch_libs.sh to copy them
# here automatically).
# ---------------------------------------------------------------------------
if(NOT DEFINED ANYKA_LIBS_DIR)
    set(ANYKA_LIBS_DIR "$ENV{ANYKA_LIBS_DIR}")
endif()
if(NOT ANYKA_LIBS_DIR)
    set(ANYKA_LIBS_DIR "${CMAKE_CURRENT_SOURCE_DIR}/third_party/anyka_libs")
endif()
message(STATUS "Anyka SDK libraries directory: ${ANYKA_LIBS_DIR}")

# The exact 30-library set anyka_ipc itself links against (see
# ../SDK_API_NOTES.md and the link-feasibility test that validated this
# full set resolves cleanly).
set(ANYKA_SDK_LIBS
    app_ats app_osd_ex mpi_mux mpi_demux mpi_osd mpi_venc mpi_aenc mpi_adec
    plat_vi plat_ai plat_ao plat_vpss plat_isp_sdk plat_mem plat_thread
    plat_log plat_common plat_vqe akv_encode akmedia akaudiofilter
    akaudiocodec ak_mrd ak_mt plat_timer plat_dbg plat_osal app_its
    lvhsr app_video
)

add_executable(anyka_rtsp_poc
    src/main.c
    src/anyka_capture.c
    src/anyka_audio.c
    src/anyka_ptz.c
    src/anyka_osd.c
    src/anyka_config.c
    src/rtsp_session.c
    src/media_broadcast.c
    src/onvif_util.c
    src/onvif_server.c
    src/onvif_auth.c
    src/ws_discovery.c
)
target_include_directories(anyka_rtsp_poc PRIVATE src)
target_link_directories(anyka_rtsp_poc PRIVATE "${ANYKA_LIBS_DIR}")
# pthread/rt/dl/m are linked here only so the BUILD can resolve
# pthread_create/clock_gettime/dlopen/sin-etc. symbols against the
# cross-toolchain's stub .so files - deploy/build.sh's patchelf step
# afterwards strips the resulting DT_NEEDED entries for
# libpthread.so.0/librt.so.0/libdl.so.0/libm.so.0 again. See the comment
# in deploy/build.sh for why: those four .so files come from the
# toolchain's own uClibc 0.9.33.2 and can never dynamically load against
# the camera's actual runtime libc (uClibc 1.0.28) - static linking them
# doesn't work either (needs _dl_allocate_static_tls/__libc_setup_tls,
# which only a matching dynamic loader provides). The camera's libc.so.0
# already exports every one of these symbols directly (confirmed via
# readelf, same as anyka_ipc's own NEEDED list - just libc.so.0, no
# separate pthread/rt/dl/m), so once the DT_NEEDED entries pointing at
# the incompatible stubs are gone, the dynamic linker resolves them from
# libc.so.0 like it does for anyka_ipc.
target_link_libraries(anyka_rtsp_poc PRIVATE
    smolrtsp
    ${ANYKA_SDK_LIBS}
    pthread
    rt
    dl
    m
)
target_link_options(anyka_rtsp_poc PRIVATE
    "-Wl,-rpath-link,${ANYKA_LIBS_DIR}"
    # Some Anyka .so files (float/double math, e.g. libakaudiocodec.so) need
    # libgcc helper symbols (like __aeabi_ul2d) visible as DSO-referenceable;
    # the static libgcc.a marks them hidden, which the linker rejects
    # ("referenced by DSO") - use the shared libgcc instead.
    "-shared-libgcc"
)

# ---------------------------------------------------------------------------
# Standalone PTZ diagnostic/test tool - deliberately separate from the main
# server binary (see src/ptz_test.c, src/anyka_ptz.c/.h). Pure libc + Linux
# ioctl on /dev/motorN, no Anyka SDK libraries or SmolRTSP needed.
# ---------------------------------------------------------------------------
add_executable(ptz_test
    src/ptz_test.c
    src/anyka_ptz.c
)
target_include_directories(ptz_test PRIVATE src)
