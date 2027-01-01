cmake_minimum_required(VERSION 3.16)
project(div5_skate_ecosystem CXX)

# Offline, dependency-free C++17. No network, no Skate, no PC, no Discord.
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release)
endif()
if(MSVC)
 add_compile_options(/W4 /UNDEBUG)
else()
 add_compile_options(-Wall -Wextra -Wpedantic -UNDEBUG)
endif()

add_library(div5
  src/edram.cpp
  src/pacing.cpp
  src/screen_state.cpp
  src/crypto.cpp
  src/session_protocol.cpp
  src/discord_presence.cpp)
target_include_directories(div5 PUBLIC include)

add_executable(div5_tests tests/test_main.cpp)
target_link_libraries(div5_tests PRIVATE div5)

add_executable(div5_synthetic_demo tools/synthetic_demo.cpp)
target_link_libraries(div5_synthetic_demo PRIVATE div5)

enable_testing()
add_test(NAME div5_synthetic COMMAND div5_tests)
