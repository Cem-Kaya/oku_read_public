# Setup alone downloads pinned assets. The application and worker remain offline.
add_library(oku_read_setup_actions SHARED installer/custom_actions.cpp)
target_include_directories(oku_read_setup_actions PRIVATE include src/native)
target_link_libraries(oku_read_setup_actions PRIVATE oku_read_warnings msi user32 advapi32 shell32 ole32 userenv winhttp bcrypt)
set_target_properties(oku_read_setup_actions PROPERTIES MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
add_executable(oku_read_setup_gpu installer/gpu_setup_main.cpp tools/prototype/runtime.manifest)
okuread_app_resources(oku_read_setup_gpu)
target_include_directories(oku_read_setup_gpu PRIVATE installer)
target_link_libraries(oku_read_setup_gpu PRIVATE oku_read_capture_runtime gdi32 shell32 ole32)
