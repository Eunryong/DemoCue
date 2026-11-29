find_package(GTest CONFIG REQUIRED)
include(GoogleTest)

add_executable(democue_compare_tests
  normalize_test.cpp
  numbers_test.cpp
  align_test.cpp
  screen_test.cpp
  terms_test.cpp
  sync_test.cpp
  analyze_test.cpp
  consistency_test.cpp)
# The heuristics behind analyze() (subtitles, terms, lists) are tested directly through the
# private headers; no other target can include compare/src.
target_include_directories(democue_compare_tests PRIVATE ../src)
target_link_libraries(democue_compare_tests PRIVATE democue_compare GTest::gtest_main)
target_compile_options(democue_compare_tests PRIVATE ${DEMOCUE_WARNINGS})

gtest_discover_tests(democue_compare_tests)
