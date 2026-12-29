cmake_minimum_required(VERSION 3.20)

project(VortexExecutor VERSION 0.1.0 LANGUAGES CXX)

enable_testing()

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# Keep the DLL self contained.  It is manual mapped into Vortex.exe, which sets
# PROCESS_MITIGATION_BINARY_SIGNATURE_POLICY and therefore cannot LoadLibrary
# an unsigned DLL.  A static CRT means fewer imports for the mapper to resolve.
if(MSVC)
  cmake_policy(SET CMP0091 NEW)
  set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
endif()

foreach(cfg DEBUG RELEASE RELWITHDEBINFO MINSIZEREL)
  set(CMAKE_RUNTIME_OUTPUT_DIRECTORY_${cfg} "${CMAKE_BINARY_DIR}/bin")
  set(CMAKE_LIBRARY_OUTPUT_DIRECTORY_${cfg} "${CMAKE_BINARY_DIR}/bin")
  set(CMAKE_ARCHIVE_OUTPUT_DIRECTORY_${cfg} "${CMAKE_BINARY_DIR}/lib")
endforeach()
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin")
set(CMAKE_LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin")
set(CMAKE_ARCHIVE_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/lib")

# Luau 0.665 is the version used by the earlier Vortex executor work.
set(VX_LUAU_TAG "0.665" CACHE STRING "Luau release tag")
set(VX_LUAU_DIR "" CACHE PATH "Existing Luau 0.665 source directory (optional)")

if(NOT VX_LUAU_DIR)
  set(VX_LUAU_DIR "${CMAKE_BINARY_DIR}/luau-src")
  if(NOT EXISTS "${VX_LUAU_DIR}/CMakeLists.txt")
    find_package(Git REQUIRED)
    message(STATUS "Cloning Luau ${VX_LUAU_TAG} into ${VX_LUAU_DIR}")
    execute_process(
      COMMAND "${GIT_EXECUTABLE}" clone --depth 1 --branch "${VX_LUAU_TAG}"
              https://github.com/luau-lang/luau.git "${VX_LUAU_DIR}"
      RESULT_VARIABLE VX_LUAU_CLONE_RESULT)
    if(NOT VX_LUAU_CLONE_RESULT EQUAL 0)
      message(FATAL_ERROR "Could not clone Luau. Pass -DVX_LUAU_DIR=<path> to an existing checkout.")
    endif()
  endif()
endif()

# Luau 0.665 still declares cmake_minimum_required(VERSION 3.0), which
# CMake 4.x rejects unless a compatibility floor is set.
set(CMAKE_POLICY_VERSION_MINIMUM 3.5 CACHE STRING "" FORCE)

set(LUAU_BUILD_CLI OFF CACHE BOOL "" FORCE)
set(LUAU_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(LUAU_BUILD_WEB OFF CACHE BOOL "" FORCE)
set(LUAU_WERROR OFF CACHE BOOL "" FORCE)
if(MSVC)
  set(LUAU_STATIC_CRT ON CACHE BOOL "" FORCE)
endif()
add_subdirectory("${VX_LUAU_DIR}" "${CMAKE_BINARY_DIR}/luau" EXCLUDE_FROM_ALL)

# VxDll is injected by manual mapping.  The Windows unwinder cannot find the
# exception tables of an image that is not in the loader's module list, so a
# C++ exception thrown inside the mapped DLL would kill the worker thread before
# lua_pcall can catch it.  Luau's setjmp/longjmp error path keeps script errors
# (and timeouts) inside the mapped DLL.
target_compile_definitions(Luau.VM PUBLIC LUA_USE_LONGJMP=1)

# ---------------------------------------------------------------------------
# Platform independent Luau engine.  The DLL and the local test host use the
# same source file.
# ---------------------------------------------------------------------------
add_library(vx_engine STATIC
  src/engine/vx_engine.cpp
)
target_include_directories(vx_engine PUBLIC src/engine)
target_link_libraries(vx_engine PUBLIC Luau.VM Luau.Compiler)
if(MSVC)
  target_compile_options(vx_engine PRIVATE /W3 /utf-8 /D_CRT_SECURE_NO_WARNINGS)
else()
  target_compile_options(vx_engine PRIVATE -Wall -Wextra -Wno-unused-parameter)
endif()

# Local host test that runs the same engine code on Linux and Windows.
add_executable(vx_engine_test tests/engine_test.cpp)
target_link_libraries(vx_engine_test PRIVATE vx_engine)
if(MSVC)
  target_compile_options(vx_engine_test PRIVATE /W3 /utf-8)
endif()

# Bridge chain test: fake instance tree read/write/children/find/getservice.
add_executable(vx_bridge_chain_test tests/bridge_chain_test.cpp)
target_link_libraries(vx_bridge_chain_test PRIVATE vx_engine)
if(MSVC)
  target_compile_options(vx_bridge_chain_test PRIVATE /W3 /utf-8)
endif()

# Instance-hook test: installs the guard hook on a small executable stub in this
# process, checks that two calls produce two records with the right arguments,
# and that the trampoline keeps the stub callable after uninstall.
add_executable(vx_hook_test tests/hook_test.cpp src/dll/vx_bridge.cpp)
target_include_directories(vx_hook_test PRIVATE src/engine src/dll src/common)
target_compile_definitions(vx_hook_test PRIVATE UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN)
if(MSVC)
  target_compile_options(vx_hook_test PRIVATE /W3 /utf-8)
endif()
add_test(NAME vx_hook_test COMMAND vx_hook_test)

# ---------------------------------------------------------------------------
# Windows components
# ---------------------------------------------------------------------------
if(WIN32)
  # DLL injected into Vortex.exe.
  add_library(VxDll SHARED
    src/dll/vxdll.cpp
    src/dll/vx_bridge.cpp
    src/dll/vx_offsets.cpp
  )
  target_include_directories(VxDll PRIVATE src/engine src/dll src/common)
  target_link_libraries(VxDll PRIVATE vx_engine)
  target_compile_definitions(VxDll PRIVATE UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN _CRT_SECURE_NO_WARNINGS VX_VERSION_STRING="0.1.0" VX_TARGET_VERSION="0.12.0")
  target_compile_options(VxDll PRIVATE /W3 /utf-8)
  set_target_properties(VxDll PROPERTIES OUTPUT_NAME "VxDll")

  # Shared manual mapper code.
  add_library(vx_inject_core STATIC
    src/injector/injector_core.cpp
  )
  target_include_directories(vx_inject_core PUBLIC src/injector src/common)
  target_compile_definitions(vx_inject_core PRIVATE UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN _CRT_SECURE_NO_WARNINGS)
  target_compile_options(vx_inject_core PRIVATE /W3 /utf-8)
  target_link_libraries(vx_inject_core PUBLIC psapi)

  add_executable(VxInjector src/injector/vxinjector.cpp)
  target_link_libraries(VxInjector PRIVATE vx_inject_core)
  target_compile_definitions(VxInjector PRIVATE UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN _CRT_SECURE_NO_WARNINGS)
  target_compile_options(VxInjector PRIVATE /W3 /utf-8)
  target_link_options(VxInjector PRIVATE "/MANIFESTUAC:level='requireAdministrator' uiAccess='false'")
  add_dependencies(VxInjector VxDll)

  add_executable(VxRun src/injector/vxrun.cpp src/dll/vx_offsets.cpp)
  target_include_directories(VxRun PRIVATE src/common src/dll)
  target_compile_definitions(VxRun PRIVATE UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN _CRT_SECURE_NO_WARNINGS)
  target_compile_options(VxRun PRIVATE /W3 /utf-8)

  add_executable(VxGui WIN32 src/gui/vxgui.cpp)
  target_include_directories(VxGui PRIVATE src/common)
  target_link_libraries(VxGui PRIVATE vx_inject_core)
  target_compile_definitions(VxGui PRIVATE UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN _CRT_SECURE_NO_WARNINGS VX_VERSION_STRING="0.1.0")
  target_compile_options(VxGui PRIVATE /W3 /utf-8)
  add_dependencies(VxGui VxDll)

  # Small process that enables the same binary-signature policy as Vortex and
  # waits.  CI injects into it to test the real manual mapper and IPC path.
  add_executable(VxTestTarget src/host/vxtest_target.cpp)
  target_include_directories(VxTestTarget PRIVATE src/common)
  target_compile_definitions(VxTestTarget PRIVATE UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN _CRT_SECURE_NO_WARNINGS)
  target_compile_options(VxTestTarget PRIVATE /W3 /utf-8)
endif()
