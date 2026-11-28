# Must not link democue_engine: the CLI stays light and the daemon does the heavy work (design.md R-14).
add_executable(democue main.cpp)
target_compile_options(democue PRIVATE ${DEMOCUE_WARNINGS})
