cmake_minimum_required(VERSION 3.25)
project(component_consumer LANGUAGES CXX)

# Only the version check is simulated. The actual dependency lookups below
# must use the native pointer width.
block()
  if(CMAKE_SIZEOF_VOID_P EQUAL 8)
    set(CMAKE_SIZEOF_VOID_P 4)
  else()
    set(CMAKE_SIZEOF_VOID_P 8)
  endif()
  find_package(cbor_tags CONFIG REQUIRED COMPONENTS core NO_DEFAULT_PATH)
  if(NOT cbor_tags_core_FOUND OR NOT TARGET cbor::core OR TARGET cbor::tags)
    message(FATAL_ERROR "Expected just the core component at the other pointer width")
  endif()
endblock()

# Use configure-only packages to test version floors independently of the
# packages installed on the host. A second lookup may reuse the same target.
foreach(package fmt nameof)
  if(DEFINED TEST_${package}_VERSION)
    set(${package}_DIR "${CMAKE_CURRENT_BINARY_DIR}/${package}")
    file(WRITE "${${package}_DIR}/${package}Config.cmake"
      "set(${package}_VERSION ${TEST_${package}_VERSION})\n"
      "if(NOT TARGET ${package}::${package})\n"
      "  add_library(${package}::${package} INTERFACE IMPORTED)\n"
      "endif()\n")
  endif()
endforeach()

find_package(cbor_tags CONFIG REQUIRED COMPONENTS core OPTIONAL_COMPONENTS tags NO_DEFAULT_PATH)
if(NOT cbor_tags_core_FOUND OR NOT TARGET cbor::core)
  message(FATAL_ERROR "The required core component is missing")
endif()
if(EXPECT_TAGS)
  if(NOT cbor_tags_tags_FOUND OR NOT TARGET cbor::tags OR NOT TARGET cbor::cwt)
    message(FATAL_ERROR "Expected the full installation to provide optional tags")
  endif()
elseif(cbor_tags_tags_FOUND OR TARGET cbor::tags OR TARGET cbor::cwt)
  message(FATAL_ERROR "Imported optional tags without its dependencies")
endif()

# A required component must still make the package unavailable. Use QUIET
# so the test can assert that result explicitly.
find_package(cbor_tags CONFIG QUIET COMPONENTS core tags NO_DEFAULT_PATH)
if((EXPECT_TAGS AND NOT cbor_tags_FOUND) OR (NOT EXPECT_TAGS AND cbor_tags_FOUND))
  message(FATAL_ERROR "Unexpected package result for required tags")
endif()

find_package(cbor_tags CONFIG QUIET NO_DEFAULT_PATH)
if((EXPECT_TAGS AND NOT cbor_tags_FOUND) OR (NOT EXPECT_TAGS AND cbor_tags_FOUND))
  message(FATAL_ERROR "Unexpected package result for the default lookup")
endif()
