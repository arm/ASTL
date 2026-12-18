# SPDX-FileCopyrightText: Copyright 2026 Arm Limited and/or its affiliates <open-source-office@arm.com>
#
# SPDX-License-Identifier: Apache-2.0

# build a static library `astl_static` that's easy to link with the shared library `astl` or with unit tests. useful for
# providing access to internal functions and classes of the implementation, without exporting everything across the
# shared library interface

set(LIBRARY_NAME "${PROJECT_NAME}_static")
add_library(${LIBRARY_NAME} STATIC)
# add an alias for the library for unambiguous FindPackage
add_library(Astl::${LIBRARY_NAME} ALIAS ${LIBRARY_NAME})
target_link_libraries(${LIBRARY_NAME} PUBLIC tl::expected tl::optional)
target_compile_features(${LIBRARY_NAME} PUBLIC cxx_std_${CMAKE_CXX_STANDARD})
include(EmbeddedConfig)
target_sources(${LIBRARY_NAME} PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/config/config_source.cpp")
target_link_libraries(${LIBRARY_NAME} PRIVATE ${CMAKE_DL_LIBS})
target_compile_definitions(${LIBRARY_NAME} PRIVATE ASTL_BUILD)

if(ASTL_LIBC_MUSL)
  target_compile_definitions(${LIBRARY_NAME} PRIVATE ASTL_LIBC_MUSL)
endif()

include(Warnings)
set_project_warnings(${LIBRARY_NAME})

target_sources(
  ${LIBRARY_NAME}
  PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/collector/collector_backend.cpp"
          "${CMAKE_CURRENT_SOURCE_DIR}/scmi/scmi_backend.cpp"
          "${CMAKE_CURRENT_SOURCE_DIR}/procfs/procfs_backend.cpp"
          "${CMAKE_CURRENT_SOURCE_DIR}/libsensors/libsensors_backend.cpp"
          "${CMAKE_CURRENT_SOURCE_DIR}/windows_pdh/windows_pdh_backend.cpp"
          "${CMAKE_CURRENT_SOURCE_DIR}/qnx_sysutil/qnx_sysutil_backend.cpp"
          "${CMAKE_CURRENT_SOURCE_DIR}/numa/numa_backend.cpp"
          "${CMAKE_CURRENT_SOURCE_DIR}/numa/numa_source.cpp"
          "${CMAKE_CURRENT_SOURCE_DIR}/numa/numa_collector.cpp"
          "${CMAKE_CURRENT_SOURCE_DIR}/numa/numa_sampling.cpp"
          "${CMAKE_CURRENT_SOURCE_DIR}/orchestrator/orchestrator.cpp"
          "${CMAKE_CURRENT_SOURCE_DIR}/orchestrator/orchestrator_builder.cpp"
          "${CMAKE_CURRENT_SOURCE_DIR}/collector/collector_builder.cpp"
          "${CMAKE_CURRENT_SOURCE_DIR}/collector/collector_manager.cpp"
          "${CMAKE_CURRENT_SOURCE_DIR}/scmi/scmi_ioctl_collector.cpp"
          "${CMAKE_CURRENT_SOURCE_DIR}/scmi/scmi_ioctl_collector_configuration.cpp"
          "${CMAKE_CURRENT_SOURCE_DIR}/scmi/scmi_ioctl_collector_clock.cpp"
          "${CMAKE_CURRENT_SOURCE_DIR}/scmi/scmi_clock_correlation.cpp"
          "${CMAKE_CURRENT_SOURCE_DIR}/scmi/scmi_ioctl_collector_data_events.cpp"
          "${CMAKE_CURRENT_SOURCE_DIR}/scmi/scmi_ioctl_collector_sampling.cpp"
          "${CMAKE_CURRENT_SOURCE_DIR}/scmi/scmi_ioctl_collector_single_read.cpp"
          "${CMAKE_CURRENT_SOURCE_DIR}/scmi/scmi_ioctl_interface.cpp"
          "${CMAKE_CURRENT_SOURCE_DIR}/scmi/scmi_operation_helpers.cpp"
          "${CMAKE_CURRENT_SOURCE_DIR}/scmi/scmi_sysfs_collector.cpp"
          "${CMAKE_CURRENT_SOURCE_DIR}/config/astl_configuration.cpp"
          "${CMAKE_CURRENT_SOURCE_DIR}/config/configuration_manager.cpp"
          "${CMAKE_CURRENT_SOURCE_DIR}/config/metric_json_declaration.cpp"
          "${CMAKE_CURRENT_SOURCE_DIR}/scmi/scmi_metric_json_declaration.cpp"
          "${CMAKE_CURRENT_SOURCE_DIR}/scmi/scmi_platform_telemetry_spec.cpp"
          "${CMAKE_CURRENT_SOURCE_DIR}/scmi/scmi_topology_plugin.cpp"
          "${CMAKE_CURRENT_SOURCE_DIR}/topology/topology_builder.cpp"
          "${CMAKE_CURRENT_SOURCE_DIR}/topology/topology_manager.cpp"
          "${CMAKE_CURRENT_SOURCE_DIR}/common/astl_value.cpp"
          "${CMAKE_CURRENT_SOURCE_DIR}/common/collection_lifecycle.cpp"
          "${CMAKE_CURRENT_SOURCE_DIR}/common/string_pool.cpp"
          "${CMAKE_CURRENT_SOURCE_DIR}/common/key_value_text_utils.cpp"
          "${CMAKE_CURRENT_SOURCE_DIR}/common/system_info.cpp"
          "${CMAKE_CURRENT_SOURCE_DIR}/common/text_file_utils.cpp"
          "${CMAKE_CURRENT_SOURCE_DIR}/libsensors/libsensors_metric_builder.cpp"
          "${CMAKE_CURRENT_SOURCE_DIR}/procfs/procfs_composite_metric.cpp"
          "${CMAKE_CURRENT_SOURCE_DIR}/procfs/procfs_utils.cpp"
          "${CMAKE_CURRENT_SOURCE_DIR}/procfs/procfs_system_utils.cpp"
          "${CMAKE_CURRENT_SOURCE_DIR}/procfs/procfs_io_utils.cpp"
          "${CMAKE_CURRENT_SOURCE_DIR}/procfs/procfs_interrupt_utils.cpp"
          "${CMAKE_CURRENT_SOURCE_DIR}/procfs/procfs_cpu_utils.cpp"
          "${CMAKE_CURRENT_SOURCE_DIR}/procfs/procfs_utils_readers.cpp"
          "${CMAKE_CURRENT_SOURCE_DIR}/procfs/procfs_utils_readers_primitives.cpp"
          "${CMAKE_CURRENT_SOURCE_DIR}/metric/counter.cpp"
          "${CMAKE_CURRENT_SOURCE_DIR}/metric/metric_group.cpp"
          "${CMAKE_CURRENT_SOURCE_DIR}/metric/metric_manager.cpp"
          "${CMAKE_CURRENT_SOURCE_DIR}/metric/metric_builder.cpp"
          "${CMAKE_CURRENT_SOURCE_DIR}/metric/metric_manager_cache_loader.cpp"
          "${CMAKE_CURRENT_SOURCE_DIR}/scmi/scmi_metric_availability.cpp"
          "${CMAKE_CURRENT_SOURCE_DIR}/scmi/scmi_metric_builder.cpp"
          "${CMAKE_CURRENT_SOURCE_DIR}/scmi/scmi_target_configuration.cpp"
          "${CMAKE_CURRENT_SOURCE_DIR}/metric/raw_metric.cpp"
          "${CMAKE_CURRENT_SOURCE_DIR}/metric/sampled_value_metric.cpp"
          "${CMAKE_CURRENT_SOURCE_DIR}/metric/delta_metric.cpp"
          "${CMAKE_CURRENT_SOURCE_DIR}/metric/rate_metric.cpp"
          "${CMAKE_CURRENT_SOURCE_DIR}/metric/raw_metric.cpp"
          "${CMAKE_CURRENT_SOURCE_DIR}/metric/residency_metric.cpp"
          "${CMAKE_CURRENT_SOURCE_DIR}/metric/finite_set_metric.cpp"
          "${CMAKE_CURRENT_SOURCE_DIR}/metric/event_metric.cpp"
          "${CMAKE_CURRENT_SOURCE_DIR}/metric/formula_builder.cpp"
          "${CMAKE_CURRENT_SOURCE_DIR}/metric/expression_formula.cpp"
          "${CMAKE_CURRENT_SOURCE_DIR}/output/output_builder.cpp"
          "${CMAKE_CURRENT_SOURCE_DIR}/output/output_manager.cpp"
          "${CMAKE_CURRENT_SOURCE_DIR}/output/buffer_output.cpp"
          "${CMAKE_CURRENT_SOURCE_DIR}/output/summarizer.cpp"
          "${CMAKE_CURRENT_SOURCE_DIR}/output/summary_output.cpp"
          "${CMAKE_CURRENT_SOURCE_DIR}/output/perfetto_output.cpp"
          "${CMAKE_CURRENT_SOURCE_DIR}/output/csv_system_info.cpp"
          "${CMAKE_CURRENT_SOURCE_DIR}/output/interval_csv_output.cpp"
          "${CMAKE_CURRENT_SOURCE_DIR}/output/summary_csv_output.cpp"
          "${CMAKE_CURRENT_SOURCE_DIR}/scmi/scmi_operation_builder.cpp"
          "${CMAKE_CURRENT_SOURCE_DIR}/target.cpp"
          "${CMAKE_CURRENT_SOURCE_DIR}/serdes/serdes_raw_samples.cpp"
          "${CMAKE_CURRENT_SOURCE_DIR}/serdes/serdes_topology_manager.cpp"
          "${CMAKE_CURRENT_SOURCE_DIR}/serdes/serdes_counters.cpp"
          "${CMAKE_CURRENT_SOURCE_DIR}/serdes/serdes_metrics.cpp"
          # tinyexpr++ for formulas.
          "${PROJECT_SOURCE_DIR}/third_party/tinyexpr-plusplus/tinyexpr.cpp"
          "${CMAKE_CURRENT_SOURCE_DIR}/serdes/archive_utils.cpp"
          # for unit tests
          "${PROJECT_SOURCE_DIR}/src/astl_errors.cpp"
          "${PROJECT_SOURCE_DIR}/src/astl_telemetry.cpp"
          "${PROJECT_SOURCE_DIR}/src/astl_test_hooks.cpp"
          "${PROJECT_SOURCE_DIR}/src/astl_version.cpp"
          "${PROJECT_SOURCE_DIR}/utils/astl_read_file_handle_cache.cpp")

# Disable noisy warnings from third - party tinyexpr++ code
if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
  set_source_files_properties("${PROJECT_SOURCE_DIR}/third_party/tinyexpr-plusplus/tinyexpr.cpp"
                              PROPERTIES COMPILE_OPTIONS "-Wno-conversion")
elseif(MSVC)
  set_source_files_properties("${PROJECT_SOURCE_DIR}/third_party/tinyexpr-plusplus/tinyexpr.cpp"
                              PROPERTIES COMPILE_OPTIONS "/wd4146;/wd4702")
endif()

# Enable uint64 mode for tinyexpr++ for exact integer arithmetic Enable bitwise operators so &and | work as bitwise
# operators instead of logical operators
target_compile_definitions(${LIBRARY_NAME} PRIVATE TE_UINT64 TE_BITWISE_OPERATORS)
message(STATUS "Using TE_UINT64 for tinyexpr++ (exact uint64_t arithmetic)")
message(STATUS "Using TE_BITWISE_OPERATORS for tinyexpr++ (& and | are bitwise)")

if(ASTL_NUMA
   AND CMAKE_SYSTEM_NAME STREQUAL "Linux"
   AND NOT ANDROID)
  target_compile_definitions(${LIBRARY_NAME} PUBLIC ASTL_INCLUDE_NUMA)
endif()

if(ASTL_HAVE_LIBSENSORS)
  target_compile_definitions(${LIBRARY_NAME} PUBLIC ASTL_INCLUDE_LIBSENSORS)
endif()

# Portable collector logic is also built on other hosts for deterministic API-mock tests.
target_sources(
  ${LIBRARY_NAME}
  PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/windows_pdh/windows_pdh_system_api.cpp"
          "${CMAKE_CURRENT_SOURCE_DIR}/windows_pdh/windows_pdh_system_collector.cpp"
          "${CMAKE_CURRENT_SOURCE_DIR}/windows_pdh/windows_pdh_system_sampling.cpp"
          "${CMAKE_CURRENT_SOURCE_DIR}/windows_pdh/windows_pdh_metric_builder.cpp")
if(ASTL_INCLUDE_WINDOWS_PDH)
  target_compile_definitions(${LIBRARY_NAME} PUBLIC ASTL_INCLUDE_WINDOWS_PDH)
  target_sources(${LIBRARY_NAME} PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/windows_pdh/windows_pdh_native_api.cpp")
  target_link_libraries(${LIBRARY_NAME} PRIVATE pdh)
endif()

# Keep native QNX calls separate from portable sampling logic and offline replay.
target_sources(
  ${LIBRARY_NAME}
  PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/qnx_sysutil/qnx_cpu_source.cpp"
          "${CMAKE_CURRENT_SOURCE_DIR}/qnx_sysutil/qnx_sysutil_collector.cpp"
          "${CMAKE_CURRENT_SOURCE_DIR}/qnx_sysutil/qnx_sysutil_metric_builder.cpp")
if(ASTL_INCLUDE_QNX_SYSUTIL)
  target_compile_definitions(${LIBRARY_NAME} PUBLIC ASTL_INCLUDE_QNX_SYSUTIL)
  target_sources(${LIBRARY_NAME} PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/qnx_sysutil/qnx_native_cpu_source.cpp")
endif()

# Platform metadata is available even without live telemetry.
if(CMAKE_SYSTEM_NAME STREQUAL "QNX")
  target_sources(${LIBRARY_NAME} PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/common/qnx_system_info.cpp"
                                         "${CMAKE_CURRENT_SOURCE_DIR}/common/qnx_native_memory_source.cpp")
endif()

if(ASTL_INCLUDE_PROCFS)
  target_compile_definitions(${LIBRARY_NAME} PUBLIC ASTL_INCLUDE_PROCFS)
  target_sources(
    ${LIBRARY_NAME}
    PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/procfs/procfs_metric_json_declaration.cpp"
            "${CMAKE_CURRENT_SOURCE_DIR}/procfs/procfs_collector.cpp"
            "${CMAKE_CURRENT_SOURCE_DIR}/procfs/procfs_collector_cpu.cpp"
            "${CMAKE_CURRENT_SOURCE_DIR}/procfs/procfs_collector_prepare.cpp"
            "${CMAKE_CURRENT_SOURCE_DIR}/procfs/procfs_metric_builder.cpp"
            "${CMAKE_CURRENT_SOURCE_DIR}/procfs/procfs_metric_builder_helpers.cpp"
            "${CMAKE_CURRENT_SOURCE_DIR}/procfs/procfs_metric_builder_expansion_helpers.cpp"
            "${CMAKE_CURRENT_SOURCE_DIR}/procfs/procfs_metric_builder_parsing_helpers.cpp"
            "${CMAKE_CURRENT_SOURCE_DIR}/procfs/procfs_operation_builder.cpp"
            "${CMAKE_CURRENT_SOURCE_DIR}/procfs/procfs_counter_discovery.cpp"
            "${CMAKE_CURRENT_SOURCE_DIR}/procfs/procfs_system_discovery.cpp"
            "${CMAKE_CURRENT_SOURCE_DIR}/procfs/procfs_source_availability.cpp")
endif()

if(ASTL_INCLUDE_LIBSENSORS)
  target_sources(
    ${LIBRARY_NAME}
    PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/libsensors/libsensors_api.cpp"
            "${CMAKE_CURRENT_SOURCE_DIR}/libsensors/libsensors_collector.cpp"
            "${CMAKE_CURRENT_SOURCE_DIR}/libsensors/libsensors_operation_builder.cpp")

  target_link_libraries(${LIBRARY_NAME} PRIVATE dl)
endif()

# include directories
target_include_directories(
  ${LIBRARY_NAME}
  PUBLIC # where top-level project will look for the library's public headers this static library should make a lot
         # public so unit tests can instantiate objects defined in these directories.
         $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}>
         $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/common>
         $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
         $<BUILD_INTERFACE:${PROJECT_SOURCE_DIR}/include>
         $<BUILD_INTERFACE:${PROJECT_SOURCE_DIR}/utils>
         $<BUILD_INTERFACE:${PROJECT_BINARY_DIR}>
         $<BUILD_INTERFACE:${PROJECT_BINARY_DIR}/include>
         # where external projects will look for the library's public headers
         $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>)

# Include third - party tinyexpr++ as SYSTEM to suppress warnings from its headers
target_include_directories(${LIBRARY_NAME} SYSTEM
                           PUBLIC $<BUILD_INTERFACE:${PROJECT_SOURCE_DIR}/third_party/tinyexpr-plusplus>)

# include nlohmann_json - json parser for importing configuration files
find_package(nlohmann_json CONFIG REQUIRED)
target_link_libraries(${LIBRARY_NAME} PRIVATE nlohmann_json::nlohmann_json)

find_package(miniz CONFIG REQUIRED)
target_link_libraries(${LIBRARY_NAME} PRIVATE miniz::miniz)

find_package(magic_enum CONFIG REQUIRED)
target_link_libraries(${LIBRARY_NAME} PRIVATE magic_enum::magic_enum)

# if doing a debug build, include detailed json diagnostics on parse errors This setting has two parts : -the CMake
# cache variable JSON_DIAGNOSTICS, which is set in the CmakePresets.json file and used here in the conditional below -
# the preprocessor definition JSON_DIAGNOSTICS which nlohmann::json looks for at compile time.
if(JSON_DIAGNOSTICS)
  target_compile_definitions(${LIBRARY_NAME} PRIVATE JSON_DIAGNOSTICS=1)
endif()

target_compile_definitions(${LIBRARY_NAME} PRIVATE ASTL_BUILD)

find_package(Protobuf REQUIRED)

set(PROTO_FILES
    "${CMAKE_CURRENT_SOURCE_DIR}/serdes/raw_samples.proto" "${CMAKE_CURRENT_SOURCE_DIR}/serdes/targets.proto"
    "${CMAKE_CURRENT_SOURCE_DIR}/serdes/metrics.proto" "${CMAKE_CURRENT_SOURCE_DIR}/serdes/serdes_common.proto")
set(GEN_DIR "${CMAKE_BINARY_DIR}/src/impl/gen")
file(MAKE_DIRECTORY "${GEN_DIR}")

# Use the configured host protoc when cross-compiling with protobuf's config package. CMake's FindProtobuf module
# already uses this variable for its imported protoc target, and older module versions do not recognize the PROTOC_EXE
# argument.
set(_astl_protoc_arguments)
if(CMAKE_CROSSCOMPILING
   AND Protobuf_PROTOC_EXECUTABLE
   AND Protobuf_CONFIG)
  list(APPEND _astl_protoc_arguments PROTOC_EXE "${Protobuf_PROTOC_EXECUTABLE}")
endif()

# Generate .pb.cc and .pb.h
# cmake-format: off
protobuf_generate(
  LANGUAGE
  cpp
  OUT_VAR
  GEN_FILES
  PROTOC_OUT_DIR
  "${GEN_DIR}"
  PROTOS
  ${PROTO_FILES}
  ${_astl_protoc_arguments})
# cmake-format: on

# Separate target to just run protoc
add_custom_target(
  proto_gen
  DEPENDS ${GEN_FILES}
  COMMENT "Generate protobuf source files")

target_sources(${LIBRARY_NAME} PRIVATE ${GEN_FILES})

target_include_directories(${LIBRARY_NAME} PRIVATE "${GEN_DIR}" ${Protobuf_INCLUDE_DIRS})

if(CMAKE_CXX_COMPILER_ID MATCHES "Clang")
  set_source_files_properties(${GEN_FILES} PROPERTIES COMPILE_OPTIONS "-Wno-nullability-extension;")
endif()

# Protobuf-generated code can trigger `-Wconversion` and `-Wnullability-extension`; suppress these warnings for
# generated sources and protobuf serde sources.
if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
  set_source_files_properties(
    "${CMAKE_CURRENT_SOURCE_DIR}/serdes/serdes_counters.cpp" "${CMAKE_CURRENT_SOURCE_DIR}/serdes/serdes_metrics.cpp"
    ${GEN_FILES} PROPERTIES COMPILE_OPTIONS "-Wno-conversion;-Wno-sign-conversion;-Wno-nullability-extension")
elseif(MSVC)
  # Suppress noisy warnings from protobuf - generated code and includes when compiling on MSVC : -C4267 : size_t->int
  # conversion in generated accessors - C4100 : unreferenced parameters in generated helper functions
  foreach(gen_src IN LISTS GEN_FILES)
    set_source_files_properties(${gen_src} APPEND_STRING PROPERTY COMPILE_FLAGS " /wd4267 /wd4100")
  endforeach()
  set_source_files_properties(
    "${CMAKE_CURRENT_SOURCE_DIR}/serdes/serdes_counters.cpp" "${CMAKE_CURRENT_SOURCE_DIR}/serdes/serdes_metrics.cpp"
    APPEND_STRING PROPERTY COMPILE_FLAGS " /wd4267 /wd4100")
endif()

target_link_libraries(${LIBRARY_NAME} PRIVATE protobuf::libprotobuf)

# find spdlog and use header-only mode. This is slightly slower to compile, but avoids duplicate symbol/linker issues
# from spdlog in multiple translation units.
find_package(spdlog CONFIG REQUIRED)
target_link_libraries(${LIBRARY_NAME} PRIVATE spdlog::spdlog_header_only)

set(PUBLIC_HEADERS include/astl/astl.h include/astl/astl_version.h include/astl/astl_errors.h)

# public headers
set_target_properties(
  ${LIBRARY_NAME}
  PROPERTIES PUBLIC_HEADER "${PUBLIC_HEADERS}"
             DEBUG_POSTFIX "d"
             OUTPUT_NAME "astl_static-${PROJECT_VERSION_MAJOR}")

set_target_properties(
  ${LIBRARY_NAME}
  PROPERTIES DEBUG_POSTFIX "d" # enable position-independent code, since this is linked into a shared library
             POSITION_INDEPENDENT_CODE ON)
