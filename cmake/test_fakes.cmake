# Test fakes: a scripted stdio MCP server, ACP agent and node.exe (tests/fakes/), built next to ade-tests.exe, which
# finds them beside itself. Never shipped. They only need the JSON reader / writer from the core.
foreach(fake mcp acp node)
    add_executable(ade-fake-${fake} tests/fakes/fake_${fake}.cpp src/core/json.cpp)
    target_include_directories(ade-fake-${fake} PRIVATE src)
    target_link_libraries(ade-fake-${fake} PRIVATE zc_core ade_flags ade_warnings)
    add_dependencies(ade-tests ade-fake-${fake})
endforeach()
