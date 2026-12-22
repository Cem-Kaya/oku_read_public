# Shared cross-platform core, reading interface, and unconditional native
# snapshot decoder (Windows and Linux). Included at root directory scope.

add_library(oku_read_core STATIC
  src/app/session.cpp
  src/display/geometry.cpp
  src/ocr/artifacts.cpp
  src/ocr/verified_file.cpp)
target_include_directories(oku_read_core PUBLIC include "${CMAKE_BINARY_DIR}/generated")
target_link_libraries(oku_read_core PUBLIC oku_read_warnings)
if(WIN32)
  target_link_libraries(oku_read_core PRIVATE bcrypt)
else()
  # Linux: SHA-256 comes from the system OpenSSL (Arch/Omarchy base package).
  find_package(OpenSSL 3 REQUIRED COMPONENTS Crypto)
  target_link_libraries(oku_read_core PRIVATE OpenSSL::Crypto)
endif()

# Portable reading/document/layout headers shared by Windows and Linux.
add_library(oku_read_reading INTERFACE)
target_include_directories(oku_read_reading INTERFACE src/reading)
target_link_libraries(oku_read_reading INTERFACE oku_read_core)

# Defined once unconditionally on both platforms (independent of tests).
add_library(oku_read_native_decoder STATIC src/prototype/snapshot_native.cpp)
target_include_directories(oku_read_native_decoder PUBLIC src/prototype)
target_link_libraries(oku_read_native_decoder PUBLIC oku_read_reading)

add_executable(oku_read_bench EXCLUDE_FROM_ALL tools/bench/main.cpp)
target_link_libraries(oku_read_bench PRIVATE oku_read_core)
