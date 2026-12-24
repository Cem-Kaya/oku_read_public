# Windows Vulkan OCR worker: Windows Graphics Capture and D3D11 texture import
# on ncnn's Vulkan device. Include after cmake/VulkanKernels.cmake.
if(NOT (WIN32 AND OKUREAD_ENABLE_VULKAN AND OKUREAD_ENABLE_DIRECTML))
  return()
endif()
if(NOT TARGET oku_read_vulkan_ocr)
  message(FATAL_ERROR "Include cmake/VulkanKernels.cmake, with ncnn available, before cmake/WindowsVulkan.cmake.")
endif()

add_library(oku_read_vulkan_capture STATIC src/vulkan/win_capture.cpp)
target_include_directories(oku_read_vulkan_capture PUBLIC src/prototype)
target_link_libraries(oku_read_vulkan_capture PUBLIC oku_read_vulkan_kernels d3d11 dxgi windowsapp)

add_executable(oku_read_vulkan_worker tools/vulkan/worker_main.cpp tools/prototype/runtime.manifest)
okuread_app_resources(oku_read_vulkan_worker)
target_link_libraries(oku_read_vulkan_worker PRIVATE
  oku_read_vulkan_ocr oku_read_vulkan_capture oku_read_monitors delayimp)
# The graphics driver installs vulkan-1.dll. Without it the worker must start
# and decline with exit code 78, not fail to load.
target_link_options(oku_read_vulkan_worker PRIVATE /DELAYLOAD:vulkan-1.dll)
