# Post-link check of ade.dll (cmake/cef.cmake, cmake -P): every import besides kernel32 must be delay-loaded.
# CEF's sandboxed subprocesses load ade.dll too; an eager import (user32, gdi32, ...) would be mapped into renderers
# before the sandbox locks them down. Fix: add the dll to ADE_DLL_DELAYLOAD in cmake/cef.cmake.
# Inputs: -DDLL=<ade.dll> -DREADOBJ=<llvm-readobj>.
execute_process(COMMAND "${READOBJ}" --coff-imports "${DLL}" OUTPUT_VARIABLE out RESULT_VARIABLE rc)
if(NOT rc EQUAL 0)
    message(FATAL_ERROR "dll_imports: llvm-readobj failed on ${DLL} (${rc})")
endif()
string(REGEX MATCHALL "(^|\n)Import {[\r\n]+ *Name: [^\r\n]+" eager "${out}")
set(bad "")
foreach(m ${eager})
    string(REGEX REPLACE ".*Name: " "" name "${m}")
    string(TOLOWER "${name}" lower)
    if(NOT lower STREQUAL "kernel32.dll")
        list(APPEND bad "${name}")
    endif()
endforeach()
if(bad)
    file(REMOVE "${DLL}")
    message(FATAL_ERROR "dll_imports: ${DLL} imports ${bad} eagerly; add them to ADE_DLL_DELAYLOAD in cmake/cef.cmake")
endif()
