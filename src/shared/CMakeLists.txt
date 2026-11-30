# Wire names and constants that more than one module spells. std only, so the CLI can link it and
# stay light (design.md R-14).
add_library(democue_shared INTERFACE)
target_include_directories(democue_shared INTERFACE include)
