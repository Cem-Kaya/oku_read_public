# DXIL versions of the Vulkan OCR shaders for the Windows DirectML worker.
# glslc, spirv-cross and dxc come from the Vulkan SDK (dxc also ships in the
# Windows SDK). They are build tools only: the binaries need no Vulkan runtime.
include_guard(GLOBAL)

# Generates <okuread/directml/NAME_dxil.hpp> for every OCR shader and makes
# them available to target's sources.
function(okuread_directml_shaders target)
  if(NOT TARGET oku_read_directml_shaders)
    foreach(_tool GLSLC=glslc SPIRV_CROSS=spirv-cross DXC=dxc)
      string(REGEX MATCH "^([^=]+)=(.+)$" _ "${_tool}")
      find_program(OKUREAD_${CMAKE_MATCH_1} NAMES ${CMAKE_MATCH_2}
        HINTS "$ENV{VULKAN_SDK}/Bin" "$ENV{WindowsSdkVerBinPath}/x64" REQUIRED)
    endforeach()
    if(NOT Python3_EXECUTABLE)
      find_package(Python3 3.11 REQUIRED COMPONENTS Interpreter)
    endif()

    cmake_path(GET CMAKE_CURRENT_FUNCTION_LIST_DIR PARENT_PATH _root)
    set(_script "${_root}/tools/directml/compile_shader.py")
    set(_headers)
    foreach(_name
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
      ocr_recognize_argmax
      ocr_word_palette)
      set(_source "${_root}/src/vulkan/shaders/${_name}.comp")
      set(_header "${CMAKE_BINARY_DIR}/generated/okuread/directml/${_name}_dxil.hpp")
      add_custom_command(
        OUTPUT "${_header}"
        COMMAND "${Python3_EXECUTABLE}" -B "${_script}"
          --glslc "${OKUREAD_GLSLC}" --spirv-cross "${OKUREAD_SPIRV_CROSS}" --dxc "${OKUREAD_DXC}"
          --source "${_source}" --symbol "${_name}"
          --work-dir "${CMAKE_BINARY_DIR}/generated/directml" --header "${_header}"
        DEPENDS "${_source}" "${_script}"
        COMMENT "Compiling DirectML shader ${_name}"
        VERBATIM)
      list(APPEND _headers "${_header}")
    endforeach()
    add_custom_target(oku_read_directml_shaders DEPENDS ${_headers})
  endif()
  add_dependencies(${target} oku_read_directml_shaders)
  target_include_directories(${target} PRIVATE "${CMAKE_BINARY_DIR}/generated")
endfunction()
