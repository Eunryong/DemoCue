find_package(GTest CONFIG REQUIRED)
include(GoogleTest)

add_executable(democue_compare_tests
  normalize_test.cpp
  numbers_test.cpp
  align_test.cpp)
target_link_libraries(democue_compare_tests PRIVATE democue_compare GTest::gtest_main)
target_compile_options(democue_compare_tests PRIVATE ${DEMOCUE_WARNINGS})

gtest_discover_tests(democue_compare_tests)
