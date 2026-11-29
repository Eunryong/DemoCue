find_package(GTest CONFIG REQUIRED)
include(GoogleTest)

add_executable(democued_tests asr_eval_test.cpp dev_bench_test.cpp dev_eval_test.cpp ocr_eval_test.cpp
  report_eval_test.cpp scene_eval_test.cpp)
target_link_libraries(democued_tests PRIVATE democued_dev_bench democued_report_eval democue_test_support GTest::gtest_main)
target_compile_options(democued_tests PRIVATE ${DEMOCUE_WARNINGS})

gtest_discover_tests(democued_tests)
