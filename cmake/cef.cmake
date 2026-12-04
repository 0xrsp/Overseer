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
# Sandbox: OFF. CEF >= 138 ships no cef_sandbox.lib any more; the Windows sandbox needs the *browser process* exe to
# be CEF's prebuilt bootstrap.exe (renamed) that loads the application as a DLL exporting RunWinMain, and it needs
# the same exe for all subprocesses. ade.exe is a normal exe that must start without CEF (libcef.dll is
# delay-loaded), so web content runs unsandboxed in ade-cef.exe (site isolation still on). See DESIGN.md §8.
#
# Targets: imported `libcef` (libcef.lib, include dir, CEF_API_VERSION), `ade-cef` (subprocess exe), `cef_runtime`
# (copies the runtime files next to ade.exe). `ade` links libcef with /DELAYLOAD:libcef.dll.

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

# Imported libcef (Release only: the minimal distribution has no Debug build; the C API has no CRT coupling).
add_library(libcef SHARED IMPORTED)
set_target_properties(libcef PROPERTIES
    IMPORTED_IMPLIB "${ADE_CEF_ROOT}/Release/libcef.lib"
    IMPORTED_LOCATION "${ADE_CEF_ROOT}/Release/libcef.dll")
target_include_directories(libcef SYSTEM INTERFACE "${ADE_CEF_ROOT}")
target_compile_definitions(libcef INTERFACE CEF_API_VERSION=${ADE_CEF_API_VERSION})

# GUI: libcef.dll is delay-loaded so ade.exe starts (with a "browser unavailable" panel) when the runtime is missing.
target_link_libraries(ade PRIVATE libcef delayimp)
target_link_options(ade PRIVATE /DELAYLOAD:libcef.dll)

# Subprocess exe (renderer, GPU, network, ... processes): cef_execute_process only.
add_executable(ade-cef WIN32 src/cef_helper/cef_helper.cpp src/cef_helper/cef_helper.rc)
target_link_libraries(ade-cef PRIVATE libcef ade_flags ade_warnings)
target_link_options(ade-cef PRIVATE /MANIFEST:NO)
set_source_files_properties(src/cef_helper/cef_helper.rc PROPERTIES OBJECT_DEPENDS
    "${CMAKE_SOURCE_DIR}/src/cef_helper/cef_helper.manifest")
add_dependencies(ade ade-cef)

# Runtime files next to ade.exe (only re-copied when the distribution changes).
set(_cef_rel "${ADE_CEF_ROOT}/Release")
set(_cef_res "${ADE_CEF_ROOT}/Resources")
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
