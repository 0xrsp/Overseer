# The terminal panel is sane-win-term as a library (third_party/sane-win-term, git submodule; DESIGN.md decision 49).
# It builds against our `imgui` and libzcomms targets (both exist by now). Its elevated helper for admin tabs,
# sane-term-broker.exe, is built next to Overseer.exe / Overseer.dll.
add_subdirectory(${CMAKE_SOURCE_DIR}/third_party/sane-win-term ${CMAKE_BINARY_DIR}/sane-win-term EXCLUDE_FROM_ALL)
target_link_libraries(ade PRIVATE sane_term)
set_target_properties(sane-term-broker PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR})
add_dependencies(ade sane-term-broker)
