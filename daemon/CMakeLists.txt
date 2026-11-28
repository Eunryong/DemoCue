# Scoring for `democued dev ocr`, a library so the tests can link it.
add_library(democued_ocr_eval STATIC ocr_eval.cpp)
target_include_directories(democued_ocr_eval PUBLIC .)
target_link_libraries(democued_ocr_eval PUBLIC democue_engine)
target_compile_options(democued_ocr_eval PRIVATE ${DEMOCUE_WARNINGS})

add_subdirectory(tests)