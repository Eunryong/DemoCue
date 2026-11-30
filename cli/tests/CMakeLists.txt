find_package(GTest CONFIG REQUIRED)
include(GoogleTest)

add_executable(democue_cli_tests cli_test.cpp report_test.cpp)
target_link_libraries(democue_cli_tests PRIVATE
  democue_protocol democue_test_schema GTest::gtest_main)
# The tests run the democue executable itself.
add_dependencies(democue_cli_tests democue)
target_compile_definitions(democue_cli_tests PRIVATE DEMOCUE="$<TARGET_FILE:democue>")
target_compile_options(democue_cli_tests PRIVATE ${DEMOCUE_WARNINGS})

gtest_discover_tests(democue_cli_tests)
