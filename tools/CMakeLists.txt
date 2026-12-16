cmake_minimum_required(VERSION 3.23)
project(tools VERSION 0.1.0)

include(${CMAKE_CURRENT_SOURCE_DIR}/../cmake/get_cpm.cmake)
set(CPM_SOURCE_CACHE ${CMAKE_BINARY_DIR}/cpm_cache)
include(GNUInstallDirs)

if(NOT CBOR_TAGS_STL_ONLY AND NOT TARGET fmt::fmt)
  cpmaddpackage("gh:fmtlib/fmt#11.1.2")
endif()

if(CBOR_TAGS_BUILD_CLI)
  add_executable(cborctl cborctl.cpp)
  target_link_libraries(cborctl PRIVATE cbor::tags)
  if(NOT CBOR_TAGS_STL_ONLY)
    target_link_libraries(cborctl PRIVATE fmt::fmt nameof::nameof)
  endif()

  install(
    TARGETS cborctl
    RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
    COMPONENT tools)
endif()

if(CBOR_TAGS_BUILD_TOOLS)
  add_executable(reflection_module_generator reflection_module_generator.cpp)
  target_link_libraries(reflection_module_generator PRIVATE fmt::fmt)

  # Set specific compile options for reflection_module_generator
  if(MSVC)
    # target_compile_options(reflection_module_generator PRIVATE /O2 /Ob2 /Oi /Ot /GL)
  else()
    target_compile_options(reflection_module_generator PRIVATE -O2 -g0)
  endif()

  # Define ranges as a space-separated string

  set(CBOR_TAGS_REFLECTION_RANGES
      "1:24" # Default ranges, space-separated
      CACHE STRING "Ranges for reflection (format: start1:end1 start2:end2 ...)")
  foreach(RANGE ${CBOR_TAGS_REFLECTION_RANGES})
    if(NOT RANGE MATCHES "^\"?([0-9]+):([0-9]+)\"?$")
      message(FATAL_ERROR "Invalid range format: ${RANGE}. Expected format: start:end")
    endif()
  endforeach()

  set(OUTPUT_HEADER_DIR "${CMAKE_CURRENT_BINARY_DIR}/include/cbor_tags")
  set(OUTPUT_HEADER_FILE "${OUTPUT_HEADER_DIR}/cbor_reflection_impl.h")
  file(MAKE_DIRECTORY "${OUTPUT_HEADER_DIR}")

  # Makefile generators need a file dependency to notice changed arguments.
  set(RANGES_FILE "${CMAKE_CURRENT_BINARY_DIR}/reflection_ranges.txt")
  file(CONFIGURE OUTPUT "${RANGES_FILE}" CONTENT "${CBOR_TAGS_REFLECTION_RANGES}")

  add_custom_command(
    OUTPUT "${OUTPUT_HEADER_FILE}"
    COMMAND reflection_module_generator ${CBOR_TAGS_REFLECTION_RANGES}
    DEPENDS reflection_module_generator "${RANGES_FILE}"
    WORKING_DIRECTORY "${OUTPUT_HEADER_DIR}"
    COMMENT "Generating reflection module header"
    VERBATIM)
  add_custom_target(generate_reflection_module ALL DEPENDS "${OUTPUT_HEADER_FILE}")

  # Keep the standalone headers component. A full package install already
  # includes the generated header through the library's file set.
  if(CBOR_TAGS_INSTALL)
    set(HEADER_INSTALL_OPTION EXCLUDE_FROM_ALL)
  endif()
  install(
    FILES "${OUTPUT_HEADER_FILE}"
    DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}/cbor_tags
    COMPONENT headers ${HEADER_INSTALL_OPTION})

  add_custom_target(
    run_reflection_module_generator
    COMMAND reflection_module_generator ${CBOR_TAGS_REFLECTION_RANGES}
    DEPENDS reflection_module_generator
    WORKING_DIRECTORY "${OUTPUT_HEADER_DIR}"
    VERBATIM)
endif()
