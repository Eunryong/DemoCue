find_package(GTest CONFIG REQUIRED)
include(GoogleTest)

add_executable(democued_tests asr_eval_test.cpp dev_bench_test.cpp dev_eval_test.cpp main_args_test.cpp
  ocr_eval_test.cpp report_eval_test.cpp scene_eval_test.cpp)
target_link_libraries(democued_tests PRIVATE democued_dev_bench democued_report_eval democue_test_support GTest::gtest_main)
# main_args_test runs the democued executable itself.
add_dependencies(democued_tests democued)
target_compile_definitions(democued_tests PRIVATE DEMOCUED="$<TARGET_FILE:democued>")
target_compile_options(democued_tests PRIVATE ${DEMOCUE_WARNINGS})

gtest_discover_tests(democued_tests)
