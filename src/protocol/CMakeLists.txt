# What the CLI and the daemon share (design.md 8.1, 9.6). std, nlohmann and POSIX only: the CLI
# links it and must stay free of the engine, OpenCV, ONNX Runtime and whisper (design.md R-14).
add_library(democue_protocol STATIC
  src/commands.cpp
  src/envelope.cpp
  src/framing.cpp
  src/request.cpp
  src/runtime.cpp
  src/time.cpp
  src/values.cpp)
target_include_directories(democue_protocol PUBLIC include)
target_link_libraries(democue_protocol PUBLIC democue_shared nlohmann_json::nlohmann_json)
target_compile_definitions(democue_protocol PRIVATE DEMOCUE_VERSION="${PROJECT_VERSION}")
target_compile_options(democue_protocol PRIVATE ${DEMOCUE_WARNINGS})

add_subdirectory(tests)
