# SPDX-License-Identifier: GPL-2.0-or-later
# SPDX-FileCopyrightText: 2026 Ivan Arsic
cmake_minimum_required(VERSION 3.16)

# The app name lives in src/appinfo.h (kAppName) and nothing else defines it:
# read it here so the executable name always follows that one line. The target
# name is the lower-cased form, so kAppName = "Zvuk" builds ./zvuk.
file(READ "${CMAKE_CURRENT_SOURCE_DIR}/src/appinfo.h" APPINFO_HEADER)
string(REGEX MATCH "kAppName[^\"]*\"([^\"]+)\"" _appinfo_match "${APPINFO_HEADER}")
if(NOT _appinfo_match)
    message(FATAL_ERROR "Could not read kAppName from src/appinfo.h")
endif()
set(APP_NAME "${CMAKE_MATCH_1}")
string(TOLOWER "${APP_NAME}" APP_TARGET)
message(STATUS "App name: ${APP_NAME} (executable: ${APP_TARGET})")

project(${APP_TARGET}_cpp LANGUAGES CXX)

# C++20, not because our own sources need it but because Bungee's Stream adapter
# includes <span>.
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# Optional: point at a local prefix containing usr/include + usr/lib when the
# system -dev packages are not installed:
#   cmake -B build -DWF_DEPS_PREFIX=/path/to/prefix
#     or  WF_DEPS_PREFIX=/path/to/prefix cmake -B build
#     or  let cpp/build.sh / cpp/deps.sh decide (they read cpp/deps.txt, else a
#         cpp/deps prefix kept in this repository).
# A cpp/deps directory here is picked up even by a plain cmake invocation, so a
# tree that carries its own dependencies configures without arguments.
# Nothing here names a concrete machine path, so the tree builds wherever it is
# placed; without a prefix it uses the system packages.
if(NOT WF_DEPS_PREFIX AND DEFINED ENV{WF_DEPS_PREFIX})
    set(WF_DEPS_PREFIX "$ENV{WF_DEPS_PREFIX}")
endif()
if(NOT WF_DEPS_PREFIX AND IS_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/deps/usr/lib")
    set(WF_DEPS_PREFIX "${CMAKE_CURRENT_SOURCE_DIR}/deps")
endif()
if(WF_DEPS_PREFIX)
    if(NOT IS_DIRECTORY "${WF_DEPS_PREFIX}")
        message(FATAL_ERROR "WF_DEPS_PREFIX='${WF_DEPS_PREFIX}' is not a directory")
    endif()
    # A prefix is the "dpkg -x" layout: usr/include and usr/lib/<arch triplet>.
    # The sub-directories are globbed rather than assumed, so any triplet works.
    file(GLOB _wf_include_dirs "${WF_DEPS_PREFIX}/usr/include/*")
    file(GLOB _wf_lib_dirs "${WF_DEPS_PREFIX}/usr/lib/*")
    list(PREPEND CMAKE_PREFIX_PATH "${WF_DEPS_PREFIX}/usr" ${_wf_lib_dirs})
    list(PREPEND CMAKE_LIBRARY_PATH "${WF_DEPS_PREFIX}/usr/lib" ${_wf_lib_dirs})
    list(PREPEND CMAKE_INCLUDE_PATH "${WF_DEPS_PREFIX}/usr/include" ${_wf_include_dirs})
    message(STATUS "Using dependency prefix ${WF_DEPS_PREFIX}")
endif()

find_path(SDL2_INCLUDE_DIR SDL.h PATH_SUFFIXES SDL2)
# Prefer the shared object: linking the static libSDL2.a would require naming
# every transitive dependency (pulse, X11, ...) on the command line.
find_library(SDL2_LIBRARY NAMES libSDL2.so SDL2 SDL2-2.0)
find_path(SDL2_TTF_INCLUDE_DIR SDL_ttf.h PATH_SUFFIXES SDL2)
find_library(SDL2_TTF_LIBRARY NAMES SDL2_ttf)

# The stretcher is Bungee Basic (Parabola Research, MPL-2.0).  It is vendored in
# cpp/vendor rather than found on the system: the released SDK is a header set
# plus a prebuilt shared object, and shipping that copy is what makes the
# AppImage redistributable.
set(BUNGEE_INCLUDE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/vendor/bungee")
set(BUNGEE_LIBDIR "${CMAKE_CURRENT_SOURCE_DIR}/vendor/lib")
set(BUNGEE_LIBRARY "${BUNGEE_LIBDIR}/libbungee.so")

# The Windows build is the same SDK release for the same target: an import library
# to link against and the DLL that sits next to zvuk.exe.  cpp/winbuild.sh supplies
# the SDL2 pair from the official mingw development archives (see the WIN32 branch
# below); nothing is looked up on a Windows system.
if(WIN32)
    set(BUNGEE_LIBDIR "${CMAKE_CURRENT_SOURCE_DIR}/vendor/win")
    set(BUNGEE_LIBRARY "${BUNGEE_LIBDIR}/bungee.lib")
    set(BUNGEE_DLL "${BUNGEE_LIBDIR}/bungee.dll")
endif()

foreach(var SDL2_INCLUDE_DIR SDL2_LIBRARY SDL2_TTF_INCLUDE_DIR SDL2_TTF_LIBRARY)
    if(NOT ${var})
        if(WIN32)
            # Nothing is searched for on a Windows system: the SDL2 pair comes
            # from the official mingw development archives, so that the shipped
            # zip carries exactly those DLLs and no others.
            message(FATAL_ERROR
                "A Windows build needs ${var} from the SDL2 mingw archives.\n"
                "Build with: sh cpp/winbuild.sh")
        else()
            message(FATAL_ERROR
                "Could not find ${var}.\n"
                "Install the development packages:\n"
                "  sudo apt install libsdl2-dev libsdl2-ttf-dev\n"
                "or build against a local prefix with -DWF_DEPS_PREFIX=<prefix>.")
        endif()
    endif()
endforeach()

foreach(header bungee/Bungee.h bungee/Stream.h)
    if(NOT EXISTS "${BUNGEE_INCLUDE_DIR}/${header}")
        message(FATAL_ERROR
            "Missing vendored Bungee header ${header}.\n"
            "Unpack the Bungee SDK so that cpp/vendor/bungee/bungee/ holds the\n"
            "SDK include/bungee directory (see cpp/vendor/bungee/VERSION.txt).")
    endif()
endforeach()

if(NOT EXISTS "${BUNGEE_LIBRARY}")
    message(FATAL_ERROR
        "Missing vendored Bungee library ${BUNGEE_LIBRARY}.\n"
        "Copy the SDK's linux-x86_64/libbungee.so into cpp/vendor/lib, or its\n"
        "windows-x86_64/bungee.lib and bungee.dll into cpp/vendor/win.")
endif()

# miniaudio dlopen()s libasound at runtime by default; linking it is optional.
find_library(ALSA_LIBRARY asound)

# A Windows build (cpp/winbuild.sh, or any mingw cross toolchain) does not find
# SDL2 on the system: it is handed in from the official mingw development
# archives, so that the shipped zip carries exactly those DLLs and no others.
if(WIN32)
    # mingw import libraries are named lib<name>.dll.a and live in <tree>/lib,
    # while the DLL that actually gets loaded lives in <tree>/bin.  A build script
    # may name each DLL outright (<var>_RUNTIME_DLL); otherwise it is looked for
    # beside the library it belongs to.
    function(zvuk_runtime_dll library explicit_var out_var)
        if(${explicit_var})
            set(${out_var} "${${explicit_var}}" PARENT_SCOPE)
            return()
        endif()
        get_filename_component(lib_name "${library}" NAME)
        get_filename_component(lib_dir "${library}" DIRECTORY)
        string(REGEX REPLACE "^lib(.*)\\.dll\\.a$" "\\1.dll" dll_name "${lib_name}")
        foreach(candidate "${lib_dir}/${dll_name}" "${lib_dir}/../bin/${dll_name}")
            if(EXISTS "${candidate}")
                get_filename_component(found "${candidate}" ABSOLUTE)
                set(${out_var} "${found}" PARENT_SCOPE)
                return()
            endif()
        endforeach()
        message(FATAL_ERROR
            "Could not find the runtime DLL that ${library} imports (${dll_name}).\n"
            "Pass -D${explicit_var}=<path to ${dll_name}>.")
    endfunction()

    zvuk_runtime_dll("${SDL2_LIBRARY}" SDL2_RUNTIME_DLL SDL2_RUNTIME_DLL)
    zvuk_runtime_dll("${SDL2_TTF_LIBRARY}" SDL2_TTF_RUNTIME_DLL SDL2_TTF_RUNTIME_DLL)
    set(WIN_RUNTIME_DLLS
        "${SDL2_RUNTIME_DLL}"
        "${SDL2_TTF_RUNTIME_DLL}"
        "${BUNGEE_DLL}"
    )
endif()

add_executable(${APP_TARGET}
    src/main.cpp
    src/decoder.cpp
    src/waveform.cpp
    src/stretcher.cpp
    src/player.cpp
    src/metronome.cpp
    src/tempo.cpp
    src/settings.cpp
    src/filepicker.cpp
    src/appicon.cpp
    src/ui.cpp
    src/vendor_impl.cpp
)

target_include_directories(${APP_TARGET} PRIVATE
    src
    vendor
    ${SDL2_INCLUDE_DIR}
    ${SDL2_TTF_INCLUDE_DIR}
    ${BUNGEE_INCLUDE_DIR}
)

# minimp3 decodes to float (mp3d_sample_t becomes float) instead of int16, which
# removes a 16-bit quantisation step from a pipeline that works in float32
# throughout.  The definition changes the type every translation unit that
# includes minimp3.h sees, so it must be target-wide, not a #define in one file.
target_compile_definitions(${APP_TARGET} PRIVATE MINIMP3_FLOAT_OUTPUT)

# SDL's SDL_main.h rewrites main() into SDL_main() on Windows and expects
# libSDL2main.a to supply the WinMain() that calls it.  Zvuk keeps the same plain
# main() it uses on Linux (the toolchain links the console subsystem), so the
# rewrite is turned off here.
if(WIN32)
    target_compile_definitions(${APP_TARGET} PRIVATE SDL_MAIN_HANDLED)
endif()

# Some distros (e.g. Ubuntu) put SDL2's real config header in the multiarch
# include dir (usr/include/<triplet>/SDL2); make sure it is available.  The
# sub-directories are globbed, so no triplet is assumed here.
if(WF_DEPS_PREFIX AND NOT WIN32)
    target_include_directories(${APP_TARGET} PRIVATE ${_wf_include_dirs})
endif()

# Windows needs comdlg32 for the open dialog (src/filepicker.cpp); the stretcher
# import library resolves through the DLL staged beside the executable.  There is
# no dl, no pthread and no libasound to link on Windows: mingw provides what the
# sources use through kernel32 and the C++ runtime, and miniaudio loads the
# Windows audio backend at runtime.
if(WIN32)
    target_link_libraries(${APP_TARGET} PRIVATE
        ${SDL2_LIBRARY}
        ${SDL2_TTF_LIBRARY}
        ${BUNGEE_LIBRARY}
        comdlg32
    )
else()
    target_link_libraries(${APP_TARGET} PRIVATE
        ${SDL2_LIBRARY}
        ${SDL2_TTF_LIBRARY}
        ${BUNGEE_LIBRARY}
        dl
        pthread
    )
endif()

if(ALSA_LIBRARY)
    target_link_libraries(${APP_TARGET} PRIVATE ${ALSA_LIBRARY})
endif()

# --- Packaging on Windows ------------------------------------------------------
#
# A Windows PE image has no runpath: Windows searches the directory of the
# executable first for an imported DLL.  So the three DLLs are copied next to
# zvuk.exe, which is also exactly what ends up in the zip (cpp/winbuild.sh).
# Everything below this point is the Linux-side bundling ($ORIGIN runpaths,
# bundle_libs.sh, patchelf) and does not apply here.
if(WIN32)
    add_custom_command(TARGET ${APP_TARGET} POST_BUILD
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different
                ${WIN_RUNTIME_DLLS}
                "$<TARGET_FILE_DIR:${APP_TARGET}>"
        COMMENT "Copying the runtime DLLs next to the executable"
        VERBATIM
    )

    # cmake --install build-win --prefix dist-win  ->  dist-win/bin, self-contained:
    # the DLLs travel with the executable because they are what makes it run on a
    # machine that has nothing installed.
    install(TARGETS ${APP_TARGET} RUNTIME DESTINATION bin)
    install(FILES ${WIN_RUNTIME_DLLS} DESTINATION bin)
    return()
endif()

# Make the binary find those shared libraries at runtime without extra
# LD_LIBRARY_PATH fiddling.
#
# The local prefix usually lives in a private home directory, which *other*
# users on the same machine cannot read; then the absolute runpath is useless
# and the run fails with "libSDL2_ttf-2.0.so.0: cannot open shared object
# file". So the needed libraries are also copied next to the executable
# (build/lib) and looked up through "$ORIGIN/lib" first.
option(WF_BUNDLE_LIBS "Copy prefix-provided shared libraries next to the binary" ON)

# The directory the prefix keeps its shared libraries in ("dpkg -x" puts them in
# usr/lib/<triplet>; bundling only needs the top level, which covers every
# triplet).
set(WF_DEP_LIBDIR "")
if(WF_DEPS_PREFIX)
    set(WF_DEP_LIBDIR "${WF_DEPS_PREFIX}/usr/lib")
endif()

# The build-tree binary may still use the prefix directly, which is handy while
# developing.  The installed copy must not: dist/ carries its own lib/ beside the
# executable, so dist/ keeps working after the prefix is gone, the folder is
# moved, or another user runs it.
set(WF_BUILD_RPATH "$ORIGIN/lib")
set(WF_INSTALL_RPATH "$ORIGIN/../lib")
list(APPEND WF_BUILD_RPATH ${BUNGEE_LIBDIR})
if(WF_DEPS_PREFIX)
    list(APPEND WF_BUILD_RPATH ${_wf_lib_dirs})
endif()

set_target_properties(${APP_TARGET} PROPERTIES
    BUILD_RPATH "${WF_BUILD_RPATH}"
    INSTALL_RPATH "${WF_INSTALL_RPATH}"
)

# The vendored stretcher is not part of the dependency prefix, so bundle_libs.sh
# would never find it there: libbungee.so needs nothing but libstdc++, libm and
# libc, which a target system has.  Copy it into build/lib by hand so that
# "$ORIGIN/lib" resolves it, which is also what carries it into dist/lib and the
# AppImage.
if(WF_BUNDLE_LIBS)
    # build/lib is rebuilt from scratch on every build.  install(DIRECTORY ...)
    # below copies the whole directory, so a leftover library from an older
    # engine would silently ride along into dist/ and the AppImage.
    add_custom_command(TARGET ${APP_TARGET} POST_BUILD
        COMMAND "${CMAKE_COMMAND}" -E rm -rf "$<TARGET_FILE_DIR:${APP_TARGET}>/lib"
        COMMAND "${CMAKE_COMMAND}" -E make_directory "$<TARGET_FILE_DIR:${APP_TARGET}>/lib"
        COMMENT "Clearing build/lib before restaging it"
        VERBATIM
    )

    add_custom_command(TARGET ${APP_TARGET} POST_BUILD
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different
                "${BUNGEE_LIBRARY}"
                "$<TARGET_FILE_DIR:${APP_TARGET}>/lib/libbungee.so"
        COMMENT "Copying the vendored Bungee library into build/lib"
        VERBATIM
    )
endif()

if(WF_BUNDLE_LIBS AND WF_DEP_LIBDIR)
    find_program(SH_EXE sh)

    # A patchelf from the prefix lets bundle_libs.sh give every bundled library a
    # "$ORIGIN" runpath, so the bundled copies resolve each other instead of
    # falling back to system libraries that may not exist elsewhere.
    set(WF_PATCHELF "")
    find_program(WF_PATCHELF_EXE patchelf
        PATHS "${WF_DEPS_PREFIX}/usr/bin" NO_DEFAULT_PATH)
    if(WF_PATCHELF_EXE)
        set(WF_PATCHELF "${WF_PATCHELF_EXE}")
        message(STATUS "Bundled libraries will be given a \$ORIGIN runpath (${WF_PATCHELF})")
    endif()

    if(SH_EXE)
        add_custom_command(TARGET ${APP_TARGET} POST_BUILD
            COMMAND "${SH_EXE}" "${CMAKE_CURRENT_SOURCE_DIR}/bundle_libs.sh"
                    "$<TARGET_FILE:${APP_TARGET}>"
                    "${WF_DEPS_PREFIX}/usr/lib"
                    "$<TARGET_FILE_DIR:${APP_TARGET}>/lib"
                    "${WF_PATCHELF}"
            COMMENT "Bundling local shared libraries into build/lib"
            VERBATIM
        )
    endif()
endif()

# cmake --install build --prefix dist  ->  dist/bin + dist/lib, self-contained.
install(TARGETS ${APP_TARGET} RUNTIME DESTINATION bin)
install(DIRECTORY "${CMAKE_BINARY_DIR}/lib/" DESTINATION lib OPTIONAL)
