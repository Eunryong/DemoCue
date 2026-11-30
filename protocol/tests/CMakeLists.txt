find_package(GTest CONFIG REQUIRED)
include(GoogleTest)

add_executable(democue_protocol_tests
  commands_test.cpp envelope_test.cpp framing_test.cpp request_test.cpp runtime_test.cpp
  time_test.cpp values_test.cpp)
# values_test checks the validator's rules through the private values.h.
target_include_directories(democue_protocol_tests PRIVATE ../src)
target_link_libraries(democue_protocol_tests PRIVATE
  democue_protocol democue_test_schema GTest::gtest_main)
target_compile_definitions(democue_protocol_tests PRIVATE
  DEMOCUE_EXPECTED_VERSION="${PROJECT_VERSION}")
target_compile_options(democue_protocol_tests PRIVATE ${DEMOCUE_WARNINGS})

gtest_discover_tests(democue_protocol_tests)
