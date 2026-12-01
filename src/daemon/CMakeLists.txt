# Scoring for the dev commands, libraries so the tests can link them.
add_library(democued_ocr_eval STATIC ocr_eval.cpp)
target_include_directories(democued_ocr_eval PUBLIC .)
target_link_libraries(democued_ocr_eval PUBLIC democue_engine PRIVATE democue_shared)
target_compile_options(democued_ocr_eval PRIVATE ${DEMOCUE_WARNINGS})

add_library(democued_scene_eval STATIC scene_eval.cpp)
target_include_directories(democued_scene_eval PUBLIC .)
target_compile_options(democued_scene_eval PRIVATE ${DEMOCUE_WARNINGS})

add_library(democued_asr_eval STATIC asr_eval.cpp)
target_include_directories(democued_asr_eval PUBLIC .)
target_link_libraries(democued_asr_eval PUBLIC democue_engine PRIVATE democue_shared)
target_compile_options(democued_asr_eval PRIVATE ${DEMOCUE_WARNINGS})

add_library(democued_report_eval STATIC report_eval.cpp dev_eval.cpp)
target_include_directories(democued_report_eval PUBLIC .)
target_link_libraries(democued_report_eval
  PUBLIC democued_asr_eval PRIVATE democue_shared nlohmann_json::nlohmann_json)
target_compile_options(democued_report_eval PRIVATE ${DEMOCUE_WARNINGS})

add_library(democued_dev_bench STATIC dev_bench.cpp)
target_include_directories(democued_dev_bench PUBLIC .)
target_link_libraries(democued_dev_bench
  PUBLIC democued_asr_eval democued_ocr_eval democued_scene_eval PRIVATE democue_shared)
target_compile_options(democued_dev_bench PRIVATE ${DEMOCUE_WARNINGS})

add_library(democued_dev_nouns STATIC dev_nouns.cpp)
target_include_directories(democued_dev_nouns PUBLIC .)
target_link_libraries(democued_dev_nouns
  PUBLIC democue_engine PRIVATE democued_ocr_eval democue_shared nlohmann_json::nlohmann_json)
target_compile_options(democued_dev_nouns PRIVATE ${DEMOCUE_WARNINGS})

add_library(democued_dev_p4 STATIC dev_p4.cpp)
target_include_directories(democued_dev_p4 PUBLIC .)
target_link_libraries(democued_dev_p4 PUBLIC democued_ocr_eval democue_protocol PRIVATE democue_shared)
target_compile_options(democued_dev_p4 PRIVATE ${DEMOCUE_WARNINGS})

# The agent commands' server: sessions, handlers and the socket loop (docs/decisions/D-23-democued.md).
add_library(democued_server STATIC
  analyze.cpp check.cpp daemon.cpp live.cpp models.cpp observe.cpp server.cpp session.cpp waits.cpp)
target_include_directories(democued_server PUBLIC .)
target_link_libraries(democued_server
  PUBLIC democue_engine democue_protocol democue_report PRIVATE democue_shared opencv_videoio)
target_compile_options(democued_server PRIVATE ${DEMOCUE_WARNINGS})

# The daemon and dev commands; the only executable that links the engine (docs/decisions/D-23-democued.md).
add_executable(democued main.cpp dev_analyze.cpp dev_ocr.cpp dev_run.cpp)
# videoio is named before imgcodecs, which it depends on, so the static imgcodecs is linked once.
target_link_libraries(democued PRIVATE
  democued_dev_bench democued_dev_nouns democued_dev_p4 democued_report_eval democued_asr_eval democued_ocr_eval democued_scene_eval
  democued_server democue_report democue_engine democue_shared
  opencv_videoio opencv_imgcodecs)
# start takes no model paths (design.md 8.2); installation is outside stage 6 (provisional).
target_compile_definitions(democued PRIVATE DEMOCUE_BUILD_MODEL_DIR="${PROJECT_SOURCE_DIR}/models")
target_compile_options(democued PRIVATE ${DEMOCUE_WARNINGS})

add_subdirectory(tests)
