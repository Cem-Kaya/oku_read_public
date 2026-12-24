add_library(oku_read_cpu_ocr STATIC
  src/cpu/engine.cpp src/cpu/kernels.cpp src/gpu/ocr_tokens.cpp
  src/gpu/ocr_pipeline.cpp src/gpu/dictionary.cpp)
target_sources(oku_read_cpu_ocr PRIVATE src/cpu/argmax.cpp)
# Compile only the specialized translation units with a higher ISA. The
# compiler target, not the build machine, decides which variants exist.
if((MSVC AND CMAKE_CXX_COMPILER_ARCHITECTURE_ID STREQUAL "x64") OR
   (NOT MSVC AND CMAKE_SYSTEM_PROCESSOR MATCHES "^(x86_64|AMD64|amd64)$"))
  target_compile_definitions(oku_read_cpu_ocr PRIVATE OKUREAD_X86_SIMD=1)
  target_sources(oku_read_cpu_ocr PRIVATE src/cpu/argmax_avx2.cpp src/cpu/argmax_avx512.cpp)
  if(MSVC)
    set_source_files_properties(src/cpu/argmax_avx2.cpp PROPERTIES COMPILE_OPTIONS "/arch:AVX2")
    set_source_files_properties(src/cpu/argmax_avx512.cpp PROPERTIES COMPILE_OPTIONS "/arch:AVX512")
  else()
    set_source_files_properties(src/cpu/argmax_avx2.cpp PROPERTIES COMPILE_OPTIONS "-mavx2")
    set_source_files_properties(src/cpu/argmax_avx512.cpp PROPERTIES COMPILE_OPTIONS "-mavx512f")
  endif()
endif()
target_compile_definitions(oku_read_cpu_ocr PUBLIC OKUREAD_USE_CPU=1)
target_include_directories(oku_read_cpu_ocr PUBLIC src/cpu src/gpu)
target_link_libraries(oku_read_cpu_ocr PUBLIC oku_read_core oku_read_native_decoder)

# Keep IEEE finite checks and baseline ISA compatibility. MLAS dispatches
# its own AVX/NEON kernels. Limit aggressive inlining to optimized builds.
if(MSVC)
  target_compile_options(oku_read_cpu_ocr PRIVATE "$<$<CONFIG:Release>:/O2;/Ob3;/fp:contract>")
else()
  target_compile_options(oku_read_cpu_ocr PRIVATE "$<$<CONFIG:Release>:-O3;-fno-math-errno;-ffp-contract=fast>")
endif()

# Optional inference engines are qualified per build. The standard
# redistributable uses ORT CPU with its own runtime ISA selection.
option(OKUREAD_CPU_ONEDNN "Try an installed ONNX Runtime oneDNN CPU provider" OFF)
option(OKUREAD_CPU_ARM_BF16 "Allow MLAS BF16 GEMM on capable ARM64 CPUs" OFF)
if(OKUREAD_CPU_ONEDNN)
  target_compile_definitions(oku_read_cpu_ocr PRIVATE OKUREAD_CPU_ONEDNN=1)
endif()
if(OKUREAD_CPU_ARM_BF16)
  target_compile_definitions(oku_read_cpu_ocr PRIVATE OKUREAD_CPU_ARM_BF16=1)
endif()

if(WIN32)
  target_include_directories(oku_read_cpu_ocr SYSTEM PRIVATE "${OKUREAD_DIRECTML_SDK}/include")
  target_link_libraries(oku_read_cpu_ocr PRIVATE "${OKUREAD_DIRECTML_SDK}/onnxruntime.lib")
else()
  find_package(Threads REQUIRED)
  find_path(OKUREAD_ORT_INCLUDE onnxruntime_cxx_api.h PATH_SUFFIXES onnxruntime onnxruntime/core/session REQUIRED)
  find_library(OKUREAD_ORT_LIBRARY onnxruntime REQUIRED)
  target_include_directories(oku_read_cpu_ocr SYSTEM PRIVATE "${OKUREAD_ORT_INCLUDE}")
  target_link_libraries(oku_read_cpu_ocr PRIVATE "${OKUREAD_ORT_LIBRARY}" Threads::Threads)
  add_executable(oku_read_linux_cpu_worker tools/linux/worker_main.cpp)
  target_link_libraries(oku_read_linux_cpu_worker PRIVATE oku_read_cpu_ocr)
endif()
