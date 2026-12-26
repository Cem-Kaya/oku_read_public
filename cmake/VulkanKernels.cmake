# Vulkan compute kernels and optional ncnn Vulkan OCR pipeline for Windows and Linux.
# Compiles GLSL compute shaders to SPIR-V at build time using
# glslc (shaderc), validates every module with spirv-val when available, and
# embeds the SPIR-V words into C++ headers so shipping binaries need no runtime
# shader compiler.
if(TARGET oku_read_vulkan_kernels)
  return()
endif()

option(OKUREAD_VULKAN_REQUIRE_NCNN "Fail configure if ncnn or spirv-val is unavailable in Vulkan builds" OFF)
find_package(Vulkan REQUIRED)
find_program(OKUREAD_GLSLC NAMES glslc REQUIRED)
if(OKUREAD_VULKAN_REQUIRE_NCNN)
  find_program(OKUREAD_SPIRV_VAL NAMES spirv-val REQUIRED)
else()
  find_program(OKUREAD_SPIRV_VAL NAMES spirv-val)
endif()

function(okuread_add_vulkan_shader out_header source_comp symbol)
  get_filename_component(_name "${source_comp}" NAME_WE)
  set(_spv "${CMAKE_BINARY_DIR}/generated/spirv/${_name}.spv")
  set(_hdr "${CMAKE_BINARY_DIR}/generated/okuread/vulkan/spirv/${_name}_spv.hpp")
  file(MAKE_DIRECTORY "${CMAKE_BINARY_DIR}/generated/spirv")
  file(MAKE_DIRECTORY "${CMAKE_BINARY_DIR}/generated/okuread/vulkan/spirv")
  set(_cmd
    COMMAND "${OKUREAD_GLSLC}" --target-env=vulkan1.1 -O "${CMAKE_SOURCE_DIR}/${source_comp}" -o "${_spv}")
  if(OKUREAD_SPIRV_VAL)
    list(APPEND _cmd COMMAND "${OKUREAD_SPIRV_VAL}" --target-env vulkan1.1 "${_spv}")
  endif()
  list(APPEND _cmd
    COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_SOURCE_DIR}/tools/linux/embed_spv.py" "${_spv}" "${_hdr}" "${symbol}")
  add_custom_command(
    OUTPUT "${_spv}" "${_hdr}"
    ${_cmd}
    DEPENDS "${CMAKE_SOURCE_DIR}/${source_comp}" "${CMAKE_SOURCE_DIR}/tools/linux/embed_spv.py"
    COMMENT "Compiling and embedding Vulkan shader ${source_comp}"
    VERBATIM)
  set(${out_header} "${_hdr}" PARENT_SCOPE)
endfunction()

set(_okuread_vk_shaders)
foreach(_shader
  verified_ocr_hash
  ocr_detect_input
  ocr_detect_init
  ocr_detect_connect
  ocr_detect_moments
  ocr_detect_axes
  ocr_detect_extents
  ocr_detect_boxes
  ocr_proposal_bounds
  ocr_proposal_boxes
  ocr_recognize_rectify
  ocr_word_palette
  ocr_recognize_argmax)
  okuread_add_vulkan_shader(_hdr "src/vulkan/shaders/${_shader}.comp" "${_shader}")
  list(APPEND _okuread_vk_shaders "${_hdr}")
endforeach()

add_library(oku_read_vulkan_kernels STATIC
  src/vulkan/context.cpp
  src/vulkan/verified_ocr_hash.cpp
  src/gpu/ocr_kernels.cpp
  ${_okuread_vk_shaders})
target_include_directories(oku_read_vulkan_kernels PUBLIC
  src/vulkan src/gpu
  "${CMAKE_BINARY_DIR}/generated")
target_link_libraries(oku_read_vulkan_kernels PUBLIC
  oku_read_core
  Vulkan::Vulkan)

if(OKUREAD_VULKAN_REQUIRE_NCNN OR WIN32)
  find_package(ncnn REQUIRED)
else()
  find_package(ncnn QUIET)
endif()
if(ncnn_FOUND)
  if(DEFINED NCNN_VULKAN AND NOT NCNN_VULKAN)
    message(FATAL_ERROR "OkuRead requires ncnn built with Vulkan support.")
  endif()
  add_library(oku_read_vulkan_ocr STATIC
    src/gpu/dictionary.cpp
    src/vulkan/ncnn_engine.cpp
    src/gpu/ocr_pipeline.cpp)
  target_include_directories(oku_read_vulkan_ocr PUBLIC src/vulkan)
  target_link_libraries(oku_read_vulkan_ocr PUBLIC
    oku_read_vulkan_kernels
    oku_read_native_decoder
    ncnn)
  if(NCNN_SHARED_LIB OR NOT NCNN_SIMPLEVK)
    target_compile_definitions(oku_read_vulkan_ocr PRIVATE OKUREAD_NCNN_HIDES_VULKAN=1)
  endif()

  add_executable(oku_read_vulkan_ocr_cli tools/linux/vulkan_ocr_cli.cpp)
  target_link_libraries(oku_read_vulkan_ocr_cli PRIVATE oku_read_vulkan_ocr)

  if(NOT WIN32)
    add_executable(oku_read_linux_worker tools/linux/worker_main.cpp)
    target_link_libraries(oku_read_linux_worker PRIVATE oku_read_vulkan_ocr)
  else()
    add_executable(oku_read_vulkan_inference EXCLUDE_FROM_ALL tools/bench/vulkan_inference.cpp)
    target_link_libraries(oku_read_vulkan_inference PRIVATE oku_read_vulkan_ocr)

    if(NCNN_SHARED_LIB OR NOT NCNN_SIMPLEVK)
      message(FATAL_ERROR "Windows GPU capture requires static ncnn with NCNN_SIMPLEVK=ON.")
    endif()
    # The upstream Windows archive exports include/ncnn but the source
    # includes ncnn/... to avoid collisions with the SDK and Win32 headers.
    get_filename_component(_ncnn_prefix "${ncnn_DIR}/../../.." ABSOLUTE)
    target_include_directories(oku_read_vulkan_ocr SYSTEM PRIVATE "${_ncnn_prefix}/include")
  endif()
else()
  message(STATUS "ncnn not found; building Vulkan compute kernels without the ncnn OCR pipeline.")
endif()
