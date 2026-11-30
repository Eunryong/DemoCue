find_package(GTest CONFIG REQUIRED)
include(GoogleTest)

add_executable(democue_engine_tests
  version_test.cpp
  ocr_engine_test.cpp
  asr_worker_test.cpp
  audio_ring_test.cpp
  frame_queue_test.cpp
  file_audio_source_test.cpp
  group_words_test.cpp
  metrics_test.cpp
  file_video_source_test.cpp
  vision_worker_test.cpp
  session_log_test.cpp
  session_log_queue_test.cpp
  session_log_roundtrip_test.cpp
  state_store_test.cpp
  engine_test.cpp
  ocr_worker_test.cpp
  speech_segmenter_test.cpp)
target_link_libraries(democue_engine_tests PRIVATE democue_engine democue_report democue_test_support GTest::gtest_main)
target_compile_definitions(democue_engine_tests PRIVATE
  DEMOCUE_EXPECTED_VERSION="${PROJECT_VERSION}")
target_compile_options(democue_engine_tests PRIVATE ${DEMOCUE_WARNINGS})

gtest_discover_tests(democue_engine_tests)
