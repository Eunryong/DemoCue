add_library(democue_compare STATIC
  src/normalize.cpp
  src/numbers.cpp
  src/align.cpp
  src/jamo.cpp
  src/screen.cpp
  src/terms.cpp
  src/sync.cpp
  src/dtw.cpp
  src/analyze.cpp
  src/consistency.cpp)
target_include_directories(democue_compare PUBLIC include)
target_link_libraries(democue_compare PUBLIC democue_speech)
target_compile_options(democue_compare PRIVATE ${DEMOCUE_WARNINGS})

add_subdirectory(tests)
