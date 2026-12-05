# CEF (Chromium Embedded Framework), minimal binary distribution, C API only (DESIGN.md §8, decision log 3 + 4).
#
#   Version   158.0.7+g8900448+chromium-158.0.8127.108 (latest windows64 stable, 2026-12-03)
#   Archive   cef_binary_158.0.7+g8900448+chromium-158.0.8127.108_windows64_minimal.tar.bz2 (181219954 bytes)
#   SHA-1     2b5634cb982bdac9463a161e009240fcb2601726   (published in https://cef-builds.spotifycdn.com/index.json)
#   SHA-256   023833365c59078555fc083642083dfdd047213bc91f2fbf54074089bfc3e9af   (of the verified archive)
#
# Downloaded once into third_party/cef/ (git-ignored) and extracted there; configure is offline afterwards. Set
# ADE_CEF_ROOT to use an already extracted distribution elsewhere.
#
# Sandbox: ON. CEF >= 138 ships no cef_sandbox.lib; the Windows sandbox lives in CEF's prebuilt bootstrap.exe
# (https://chromiumembedded.github.io/cef/sandbox_setup). The app is named Overseer: the exe is Overseer.exe and the
# "ade" target builds Overseer.dll (the names below say ade.exe / ade.dll). ade.exe IS that bootstrap: copied from the distribution
# with our manifest + version info (tools/stamp_exe.cpp). It loads ade.dll (its own name with .dll, from its own
# folder) and calls RunWinMain(hinst, cmdline, show, sandbox_info, version_info) in every process: the GUI, the
# `--mcp-bridge` helper and all CEF subprocesses (renderer, GPU, utility), which are ade.exe again with --type=.
#
# Signatures: the bootstrap requires ade.exe, chrome_elf.dll and ade.dll to be either all unsigned (dev builds; the
# distribution ships them unsigned) or all validly signed with the same primary certificate (release: sign all three
# with one certificate after stamping, plus libcef.dll and the other CEF dlls).
#
# Targets: imported `libcef` (libcef.lib, include dir, CEF_API_VERSION), `ade-stamp` (build tool), `ade_exe`
# (ade.exe from bootstrap.exe), `cef_runtime` (copies the runtime files next to ade.exe). `ade` (ade.dll) links
# libcef with /DELAYLOAD and delay-loads every other non-kernel32 dll, checked after each link
# (tools/dll_imports.cmake): CEF subprocesses load ade.dll too and must not map user32 & co. before the sandbox
# locks them down.

set(ADE_CEF_VERSION "158.0.7+g8900448+chromium-158.0.8127.108")
set(ADE_CEF_DIST "cef_binary_${ADE_CEF_VERSION}_windows64_minimal")
set(ADE_CEF_SHA1 "2b5634cb982bdac9463a161e009240fcb2601726")
set(ADE_CEF_SHA256 "023833365c59078555fc083642083dfdd047213bc91f2fbf54074089bfc3e9af")
set(ADE_CEF_API_VERSION 15800)     # CEF_API_VERSION_LAST of this distribution
set(ADE_CEF_ROOT "${CMAKE_SOURCE_DIR}/third_party/cef/${ADE_CEF_DIST}" CACHE PATH "Extracted CEF binary distribution")

if(NOT EXISTS "${ADE_CEF_ROOT}/include/capi/cef_app_capi.h")
    set(_cef_dir "${CMAKE_SOURCE_DIR}/third_party/cef")
    set(_cef_tar "${_cef_dir}/${ADE_CEF_DIST}.tar.bz2")
    file(MAKE_DIRECTORY "${_cef_dir}")
    set(_cef_ok FALSE)
    if(EXISTS "${_cef_tar}")
        file(SHA256 "${_cef_tar}" _cef_have)
        if(_cef_have STREQUAL ADE_CEF_SHA256)
            set(_cef_ok TRUE)
        endif()
    endif()
    if(NOT _cef_ok)
        string(REPLACE "+" "%2B" _cef_url "https://cef-builds.spotifycdn.com/${ADE_CEF_DIST}.tar.bz2")
        message(STATUS "CEF: downloading ${_cef_url} (~180 MB)")
        file(DOWNLOAD "${_cef_url}" "${_cef_tar}.part" TLS_VERIFY ON STATUS _cef_status
             EXPECTED_HASH SHA256=${ADE_CEF_SHA256})
        list(GET _cef_status 0 _cef_code)
        if(NOT _cef_code EQUAL 0)
            file(REMOVE "${_cef_tar}.part")
            message(FATAL_ERROR "CEF download failed (${_cef_status}). Retry online, or set ADE_CEF_ROOT to an extracted ${ADE_CEF_DIST}.")
        endif()
        file(RENAME "${_cef_tar}.part" "${_cef_tar}")
    endif()
    # The published checksum is SHA-1: check it too.
    file(SHA1 "${_cef_tar}" _cef_sha1)
    if(NOT _cef_sha1 STREQUAL ADE_CEF_SHA1)
        file(REMOVE "${_cef_tar}")
        message(FATAL_ERROR "CEF archive SHA-1 mismatch (${_cef_sha1})")
    endif()
    message(STATUS "CEF: extracting into ${_cef_dir}")
    file(ARCHIVE_EXTRACT INPUT "${_cef_tar}" DESTINATION "${_cef_dir}")
    if(NOT EXISTS "${ADE_CEF_ROOT}/include/capi/cef_app_capi.h")
        message(FATAL_ERROR "CEF archive didn't contain ${ADE_CEF_DIST}")
    endif()
    file(REMOVE "${_cef_tar}")
endif()

set(_cef_rel "${ADE_CEF_ROOT}/Release")
set(_cef_res "${ADE_CEF_ROOT}/Resources")
foreach(f bootstrap.exe chrome_elf.dll libcef.dll libcef.lib)
    if(NOT EXISTS "${_cef_rel}/${f}")
        message(FATAL_ERROR "CEF: ${_cef_rel}/${f} is missing. ade.exe is CEF's bootstrap.exe and needs the complete "
            "${ADE_CEF_DIST}: delete third_party/cef/ and configure again (downloads it), or fix ADE_CEF_ROOT.")
    endif()
endforeach()

# Imported libcef (Release only: the minimal distribution has no Debug build; the C API has no CRT coupling).
add_library(libcef SHARED IMPORTED)
set_target_properties(libcef PROPERTIES
    IMPORTED_IMPLIB "${_cef_rel}/libcef.lib"
    IMPORTED_LOCATION "${_cef_rel}/libcef.dll")
target_include_directories(libcef SYSTEM INTERFACE "${ADE_CEF_ROOT}")
target_compile_definitions(libcef INTERFACE CEF_API_VERSION=${ADE_CEF_API_VERSION})

# ade.dll: libcef.dll is delay-loaded, so the GUI starts with a "browser unavailable" panel when it is missing or
# doesn't match (src/app/cef_app.cpp). Everything else besides kernel32 is delay-loaded too (see the top).
set(ADE_DLL_DELAYLOAD libcef user32 gdi32 imm32 advapi32 shell32 ole32 oleaut32 comdlg32 shlwapi d3d11 dxgi dwmapi
    d3dcompiler_47 windowscodecs winhttp bcrypt crypt32 ws2_32 rstrtmgr version)
target_link_libraries(ade PRIVATE libcef delayimp rstrtmgr)
foreach(d ${ADE_DLL_DELAYLOAD})
    target_link_options(ade PRIVATE /DELAYLOAD:${d}.dll)
endforeach()
get_filename_component(_llvm_bin "${CMAKE_CXX_COMPILER}" DIRECTORY)
find_program(ADE_LLVM_READOBJ llvm-readobj HINTS "${_llvm_bin}")
if(ADE_LLVM_READOBJ)
    add_custom_command(TARGET ade POST_BUILD
        COMMAND ${CMAKE_COMMAND} "-DDLL=$<TARGET_FILE:ade>" "-DREADOBJ=${ADE_LLVM_READOBJ}"
            -P "${CMAKE_SOURCE_DIR}/tools/dll_imports.cmake"
        VERBATIM)
else()
    message(WARNING "CEF: llvm-readobj not found; ade.dll's eager imports aren't checked")
endif()

# ade.exe = bootstrap.exe with ade's manifest (app.manifest: UTF-8 code page, long paths, PerMonitorV2) and version
# info, both taken from ade.dll's resources (src/app/gui.rc).
add_executable(ade-stamp tools/stamp_exe.cpp)
target_link_libraries(ade-stamp PRIVATE ade_flags ade_warnings)
# (A stamp file as OUTPUT: CMake reads a dependency on ".../ade.exe" as one on the target `ade`.)
add_custom_command(OUTPUT "${CMAKE_BINARY_DIR}/CMakeFiles/ade_exe.stamp"
    BYPRODUCTS "${CMAKE_BINARY_DIR}/Overseer.exe"
    COMMAND ade-stamp "${_cef_rel}/bootstrap.exe" "$<TARGET_FILE:ade>" "${CMAKE_BINARY_DIR}/Overseer.exe"
    COMMAND ${CMAKE_COMMAND} -E touch "${CMAKE_BINARY_DIR}/CMakeFiles/ade_exe.stamp"
    DEPENDS ade-stamp ade "${_cef_rel}/bootstrap.exe"
    COMMENT "Stamping Overseer.exe (CEF bootstrap)"
    VERBATIM)
add_custom_target(ade_exe ALL DEPENDS "${CMAKE_BINARY_DIR}/CMakeFiles/ade_exe.stamp")

# Runtime files next to ade.exe (only re-copied when the distribution changes).
file(GLOB _cef_bin_files "${_cef_rel}/*.dll" "${_cef_rel}/*.bin" "${_cef_rel}/*.json")
file(GLOB _cef_res_files "${_cef_res}/*.pak" "${_cef_res}/*.dat")
file(GLOB _cef_locale_files "${_cef_res}/locales/*.pak")
set(_cef_out "")
foreach(f ${_cef_bin_files} ${_cef_res_files})
    get_filename_component(n "${f}" NAME)
    list(APPEND _cef_out "${CMAKE_BINARY_DIR}/${n}")
endforeach()
foreach(f ${_cef_locale_files})
    get_filename_component(n "${f}" NAME)
    list(APPEND _cef_out "${CMAKE_BINARY_DIR}/locales/${n}")
endforeach()
add_custom_command(OUTPUT ${_cef_out}
    COMMAND ${CMAKE_COMMAND} -E copy_if_different ${_cef_bin_files} ${_cef_res_files} "${CMAKE_BINARY_DIR}"
    COMMAND ${CMAKE_COMMAND} -E copy_directory_if_different "${_cef_res}/locales" "${CMAKE_BINARY_DIR}/locales"
    DEPENDS ${_cef_bin_files} ${_cef_res_files} ${_cef_locale_files}
    COMMENT "Copying the CEF runtime")
add_custom_target(cef_runtime ALL DEPENDS ${_cef_out})
add_dependencies(ade cef_runtime)

# LPAC sandboxes (network service, some utilities) run as "ALL RESTRICTED APPLICATION PACKAGES" and must be able to
# read the program folder; without this ACE Chromium leaves those processes unsandboxed. Granted once per build tree
# (inherited by everything created in it later), like CEF's SET_LPAC_ACLS. A portable zip loses it (DESIGN.md 8).
if(NOT EXISTS "${CMAKE_BINARY_DIR}/.lpac-acl")
    execute_process(COMMAND icacls "${CMAKE_BINARY_DIR}" /grant "*S-1-15-2-2:(OI)(CI)(RX)" /Q
        RESULT_VARIABLE _acl_rc OUTPUT_QUIET ERROR_VARIABLE _acl_err)
    if(_acl_rc EQUAL 0)
        file(TOUCH "${CMAKE_BINARY_DIR}/.lpac-acl")
    else()
        message(WARNING "CEF: couldn't grant the LPAC read ACL on ${CMAKE_BINARY_DIR} (${_acl_err}); the network "
            "service will run unsandboxed")
    endif()
endif()