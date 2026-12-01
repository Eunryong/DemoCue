cmake_minimum_required(VERSION 3.25)
project(DemoCue VERSION 0.1.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
# democue finds democued as its sibling, so every executable goes to one directory.
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/bin)

# Applied per target, never globally, so third-party code keeps its own flags (CLAUDE.md 4).
if(MSVC)
  set(DEMOCUE_WARNINGS /W4 /WX)
else()
  set(DEMOCUE_WARNINGS -Wall -Wextra -Wpedantic -Werror)
endif()

enable_testing()

find_package(OpenCV CONFIG REQUIRED COMPONENTS core imgproc imgcodecs videoio)
find_package(onnxruntime CONFIG REQUIRED)
find_package(FFMPEG REQUIRED)
find_package(whisper CONFIG REQUIRED)
find_package(kiwi CONFIG REQUIRED)
find_package(nlohmann_json CONFIG REQUIRED)

# Shared by every module's tests/ so each test gets its own temp path.
add_library(democue_test_support INTERFACE)
target_include_directories(democue_test_support INTERFACE test_support)

# Tests that print an envelope check it against schemas/ (democue_test/schema.h).
find_package(nlohmann_json_schema_validator CONFIG REQUIRED)
add_library(democue_test_schema INTERFACE)
target_link_libraries(democue_test_schema INTERFACE
  democue_test_support nlohmann_json_schema_validator::validator)
target_compile_definitions(democue_test_schema INTERFACE
  DEMOCUE_SCHEMAS="${PROJECT_SOURCE_DIR}/schemas")

add_subdirectory(src/shared)
add_subdirectory(src/protocol)
add_subdirectory(src/compare)
add_subdirectory(src/engine)
add_subdirectory(src/cli)
add_subdirectory(src/daemon)
