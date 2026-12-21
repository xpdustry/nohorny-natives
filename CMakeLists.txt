cmake_minimum_required(VERSION 3.25)

# Must be set before project(), oldest macOS version we support (ORT requires 13.3+ for float std::to_chars)
set(CMAKE_OSX_DEPLOYMENT_TARGET 14.0 CACHE STRING "")

project(nohorny LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)
set(CMAKE_CXX_VISIBILITY_PRESET hidden)
set(CMAKE_VISIBILITY_INLINES_HIDDEN ON)
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

set(NOHORNY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/output" CACHE PATH "Where to put the nohorny library")

list(APPEND CMAKE_MODULE_PATH "${CMAKE_CURRENT_SOURCE_DIR}/cmake")
include(BuildOnnxRuntime)

build_onnxruntime(
  VERSION 1.32.0
  OPS_CONFIG "${CMAKE_CURRENT_SOURCE_DIR}/cmake/operators.config"
)

add_library(nohorny SHARED src/main/cpp/nohorny.cpp)
target_include_directories(nohorny PRIVATE src/main/cpp)
target_include_directories(nohorny SYSTEM PRIVATE ${OnnxRuntime_INCLUDE_DIRS})

# The generator expression stops multi-config generators from appending a per-config subdirectory
set_target_properties(nohorny PROPERTIES
  LIBRARY_OUTPUT_DIRECTORY "$<1:${NOHORNY_OUTPUT_DIRECTORY}>"
  RUNTIME_OUTPUT_DIRECTORY "$<1:${NOHORNY_OUTPUT_DIRECTORY}>"
)

if(APPLE)
  target_compile_options(nohorny PRIVATE -fno-rtti -ffunction-sections -fdata-sections)
  target_link_libraries(nohorny PRIVATE ${OnnxRuntime_LIBRARIES} "-framework Foundation")
  target_link_options(nohorny PRIVATE LINKER:-dead_strip $<$<CONFIG:Release>:LINKER:-x>)
elseif(MSVC)
  target_compile_options(nohorny PRIVATE /GR-)
  target_link_libraries(nohorny PRIVATE ${OnnxRuntime_LIBRARIES})
  target_link_options(nohorny PRIVATE $<$<CONFIG:Release>:/OPT:REF /OPT:ICF>)
elseif(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
  target_compile_options(nohorny PRIVATE -fno-rtti -ffunction-sections -fdata-sections)
  target_link_libraries(nohorny PRIVATE
    -Wl,--start-group
    ${OnnxRuntime_LIBRARIES}
    -Wl,--end-group
    pthread dl m rt
  )
  target_link_options(nohorny PRIVATE
    LINKER:--exclude-libs,ALL
    LINKER:--as-needed
    LINKER:--gc-sections
    LINKER:-z,noexecstack
    LINKER:-z,defs
    $<$<CONFIG:Release>:LINKER:--strip-all>
  )
  # Make the library self-contained when possible, the JVM host is unlikely to share our toolchain
  include(CheckLinkerFlag)
  check_linker_flag(CXX -static-libstdc++ NOHORNY_HAS_STATIC_LIBSTDCXX)
  if(NOHORNY_HAS_STATIC_LIBSTDCXX)
    target_link_options(nohorny PRIVATE -static-libstdc++ -static-libgcc)
  else()
    message(WARNING "Static libstdc++ not found, the nohorny library will depend on the system one")
  endif()
endif()
