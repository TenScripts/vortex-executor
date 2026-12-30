# CMakeLists.txt - Vortex Executor
# Minimal build configuration for the Windows DLL/injector.

cmake_minimum_required(VERSION 3.16)
project(VortexExecutor LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

if(NOT WIN32)
    message(FATAL_ERROR "This project targets Windows only.")
endif()

# ---------------------------------------------------------------------------
# Engine library (platform-independent logic, testable on any OS)
# ---------------------------------------------------------------------------
add_library(vx_engine STATIC
    src/engine/vx_engine.cpp
)
target_include_directories(vx_engine PUBLIC src/engine src/common)
target_compile_definitions(vx_engine PRIVATE _WIN32_WINNT=0x0A00 NOMINMAX)
if(MSVC)
    target_compile_options(vx_engine PRIVATE /W3 /utf-8)
endif()

# ---------------------------------------------------------------------------
# Tests (engine only, no Windows deps)
# ---------------------------------------------------------------------------
add_executable(vx_engine_test tests/engine_test.cpp)
target_link_libraries(vx_engine_test PRIVATE vx_engine)
target_compile_options(vx_engine_test PRIVATE /W3 /utf-8)

add_executable(vx_bridge_chain_test tests/bridge_chain_test.cpp)
target_link_libraries(vx_bridge_chain_test PRIVATE vx_engine)
target_compile_options(vx_bridge_chain_test PRIVATE /W3 /utf-8)

add_executable(hook_stub_test tests/hook_stub_test.cpp src/dll/vx_bridge.cpp)
target_include_directories(hook_stub_test PRIVATE src/dll src/common src/engine)
target_compile_definitions(hook_stub_test PRIVATE _WIN32_WINNT=0x0A00 NOMINMAX)
if(MSVC)
    target_compile_options(hook_stub_test PRIVATE /W3 /utf-8)
endif()

# ---------------------------------------------------------------------------
# Windows components
# ---------------------------------------------------------------------------
if(WIN32)
  # DLL injected into Vortex.exe.
  add_library(VxDll SHARED
    src/dll/vxdll.cpp
    src/dll/vx_bridge.cpp
    src/dll/vx_sampler.cpp
    src/dll/vx_offsets.cpp
    src/dll/vx_players.cpp
  )
  target_include_directories(VxDll PRIVATE src/engine src/dll src/common)
  target_link_libraries(VxDll PRIVATE vx_engine)
  target_compile_definitions(VxDll PRIVATE UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN _CRT_SECURE_NO_WARNINGS VX_VERSION_STRING="0.1.0" VX_TARGET_VERSION="0.12.0")
  target_compile_options(VxDll PRIVATE /W3 /utf-8)
  set_target_properties(VxDll PROPERTIES OUTPUT_NAME "VxDll")

  # Shared manual mapper code.
  add_library(vx_inject_core STATIC
    src/injector/injector_core.cpp
    src/dll/vx_offsets.cpp
  )
  target_include_directories(vx_inject_core PRIVATE src/engine src/dll src/common src/injector)
  target_link_libraries(vx_inject_core PRIVATE vx_engine)
  target_compile_definitions(vx_inject_core PRIVATE UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN _CRT_SECURE_NO_WARNINGS)
  target_compile_options(vx_inject_core PRIVATE /W3 /utf-8)

  add_executable(VxInjector src/injector/vxinjector.cpp)
  target_link_libraries(VxInjector PRIVATE vx_inject_core)
  target_compile_definitions(VxInjector PRIVATE UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN _CRT_SECURE_NO_WARNINGS)
  target_compile_options(VxInjector PRIVATE /W3 /utf-8)

  add_executable(VxRun src/injector/vxrun.cpp src/dll/vx_offsets.cpp)
  target_include_directories(VxRun PRIVATE src/engine src/dll src/common src/injector)
  target_compile_definitions(VxRun PRIVATE UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN _CRT_SECURE_NO_WARNINGS)
  target_compile_options(VxRun PRIVATE /W3 /utf-8)

  add_executable(VxGui WIN32 src/gui/vxgui.cpp)
  target_compile_definitions(VxGui PRIVATE UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN _CRT_SECURE_NO_WARNINGS)
  target_compile_options(VxGui PRIVATE /W3 /utf-8)

  add_executable(VxTestTarget src/host/vxtest_target.cpp)
  target_compile_definitions(VxTestTarget PRIVATE UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN _CRT_SECURE_NO_WARNINGS)
  target_compile_options(VxTestTarget PRIVATE /W3 /utf-8)
endif()
