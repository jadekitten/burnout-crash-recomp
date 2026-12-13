cmake_minimum_required(VERSION 3.20)
project(BurnoutCrashRecomp CXX C)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

# Recompiler toolchain (XenonRecomp, XenonUtils) with this port's patches.
add_subdirectory(XenonRecomp)

# The recompiled code of both modules (regen.sh writes ppc/exe and ppc/dll).
# Each gets its own library because each has its own ppc_config.h.
file(GLOB BURNOUT_EXE_SOURCES CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/ppc/exe/*.cpp)
file(GLOB BURNOUT_DLL_SOURCES CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/ppc/dll/*.cpp)
if(NOT BURNOUT_EXE_SOURCES OR NOT BURNOUT_DLL_SOURCES)
    message(STATUS "ppc/ is empty: building only the tools. Run regen.sh, then build again.")
    return()
endif()

set(PPC_OPTIONS
    /Z7                       # debug info, so crashes resolve to sub_XXXXXXXX
    /clang:-march=x86-64-v3   # AVX2/FMA
    -Wno-unused-label -Wno-unused-variable -Wno-unused-but-set-variable)

add_library(BurnoutExeLib STATIC ${BURNOUT_EXE_SOURCES})
target_include_directories(BurnoutExeLib PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/ppc/exe
    ${CMAKE_CURRENT_SOURCE_DIR}/XenonRecomp/thirdparty/simde)
target_compile_options(BurnoutExeLib PRIVATE ${PPC_OPTIONS})

add_library(BurnoutDllLib STATIC ${BURNOUT_DLL_SOURCES})
target_include_directories(BurnoutDllLib PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/ppc/dll
    ${CMAKE_CURRENT_SOURCE_DIR}/XenonRecomp/thirdparty/simde)
target_compile_options(BurnoutDllLib PRIVATE ${PPC_OPTIONS})

# The runtime (from the Trials HD port): kernel/XAM/video/audio on Windows.
# Run runtime/gen_stubs.py after adding or removing GUEST_EXPORTs.
file(GLOB BURNOUT_RUNTIME_SOURCES CONFIGURE_DEPENDS
    ${CMAKE_CURRENT_SOURCE_DIR}/runtime/*.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/runtime/generated/*.cpp)
add_executable(BurnoutCrash ${BURNOUT_RUNTIME_SOURCES})
target_include_directories(BurnoutCrash PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/runtime
    ${CMAKE_CURRENT_SOURCE_DIR}/XenonRecomp/thirdparty/TinySHA1)
target_compile_definitions(BurnoutCrash PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
target_compile_options(BurnoutCrash PRIVATE /Z7 /clang:-march=x86-64-v3 -Wno-unused-parameter)
target_link_options(BurnoutCrash PRIVATE /DEBUG)
target_link_libraries(BurnoutCrash PRIVATE BurnoutExeLib BurnoutDllLib XenonUtils xinput dbghelp ole32 onecore d3d12 dxgi dxguid d3dcompiler gdiplus shlwapi winmm)

# FFmpeg (LGPL shared build) for the XMA decoder: thirdparty/ffmpeg (where the installer puts
# it), else the Trials HD port's copy next to this project.
set(FFMPEG_DEFAULT ${CMAKE_CURRENT_SOURCE_DIR}/thirdparty/ffmpeg/ffmpeg-n8.1-latest-win64-lgpl-shared-8.1)
if(NOT EXISTS ${FFMPEG_DEFAULT}/lib/avcodec.lib)
    set(FFMPEG_DEFAULT ${CMAKE_CURRENT_SOURCE_DIR}/../../Trials/recomp/thirdparty/ffmpeg/ffmpeg-n8.1-latest-win64-lgpl-shared-8.1)
endif()
set(FFMPEG_DIR ${FFMPEG_DEFAULT} CACHE PATH "FFmpeg 8.x LGPL shared build (include/, lib/, bin/)")
if(NOT EXISTS ${FFMPEG_DIR}/lib/avcodec.lib)
    message(FATAL_ERROR "FFmpeg not found at ${FFMPEG_DIR}; pass -DFFMPEG_DIR=<folder>.")
endif()
target_include_directories(BurnoutCrash PRIVATE ${FFMPEG_DIR}/include)
target_link_libraries(BurnoutCrash PRIVATE ${FFMPEG_DIR}/lib/avcodec.lib ${FFMPEG_DIR}/lib/avutil.lib)
add_custom_command(TARGET BurnoutCrash POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_if_different ${FFMPEG_DIR}/bin/avcodec-62.dll ${FFMPEG_DIR}/bin/avutil-60.dll
        ${FFMPEG_DIR}/bin/swresample-6.dll $<TARGET_FILE_DIR:BurnoutCrash>)
