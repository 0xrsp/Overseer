# `package` target: the portable zip dist/multi-acc-ade-<version>-win-x64.zip (tools/package.cmake lists what goes
# in). Version: -DADE_VERSION=<x> at configure, else `git describe` when packaging.
#     cmake --build --preset release --target package
set(ADE_VERSION "" CACHE STRING "Version in the package name (empty: git describe)")
add_custom_target(package
    COMMAND ${CMAKE_COMMAND} "-DEXE_DIR=$<TARGET_FILE_DIR:ade>" "-DSRC_DIR=${CMAKE_SOURCE_DIR}"
        "-DOUT_DIR=${CMAKE_SOURCE_DIR}/dist" "-DVERSION=${ADE_VERSION}" -P "${CMAKE_SOURCE_DIR}/tools/package.cmake"
    COMMENT "Packaging dist/multi-acc-ade-*-win-x64.zip"
    VERBATIM)
add_dependencies(package ade)
if(TARGET ade-cef)
    add_dependencies(package ade-cef)
endif()
