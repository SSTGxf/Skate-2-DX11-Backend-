cmake_minimum_required(VERSION 3.16)
project(div5_skate_ecosystem CXX)

# Genesis Phase II Division V. Offline, dependency-free C++17.
# No game launch, no physical benchmark, no sockets, no Discord client. Phase I sources are preserved unchanged; Phase II
# adds targets/backend/overlay/session-lifecycle/discord-ipc modules
# and the div5_backend, div5_overlay, div5_session tools.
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
  src/discord_presence.cpp
  src/targets.cpp
  src/overlay.cpp
  src/backend.cpp
  src/session_lifecycle.cpp
  src/discord_ipc.cpp)
target_include_directories(div5 PUBLIC include)

add_executable(div5_tests tests/test_main.cpp)
target_link_libraries(div5_tests PRIVATE div5)

add_executable(div5_phase2_tests tests/test_phase2.cpp)
target_link_libraries(div5_phase2_tests PRIVATE div5)

add_executable(div5_synthetic_demo tools/synthetic_demo.cpp)
target_link_libraries(div5_synthetic_demo PRIVATE div5)

add_executable(div5_backend tools/backend_tool.cpp)
target_link_libraries(div5_backend PRIVATE div5)

add_executable(div5_overlay tools/overlay_tool.cpp)
target_link_libraries(div5_overlay PRIVATE div5)

add_executable(div5_session tools/session_tool.cpp)
target_link_libraries(div5_session PRIVATE div5)

enable_testing()
add_test(NAME div5_synthetic COMMAND div5_tests)
add_test(NAME div5_phase2_synthetic COMMAND div5_phase2_tests)
