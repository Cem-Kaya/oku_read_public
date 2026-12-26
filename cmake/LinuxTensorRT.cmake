# Linux uses the platform's native TensorRT libraries on both x86-64 and
# ARM64 SBSA. Keep the bare CUDA kernel preset usable without that SDK.
find_path(OKUREAD_TRT_HEADERS NvInfer.h HINTS ENV TENSORRT_ROOT PATH_SUFFIXES include REQUIRED)
find_library(OKUREAD_TRT_RUNTIME nvinfer HINTS ENV TENSORRT_ROOT PATH_SUFFIXES lib lib64 REQUIRED)
find_library(OKUREAD_TRT_PARSER nvonnxparser HINTS ENV TENSORRT_ROOT PATH_SUFFIXES lib lib64 REQUIRED)
add_executable(oku_read_linux_cuda_worker tools/linux/worker_main.cpp
  src/prototype/engine.cpp src/prototype/model_plugins.cpp src/prototype/pipeline.cpp src/prototype/pipeline_detect.cpp
  src/prototype/pipeline_recognize.cpp src/prototype/pipeline_appearance.cpp
  src/prototype/clock_request_linux.cpp)
target_compile_definitions(oku_read_linux_cuda_worker PRIVATE OKUREAD_USE_TENSORRT=1)
target_include_directories(oku_read_linux_cuda_worker SYSTEM PRIVATE "${OKUREAD_TRT_HEADERS}")
target_link_libraries(oku_read_linux_cuda_worker PRIVATE oku_read_native_decoder oku_read_ocr_kernels
  CUDA::cuda_driver "${OKUREAD_TRT_RUNTIME}" "${OKUREAD_TRT_PARSER}" ${CMAKE_DL_LIBS} Threads::Threads)
if(OKUREAD_BUILD_TESTS)
  set(OKUREAD_CUDA_ASSETS "${OKUREAD_WORK_DIR}" CACHE PATH "Pinned models and writable local TensorRT engine cache")
  add_test(NAME linux_cuda_worker COMMAND "${Python3_EXECUTABLE}" -B
    "${CMAKE_SOURCE_DIR}/tests/linux_cpu_worker.py" "$<TARGET_FILE:oku_read_linux_cuda_worker>"
    "${OKUREAD_CUDA_ASSETS}/models" cuda)
  # TensorRT dlopens builder resources by soname, including for a non-system SDK.
  get_filename_component(trt_dir "${OKUREAD_TRT_RUNTIME}" DIRECTORY)
  set_tests_properties(linux_cuda_worker PROPERTIES
    ENVIRONMENT_MODIFICATION "LD_LIBRARY_PATH=path_list_prepend:${trt_dir}"
    LABELS "headless;window-free;gpu" RESOURCE_LOCK okuread_gpu TIMEOUT 900)
endif()
