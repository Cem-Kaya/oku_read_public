# Shared window-free CPU validation test suite (Windows and Linux).
# Included via include() at root directory scope so the CTest isolation
# finalizer in CMakeLists.txt inspects every registered test.

set(okuread_cpu_test_sources
  tests/cpu_tests_main.cpp
  tests/core_tests.cpp
  tests/native_workflow_tests.cpp
  tests/worker_metrics_adapter_tests.cpp
  tests/native_verified_file_tests.cpp
  tests/native_capture_exposure_tests.cpp
  tests/native_report_issue_tests.cpp
  tests/native_snapshot_decoder_tests.cpp
  tests/native_reading_blocks_tests.cpp
  tests/native_drawing_plan_tests.cpp
  tests/native_snapshot_wire_tests.cpp
  tests/native_report_image_tests.cpp
  tests/native_control_placement_tests.cpp)

if(WIN32)
  list(APPEND okuread_cpu_test_sources tests/setup_models_tests.cpp)
endif()

add_executable(oku_read_tests ${okuread_cpu_test_sources})
target_include_directories(oku_read_tests PRIVATE src/prototype src/native src/reading)
target_link_libraries(oku_read_tests PRIVATE oku_read_core oku_read_native_decoder)
if(WIN32)
  target_link_libraries(oku_read_tests PRIVATE bcrypt ole32)
endif()
# GCC and Clang refuse a shared PCH for sources that define `main` to their
# suite name on the command line; the precompiled header is an MSVC speedup.
if(MSVC AND NOT CMAKE_CXX_COMPILER_LAUNCHER)
  set(okuread_test_pch
    <algorithm> <array> <atomic> <chrono> <cmath> <cstdint> <cstdio>
    <filesystem> <fstream> <functional> <iostream> <limits> <optional>
    <random> <span> <stdexcept> <string> <string_view> <thread> <vector>)
  if(WIN32)
    list(APPEND okuread_test_pch <windows.h>)
  endif()
  target_precompile_headers(oku_read_tests PRIVATE ${okuread_test_pch})
endif()

set_source_files_properties(tests/core_tests.cpp PROPERTIES COMPILE_DEFINITIONS "main=okuread_suite_core_main")
set_source_files_properties(tests/native_workflow_tests.cpp PROPERTIES COMPILE_DEFINITIONS "main=okuread_suite_native_workflow_main")
set_source_files_properties(tests/worker_metrics_adapter_tests.cpp PROPERTIES COMPILE_DEFINITIONS "main=okuread_suite_worker_metrics_adapter_main")
set_source_files_properties(tests/native_verified_file_tests.cpp PROPERTIES COMPILE_DEFINITIONS "main=okuread_suite_verified_file_main")
set_source_files_properties(tests/native_capture_exposure_tests.cpp PROPERTIES COMPILE_DEFINITIONS "main=okuread_suite_native_capture_exposure_main")
set_source_files_properties(tests/native_report_issue_tests.cpp PROPERTIES COMPILE_DEFINITIONS "main=okuread_suite_native_report_issue_main")
set_source_files_properties(tests/native_snapshot_decoder_tests.cpp PROPERTIES COMPILE_DEFINITIONS "main=okuread_suite_native_snapshot_decoder_main")
set_source_files_properties(tests/native_reading_blocks_tests.cpp PROPERTIES COMPILE_DEFINITIONS "main=okuread_suite_native_reading_blocks_main")
set_source_files_properties(tests/native_drawing_plan_tests.cpp PROPERTIES COMPILE_DEFINITIONS "main=okuread_suite_native_drawing_plan_main")
set_source_files_properties(tests/native_snapshot_wire_tests.cpp PROPERTIES COMPILE_DEFINITIONS "main=okuread_suite_native_snapshot_wire_main")
set_source_files_properties(tests/native_report_image_tests.cpp PROPERTIES COMPILE_DEFINITIONS "main=okuread_suite_native_report_image_main")
set_source_files_properties(tests/native_control_placement_tests.cpp PROPERTIES COMPILE_DEFINITIONS "main=okuread_suite_native_control_placement_main")
set_source_files_properties(tests/setup_models_tests.cpp PROPERTIES COMPILE_DEFINITIONS "main=okuread_suite_setup_models_main")

add_test(NAME core COMMAND oku_read_tests --suite core)
set_tests_properties(core PROPERTIES LABELS "headless;window-free" TIMEOUT 15)
add_test(NAME prototype_native_workflow COMMAND oku_read_tests --suite native_workflow)
set_tests_properties(prototype_native_workflow PROPERTIES LABELS "headless;window-free" TIMEOUT 10)
add_test(NAME worker_metrics_adapter COMMAND oku_read_tests --suite worker_metrics_adapter)
set_tests_properties(worker_metrics_adapter PROPERTIES LABELS "headless;window-free" TIMEOUT 10)
add_test(NAME verified_asset_files COMMAND oku_read_tests --suite verified_file)
set_tests_properties(verified_asset_files PROPERTIES LABELS "headless;window-free" TIMEOUT 30)
add_test(NAME native_capture_exposure COMMAND oku_read_tests --suite native_capture_exposure)
add_test(NAME native_report_issue COMMAND oku_read_tests --suite native_report_issue)
set_tests_properties(native_capture_exposure native_report_issue PROPERTIES LABELS "headless;window-free" TIMEOUT 15)
add_test(NAME native_snapshot_decoder_unit COMMAND oku_read_tests --suite native_snapshot_decoder)
add_test(NAME native_reading_blocks COMMAND oku_read_tests --suite native_reading_blocks)
add_test(NAME native_drawing_plan COMMAND oku_read_tests --suite native_drawing_plan)
add_test(NAME native_snapshot_wire COMMAND oku_read_tests --suite native_snapshot_wire)
add_test(NAME native_report_image COMMAND oku_read_tests --suite native_report_image)
add_test(NAME native_control_placement COMMAND oku_read_tests --suite native_control_placement)
set_tests_properties(
  native_snapshot_decoder_unit native_reading_blocks native_snapshot_wire native_control_placement
  native_report_image
  PROPERTIES LABELS "headless;window-free" TIMEOUT 15)
set_tests_properties(native_drawing_plan PROPERTIES LABELS "headless;window-free" TIMEOUT 30)

# Independent PCH-free, CUDA-free executable proving portable OCR types, policy
# headers, and worker-wire-to-decoder round-trips compile cleanly on both OSes.
add_executable(oku_read_ocr_policy_tests tests/ocr_policy_tests.cpp)
target_link_libraries(oku_read_ocr_policy_tests PRIVATE oku_read_native_decoder)
add_test(NAME ocr_policy COMMAND oku_read_ocr_policy_tests)
set_tests_properties(ocr_policy PROPERTIES LABELS "headless;window-free" TIMEOUT 15)

if(WIN32)
  add_test(NAME setup_models COMMAND oku_read_tests --suite setup_models)
  set_tests_properties(setup_models PROPERTIES LABELS "headless;window-free" TIMEOUT 30)
  add_test(NAME prototype_native_snapshot_decoder_self_test COMMAND oku_read_snapshot_decoder --self-test)
  set_tests_properties(prototype_native_snapshot_decoder_self_test PROPERTIES LABELS "headless;window-free" TIMEOUT 15)
  add_test(NAME independence_guard COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_SOURCE_DIR}/tools/check_independence.py"
    --root "${CMAKE_SOURCE_DIR}"
    --binary "$<TARGET_FILE:oku_read_tests>"
    --binary "$<TARGET_FILE:oku_read_ocr_policy_tests>"
    --binary "$<TARGET_FILE:oku_read_snapshot_decoder>"
    --binary "$<TARGET_FILE:oku_read>"
    --binary "$<TARGET_FILE:oku_read_document>")
else()
  # Linux reads each binary's dynamic imports with readelf instead of dumpbin.
  find_program(OKUREAD_READELF NAMES readelf REQUIRED)
  add_test(NAME independence_guard COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_SOURCE_DIR}/tools/check_independence.py"
    --root "${CMAKE_SOURCE_DIR}" --readelf "${OKUREAD_READELF}"
    --binary "$<TARGET_FILE:oku_read_tests>"
    --binary "$<TARGET_FILE:oku_read_ocr_policy_tests>"
    --binary "$<TARGET_FILE:oku_read_linux_process_tests>")
endif()
add_test(NAME independence_negative_fixtures COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_SOURCE_DIR}/tests/test_independence.py")
add_test(NAME prototype_ocr_codegen COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_SOURCE_DIR}/tools/generate_ocr_port.py" --check)
add_test(NAME shipping_cuda_targets COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_SOURCE_DIR}/tools/cuda_targets.py"
  --check --cmake-sms "${_okuread_packaged_sms}")
add_test(NAME test_catalog_consistency COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_SOURCE_DIR}/tests/test_catalog_consistency.py")
set_tests_properties(
  independence_guard independence_negative_fixtures prototype_ocr_codegen
  shipping_cuda_targets test_catalog_consistency
  PROPERTIES LABELS "headless;window-free" TIMEOUT 15)
