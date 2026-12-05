cmake_minimum_required(VERSION 3.29)
project(multi-acc-ade LANGUAGES C CXX RC)

if(NOT CMAKE_CXX_COMPILER_ID STREQUAL "Clang" OR NOT CMAKE_CXX_COMPILER_FRONTEND_VARIANT STREQUAL "MSVC")
    message(FATAL_ERROR "Build with clang-cl (see CMakePresets.json)")
endif()

set(CMAKE_C_STANDARD 11)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
set(CMAKE_CXX_SCAN_FOR_MODULES OFF)
string(REPLACE "/EHsc" "" CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS}")

# Common flags for all our targets (baseline x86-64-v2, the Windows 11 24H2 floor).
add_library(ade_flags INTERFACE)
target_compile_options(ade_flags INTERFACE /EHs-c- /GR- /clang:-march=x86-64-v2 /clang:-mtune=generic /utf-8 /Zc:__cplusplus)
# Control Flow Guard: indirect calls checked (CEF's bootstrap exe enables CFG for the process, so ade.dll's count).
target_compile_options(ade_flags INTERFACE /guard:cf)
target_link_options(ade_flags INTERFACE /guard:cf)
target_compile_definitions(ade_flags INTERFACE
    _HAS_EXCEPTIONS=0 WIN32_LEAN_AND_MEAN NOMINMAX UNICODE _UNICODE _CRT_SECURE_NO_WARNINGS)

add_library(ade_warnings INTERFACE)
target_compile_options(ade_warnings INTERFACE /W4 -Wno-missing-field-initializers -Wno-unused-parameter)

# Dear ImGui, docking branch (vendored, warnings off). 32-bit ImWchar: any Unicode scalar can be a glyph.
set(IMGUI_DIR ${CMAKE_SOURCE_DIR}/third_party/imgui)
add_library(imgui STATIC
    ${IMGUI_DIR}/imgui.cpp
    ${IMGUI_DIR}/imgui_draw.cpp
    ${IMGUI_DIR}/imgui_tables.cpp
    ${IMGUI_DIR}/imgui_widgets.cpp
    ${IMGUI_DIR}/backends/imgui_impl_win32.cpp
    ${IMGUI_DIR}/backends/imgui_impl_dx11.cpp)
target_include_directories(imgui SYSTEM PUBLIC ${IMGUI_DIR} ${IMGUI_DIR}/backends)
target_compile_definitions(imgui PUBLIC IMGUI_DISABLE_OBSOLETE_FUNCTIONS IMGUI_DISABLE_DEMO_WINDOWS IMGUI_USE_WCHAR32)
target_compile_options(imgui PRIVATE /W0)
target_link_libraries(imgui PRIVATE ade_flags)

# libzcomms (git submodule): the shared code of the Win32 / ImGui apps. After the imgui target, so zc_ui uses ours.
# Linked per area: ADE keeps its own json, proc, net and MCP server for now (docs/PLAN.md). The terminal is
# sane-win-term's library (cmake/sane_term.cmake).
add_subdirectory(third_party/libzcomms EXCLUDE_FROM_ALL)

# libextupdate (git submodule): self-update from GitHub releases (reuses libzcomms above; GUI target only).
add_subdirectory(third_party/libextupdate EXCLUDE_FROM_ALL)

# Core: everything that isn't UI (shared by the GUI and the tests). One directory per area (DESIGN.md §3), picked
# up by glob so parallel work on different areas never touches this file. Missing directories are fine.
set(ADE_CORE_DIRS core net llm agent acp mcp browser acct project shell config text)
set(ADE_CORE_GLOBS "")
foreach(dir ${ADE_CORE_DIRS})
    list(APPEND ADE_CORE_GLOBS src/${dir}/*.cpp src/${dir}/*.c)
endforeach()
file(GLOB ADE_CORE_SRC CONFIGURE_DEPENDS ${ADE_CORE_GLOBS})
add_library(ade_core STATIC ${ADE_CORE_SRC})
target_include_directories(ade_core PUBLIC src)
target_link_libraries(ade_core PUBLIC ade_flags zc_core zc_text zc_fs zc_os zc_net PRIVATE ade_warnings)
target_link_libraries(ade_core PUBLIC advapi32 shell32 ole32 winhttp bcrypt crypt32 ws2_32 shlwapi)
# Self-registering rows (provider adapters, tools, ...) live in objects nothing references by name: keep them.
target_link_options(ade_core INTERFACE "/WHOLEARCHIVE:$<TARGET_FILE:ade_core>")

# .rc files aren't dependency-scanned: rebuild when the embedded files change.
set_source_files_properties(src/app/gui.rc PROPERTIES OBJECT_DEPENDS
    "${CMAKE_SOURCE_DIR}/src/app/app.manifest;${CMAKE_SOURCE_DIR}/src/app/overseer.ico;${CMAKE_SOURCE_DIR}/third_party/inter/Inter-Regular.ttf;${CMAKE_SOURCE_DIR}/third_party/inter/Inter-Medium.ttf")

# GUI: every src/app/*.cpp, built as ade.dll. ade.exe is CEF's prebuilt bootstrap (the sandbox), which loads ade.dll
# and calls its RunWinMain in every process: cmake/cef.cmake, DESIGN.md 8.
file(GLOB ADE_GUI_SRC CONFIGURE_DEPENDS src/app/*.cpp)
add_library(ade SHARED ${ADE_GUI_SRC} src/app/gui.rc)
# The product is called Overseer (decision 20): Overseer.exe + Overseer.dll; targets and code keep the "ade" names.
set_target_properties(ade PROPERTIES OUTPUT_NAME Overseer)
target_link_libraries(ade PRIVATE ade_core imgui zc_ui extupdate ade_flags ade_warnings d3d11 dxgi dwmapi comdlg32 shell32 ole32 windowscodecs)
target_link_options(ade PRIVATE /MANIFEST:NO)

# Tests (console runner; links the core only, never the GUI). Fixture files (recorded streams, ...) live in
# tests/data and are found through ADE_TEST_DATA.
file(GLOB ADE_TEST_SRC CONFIGURE_DEPENDS tests/*.cpp)
add_executable(ade-tests ${ADE_TEST_SRC})
target_include_directories(ade-tests PRIVATE tests)
target_link_libraries(ade-tests PRIVATE ade_core ade_flags ade_warnings)
target_compile_definitions(ade-tests PRIVATE ADE_GUI_EXE="$<TARGET_FILE_DIR:ade>/Overseer.exe" ADE_TEST_DATA="${CMAKE_SOURCE_DIR}/tests/data")

# Extra build pieces (CEF, test fakes, bundled tools, ...): one cmake/*.cmake each, so areas don't edit this file.
# Included last: they may attach to the targets above (ade, ade-tests, ade_core).
file(GLOB ADE_EXTRA_CMAKE CONFIGURE_DEPENDS cmake/*.cmake)
foreach(f ${ADE_EXTRA_CMAKE})
    include(${f})
endforeach()
