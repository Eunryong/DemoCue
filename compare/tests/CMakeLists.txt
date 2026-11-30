find_package(GTest CONFIG REQUIRED)
include(GoogleTest)

add_executable(democue_compare_tests
  normalize_test.cpp
  numbers_test.cpp
  align_test.cpp
  screen_test.cpp
  screen_view_test.cpp
  terms_test.cpp
  sync_test.cpp
  analyze_test.cpp
  intent_test.cpp
  consistency_test.cpp
  session_dir_test.cpp
  report_json_test.cpp
  report_reply_test.cpp)
# The heuristics behind analyze() (subtitles, terms, lists) are tested directly through the
# private headers; no other target can include compare/src.
target_include_directories(democue_compare_tests PRIVATE ../src)
target_link_libraries(democue_compare_tests PRIVATE
  democue_report nlohmann_json::nlohmann_json democue_test_schema GTest::gtest_main)
target_compile_definitions(democue_compare_tests PRIVATE
  DEMOCUE_FIXTURES="${CMAKE_CURRENT_SOURCE_DIR}/fixtures")
target_compile_options(democue_compare_tests PRIVATE ${DEMOCUE_WARNINGS})

gtest_discover_tests(democue_compare_tests)
