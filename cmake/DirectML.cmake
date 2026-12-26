# Only this Windows worker and its generated tests acquire the D3D12/ORT dependencies.
include(cmake/DirectMLShaders.cmake)
find_package(Python3 3.11 REQUIRED COMPONENTS Interpreter)
set(_dml_arch "x64")
set(_sdk_suffix "")
if(CMAKE_CXX_COMPILER_ARCHITECTURE_ID STREQUAL "ARM64" OR MSVC_CXX_ARCHITECTURE_ID STREQUAL "ARM64")
  set(_dml_arch "arm64")
  set(_sdk_suffix "-arm64")
elseif(OKUREAD_TARGET_ARM64)
  message(FATAL_ERROR "The ARM64 preset requires the MSVC ARM64 environment (vcvarsall.bat x64_arm64).")
endif()
set(OKUREAD_DIRECTML_SDK "${OKUREAD_WORK_DIR}/deps/directml${_sdk_suffix}" CACHE PATH "Pinned DirectML and ONNX Runtime SDK")
set(OKUREAD_DIRECTML_MODELS "${OKUREAD_WORK_DIR}/models" CACHE PATH "Offline DirectML models and dictionary")
if(NOT EXISTS "${OKUREAD_DIRECTML_SDK}/include/onnxruntime_cxx_api.h")
  message(FATAL_ERROR "Prepare the SDK with tools/directml/prepare.py or set OKUREAD_DIRECTML_SDK")
endif()
add_library(oku_read_directml STATIC
  src/directml/context.cpp src/directml/engine.cpp src/directml/win_capture.cpp
  src/gpu/dictionary.cpp src/gpu/ocr_kernels.cpp src/gpu/ocr_tokens.cpp src/gpu/ocr_pipeline.cpp)
target_compile_definitions(oku_read_directml PUBLIC OKUREAD_USE_DIRECTML=1)
target_include_directories(oku_read_directml PUBLIC src/directml src/gpu)
target_include_directories(oku_read_directml SYSTEM PRIVATE "${OKUREAD_DIRECTML_SDK}/include")
target_link_libraries(oku_read_directml PUBLIC oku_read_core oku_read_native_decoder
  d3d11 d3d12 dxgi windowsapp "${OKUREAD_DIRECTML_SDK}/onnxruntime.lib" "${OKUREAD_DIRECTML_SDK}/DirectML.lib")
okuread_directml_shaders(oku_read_directml)
add_executable(oku_read_directml_worker tools/directml/worker_main.cpp tools/prototype/runtime.manifest)
okuread_app_resources(oku_read_directml_worker)
target_link_libraries(oku_read_directml_worker PRIVATE oku_read_directml oku_read_monitors)
target_compile_definitions(oku_read PRIVATE OKUREAD_HAS_DIRECTML_WORKER=1)
if(NOT OKUREAD_ENABLE_PROTOTYPE)
  target_compile_definitions(oku_read PRIVATE OKUREAD_DIRECTML_ONLY=1)
  add_custom_target(oku_read_shipping DEPENDS oku_read oku_read_document oku_read_snapshot_decoder oku_read_directml_worker)
endif()

add_custom_target(oku_read_directml_models
  COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_SOURCE_DIR}/tools/directml/stage_models.py"
    --arch "${_dml_arch}" --sdk "${OKUREAD_DIRECTML_SDK}" --models "${OKUREAD_DIRECTML_MODELS}" --output "${CMAKE_CURRENT_BINARY_DIR}"
  VERBATIM)
add_dependencies(oku_read_directml_worker oku_read_directml_models)
add_executable(oku_read_directml_ocr_cli EXCLUDE_FROM_ALL tools/linux/vulkan_ocr_cli.cpp)
target_link_libraries(oku_read_directml_ocr_cli PRIVATE oku_read_directml)
add_dependencies(oku_read_directml_ocr_cli oku_read_directml_models)
include(cmake/CpuOcr.cmake)
foreach(_backend directml cpu)
  set(_library "oku_read_${_backend}")
  if(_backend STREQUAL "cpu")
    set(_library oku_read_cpu_ocr)
  endif()
  add_executable(oku_read_${_backend}_accuracy EXCLUDE_FROM_ALL tools/bench/portable_accuracy_main.cpp)
  target_include_directories(oku_read_${_backend}_accuracy PRIVATE src/native)
  target_link_libraries(oku_read_${_backend}_accuracy PRIVATE ${_library})
  add_dependencies(oku_read_${_backend}_accuracy oku_read_directml_models)
endforeach()
add_executable(oku_read_cpu_worker tools/directml/worker_main.cpp src/cpu/capture.cpp tools/prototype/runtime.manifest)
okuread_app_resources(oku_read_cpu_worker)
target_link_libraries(oku_read_cpu_worker PRIVATE oku_read_cpu_ocr oku_read_monitors d3d11 windowsapp)
target_compile_definitions(oku_read PRIVATE OKUREAD_HAS_CPU_WORKER=1)
add_dependencies(oku_read_cpu_worker oku_read_directml_models)

if(OKUREAD_BUILD_TESTS)
  add_test(NAME directml_model_staging COMMAND "${Python3_EXECUTABLE}" -B
    "${CMAKE_SOURCE_DIR}/installer/test_directml_payload.py")
  set_tests_properties(directml_model_staging PROPERTIES LABELS "headless;window-free" TIMEOUT 60)
  add_executable(oku_read_directml_win_capture_tests tests/directml_win_capture_tests.cpp)
  target_link_libraries(oku_read_directml_win_capture_tests PRIVATE oku_read_directml)
  add_test(NAME directml_win_capture COMMAND oku_read_directml_win_capture_tests)
  set_tests_properties(directml_win_capture PROPERTIES LABELS "headless;window-free;gpu"
    TIMEOUT 60 RESOURCE_LOCK okuread_gpu SKIP_RETURN_CODE 77)
  if(NOT OKUREAD_INSTALLED_LAYOUT)
    add_test(NAME cpu_worker_protocol COMMAND "${Python3_EXECUTABLE}" -B
      "${CMAKE_SOURCE_DIR}/tests/directml_worker_protocol.py"
      "$<TARGET_FILE:oku_read_cpu_worker>" "$<TARGET_FILE:oku_read_snapshot_decoder>")
    set_tests_properties(cpu_worker_protocol PROPERTIES LABELS "headless;window-free" TIMEOUT 120
      ENVIRONMENT "OKUREAD_DIRECTML_REQUIRE_EXECUTION=1")
    add_test(NAME directml_worker_protocol COMMAND "${Python3_EXECUTABLE}" -B
      "${CMAKE_SOURCE_DIR}/tests/directml_worker_protocol.py"
      "$<TARGET_FILE:oku_read_directml_worker>" "$<TARGET_FILE:oku_read_snapshot_decoder>")
    set_tests_properties(directml_worker_protocol PROPERTIES LABELS "headless;window-free;gpu"
      TIMEOUT 90 RESOURCE_LOCK okuread_gpu SKIP_RETURN_CODE 77)
  endif()
endif()
