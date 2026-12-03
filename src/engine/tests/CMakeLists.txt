find_package(GTest CONFIG REQUIRED)
include(GoogleTest)

add_executable(democue_engine_tests
  version_test.cpp
  ocr_engine_test.cpp
  kiwi_tagger_load_test.cpp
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

# Kiwi's model is 104 MB and fetched by hand (docs/decisions/D-07-kiwi.md), so the tests that load
# it are built only where it is present.
set(DEMOCUE_KIWI_MODEL ${PROJECT_SOURCE_DIR}/models/kiwi)
if(EXISTS ${DEMOCUE_KIWI_MODEL}/cong.mdl)
  add_executable(democue_kiwi_tests kiwi_tagger_test.cpp)
  target_link_libraries(democue_kiwi_tests PRIVATE democue_engine democue_test_support GTest::gtest_main)
  target_compile_definitions(democue_kiwi_tests PRIVATE DEMOCUE_KIWI_MODEL="${DEMOCUE_KIWI_MODEL}")
  target_compile_options(democue_kiwi_tests PRIVATE ${DEMOCUE_WARNINGS})
  gtest_discover_tests(democue_kiwi_tests)
else()
  message(STATUS "No Kiwi model in ${DEMOCUE_KIWI_MODEL}: democue_kiwi_tests not built")
endif()
