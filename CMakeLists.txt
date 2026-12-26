cmake_minimum_required(VERSION 3.22)
project(VisualsRevamped LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

include(FetchContent)
FetchContent_Declare(
  preloader
  GIT_REPOSITORY https://github.com/LiteLDev/preloader-android.git
  GIT_TAG main
  GIT_SHALLOW TRUE)
FetchContent_MakeAvailable(preloader)

add_library(VisualsRevamped SHARED src/main.cpp src/DepthDebug.cpp)
target_compile_options(VisualsRevamped PRIVATE -O2 -fexceptions -fno-rtti)
target_link_options(VisualsRevamped PRIVATE -Wl,--hash-style=gnu -Wl,-z,max-page-size=16384)
target_link_libraries(VisualsRevamped PRIVATE
  preloader fmt::fmt nlohmann_json::nlohmann_json Boost::pfr magic_enum::magic_enum log dl)

find_package(Python3 REQUIRED COMPONENTS Interpreter)
add_custom_command(TARGET VisualsRevamped POST_BUILD
  COMMAND "${CMAKE_STRIP}" --strip-unneeded "$<TARGET_FILE:VisualsRevamped>"
  COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/scripts/package_levipack.py"
    "$<TARGET_FILE:VisualsRevamped>" "${CMAKE_BINARY_DIR}/VisualsRevamped.levipack"
  VERBATIM)
