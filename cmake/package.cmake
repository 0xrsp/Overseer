# `package` target: the portable zip dist/Overseer-<version>-win-x64.zip + dist/SHA256SUMS.txt (tools/package.cmake
# lists what goes in). Version: -DADE_VERSION=<x> at configure, else `git describe` when packaging.
#     cmake --build --preset release --target package
set(ADE_VERSION "" CACHE STRING "Version in the package name (empty: git describe)")
add_custom_target(package
    COMMAND ${CMAKE_COMMAND} "-DEXE_DIR=$<TARGET_FILE_DIR:ade>" "-DSRC_DIR=${CMAKE_SOURCE_DIR}"
        "-DOUT_DIR=${CMAKE_SOURCE_DIR}/dist" "-DVERSION=${ADE_VERSION}"
        "-DEXTUPDATE_MANIFEST_SCRIPT=${EXTUPDATE_MANIFEST_SCRIPT}" -P "${CMAKE_SOURCE_DIR}/tools/package.cmake"
    COMMENT "Packaging dist/Overseer-*-win-x64.zip and dist/SHA256SUMS.txt"
    VERBATIM)
add_dependencies(package ade ade_exe cef_runtime)
