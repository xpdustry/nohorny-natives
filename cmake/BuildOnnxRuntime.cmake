include_guard(GLOBAL)

function(build_onnxruntime)
  cmake_parse_arguments(PARSE_ARGV 0 ORT "" "VERSION;OPS_CONFIG" "")

  find_package(Git REQUIRED)
  find_package(Python3 REQUIRED COMPONENTS Interpreter)

  # Keep paths short for Windows MAX_PATH (260 chars) and version-scoped so upgrades don't reuse old sources
  set(ort_src "${CMAKE_BINARY_DIR}/_deps/ort-${ORT_VERSION}")
  set(ort_build "${CMAKE_BINARY_DIR}/_deps/ort-bld-${ORT_VERSION}")
  set(ort_venv "${CMAKE_BINARY_DIR}/_deps/ort-venv")
  set(ort_venv_stamp "${ort_venv}/ready.stamp")
  set(ort_config "MinSizeRel")
  set(ort_out "${ort_build}/${ort_config}")
  set(ort_stamp "${ort_build}/build.stamp")

  if(NOT EXISTS "${ort_src}/tools/ci_build/build.py")
    message(STATUS "Cloning ONNX Runtime v${ORT_VERSION}...")
    file(MAKE_DIRECTORY "${CMAKE_BINARY_DIR}/_deps")
    execute_process(
      COMMAND "${GIT_EXECUTABLE}" clone --depth 1 --branch "v${ORT_VERSION}"
        https://github.com/microsoft/onnxruntime.git "${ort_src}"
      COMMAND_ERROR_IS_FATAL ANY
    )
  endif()

  if(WIN32)
    set(venv_python "${ort_venv}/Scripts/python.exe")
  else()
    set(venv_python "${ort_venv}/bin/python")
  endif()

  if(NOT EXISTS "${ort_venv_stamp}")
    message(STATUS "Creating Python venv for ONNX Runtime build...")
    execute_process(
      COMMAND "${Python3_EXECUTABLE}" -m venv "${ort_venv}"
      COMMAND_ERROR_IS_FATAL ANY
    )
    execute_process(
      COMMAND "${venv_python}" -m pip install --quiet --disable-pip-version-check flatbuffers==26.12.11
      COMMAND_ERROR_IS_FATAL ANY
    )
    file(WRITE "${ort_venv_stamp}" "ok")
  endif()

  include(ProcessorCount)
  ProcessorCount(num_jobs)
  if(num_jobs EQUAL 0)
    set(num_jobs 4)
  endif()

  set(extra_defines
    "onnxruntime_USE_TELEMETRY=OFF"
    "onnxruntime_ENABLE_CPU_FP16_OPS=OFF"
    "CMAKE_POSITION_INDEPENDENT_CODE=ON"
    "onnxruntime_BUILD_UNIT_TESTS=OFF"
  )
  set(platform_args)
  if(APPLE)
    list(APPEND extra_defines
      "CMAKE_OSX_DEPLOYMENT_TARGET=${CMAKE_OSX_DEPLOYMENT_TARGET}"
      "CMAKE_CXX_FLAGS=-ffunction-sections -fdata-sections"
      "CMAKE_C_FLAGS=-ffunction-sections -fdata-sections"
    )
  elseif(MSVC)
    list(APPEND platform_args
      --enable_msvc_static_runtime
      --cmake_generator "${CMAKE_GENERATOR}"
    )
  else()
    list(APPEND platform_args --allow_running_as_root)
    list(APPEND extra_defines
      "CMAKE_CXX_FLAGS=-ffunction-sections -fdata-sections"
      "CMAKE_C_FLAGS=-ffunction-sections -fdata-sections"
    )
  endif()

  set(generator_args)
  find_program(NINJA_EXECUTABLE ninja)
  if(NINJA_EXECUTABLE AND NOT MSVC)
    list(APPEND generator_args --cmake_generator Ninja)
  endif()

  set(build_cmd
    "${venv_python}" "${ort_src}/tools/ci_build/build.py"
    --build_dir "${ort_build}"
    --config "${ort_config}"
    --parallel "${num_jobs}"
    --skip_tests
    --compile_no_warning_as_error
    --include_ops_by_config "${ORT_OPS_CONFIG}"
    --disable_ml_ops
    --disable_generation_ops
    --disable_contrib_ops
    --disable_rtti
    --disable_types float8 float4 sparsetensor optional string
    ${platform_args}
    ${generator_args}
    --cmake_extra_defines ${extra_defines}
  )

  # Reconfigure automatically when the operator config changes
  set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${ORT_OPS_CONFIG}")

  # Rebuild whenever the version, operator config, or build flags change
  file(SHA256 "${ORT_OPS_CONFIG}" ops_hash)
  string(JOIN ";" build_cmd_str ${build_cmd})
  string(SHA256 cmd_hash "${build_cmd_str}")
  set(stamp_value "${ORT_VERSION}:${ops_hash}:${cmd_hash}")
  set(existing_stamp "")
  if(EXISTS "${ort_stamp}")
    file(READ "${ort_stamp}" existing_stamp)
  endif()
  if(NOT existing_stamp STREQUAL "${stamp_value}")
    message(STATUS "Building static reduced-op ONNX Runtime v${ORT_VERSION}...")
    execute_process(
      COMMAND ${build_cmd}
      COMMAND_ERROR_IS_FATAL ANY
    )
    file(WRITE "${ort_stamp}" "${stamp_value}")
  endif()

  if(MSVC)
    file(GLOB_RECURSE ort_all_libs "${ort_out}/*.lib")
  else()
    file(GLOB_RECURSE ort_all_libs "${ort_out}/*.a")
  endif()

  set(ort_libs)
  foreach(lib IN LISTS ort_all_libs)
    get_filename_component(lib_name "${lib}" NAME)
    # Exclude test/tool archives and full protobuf (link libprotobuf-lite only)
    if(NOT lib_name MATCHES "(test|mock|bench|protoc|gmock|gtest)" AND NOT lib_name MATCHES "^(lib)?protobuf\\.(a|lib)$")
      list(APPEND ort_libs "${lib}")
    endif()
  endforeach()
  list(SORT ort_libs)

  if(NOT ort_libs)
    message(FATAL_ERROR "No static ONNX Runtime libraries found in ${ort_out}")
  endif()

  set(OnnxRuntime_INCLUDE_DIRS
    "${ort_src}/include/onnxruntime/core/session"
    "${ort_src}/include/onnxruntime"
    PARENT_SCOPE
  )
  set(OnnxRuntime_LIBRARIES "${ort_libs}" PARENT_SCOPE)
endfunction()
