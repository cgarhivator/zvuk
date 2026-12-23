# SPDX-License-Identifier: GPL-2.0-or-later
# SPDX-FileCopyrightText: 2026 Ivan Arsic
# MinGW cross toolchain: build the Windows binary of Zvuk on a Linux machine.
#
#   cmake -S cpp -B cpp/build-win -DCMAKE_TOOLCHAIN_FILE=cpp/toolchain-mingw.cmake
#
# cpp/winbuild.sh is the supported entry point because it also supplies the SDL2
# pair, which a cross build cannot find on the host; this file only says which
# compiler produces a Windows image and what that implies for searching and
# linking.  The sources, CMakeLists.txt and tests are the same as on Linux.
#
# x86_64 only, like the AppImage: the vendored stretcher is shipped as the SDK's
# windows-x86_64 build (cpp/vendor/win), and that is what the released SDK offers.

set(CMAKE_SYSTEM_NAME Windows)
set(CMAKE_SYSTEM_PROCESSOR x86_64)

set(MINGW_TARGET x86_64-w64-mingw32)

find_program(MINGW_GCC  NAMES ${MINGW_TARGET}-gcc)
find_program(MINGW_GXX  NAMES ${MINGW_TARGET}-g++)
find_program(MINGW_WINDRES NAMES ${MINGW_TARGET}-windres)
if(NOT MINGW_GCC OR NOT MINGW_GXX)
    message(FATAL_ERROR
        "Missing ${MINGW_TARGET}-gcc / ${MINGW_TARGET}-g++.\n"
        "Install the mingw-w64 cross toolchain:\n"
        "  sudo apt install mingw-w64")
endif()

set(CMAKE_C_COMPILER "${MINGW_GCC}")
set(CMAKE_CXX_COMPILER "${MINGW_GXX}")
if(MINGW_WINDRES)
    set(CMAKE_RC_COMPILER "${MINGW_WINDRES}")
endif()

# Cross compiling: look for headers and libraries in the mingw sysroot, never in
# the host's /usr/include, which would quietly hand the Windows build Linux SDL2.
set(CMAKE_FIND_ROOT_PATH "/usr/${MINGW_TARGET}")
set(CMAKE_FIND_ROOT_PATH_MODE_PROGRAM NEVER)
set(CMAKE_FIND_ROOT_PATH_MODE_LIBRARY ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_INCLUDE ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_PACKAGE ONLY)

# Static C runtime and C++ runtime: the shipped executable then needs no
# libgcc_s-1.dll, libstdc++-6.dll or libwinpthread-1.dll, so the only DLLs beside
# zvuk.exe are the three this project redistributes (SDL2, SDL2_ttf, bungee).
#
# -mconsole: zvuk.exe is a console-subsystem image, like the Linux build.  It keeps
# the plain main() entry point (no WinMain, no libSDL2main.a) and the terminal
# output the diagnostics write there.  Double-clicking it therefore opens a console
# window next to the audio window.
set(CMAKE_EXE_LINKER_FLAGS_INIT "-static -static-libgcc -static-libstdc++ -mconsole")
