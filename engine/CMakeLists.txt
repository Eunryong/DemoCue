# speech.h is std-only, so compare can use it without linking the engine.
add_library(democue_speech INTERFACE)
target_include_directories(democue_speech INTERFACE include)

add_library(democue_engine STATIC
  src/version.cpp
  src/core/audio_ring.cpp
  src/core/frame_queue.cpp
  src/core/session_clock.cpp
  src/input/file_video.cpp
  src/metrics/metrics.cpp
  src/ocr/ocr_engine.cpp
  src/ocr/ocr_worker.cpp
  src/store/session_log.cpp
  src/vision/vision_worker.cpp)
target_include_directories(democue_engine PUBLIC include)
target_link_libraries(democue_engine
  PUBLIC opencv_core opencv_videoio onnxruntime::onnxruntime
  PRIVATE opencv_imgproc)
target_compile_definitions(democue_engine PRIVATE DEMOCUE_VERSION="${PROJECT_VERSION}")
target_compile_options(democue_engine PRIVATE ${DEMOCUE_WARNINGS})

add_subdirectory(tests)
