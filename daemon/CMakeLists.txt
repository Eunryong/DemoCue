# Scoring for `democued dev ocr`, a library so the tests can link it.
add_library(democued_ocr_eval STATIC ocr_eval.cpp)
target_include_directories(democued_ocr_eval PUBLIC .)
target_link_libraries(democued_ocr_eval PUBLIC democue_engine)
target_compile_options(democued_ocr_eval PRIVATE ${DEMOCUE_WARNINGS})

# The daemon and dev commands; the only executable that links the engine (docs/decisions/D-23-democued.md).
add_executable(democued main.cpp dev_ocr.cpp dev_run.cpp)
# videoio is named before imgcodecs, which it depends on, so the static imgcodecs is linked once.
target_link_libraries(democued PRIVATE
  democued_ocr_eval democue_engine opencv_videoio opencv_imgcodecs)
target_compile_options(democued PRIVATE ${DEMOCUE_WARNINGS})

add_subdirectory(tests)
