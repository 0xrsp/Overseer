# Bundled Agent Skills (DESIGN.md §10): skills/ at the repo root is mirrored to <exe dir>\skills on every build, so
# removed or renamed skills don't linger next to ade.exe.
set(ADE_SKILLS_SRC ${CMAKE_SOURCE_DIR}/skills)
add_custom_target(ade_skills ALL
    COMMAND ${CMAKE_COMMAND} -E rm -rf "$<TARGET_FILE_DIR:ade>/skills"
    COMMAND ${CMAKE_COMMAND} -E copy_directory "${ADE_SKILLS_SRC}" "$<TARGET_FILE_DIR:ade>/skills"
    COMMENT "Copying bundled skills"
    VERBATIM)
add_dependencies(ade ade_skills)
