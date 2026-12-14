# Resolve read-only models/engines root: OKUREAD_ASSETS_DIR -> local .work ->
# primary checkout's .work when running inside a git worktree.
if(DEFINED ENV{OKUREAD_ASSETS_DIR} AND NOT "$ENV{OKUREAD_ASSETS_DIR}" STREQUAL "")
  file(TO_CMAKE_PATH "$ENV{OKUREAD_ASSETS_DIR}" _okuread_assets_default)
elseif(EXISTS "${OKUREAD_WORK_DIR}/models")
  set(_okuread_assets_default "${OKUREAD_WORK_DIR}")
elseif(EXISTS "${CMAKE_SOURCE_DIR}/.git" AND NOT IS_DIRECTORY "${CMAKE_SOURCE_DIR}/.git")
  file(READ "${CMAKE_SOURCE_DIR}/.git" _okuread_dot_git)
  if(_okuread_dot_git MATCHES "gitdir:[ \t]*([^\r\n]+)")
    file(TO_CMAKE_PATH "${CMAKE_MATCH_1}" _okuread_gitdir)
    if(NOT IS_ABSOLUTE "${_okuread_gitdir}")
      get_filename_component(_okuread_gitdir "${CMAKE_SOURCE_DIR}/${_okuread_gitdir}" ABSOLUTE)
    endif()
    get_filename_component(_okuread_wt_dir "${_okuread_gitdir}" DIRECTORY)
    get_filename_component(_okuread_wt_name "${_okuread_wt_dir}" NAME)
    get_filename_component(_okuread_git_root "${_okuread_wt_dir}" DIRECTORY)
    get_filename_component(_okuread_git_root_name "${_okuread_git_root}" NAME)
    if(_okuread_wt_name STREQUAL "worktrees" AND _okuread_git_root_name STREQUAL ".git")
      get_filename_component(_okuread_main_repo "${_okuread_git_root}" DIRECTORY)
      if(EXISTS "${_okuread_main_repo}/.work/models")
        set(_okuread_assets_default "${_okuread_main_repo}/.work")
      endif()
    endif()
  endif()
endif()
if(NOT _okuread_assets_default)
  set(_okuread_assets_default "${OKUREAD_WORK_DIR}")
endif()
set(OKUREAD_ASSETS_DIR "${_okuread_assets_default}" CACHE PATH "Shared models/engines root (auto-inherits primary checkout in git worktrees)")

if(NOT OKUREAD_TENSORRT_DIR AND DEFINED ENV{TENSORRT_ROOT} AND NOT "$ENV{TENSORRT_ROOT}" STREQUAL "")
  file(TO_CMAKE_PATH "$ENV{TENSORRT_ROOT}" _okuread_trt_default)
else()
  set(_okuread_trt_default "")
endif()
set(OKUREAD_TENSORRT_DIR "${_okuread_trt_default}" CACHE PATH "Global TensorRT SDK root (defaults to TENSORRT_ROOT)")
if(NOT OKUREAD_TENSORRT_DIR OR NOT EXISTS "${OKUREAD_TENSORRT_DIR}/include/NvInfer.h")
  message(FATAL_ERROR "TensorRT SDK headers (include/NvInfer.h) not found. Set TENSORRT_ROOT or -DOKUREAD_TENSORRT_DIR=<path>.")
endif()
add_library(oku_read_ocr_kernels STATIC
  cuda/ocr_detect_input.cu
  cuda/ocr_detect_post.cu
  cuda/ocr_recognize.cu
  cuda/ocr_palette.cu
  cuda/ocr_ink_cover.cu
  cuda/ocr_ink_fit.cu
  cuda/verified_ocr_hash.cu
  cuda/verified_source_hash.cu
  cuda/verified_spatial_hash.cu)
set_target_properties(oku_read_ocr_kernels PROPERTIES CUDA_STANDARD 20 CUDA_STANDARD_REQUIRED ON)
list(LENGTH CMAKE_CUDA_ARCHITECTURES _okuread_cuda_arch_count)
if(_okuread_cuda_arch_count GREATER 1)
  target_compile_options(oku_read_ocr_kernels PRIVATE $<$<COMPILE_LANGUAGE:CUDA>:SHELL:--threads ${_okuread_cuda_arch_count}>)
  cmake_host_system_information(RESULT _okuread_logical_cores QUERY NUMBER_OF_LOGICAL_CORES)
  math(EXPR _okuread_cuda_pool_depth "${_okuread_logical_cores} / ${_okuread_cuda_arch_count}")
  if(_okuread_cuda_pool_depth LESS 1)
    set(_okuread_cuda_pool_depth 1)
  endif()
  set_property(GLOBAL APPEND PROPERTY JOB_POOLS "okuread_cuda=${_okuread_cuda_pool_depth}")
  set_target_properties(oku_read_ocr_kernels PROPERTIES JOB_POOL_COMPILE okuread_cuda)
endif()
target_include_directories(oku_read_ocr_kernels PUBLIC include)
target_include_directories(oku_read_ocr_kernels PRIVATE src/prototype)
target_compile_definitions(oku_read_ocr_kernels PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX)
target_link_libraries(oku_read_ocr_kernels PUBLIC CUDA::cudart_static user32)
add_library(oku_read_ocr_engine STATIC
  src/prototype/engine.cpp
  src/prototype/pipeline.cpp
  src/prototype/pipeline_detect.cpp
  src/prototype/pipeline_recognize.cpp
  src/prototype/pipeline_appearance.cpp
  src/prototype/clock_request.cpp)
target_include_directories(oku_read_ocr_engine PUBLIC src/prototype)
target_include_directories(oku_read_ocr_engine SYSTEM PRIVATE "${OKUREAD_TENSORRT_DIR}/include")
target_link_libraries(oku_read_ocr_engine PUBLIC oku_read_core oku_read_ocr_kernels CUDA::cuda_driver bcrypt shell32 ole32 d3d11 dxgi)
# Opt-in measurement only. No CTest entry, default build or release dependency.
add_executable(oku_read_ocr_accuracy EXCLUDE_FROM_ALL tools/bench/ocr_accuracy_main.cpp)
target_include_directories(oku_read_ocr_accuracy PRIVATE src/native)
target_link_libraries(oku_read_ocr_accuracy PRIVATE oku_read_ocr_engine oku_read_native_decoder)
target_compile_definitions(oku_read_rerender_accuracy PRIVATE OKUREAD_BENCH_OCR=1)
target_link_libraries(oku_read_rerender_accuracy PRIVATE oku_read_ocr_engine oku_read_native_decoder)
add_executable(oku_read_prepare tools/prototype/prepare_main.cpp tools/probes/direct_capture/probe.manifest)
target_link_libraries(oku_read_prepare PRIVATE oku_read_ocr_engine)
add_library(oku_read_capture_runtime STATIC src/prototype/capture.cpp src/prototype/owned_frame.cpp src/prototype/gpu_copy.cpp)
target_link_libraries(oku_read_capture_runtime PUBLIC oku_read_ocr_engine d3d11 dxgi windowsapp)

add_executable(oku_read_worker tools/prototype/worker_main.cpp tools/prototype/runtime.manifest)
okuread_app_resources(oku_read_worker)
target_link_libraries(oku_read_worker PRIVATE oku_read_capture_runtime gdi32 windowscodecs)

# Qt6 is optional and used only by the differential oracle (oku_read_snapshot_check)
# and offline diagnostic tool (oku_read_image_diagnostic), never by shipping binaries.
if(DEFINED ENV{QT6_DIR} AND NOT "$ENV{QT6_DIR}" STREQUAL "")
  file(TO_CMAKE_PATH "$ENV{QT6_DIR}" _okuread_qt6_hint)
  list(PREPEND CMAKE_PREFIX_PATH "${_okuread_qt6_hint}")
endif()
find_package(Qt6 6.9 QUIET COMPONENTS Core Gui)
if(Qt6_FOUND)
  add_executable(oku_read_image_diagnostic tools/prototype/image_diagnostic_main.cpp)
  target_include_directories(oku_read_image_diagnostic PRIVATE src/native src/reading src/raster tools/prototype/minimal_reading)
  target_link_libraries(oku_read_image_diagnostic PRIVATE oku_read_ocr_engine oku_read_overlay_surface Qt6::Gui gdi32 comctl32 windowscodecs ole32 windowsapp)
  add_custom_command(TARGET oku_read_image_diagnostic POST_BUILD COMMAND "${CMAKE_COMMAND}" -E copy_if_different $<TARGET_RUNTIME_DLLS:oku_read_image_diagnostic> $<TARGET_FILE_DIR:oku_read_image_diagnostic> COMMAND_EXPAND_LISTS)

  add_executable(oku_read_snapshot_check tools/prototype/snapshot_check_main.cpp)
  target_include_directories(oku_read_snapshot_check PRIVATE src/prototype src/native src/reading tools/prototype/minimal_reading)
  target_link_libraries(oku_read_snapshot_check PRIVATE oku_read_core Qt6::Gui)
  add_custom_command(TARGET oku_read_snapshot_check POST_BUILD COMMAND "${CMAKE_COMMAND}" -E copy_if_different $<TARGET_RUNTIME_DLLS:oku_read_snapshot_check> $<TARGET_FILE_DIR:oku_read_snapshot_check> COMMAND_EXPAND_LISTS)
else()
  message(STATUS "Qt6 not found (set QT6_DIR or CMAKE_PREFIX_PATH to enable dev-only oku_read_snapshot_check and oku_read_image_diagnostic).")
endif()

# Keep UI compilation decoupled from CUDA; build the shipping closure through
# the aggregate target instead of chaining oku_read objects behind oku_read_worker.
add_custom_target(oku_read_shipping DEPENDS oku_read oku_read_document oku_read_worker oku_read_snapshot_decoder)

if(OKUREAD_BUILD_TESTS)
  if(OKUREAD_ENABLE_ISOLATED_UI_TESTS)
    # Only the app, its helpers and the private host/probe are needed. The
    # independent Qt oracle remains preferred when installed.
    add_custom_target(oku_read_isolated_ui DEPENDS oku_read_shipping oku_read_desktop_host oku_read_native_app_probe)
    if(TARGET oku_read_snapshot_check)
      add_dependencies(oku_read_isolated_ui oku_read_snapshot_check)
    endif()
  endif()
  # Owner-visible probes; run only with the desktop reserved.
  add_executable(oku_read_exclusion_probe EXCLUDE_FROM_ALL tools/prototype/exclusion_probe_main.cpp tools/prototype/runtime.manifest)
  target_link_libraries(oku_read_exclusion_probe PRIVATE oku_read_warnings d3d11 dxgi dwmapi windowsapp)
  add_executable(oku_read_capture_timing_probe EXCLUDE_FROM_ALL tools/prototype/capture_timing_probe_main.cpp tools/prototype/runtime.manifest)
  target_link_libraries(oku_read_capture_timing_probe PRIVATE oku_read_warnings d3d11 dxgi dwmapi windowsapp)

  # Core window-free prototype unit tests.
  add_executable(oku_read_recognition_word_tests tests/recognition_word_tests.cpp)
  target_include_directories(oku_read_recognition_word_tests PRIVATE src/prototype ${CUDAToolkit_INCLUDE_DIRS})
  target_link_libraries(oku_read_recognition_word_tests PRIVATE oku_read_core)
  add_test(NAME prototype_recognition_words COMMAND oku_read_recognition_word_tests)
  set_tests_properties(prototype_recognition_words PROPERTIES LABELS "headless;window-free" TIMEOUT 15)

  if(Qt6_FOUND)
    add_test(NAME prototype_file_image_decode COMMAND oku_read_image_diagnostic --self-test)
    set_tests_properties(prototype_file_image_decode PROPERTIES LABELS "headless;window-free" TIMEOUT 10)
    add_test(NAME prototype_native_snapshot_decode COMMAND oku_read_snapshot_check --self-test)
    set_tests_properties(prototype_native_snapshot_decode PROPERTIES LABELS "headless;window-free" TIMEOUT 10)

    # Independent Qt oracle vs native decoder differential/malformed/resident suites.
    foreach(suite differential malformed resident)
      add_test(NAME native_snapshot_decoder_${suite} COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_SOURCE_DIR}/tests/native_decoder_${suite}.py")
    endforeach()
    set_tests_properties(prototype_native_snapshot_decoder_self_test native_snapshot_decoder_unit
      native_snapshot_decoder_differential native_snapshot_decoder_malformed native_snapshot_decoder_resident
      PROPERTIES LABELS "headless;window-free"
      ENVIRONMENT "OKUREAD_ORACLE=$<TARGET_FILE:oku_read_snapshot_check>;OKUREAD_HELPER=$<TARGET_FILE:oku_read_snapshot_decoder>;OKUREAD_TEST_DICTIONARY=${OKUREAD_ASSETS_DIR}/models/rec/medium/dictionary.bin")
    set_tests_properties(native_snapshot_decoder_differential PROPERTIES TIMEOUT 120)
    set_tests_properties(native_snapshot_decoder_malformed native_snapshot_decoder_resident PROPERTIES TIMEOUT 60)
  else()
    set_tests_properties(prototype_native_snapshot_decoder_self_test native_snapshot_decoder_unit
      PROPERTIES LABELS "headless;window-free"
      ENVIRONMENT "OKUREAD_HELPER=$<TARGET_FILE:oku_read_snapshot_decoder>;OKUREAD_TEST_DICTIONARY=${OKUREAD_ASSETS_DIR}/models/rec/medium/dictionary.bin")
  endif()

  # Only generated, private-app scenarios belong to the isolated-ui selection.
  # Scheduled across CTest-allocated private desktops (1 per active journey).
  foreach(scenario snapshot document close_paths hotkey_toggle refresh_timeout pause_ready auto_retained auto_stops settings_persist settings_shortcuts settings_screenshots preparation_lifecycle preparation_cancel virtual_desktop_manual theme_contrast reflow_225)
    add_test(NAME native_runtime_${scenario} COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_SOURCE_DIR}/tools/prototype/native_runtime_test.py" --directory "$<TARGET_FILE_DIR:oku_read>" --case ${scenario})
    set_tests_properties(native_runtime_${scenario} PROPERTIES LABELS "headless;isolated-ui" SKIP_RETURN_CODE 77 TIMEOUT 90 RESOURCE_GROUPS "desktops:1")
  endforeach()

  # Core GPU / worker / offscreen contracts.
  add_executable(oku_read_model_residency_process_tests tests/model_residency_process_tests.cpp src/native/broker.cpp src/prototype/process_deadline.cpp tools/prototype/runtime.manifest)
  target_include_directories(oku_read_model_residency_process_tests PRIVATE src/native src/prototype src/reading)
  target_link_libraries(oku_read_model_residency_process_tests PRIVATE oku_read_core user32 dwmapi)
  add_dependencies(oku_read_model_residency_process_tests oku_read_worker oku_read_snapshot_decoder)
  add_test(NAME model_residency_process COMMAND oku_read_model_residency_process_tests "$<TARGET_FILE_DIR:oku_read_worker>")
  set_tests_properties(model_residency_process PROPERTIES LABELS "headless;offscreen" TIMEOUT 25 SKIP_RETURN_CODE 77 RESOURCE_LOCK okuread_gpu)

  add_executable(oku_read_graph_replay_tests tests/graph_replay_tests.cpp)
  target_link_libraries(oku_read_graph_replay_tests PRIVATE oku_read_ocr_engine)
  add_test(NAME native_runtime_graph_replay COMMAND oku_read_graph_replay_tests)
  set_tests_properties(native_runtime_graph_replay PROPERTIES LABELS headless SKIP_RETURN_CODE 77 TIMEOUT 90 RESOURCE_LOCK okuread_gpu)

  add_executable(oku_read_verified_cache_tests tests/verified_inference_cache_tests.cpp)
  target_include_directories(oku_read_verified_cache_tests PRIVATE tests src/prototype)
  target_link_libraries(oku_read_verified_cache_tests PRIVATE oku_read_capture_runtime gdi32 windowscodecs)
  add_test(NAME native_runtime_verified_cache COMMAND oku_read_verified_cache_tests)
  set_tests_properties(native_runtime_verified_cache PROPERTIES LABELS headless SKIP_RETURN_CODE 77 TIMEOUT 120 RESOURCE_LOCK okuread_gpu
    ENVIRONMENT "OKUREAD_TEST_ATLAS_OFF=1;OKUREAD_TEST_RECOGNIZER_OFF=1;OKUREAD_TEST_VERIFIED_CACHE=1;OKUREAD_TEST_SOURCE_PROOF=1;OKUREAD_TEST_CACHE_COLLISION=1;OKUREAD_TEST_CACHE_TRACE=1")

  add_executable(oku_read_owned_copy_slot_tests tests/owned_copy_slot_tests.cpp tools/probes/direct_capture/reader_gate.cpp tools/prototype/runtime.manifest)
  target_include_directories(oku_read_owned_copy_slot_tests PRIVATE src/prototype tools/probes/direct_capture)
  target_link_libraries(oku_read_owned_copy_slot_tests PRIVATE oku_read_capture_runtime)
  add_test(NAME native_runtime_owned_copy_slot COMMAND oku_read_owned_copy_slot_tests)
  set_tests_properties(native_runtime_owned_copy_slot PROPERTIES LABELS headless SKIP_RETURN_CODE 77 TIMEOUT 60 RESOURCE_LOCK okuread_gpu)

  add_executable(oku_read_line_appearance_tests tests/line_appearance_tests.cpp)
  target_include_directories(oku_read_line_appearance_tests PRIVATE src/prototype)
  target_link_libraries(oku_read_line_appearance_tests PRIVATE oku_read_ocr_engine)
  add_test(NAME native_runtime_line_appearance COMMAND oku_read_line_appearance_tests)
  set_tests_properties(native_runtime_line_appearance PROPERTIES LABELS headless TIMEOUT 30 RESOURCE_LOCK okuread_gpu)

  add_executable(oku_read_gpu_tests tests/prototype_gpu_tests.cpp)
  target_link_libraries(oku_read_gpu_tests PRIVATE oku_read_ocr_engine)
  add_test(NAME prototype_gpu_algorithms COMMAND oku_read_gpu_tests)
  set_tests_properties(prototype_gpu_algorithms PROPERTIES LABELS offscreen TIMEOUT 30 RESOURCE_LOCK okuread_gpu)

  add_test(NAME prototype_runtime_offscreen COMMAND oku_read_worker --offscreen-self-test)
  set_tests_properties(prototype_runtime_offscreen PROPERTIES LABELS offscreen TIMEOUT 30 RESOURCE_LOCK okuread_gpu)

  set(_okuread_indep_bins
    --binary "$<TARGET_FILE:oku_read>"
    --binary "$<TARGET_FILE:oku_read_document>"
    --binary "$<TARGET_FILE:oku_read_worker>"
    --binary "$<TARGET_FILE:oku_read_snapshot_decoder>")
  if(Qt6_FOUND)
    list(APPEND _okuread_indep_bins --binary "$<TARGET_FILE:oku_read_snapshot_check>")
  endif()
  add_test(NAME prototype_binary_independence COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_SOURCE_DIR}/tools/check_independence.py"
    ${_okuread_indep_bins})
  set_tests_properties(prototype_binary_independence PROPERTIES LABELS "headless;window-free" TIMEOUT 15)
endif()
