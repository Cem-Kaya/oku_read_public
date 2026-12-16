cmake_minimum_required(VERSION 3.28)
project(OkuRead VERSION 0.2.33 LANGUAGES CXX)

if(CMAKE_SOURCE_DIR STREQUAL CMAKE_BINARY_DIR)
  message(FATAL_ERROR "Use an out-of-source build (for example ${CMAKE_SOURCE_DIR}/.work/build/<preset> or OKUREAD_WORK_DIR).")
endif()
if(CMAKE_BUILD_TYPE AND NOT CMAKE_BUILD_TYPE MATCHES "^(Debug|Release|RelWithDebInfo|MinSizeRel)$")
  message(FATAL_ERROR "Unsupported CMAKE_BUILD_TYPE '${CMAKE_BUILD_TYPE}'. Expected Debug, Release, RelWithDebInfo, or MinSizeRel (check shell quoting of -DCMAKE_BUILD_TYPE=...).")
endif()
if(DEFINED ENV{OKUREAD_WORK_DIR} AND NOT "$ENV{OKUREAD_WORK_DIR}" STREQUAL "")
  file(TO_CMAKE_PATH "$ENV{OKUREAD_WORK_DIR}" _okuread_default_work_dir)
else()
  set(_okuread_default_work_dir "${CMAKE_SOURCE_DIR}/.work")
endif()
set(OKUREAD_WORK_DIR "${_okuread_default_work_dir}" CACHE PATH "Project-local deletable work/cache directory")
set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_CXX_SCAN_FOR_MODULES OFF)
option(OKUREAD_ENABLE_CUDA "Build the S11 direct-resource qualification probe" OFF)
option(OKUREAD_BUILD_TESTS "Build headless validation" ON)
option(OKUREAD_ENABLE_WINDOW_TESTS "Enable HWND/GUI fixtures only with current explicit desktop availability" OFF)
option(OKUREAD_ENABLE_ISOLATED_UI_TESTS "Enable generated UI fixtures for the non-input desktop host" OFF)
option(OKUREAD_ENABLE_PROTOTYPE "Build the experimental one-shot user-test prototype" OFF)
option(OKUREAD_INSTALLED_LAYOUT "Resolve user-installed models and private packaged GPU runtimes" OFF)
option(OKUREAD_BUILD_INSTALLER "Build the direct-MSI custom actions and GPU preparation helper" OFF)

add_library(oku_read_warnings INTERFACE)
if(OKUREAD_INSTALLED_LAYOUT)
  target_compile_definitions(oku_read_warnings INTERFACE OKUREAD_INSTALLED_LAYOUT=1)
endif()
if(MSVC)
  target_compile_options(oku_read_warnings INTERFACE $<$<COMPILE_LANGUAGE:CXX>:/W4;/WX;/permissive-;/utf-8;/EHsc>)
  target_compile_definitions(oku_read_warnings INTERFACE UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX)
else()
  target_compile_options(oku_read_warnings INTERFACE -Wall -Wextra -Wpedantic -Werror)
endif()

add_library(oku_read_core STATIC
  src/app/session.cpp src/display/geometry.cpp
  src/ocr/artifacts.cpp src/ocr/verified_file.cpp)
target_include_directories(oku_read_core PUBLIC include)
target_link_libraries(oku_read_core PUBLIC oku_read_warnings)
if(WIN32)
  target_link_libraries(oku_read_core PRIVATE bcrypt)
endif()
add_executable(oku_read_bench EXCLUDE_FROM_ALL tools/bench/main.cpp)
target_link_libraries(oku_read_bench PRIVATE oku_read_core)

find_package(Python3 3.11 REQUIRED COMPONENTS Interpreter)
if(OKUREAD_BUILD_TESTS)
  enable_testing()
endif()
if(WIN32)
  enable_language(RC)
  # The numeric VERSIONINFO decides whether an upgrade replaces each binary.
  configure_file("${CMAKE_SOURCE_DIR}/src/native/resources/version.h.in"
    "${CMAKE_BINARY_DIR}/generated/resources/okuread_version.h" @ONLY)
  set_source_files_properties("${CMAKE_SOURCE_DIR}/src/native/resources/app.rc" PROPERTIES
    OBJECT_DEPENDS "${CMAKE_SOURCE_DIR}/src/native/resources/okuread.ico;${CMAKE_SOURCE_DIR}/src/native/resources/resource.h;${CMAKE_BINARY_DIR}/generated/resources/okuread_version.h")
  function(okuread_app_resources target)
    target_sources(${target} PRIVATE "${CMAKE_SOURCE_DIR}/src/native/resources/app.rc")
    target_include_directories(${target} PRIVATE "${CMAKE_SOURCE_DIR}/src/native/resources"
      "${CMAKE_BINARY_DIR}/generated/resources")
  endfunction()
  include(cmake/Native.cmake)
endif()

if(OKUREAD_BUILD_TESTS)
  set(okuread_cpu_test_sources
    tests/cpu_tests_main.cpp
    tests/core_tests.cpp
    tests/native_workflow_tests.cpp
    tests/native_verified_file_tests.cpp)
  if(WIN32)
    list(APPEND okuread_cpu_test_sources
      tests/native_snapshot_decoder_tests.cpp
      tests/native_reading_blocks_tests.cpp
      tests/native_drawing_plan_tests.cpp
      tests/native_snapshot_wire_tests.cpp
      tests/native_capture_exposure_tests.cpp
      tests/native_control_placement_tests.cpp)
  endif()
  add_executable(oku_read_tests ${okuread_cpu_test_sources})
  target_include_directories(oku_read_tests PRIVATE src/prototype src/native src/reading)
  target_link_libraries(oku_read_tests PRIVATE oku_read_core)
  if(WIN32)
    target_link_libraries(oku_read_tests PRIVATE oku_read_native_decoder)
  endif()
  if(NOT CMAKE_CXX_COMPILER_LAUNCHER)
    target_precompile_headers(oku_read_tests PRIVATE
      <algorithm> <array> <atomic> <chrono> <cmath> <cstdint> <cstdio>
      <filesystem> <fstream> <functional> <iostream> <limits> <optional>
      <random> <span> <stdexcept> <string> <string_view> <thread> <vector>
      $<$<PLATFORM_ID:Windows>:<windows.h>>)
  endif()
  set_source_files_properties(tests/core_tests.cpp PROPERTIES COMPILE_DEFINITIONS "main=okuread_suite_core_main")
  set_source_files_properties(tests/native_workflow_tests.cpp PROPERTIES COMPILE_DEFINITIONS "main=okuread_suite_native_workflow_main")
  set_source_files_properties(tests/native_verified_file_tests.cpp PROPERTIES COMPILE_DEFINITIONS "main=okuread_suite_verified_file_main")
  if(WIN32)
    set_source_files_properties(tests/native_snapshot_decoder_tests.cpp PROPERTIES COMPILE_DEFINITIONS "main=okuread_suite_native_snapshot_decoder_main")
    set_source_files_properties(tests/native_reading_blocks_tests.cpp PROPERTIES COMPILE_DEFINITIONS "main=okuread_suite_native_reading_blocks_main")
    set_source_files_properties(tests/native_drawing_plan_tests.cpp PROPERTIES COMPILE_DEFINITIONS "main=okuread_suite_native_drawing_plan_main")
    set_source_files_properties(tests/native_snapshot_wire_tests.cpp PROPERTIES COMPILE_DEFINITIONS "main=okuread_suite_native_snapshot_wire_main")
    set_source_files_properties(tests/native_capture_exposure_tests.cpp PROPERTIES COMPILE_DEFINITIONS "main=okuread_suite_native_capture_exposure_main")
    set_source_files_properties(tests/native_control_placement_tests.cpp PROPERTIES COMPILE_DEFINITIONS "main=okuread_suite_native_control_placement_main")
  endif()

  add_test(NAME core COMMAND oku_read_tests --suite core)
  set_tests_properties(core PROPERTIES LABELS "headless;window-free" TIMEOUT 15)
  add_test(NAME prototype_native_workflow COMMAND oku_read_tests --suite native_workflow)
  set_tests_properties(prototype_native_workflow PROPERTIES LABELS "headless;window-free" TIMEOUT 10)
  add_test(NAME verified_asset_files COMMAND oku_read_tests --suite verified_file)
  set_tests_properties(verified_asset_files PROPERTIES LABELS "headless;window-free" TIMEOUT 30)
  if(WIN32)
    add_test(NAME native_snapshot_decoder_unit COMMAND oku_read_tests --suite native_snapshot_decoder)
    add_test(NAME prototype_native_snapshot_decoder_self_test COMMAND oku_read_snapshot_decoder --self-test)
    add_test(NAME native_reading_blocks COMMAND oku_read_tests --suite native_reading_blocks)
    add_test(NAME native_drawing_plan COMMAND oku_read_tests --suite native_drawing_plan)
    add_test(NAME native_snapshot_wire COMMAND oku_read_tests --suite native_snapshot_wire)
    add_test(NAME native_capture_exposure COMMAND oku_read_tests --suite native_capture_exposure)
    add_test(NAME native_control_placement COMMAND oku_read_tests --suite native_control_placement)
    set_tests_properties(
      native_snapshot_decoder_unit prototype_native_snapshot_decoder_self_test
      native_reading_blocks native_snapshot_wire native_capture_exposure native_control_placement
      PROPERTIES LABELS "headless;window-free" TIMEOUT 15)
    set_tests_properties(native_drawing_plan PROPERTIES LABELS "headless;window-free" TIMEOUT 30)
    add_test(NAME independence_guard COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_SOURCE_DIR}/tools/check_independence.py"
      --root "${CMAKE_SOURCE_DIR}"
      --binary "$<TARGET_FILE:oku_read_tests>"
      --binary "$<TARGET_FILE:oku_read_snapshot_decoder>"
      --binary "$<TARGET_FILE:oku_read>"
      --binary "$<TARGET_FILE:oku_read_document>")
  else()
    add_test(NAME independence_guard COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_SOURCE_DIR}/tools/check_independence.py"
      --root "${CMAKE_SOURCE_DIR}" --binary "$<TARGET_FILE:oku_read_tests>")
  endif()
  add_test(NAME independence_negative_fixtures COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_SOURCE_DIR}/tests/test_independence.py")
  add_test(NAME prototype_ocr_codegen COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_SOURCE_DIR}/tools/generate_ocr_port.py" --check)
  set_tests_properties(independence_guard independence_negative_fixtures prototype_ocr_codegen PROPERTIES LABELS "headless;window-free" TIMEOUT 15)
endif()

if(OKUREAD_ENABLE_CUDA)
  enable_language(CUDA)
  find_package(CUDAToolkit 12.9 REQUIRED)
  if(CUDAToolkit_VERSION VERSION_LESS "12.9")
    message(FATAL_ERROR "OkuRead requires CUDA Toolkit 12.9 or newer (found ${CUDAToolkit_VERSION}).")
  endif()
  if(NOT DEFINED CMAKE_CUDA_ARCHITECTURES OR CMAKE_CUDA_ARCHITECTURES STREQUAL "")
    if(OKUREAD_BUILD_INSTALLER OR CMAKE_BUILD_TYPE STREQUAL "Release")
      set(CMAKE_CUDA_ARCHITECTURES 75-real 86-real 89-real 120-real 120-virtual)
    else()
      set(CMAKE_CUDA_ARCHITECTURES native)
    endif()
  endif()
  add_library(oku_read_probe_kernels STATIC tools/probes/direct_capture/sampler.cu)
  set_target_properties(oku_read_probe_kernels PROPERTIES CUDA_STANDARD 20 CUDA_STANDARD_REQUIRED ON)
  target_include_directories(oku_read_probe_kernels PUBLIC tools/probes/direct_capture include)
  target_link_libraries(oku_read_probe_kernels PUBLIC CUDA::cudart_static)
  add_executable(oku_read_direct_probe EXCLUDE_FROM_ALL tools/probes/direct_capture/main.cpp tools/probes/direct_capture/marker_window.cpp
    tools/probes/direct_capture/d3d_marker_reference.cpp tools/probes/direct_capture/reader_gate.cpp
    src/prototype/gpu_copy.cpp tools/probes/direct_capture/owned_copy_pool.cpp tools/probes/direct_capture/probe.manifest)
  target_include_directories(oku_read_direct_probe PRIVATE src/prototype)
  target_link_libraries(oku_read_direct_probe PRIVATE oku_read_probe_kernels oku_read_warnings d3d11 d3d12 d3dcompiler dxgi dwmapi gdi32 windowsapp)
endif()

if(OKUREAD_ENABLE_PROTOTYPE)
  if(NOT OKUREAD_ENABLE_CUDA)
    message(FATAL_ERROR "The one-shot prototype requires the CUDA build; no CPU-image fallback is provided.")
  endif()
  include(cmake/Prototype.cmake)
  if(OKUREAD_BUILD_INSTALLER)
    include(cmake/Installer.cmake)
  endif()
elseif(OKUREAD_BUILD_INSTALLER)
  message(FATAL_ERROR "Direct MSI preparation requires the native CUDA prototype build.")
endif()

# "Headless" used to include native hidden RichEdit/Qt windows. It is not a
# promise that a test creates no windows. Only audited window-free tests may
# run by default; all other fixtures require an explicit opt-in at configure.
if(OKUREAD_BUILD_TESTS)
  get_property(okuread_tests DIRECTORY PROPERTY TESTS)
  foreach(test IN LISTS okuread_tests)
    get_property(labels TEST "${test}" PROPERTY LABELS)
    if(NOT "window-free" IN_LIST labels)
      set_property(TEST "${test}" APPEND PROPERTY LABELS window-test)
      if(NOT OKUREAD_ENABLE_WINDOW_TESTS AND NOT (OKUREAD_ENABLE_ISOLATED_UI_TESTS AND "isolated-ui" IN_LIST labels))
        set_property(TEST "${test}" PROPERTY DISABLED TRUE)
      endif()
    endif()
  endforeach()
endif()
