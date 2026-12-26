# OCR CUDA kernels shared by the Windows prototype (Prototype.cmake) and the
# Linux CUDA build (CMakeLists.txt). Requires enable_language(CUDA) and
# find_package(CUDAToolkit).
if(TARGET oku_read_ocr_kernels)
  return()
endif()
add_library(oku_read_ocr_kernels STATIC
  cuda/ocr_detect_input.cu
  cuda/ocr_detect_post.cu
  cuda/ocr_recognize.cu
  cuda/ocr_palette.cu
  cuda/ocr_ink_cover.cu
  cuda/ocr_ink_fit.cu
  cuda/ocr_model_ops.cu
  cuda/ocr_pyramid_head.cu
  cuda/ocr_backbone_unit.cu
  cuda/ocr_stem.cu
  cuda/ocr_text_encoder.cu
  cuda/ocr_tiny_head.cu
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
if(WIN32)
  target_compile_definitions(oku_read_ocr_kernels PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX)
  target_link_libraries(oku_read_ocr_kernels PUBLIC CUDA::cudart_static user32)
else()
  target_link_libraries(oku_read_ocr_kernels PUBLIC CUDA::cudart_static)
endif()
