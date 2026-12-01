find_package(GTest CONFIG REQUIRED)
include(GoogleTest)

add_executable(democued_tests asr_eval_test.cpp dev_bench_test.cpp dev_eval_test.cpp dev_nouns_test.cpp
  dev_p4_test.cpp main_args_test.cpp ocr_eval_test.cpp report_eval_test.cpp scene_eval_test.cpp)
target_link_libraries(democued_tests PRIVATE
  democued_dev_bench democued_dev_nouns democued_dev_p4 democued_report_eval democue_test_support
  nlohmann_json::nlohmann_json GTest::gtest_main)
# main_args_test runs the democued executable itself.
add_dependencies(democued_tests democued)
target_compile_definitions(democued_tests PRIVATE DEMOCUED="$<TARGET_FILE:democued>")
target_compile_options(democued_tests PRIVATE ${DEMOCUE_WARNINGS})

gtest_discover_tests(democued_tests)

# The model boundary's fakes and generated inputs, shared by the server tests and the fake daemon.
add_library(democued_fakes STATIC fake_engines.cpp)
target_include_directories(democued_fakes PUBLIC . PRIVATE ${PROJECT_SOURCE_DIR}/src/engine/tests)
target_link_libraries(democued_fakes PUBLIC democued_server PRIVATE democue_test_support opencv_videoio)
target_compile_options(democued_fakes PRIVATE ${DEMOCUE_WARNINGS})

# democued's server with the fake engines, as fake-bin/democued beside a copy of democue: the
# end-to-end tests run the real CLI against a model-free daemon without any environment override.
# The copy is its own rule so it follows every rebuild of democue.
set(DEMOCUE_FAKE_BIN ${CMAKE_BINARY_DIR}/fake-bin)
add_executable(fake_democued fake_democued.cpp)
target_link_libraries(fake_democued PRIVATE democued_fakes)
set_target_properties(fake_democued PROPERTIES
  OUTPUT_NAME democued RUNTIME_OUTPUT_DIRECTORY ${DEMOCUE_FAKE_BIN})
target_compile_options(fake_democued PRIVATE ${DEMOCUE_WARNINGS})
add_custom_command(OUTPUT ${DEMOCUE_FAKE_BIN}/democue
  COMMAND ${CMAKE_COMMAND} -E copy $<TARGET_FILE:democue> ${DEMOCUE_FAKE_BIN}/democue
  DEPENDS democue)
add_custom_target(fake_democue ALL DEPENDS ${DEMOCUE_FAKE_BIN}/democue)

add_executable(democued_server_tests
  analyze_test.cpp check_test.cpp daemon_test.cpp observe_test.cpp server_test.cpp session_test.cpp
  waits_test.cpp)
target_include_directories(democued_server_tests PRIVATE ${PROJECT_SOURCE_DIR}/src/engine/tests)
target_link_libraries(democued_server_tests PRIVATE
  democued_fakes democue_test_schema GTest::gtest_main)
target_compile_definitions(democued_server_tests PRIVATE
  DEMOCUE_MODELS_TXT="${PROJECT_SOURCE_DIR}/scripts/models.txt")
target_compile_options(democued_server_tests PRIVATE ${DEMOCUE_WARNINGS})

gtest_discover_tests(democued_server_tests)

add_executable(democued_e2e_tests analyze_e2e_test.cpp e2e_test.cpp)
# analyze_e2e_test reuses the CLI tests' CliTest fixture on the fake-bin democue.
target_include_directories(democued_e2e_tests PRIVATE ${PROJECT_SOURCE_DIR}/src/cli/tests)
target_link_libraries(democued_e2e_tests PRIVATE
  democued_fakes democue_test_schema GTest::gtest_main)
add_dependencies(democued_e2e_tests fake_democued fake_democue)
target_compile_definitions(democued_e2e_tests PRIVATE
  DEMOCUE_FAKE_BIN="${DEMOCUE_FAKE_BIN}" DEMOCUE="${DEMOCUE_FAKE_BIN}/democue")
target_compile_options(democued_e2e_tests PRIVATE ${DEMOCUE_WARNINGS})

gtest_discover_tests(democued_e2e_tests)
