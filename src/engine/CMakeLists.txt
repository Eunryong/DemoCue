# speech.h is std-only, so compare can use it without linking the engine.
add_library(democue_speech INTERFACE)
target_include_directories(democue_speech INTERFACE include)

add_library(democue_engine STATIC
  src/version.cpp
  src/engine.cpp
  src/asr/asr_worker.cpp
  src/asr/group_words.cpp
  src/asr/kiwi_tagger.cpp
  src/asr/speech_segmenter.cpp
  src/asr/whisper_model.cpp
  src/core/audio_ring.cpp
  src/core/frame_queue.cpp
  src/core/session_clock.cpp
  src/input/file_audio.cpp
  src/input/file_video.cpp
  src/metrics/metrics.cpp
  src/ocr/ocr_engine.cpp
  src/ocr/ocr_worker.cpp
  src/picture/picture_encoder.cpp
  src/store/session_log.cpp
  src/store/state_store.cpp
  src/vision/vision_worker.cpp)
target_include_directories(democue_engine PUBLIC include)
# SYSTEM so FFmpeg's headers stay outside our warnings-as-errors (CLAUDE.md 4).
target_include_directories(democue_engine SYSTEM PRIVATE ${FFMPEG_INCLUDE_DIRS})
target_link_libraries(democue_engine
  PUBLIC democue_shared democue_speech democue_compare
    opencv_core opencv_videoio onnxruntime::onnxruntime
  PRIVATE opencv_imgproc whisper kiwi::kiwi ${FFMPEG_LIBRARIES})
target_compile_definitions(democue_engine PRIVATE DEMOCUE_VERSION="${PROJECT_VERSION}")
target_compile_options(democue_engine PRIVATE ${DEMOCUE_WARNINGS})

add_subdirectory(tests)
