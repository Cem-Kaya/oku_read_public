# Pure Win32 front-end, native raster engine, UI chrome, native snapshot decoder
# executable, document reader, and window-free native unit test binaries.
# Zero CUDA, TensorRT, or Qt dependencies.
# Note: oku_read_native_decoder static library is defined unconditionally in cmake/Core.cmake.

add_library(oku_read_monitors STATIC src/prototype/monitor_inventory.cpp)
target_link_libraries(oku_read_monitors PUBLIC oku_read_core user32 windowsapp)
target_include_directories(oku_read_monitors PUBLIC src/prototype)

add_library(oku_read_raster STATIC
  src/raster/glyph_fit.cpp
  src/raster/glyph_coverage.cpp
  src/raster/line_raster.cpp)
target_include_directories(oku_read_raster PUBLIC src/raster src/reading)
target_link_libraries(oku_read_raster PUBLIC oku_read_core gdi32 user32)

add_library(oku_read_overlay_surface STATIC
  src/native/overlay_surface.cpp
  src/native/block_visual.cpp)
target_include_directories(oku_read_overlay_surface PUBLIC src/native src/reading)
target_link_libraries(oku_read_overlay_surface PUBLIC oku_read_raster comctl32)

# Standalone measurement. Known word boxes exercise the native renderer
# without any OCR models. Prototype builds also support full-image OCR.
add_executable(oku_read_rerender_accuracy EXCLUDE_FROM_ALL tools/bench/rerender_accuracy_main.cpp)
target_include_directories(oku_read_rerender_accuracy PRIVATE tools/prototype)
target_link_libraries(oku_read_rerender_accuracy PRIVATE oku_read_overlay_surface)

add_library(oku_read_ui_paint STATIC src/native/toolbar_paint.cpp)
target_include_directories(oku_read_ui_paint PUBLIC src/native src/prototype)
target_link_libraries(oku_read_ui_paint PUBLIC oku_read_warnings gdi32 comctl32 dwmapi user32)

add_executable(oku_read_snapshot_decoder tools/prototype/snapshot_decoder_main.cpp tools/prototype/runtime.manifest)
okuread_app_resources(oku_read_snapshot_decoder)
target_link_libraries(oku_read_snapshot_decoder PRIVATE oku_read_native_decoder)

# The owner-readable Win32 front end is the application UI. No Qt Widgets shell,
# painted-text accessibility provider or Qt platform plugin is in the app path.
add_executable(oku_read WIN32
  tools/prototype/native_app_main.cpp
  src/native/broker.cpp
  src/native/document.cpp
  src/native/overlay_window.cpp
  src/native/overlay_refresh.cpp
  src/native/overlay_presentation.cpp
  src/native/overlay_toolbar.cpp
  src/native/overlay_report.cpp
  src/native/update.cpp
  src/native/report_issue.cpp
  src/native/report_capture.cpp
  src/native/settings_flyout.cpp
  src/prototype/process_deadline.cpp
  tools/prototype/runtime.manifest)
okuread_app_resources(oku_read)
target_include_directories(oku_read PRIVATE src/native src/prototype src/reading)
target_link_libraries(oku_read PRIVATE oku_read_core oku_read_overlay_surface oku_read_ui_paint ole32 oleaut32 oleacc uiautomationcore windowsapp gdi32 comctl32 dwmapi shell32 wtsapi32 advapi32 msi
  d3d11 dxgi windowscodecs)
if(NOT CMAKE_CXX_COMPILER_LAUNCHER)
  # native_app_main.cpp defines COM GUIDs via <initguid.h>; keep it outside the PCH.
  set_source_files_properties(tools/prototype/native_app_main.cpp PROPERTIES SKIP_PRECOMPILE_HEADERS ON)
  target_precompile_headers(oku_read PRIVATE
    <windows.h> <commctrl.h> <dwmapi.h> <ole2.h> <oleacc.h> <UIAutomation.h> <winrt/base.h>
    <algorithm> <array> <atomic> <chrono> <cmath> <cstdint> <cstdio>
    <filesystem> <functional> <memory> <mutex> <optional> <source_location>
    <span> <stdexcept> <string> <string_view> <thread> <vector>)
endif()

add_executable(oku_read_document WIN32 tools/prototype/native_document_main.cpp tools/prototype/runtime.manifest)
okuread_app_resources(oku_read_document)
target_include_directories(oku_read_document PRIVATE src/native src/prototype include)
target_link_libraries(oku_read_document PRIVATE oku_read_warnings oku_read_ui_paint ole32 oleaut32 oleacc uiautomationcore windowsapp dwmapi uxtheme shell32 user32 gdi32 comctl32)

add_dependencies(oku_read oku_read_snapshot_decoder oku_read_document)

add_executable(oku_read_desktop_host tools/prototype/desktop_host_main.cpp tools/prototype/runtime.manifest)
target_include_directories(oku_read_desktop_host PRIVATE src/prototype include)
target_compile_definitions(oku_read_desktop_host PRIVATE "OKUREAD_CTEST_EXECUTABLE=L\"${CMAKE_CTEST_COMMAND}\"")
target_compile_definitions(oku_read_desktop_host PRIVATE
  "OKUREAD_PYTHON_EXECUTABLE=L\"${Python3_EXECUTABLE}\""
  "OKUREAD_FILE_BENCH_SCRIPT=L\"${CMAKE_SOURCE_DIR}/tools/prototype/benchmark_file_app.py\"")
target_link_libraries(oku_read_desktop_host PRIVATE oku_read_warnings ole32)

if(OKUREAD_BUILD_TESTS)
  add_executable(oku_read_native_app_probe tools/prototype/native_app_probe.cpp tools/prototype/runtime.manifest)
  okuread_app_resources(oku_read_native_app_probe)
  target_include_directories(oku_read_native_app_probe PRIVATE src/native src/prototype src/reading)
  target_link_libraries(oku_read_native_app_probe PRIVATE oku_read_core ole32 oleaut32 oleacc uiautomationcore windowsapp gdi32)

  # Self-spawning process transport test (--burst/--hold/--delayed), kept standalone.
  add_executable(oku_read_native_process_tests tests/native_process_tests.cpp)
  target_include_directories(oku_read_native_process_tests PRIVATE src/native)
  target_link_libraries(oku_read_native_process_tests PRIVATE oku_read_warnings)
  add_test(NAME native_process_transport COMMAND oku_read_native_process_tests)
  set_tests_properties(native_process_transport PROPERTIES LABELS "headless;window-free" TIMEOUT 20)

  add_executable(oku_read_launch_probe EXCLUDE_FROM_ALL installer/custom_actions.cpp)
  target_compile_definitions(oku_read_launch_probe PRIVATE OKUREAD_LAUNCH_PROBE=1)
  target_include_directories(oku_read_launch_probe PRIVATE include src/native)
  target_link_libraries(oku_read_launch_probe PRIVATE oku_read_warnings msi user32 advapi32 shell32 ole32 userenv winhttp bcrypt)
endif()
