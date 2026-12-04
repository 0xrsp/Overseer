# Bundled programs (DESIGN.md §11): ripgrep, fd, jq and the embeddable CPython, shipped in <exe dir>\bin and put on
# the agent shell's PATH (bin and bin\python, src/agent/tools_shell.cpp). Pinned versions, SHA-256 checked; the
# downloads are cached in third_party/bin-cache/ (git-ignored), so configure works offline once they are there.
# -DBUNDLE_TOOLS=OFF downloads nothing and ships no bin\ (the agent then uses whatever is on PATH).
#
# Hashes: ripgrep from its .sha256 release file, jq from its sha256sum.txt, CPython from the python.org release page;
# fd publishes no checksum file (the hash is GitHub's asset digest, checked against the download once).
# To bump: change a row, configure, check the publisher's checksum. Licenses: THIRD_PARTY_NOTICES.md.
option(BUNDLE_TOOLS "Download (pinned, SHA-256 checked) and ship rg / fd / jq / embeddable Python in <exe dir>\\bin" ON)
if(NOT BUNDLE_TOOLS)
    return()
endif()

set(ADE_RG_VERSION 16.0.0)
set(ADE_RG_URL https://github.com/BurntSushi/ripgrep/releases/download/${ADE_RG_VERSION}/ripgrep-${ADE_RG_VERSION}-x86_64-pc-windows-msvc.zip)
set(ADE_RG_SHA256 f418ae83e63046a94a7b5f3a44bf3a169f66e689164856ecee02547131c73931)

set(ADE_FD_VERSION 10.5.2)
set(ADE_FD_URL https://github.com/sharkdp/fd/releases/download/v${ADE_FD_VERSION}/fd-v${ADE_FD_VERSION}-x86_64-pc-windows-msvc.zip)
set(ADE_FD_SHA256 7edac75ef96b7e9a01ebb251a21ee86ea365a09adcfb865f1ec3346a906153b6)

set(ADE_JQ_VERSION 1.8.2)
set(ADE_JQ_URL https://github.com/jqlang/jq/releases/download/jq-${ADE_JQ_VERSION}/jq-windows-amd64.exe)
set(ADE_JQ_SHA256 a6fc67fedaf9128a3309a1e2ebb8b986aeccf70122ee46d2cb4849e423f0c627)

set(ADE_PY_VERSION 3.14.10)
set(ADE_PY_URL https://www.python.org/ftp/python/${ADE_PY_VERSION}/python-${ADE_PY_VERSION}-embed-amd64.zip)
set(ADE_PY_SHA256 90905e64a840557d8c1bc4f5b74db3d7ee85e3ffb217611cac1c7813acea4159)

set(ADE_BIN_CACHE ${CMAKE_SOURCE_DIR}/third_party/bin-cache)
set(ADE_BUNDLE_STAGE ${CMAKE_BINARY_DIR}/bundle/bin)

# Puts `url` into the cache (downloaded once, SHA-256 checked) and returns its path in `out`, or "" when it can't be
# downloaded (offline): that program is then left out with a warning. A hash mismatch stops the configure.
function(ade_bundle_fetch url sha out)
    get_filename_component(name "${url}" NAME)
    set(path "${ADE_BIN_CACHE}/${name}")
    if(EXISTS "${path}")
        file(SHA256 "${path}" have)
        if(NOT have STREQUAL sha)
            message(WARNING "bundle: cached ${name} has a different SHA-256; downloading it again")
            file(REMOVE "${path}")
        endif()
    endif()
    if(NOT EXISTS "${path}")
        message(STATUS "bundle: downloading ${url}")
        file(DOWNLOAD "${url}" "${path}.part" TLS_VERIFY ON STATUS st)
        list(GET st 0 code)
        if(NOT code EQUAL 0)
            file(REMOVE "${path}.part")
            message(WARNING "bundle: couldn't download ${name} (${st}); it won't be bundled")
            set(${out} "" PARENT_SCOPE)
            return()
        endif()
        file(SHA256 "${path}.part" have)
        if(NOT have STREQUAL sha)
            file(REMOVE "${path}.part")
            message(FATAL_ERROR "bundle: ${name} has SHA-256 ${have}, expected ${sha}. Not using it.")
        endif()
        file(RENAME "${path}.part" "${path}")
    endif()
    set(${out} "${path}" PARENT_SCOPE)
endfunction()

# Extracts a cached zip once into bin-cache/<dir_name>/ and returns that folder.
function(ade_bundle_extract zip dir_name out)
    set(dir "${ADE_BIN_CACHE}/${dir_name}")
    if(NOT EXISTS "${dir}/.extracted")
        file(REMOVE_RECURSE "${dir}")
        file(ARCHIVE_EXTRACT INPUT "${zip}" DESTINATION "${dir}")
        file(TOUCH "${dir}/.extracted")
    endif()
    set(${out} "${dir}" PARENT_SCOPE)
endfunction()

# The stage is rebuilt on every configure; the post-build step only copies files that differ.
file(REMOVE_RECURSE "${ADE_BUNDLE_STAGE}")
file(MAKE_DIRECTORY "${ADE_BUNDLE_STAGE}/licenses")

ade_bundle_fetch(${ADE_RG_URL} ${ADE_RG_SHA256} rg_zip)
if(rg_zip)
    ade_bundle_extract("${rg_zip}" ripgrep-${ADE_RG_VERSION} rg_dir)
    set(d "${rg_dir}/ripgrep-${ADE_RG_VERSION}-x86_64-pc-windows-msvc")
    file(COPY_FILE "${d}/rg.exe" "${ADE_BUNDLE_STAGE}/rg.exe")
    file(COPY_FILE "${d}/LICENSE-MIT" "${ADE_BUNDLE_STAGE}/licenses/ripgrep-LICENSE-MIT.txt")
    file(COPY_FILE "${d}/UNLICENSE" "${ADE_BUNDLE_STAGE}/licenses/ripgrep-UNLICENSE.txt")
endif()

ade_bundle_fetch(${ADE_FD_URL} ${ADE_FD_SHA256} fd_zip)
if(fd_zip)
    ade_bundle_extract("${fd_zip}" fd-${ADE_FD_VERSION} fd_dir)
    set(d "${fd_dir}/fd-v${ADE_FD_VERSION}-x86_64-pc-windows-msvc")
    file(COPY_FILE "${d}/fd.exe" "${ADE_BUNDLE_STAGE}/fd.exe")
    file(COPY_FILE "${d}/LICENSE-MIT" "${ADE_BUNDLE_STAGE}/licenses/fd-LICENSE-MIT.txt")
    file(COPY_FILE "${d}/LICENSE-APACHE" "${ADE_BUNDLE_STAGE}/licenses/fd-LICENSE-APACHE.txt")
endif()

ade_bundle_fetch(${ADE_JQ_URL} ${ADE_JQ_SHA256} jq_exe)
if(jq_exe)
    file(COPY_FILE "${jq_exe}" "${ADE_BUNDLE_STAGE}/jq.exe")
endif()

# Embeddable CPython in bin\python: stdlib only, isolated. The ._pth keeps sys.path to the stdlib zip + the folder
# and turns isolated mode on (no PYTHON* path variables, no user site; no site-packages folder ships). `import site`
# stays on for exit() / quit() / help() and our sitecustomize.py, which puts back the script's folder as sys.path[0]
# (the ._pth forces safe_path). Extra names, all real copies of python.exe (~100 KB each) rather than shims:
#   python3.exe  `python3` from Git Bash, cmd and other programs' CreateProcess alike.
#   python       (no extension) Git Bash resolves `python` to it before python.exe. On some machines starting any
#                file named python.exe costs 0.1-1 s in CreateProcess (measured here, also for a renamed jq.exe);
#                the other names start in ~40 ms. cmd / native callers still find python.exe.
ade_bundle_fetch(${ADE_PY_URL} ${ADE_PY_SHA256} py_zip)
if(py_zip)
    ade_bundle_extract("${py_zip}" python-${ADE_PY_VERSION} py_dir)
    string(REGEX MATCH "^([0-9]+)\\.([0-9]+)" _ "${ADE_PY_VERSION}")
    set(py_tag "${CMAKE_MATCH_1}${CMAKE_MATCH_2}")
    set(py_stage "${ADE_BUNDLE_STAGE}/python")
    file(COPY "${py_dir}/" DESTINATION "${py_stage}" PATTERN ".extracted" EXCLUDE)
    file(WRITE "${py_stage}/python${py_tag}._pth"
        "python${py_tag}.zip\n.\n# multi-acc-ade: site for exit() / quit() and sitecustomize.py; no site-packages folder ships\nimport site\n")
    file(COPY_FILE "${CMAKE_SOURCE_DIR}/tools/python/sitecustomize.py" "${py_stage}/sitecustomize.py")
    file(COPY_FILE "${py_stage}/python.exe" "${py_stage}/python3.exe")
    file(COPY_FILE "${py_stage}/python.exe" "${py_stage}/python")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${CMAKE_SOURCE_DIR}/tools/python/sitecustomize.py")
endif()

set(versions "")
foreach(row "rg;rg_zip;${ADE_RG_VERSION}" "fd;fd_zip;${ADE_FD_VERSION}" "jq;jq_exe;${ADE_JQ_VERSION}" "python;py_zip;${ADE_PY_VERSION}")
    list(GET row 0 name)
    list(GET row 1 var)
    list(GET row 2 version)
    if(${var})
        string(APPEND versions "${name} ${version}\n")
    endif()
endforeach()
file(WRITE "${ADE_BUNDLE_STAGE}/VERSIONS.txt" "${versions}")

# copy_directory_if_different, not rm + copy: a running ade.exe may have a bundled program open.
add_custom_target(ade_bundle ALL
    COMMAND ${CMAKE_COMMAND} -E copy_directory_if_different "${ADE_BUNDLE_STAGE}" "$<TARGET_FILE_DIR:ade>/bin"
    COMMENT "Copying bundled programs"
    VERBATIM)
add_dependencies(ade ade_bundle)
