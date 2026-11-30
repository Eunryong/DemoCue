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

# The model boundary's fakes and generated inputs, shared by the server tests and the fake daemon.
add_library(democued_fakes STATIC fake_engines.cpp)
target_include_directories(democued_fakes PUBLIC . PRIVATE ${PROJECT_SOURCE_DIR}/engine/tests)
target_link_libraries(democued_fakes PUBLIC democued_server PRIVATE opencv_videoio)
target_compile_options(democued_fakes PRIVATE ${DEMOCUE_WARNINGS})

add_executable(democued_server_tests daemon_test.cpp session_test.cpp)
target_link_libraries(democued_server_tests PRIVATE
  democued_fakes democue_test_schema GTest::gtest_main)
target_compile_definitions(democued_server_tests PRIVATE
  DEMOCUE_MODELS_TXT="${PROJECT_SOURCE_DIR}/scripts/models.txt")
target_compile_options(democued_server_tests PRIVATE ${DEMOCUE_WARNINGS})

gtest_discover_tests(democued_server_tests)
