add_library(democue_compare STATIC
  src/normalize.cpp
  src/numbers.cpp
  src/align.cpp
  src/jamo.cpp
  src/screen.cpp
  src/terms.cpp
  src/pictures.cpp
  src/sync.cpp
  src/dtw.cpp
  src/analyze.cpp
  src/status.cpp
  src/lists.cpp
  src/consistency.cpp
  src/screen_view.cpp)
target_include_directories(democue_compare PUBLIC include)
target_link_libraries(democue_compare PUBLIC democue_shared democue_speech)
target_compile_options(democue_compare PRIVATE ${DEMOCUE_WARNINGS})

# Reads a session log directory and writes report.json. The file I/O and JSON stay out of
# democue_compare, which remains pure (CONTRIBUTING.md 4).
add_library(democue_report STATIC src/session_dir.cpp src/report_json.cpp src/check_json.cpp)
target_link_libraries(democue_report
  PUBLIC democue_compare democue_protocol nlohmann_json::nlohmann_json PRIVATE democue_shared)
target_compile_options(democue_report PRIVATE ${DEMOCUE_WARNINGS})

add_subdirectory(tests)
