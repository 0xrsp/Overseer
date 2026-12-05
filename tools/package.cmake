# Builds the portable zip + update manifest (run by the `package` target in cmake/package.cmake, cmake -P):
#   dist/Overseer-<version>-win-x64.zip (the app's name; the repo is multi-acc-ade)  →  Overseer-<version>-win-x64/
#       Overseer.exe (CEF's bootstrap), Overseer.dll, sane-term-broker.exe, the CEF runtime, bin/, skills/, LICENSE,
#       THIRD_PARTY_NOTICES.md, licenses/ (Dear ImGui, Inter, CEF)
#   dist/SHA256SUMS.txt (libextupdate manifest of every file under the staged folder; upload alongside the zip)
# Release signing (later): sign ade.exe, ade.dll and chrome_elf.dll with the same certificate (the bootstrap refuses
# a mix of signed and unsigned), plus libcef.dll and the other dlls. The zip can't carry the LPAC read ACL that
# sandboxes the network service (cmake/cef.cmake); an installer should set it.
# Inputs: -DEXE_DIR=<folder of ade.exe> -DSRC_DIR=<repo> -DOUT_DIR=<dist folder> [-DVERSION=<x>] (default: git describe).
# Only listed files are taken from EXE_DIR (never tests, test fakes, .pdb or CMake files).
foreach(v EXE_DIR SRC_DIR OUT_DIR)
    if(NOT ${v})
        message(FATAL_ERROR "package: -D${v}=... is required")
    endif()
endforeach()
if(NOT EXISTS "${EXE_DIR}/Overseer.exe")
    message(FATAL_ERROR "package: ${EXE_DIR}/Overseer.exe not found (build first)")
endif()

if(NOT VERSION)
    execute_process(COMMAND git -C "${SRC_DIR}" describe --tags --always --dirty
        OUTPUT_VARIABLE VERSION OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET RESULT_VARIABLE rc)
    if(NOT rc EQUAL 0 OR NOT VERSION)
        set(VERSION dev)
    endif()
endif()
string(REGEX REPLACE "^v" "" VERSION "${VERSION}")
string(REGEX REPLACE "[^A-Za-z0-9._+-]" "_" VERSION "${VERSION}")

set(name Overseer-${VERSION}-win-x64)
set(stage "${OUT_DIR}/${name}")
file(REMOVE_RECURSE "${stage}")
file(REMOVE "${OUT_DIR}/${name}.zip" "${OUT_DIR}/SHA256SUMS.txt")
file(MAKE_DIRECTORY "${stage}/licenses")

# ade.exe is CEF's bootstrap and loads ade.dll; it can't start without chrome_elf.dll. The other CEF files were
# copied next to them by cmake/cef.cmake (without libcef.dll the app runs with "browser unavailable").
foreach(f Overseer.dll sane-term-broker.exe chrome_elf.dll libcef.dll icudtl.dat resources.pak v8_context_snapshot.bin)
    if(NOT EXISTS "${EXE_DIR}/${f}")
        message(FATAL_ERROR "package: ${EXE_DIR}/${f} not found (build first)")
    endif()
endforeach()
file(COPY "${EXE_DIR}/Overseer.exe" DESTINATION "${stage}")
# The terminal's elevated helper for admin tabs (cmake/sane_term.cmake).
file(COPY "${EXE_DIR}/sane-term-broker.exe" DESTINATION "${stage}")
# Overseer.dll + the CEF dlls and data files (a stale ade.dll from older builds is skipped below).
file(GLOB cef_files "${EXE_DIR}/*.dll" "${EXE_DIR}/*.pak" "${EXE_DIR}/*.dat" "${EXE_DIR}/*.bin"
    "${EXE_DIR}/vk_swiftshader_icd.json")
list(FILTER cef_files EXCLUDE REGEX "/ade\\.dll$")
file(COPY ${cef_files} DESTINATION "${stage}")
if(IS_DIRECTORY "${EXE_DIR}/locales")
    file(COPY "${EXE_DIR}/locales" DESTINATION "${stage}")
endif()
file(GLOB cef_license "${SRC_DIR}/third_party/cef/*/LICENSE.txt" "${SRC_DIR}/third_party/cef/LICENSE.txt")
if(cef_license)
    list(GET cef_license 0 cef_license)
    file(COPY_FILE "${cef_license}" "${stage}/licenses/CEF-LICENSE.txt")
endif()
foreach(d bin skills)
    if(IS_DIRECTORY "${EXE_DIR}/${d}")
        file(COPY "${EXE_DIR}/${d}" DESTINATION "${stage}" PATTERN "__pycache__" EXCLUDE PATTERN "*.pyc" EXCLUDE)
    endif()
endforeach()

foreach(f LICENSE LICENSE.txt LICENSE.md THIRD_PARTY_NOTICES.md)
    if(EXISTS "${SRC_DIR}/${f}")
        file(COPY "${SRC_DIR}/${f}" DESTINATION "${stage}")
    endif()
endforeach()
if(EXISTS "${SRC_DIR}/third_party/imgui/LICENSE.txt")
    file(COPY_FILE "${SRC_DIR}/third_party/imgui/LICENSE.txt" "${stage}/licenses/imgui-LICENSE.txt")
endif()
if(EXISTS "${SRC_DIR}/third_party/inter/LICENSE.txt")
    file(COPY_FILE "${SRC_DIR}/third_party/inter/LICENSE.txt" "${stage}/licenses/Inter-OFL.txt")
endif()

if(NOT EXTUPDATE_MANIFEST_SCRIPT)
    set(EXTUPDATE_MANIFEST_SCRIPT "${SRC_DIR}/third_party/libextupdate/cmake/extupdate_manifest.cmake")
endif()
if(NOT EXISTS "${EXTUPDATE_MANIFEST_SCRIPT}")
    message(FATAL_ERROR "package: ${EXTUPDATE_MANIFEST_SCRIPT} not found")
endif()
execute_process(COMMAND "${CMAKE_COMMAND}" "-DDIR=${stage}" "-DOUT=${OUT_DIR}/SHA256SUMS.txt" -P "${EXTUPDATE_MANIFEST_SCRIPT}"
    RESULT_VARIABLE rc)
if(NOT rc EQUAL 0)
    message(FATAL_ERROR "package: SHA256SUMS.txt failed (${rc})")
endif()

execute_process(COMMAND "${CMAKE_COMMAND}" -E tar cf "${name}.zip" --format=zip "${name}"
    WORKING_DIRECTORY "${OUT_DIR}" RESULT_VARIABLE rc)
if(NOT rc EQUAL 0)
    message(FATAL_ERROR "package: zip failed (${rc})")
endif()
file(REMOVE_RECURSE "${stage}")
file(SIZE "${OUT_DIR}/${name}.zip" size)
math(EXPR mb "${size} / 1048576")
message(STATUS "package: ${OUT_DIR}/${name}.zip (${mb} MB)")
