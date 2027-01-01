cmake_minimum_required(VERSION 3.23)
if(POLICY CMP0206)
  cmake_policy(SET CMP0206 NEW)
endif()
project(
  cbor_tags
  VERSION 0.29.0
  DESCRIPTION "RFC 8949 CBOR implementation with automatic C++ reflection"
  HOMEPAGE_URL "https://github.com/jkammerland/cbor_tags")
set(cbor_tags_SPDX_LICENSE "MIT")

set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
if(NOT DEFINED CMAKE_CXX_STANDARD)
  set(CMAKE_CXX_STANDARD 20)
endif()
set(CMAKE_CXX_STANDARD_REQUIRED ON)

option(CBOR_TAGS_CORE_ONLY "Build only the encode/decode target without visualization and CDDL" OFF)
option(CBOR_TAGS_ENABLE_CWT_OPENSSL "Enable the optional OpenSSL CWT crypto backend target" OFF)
option(CBOR_TAGS_DEBUG "Enable debug mode" OFF)
option(CBOR_TAGS_STL_ONLY "Use only the C++26 standard library; no external public dependencies" OFF)
option(CBOR_TAGS_USE_STD_REFLECTION "Build cbor_tags tests with GCC C++26 std::meta reflection" OFF)
option(CBOR_TAGS_USE_BOOST_PFR_NAMES "Enable C++20 named-map reflection via Boost.PFR field names" OFF)
option(CBOR_TAGS_USE_MAGIC_ENUM_NAMES "Enable CDDL enum-name definitions via magic_enum" OFF)
option(CBOR_TAGS_USE_STD_EXPECTED "Use C++23 std::expected for public return values instead of the built-in C++20 implementation" OFF)

if(CBOR_TAGS_STL_ONLY)
  if(CMAKE_CXX_STANDARD LESS 26)
    set(CMAKE_CXX_STANDARD 26)
  endif()
  set(CBOR_TAGS_USE_STD_EXPECTED
      ON
      CACHE BOOL "Use C++23 std::expected for public return values instead of the built-in C++20 implementation" FORCE)
  set(CBOR_TAGS_USE_STD_REFLECTION
      ON
      CACHE BOOL "Build cbor_tags tests with GCC C++26 std::meta reflection" FORCE)
  if(CBOR_TAGS_USE_BOOST_PFR_NAMES OR CBOR_TAGS_USE_MAGIC_ENUM_NAMES)
    message(FATAL_ERROR "CBOR_TAGS_STL_ONLY cannot be combined with Boost.PFR or magic_enum name backends.")
  endif()
endif()

# Configure a header file to pass the CMake setting to the source code
configure_file("${PROJECT_SOURCE_DIR}/cbor_tags_config.h.in" "${PROJECT_BINARY_DIR}/include/cbor_tags/cbor_tags_config.h")

# Check minimum compiler version
include(${CMAKE_CURRENT_SOURCE_DIR}/cmake/minimum_compiler.cmake)

option(CBOR_TAGS_OFFLINE "Use installed packages only and disable dependency downloads" OFF)

option(CBOR_TAGS_USE_DEV_SETTINGS "Use dev settings" OFF)
if(CBOR_TAGS_USE_DEV_SETTINGS)
  include(${CMAKE_CURRENT_SOURCE_DIR}/cmake/ccache.cmake)
  include(${CMAKE_CURRENT_SOURCE_DIR}/cmake/use_mold_linker.cmake)
  include(${CMAKE_CURRENT_SOURCE_DIR}/cmake/common_settings.cmake)
  include(${CMAKE_CURRENT_SOURCE_DIR}/cmake/print_compiler_and_flags.cmake)
endif()

# THE LIBRARY
option(CBOR_TAGS_BUILD_TOOLS "Generate C++20 reflection for custom aggregate sizes" OFF)
file(GLOB_RECURSE CBOR_HEADERS CONFIGURE_DEPENDS include/*.h include/*.hpp)

# Expose and install exactly one implementation. Keep the generated directory
# off the include path when a build switches back to the checked-in default.
set(CBOR_TAGS_REFLECTION_IMPL "cbor_tags/cbor_reflection_impl.h")
set(CBOR_TAGS_HEADER_DIRS "${PROJECT_SOURCE_DIR}/include" "${PROJECT_BINARY_DIR}/include")
if(CBOR_TAGS_BUILD_TOOLS)
  set(CBOR_TAGS_GENERATED_INCLUDE_DIR "${PROJECT_BINARY_DIR}/tools/include")
  list(PREPEND CBOR_TAGS_HEADER_DIRS "${CBOR_TAGS_GENERATED_INCLUDE_DIR}")
  list(REMOVE_ITEM CBOR_HEADERS "${PROJECT_SOURCE_DIR}/include/${CBOR_TAGS_REFLECTION_IMPL}")
  list(APPEND CBOR_HEADERS "${CBOR_TAGS_GENERATED_INCLUDE_DIR}/${CBOR_TAGS_REFLECTION_IMPL}")
elseif(NOT EXISTS "${PROJECT_SOURCE_DIR}/include/${CBOR_TAGS_REFLECTION_IMPL}")
  message(FATAL_ERROR "cbor_reflection_impl.h not found. Enable CBOR_TAGS_BUILD_TOOLS to generate it.")
endif()

# The CDDL customization traits are also used by codecs. Only rendering
# and the optional OpenSSL implementation need these extra headers.
set(CBOR_TAGS_EXTENSION_HEADERS
    "${PROJECT_SOURCE_DIR}/include/cbor_tags/detail/text_format.h"
    "${PROJECT_SOURCE_DIR}/include/cbor_tags/detail/type_name.h"
    "${PROJECT_SOURCE_DIR}/include/cbor_tags/extensions/cbor_visualization.h")
file(GLOB_RECURSE CBOR_TAGS_OPENSSL_HEADERS CONFIGURE_DEPENDS include/cbor_tags/cwt/openssl_*.h)
file(GLOB_RECURSE CBOR_TAGS_VISUALIZATION_HEADERS CONFIGURE_DEPENDS include/cbor_tags/detail/visualization/*.h)
list(APPEND CBOR_TAGS_EXTENSION_HEADERS ${CBOR_TAGS_OPENSSL_HEADERS} ${CBOR_TAGS_VISUALIZATION_HEADERS})
list(REMOVE_ITEM CBOR_HEADERS ${CBOR_TAGS_EXTENSION_HEADERS})

add_library(cbor_tags_core INTERFACE)
add_library(cbor::core ALIAS cbor_tags_core)
set_target_properties(cbor_tags_core PROPERTIES EXPORT_NAME core)
set(CBOR_TAGS_CODEC_TARGETS cbor_tags_core)
target_sources(
  cbor_tags_core INTERFACE FILE_SET HEADERS
  BASE_DIRS ${CBOR_TAGS_HEADER_DIRS}
  FILES ${CBOR_HEADERS} "${PROJECT_BINARY_DIR}/include/cbor_tags/cbor_tags_config.h")

if(CBOR_TAGS_CORE_ONLY)
  if(CBOR_TAGS_ENABLE_CWT_OPENSSL OR CBOR_TAGS_USE_MAGIC_ENUM_NAMES)
    message(FATAL_ERROR "The CWT OpenSSL and CDDL enum-name backends require CBOR_TAGS_CORE_ONLY=OFF.")
  endif()
else()
  add_library(cbor_tags INTERFACE)
  add_library(cbor::tags ALIAS cbor_tags)
  set_target_properties(cbor_tags PROPERTIES EXPORT_NAME tags)
  list(APPEND CBOR_TAGS_CODEC_TARGETS cbor_tags)
  target_sources(
    cbor_tags INTERFACE FILE_SET HEADERS
    BASE_DIRS ${CBOR_TAGS_HEADER_DIRS}
    FILES ${CBOR_TAGS_EXTENSION_HEADERS})

  add_library(cbor_tags_cwt INTERFACE)
  add_library(cbor::cwt ALIAS cbor_tags_cwt)
  set_target_properties(cbor_tags_cwt PROPERTIES EXPORT_NAME cwt)
  target_link_libraries(cbor_tags_cwt INTERFACE cbor::tags)
endif()

if(CBOR_TAGS_ENABLE_CWT_OPENSSL)
  find_package(OpenSSL REQUIRED COMPONENTS Crypto)
  add_library(cbor_tags_cwt_openssl INTERFACE)
  target_link_libraries(cbor_tags_cwt_openssl INTERFACE cbor::cwt OpenSSL::Crypto)
  target_compile_features(cbor_tags_cwt_openssl INTERFACE cxx_std_20)
  set_target_properties(cbor_tags_cwt_openssl PROPERTIES EXPORT_NAME cwt_openssl)
  add_library(cbor::cwt_openssl ALIAS cbor_tags_cwt_openssl)
endif()

if(CBOR_TAGS_USE_STD_REFLECTION)
  if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
    include(CheckCXXSourceCompiles)
    set(_CBOR_TAGS_CMAKE_REQUIRED_FLAGS "${CMAKE_REQUIRED_FLAGS}")
    set(_CBOR_TAGS_CMAKE_CXX_EXTENSIONS "${CMAKE_CXX_EXTENSIONS}")
    set(_CBOR_TAGS_CMAKE_CXX_STANDARD "${CMAKE_CXX_STANDARD}")
    set(_CBOR_TAGS_CMAKE_CXX_STANDARD_REQUIRED "${CMAKE_CXX_STANDARD_REQUIRED}")
    set(CMAKE_CXX_STANDARD 26)
    set(CMAKE_CXX_STANDARD_REQUIRED ON)
    set(CMAKE_CXX_EXTENSIONS ON)
    set(CMAKE_REQUIRED_FLAGS "${CMAKE_REQUIRED_FLAGS} -freflection")
    check_cxx_source_compiles(
      [=[
#include <meta>
#include <string_view>
#ifndef __cpp_impl_reflection
#error "__cpp_impl_reflection is not defined"
#endif
struct S { int a; };
enum class Color : unsigned char { red = 1, green = 2 };
static_assert(__cpp_impl_reflection >= 202506L);
static_assert(std::meta::nonstatic_data_members_of(^^S, std::meta::access_context::current()).size() == 1);
static_assert(std::meta::enumerators_of(^^Color).size() == 2);
static_assert(std::meta::identifier_of(std::meta::enumerators_of(^^Color)[0]) == std::string_view{"red"});
static_assert(std::meta::extract<Color>(std::meta::enumerators_of(^^Color)[1]) == Color::green);
int main() { return 0; }
]=]
      CBOR_TAGS_COMPILER_HAS_STD_REFLECTION)
    set(CMAKE_REQUIRED_FLAGS "${_CBOR_TAGS_CMAKE_REQUIRED_FLAGS}")
    set(CMAKE_CXX_EXTENSIONS "${_CBOR_TAGS_CMAKE_CXX_EXTENSIONS}")
    set(CMAKE_CXX_STANDARD "${_CBOR_TAGS_CMAKE_CXX_STANDARD}")
    set(CMAKE_CXX_STANDARD_REQUIRED "${_CBOR_TAGS_CMAKE_CXX_STANDARD_REQUIRED}")
    unset(_CBOR_TAGS_CMAKE_REQUIRED_FLAGS)
    unset(_CBOR_TAGS_CMAKE_CXX_EXTENSIONS)
    unset(_CBOR_TAGS_CMAKE_CXX_STANDARD)
    unset(_CBOR_TAGS_CMAKE_CXX_STANDARD_REQUIRED)

    if(NOT CBOR_TAGS_COMPILER_HAS_STD_REFLECTION)
      message(FATAL_ERROR "CBOR_TAGS_USE_STD_REFLECTION requires GCC with C++26 reflection support (-std=gnu++26 -freflection).")
    endif()
  else()
    message(FATAL_ERROR "CBOR_TAGS_USE_STD_REFLECTION currently supports GCC's C++26 reflection implementation only.")
  endif()
endif()

if(CBOR_TAGS_USE_BOOST_PFR_NAMES)
  find_package(Boost 1.84 REQUIRED CONFIG)
  if(NOT TARGET Boost::headers)
    message(FATAL_ERROR "CBOR_TAGS_USE_BOOST_PFR_NAMES requires a Boost CMake config package that exports Boost::headers.")
  endif()

  include(CheckCXXSourceCompiles)
  set(_CBOR_TAGS_CMAKE_REQUIRED_INCLUDES "${CMAKE_REQUIRED_INCLUDES}")
  set(_CBOR_TAGS_BOOST_INCLUDE_DIRS ${Boost_INCLUDE_DIRS})
  get_target_property(_CBOR_TAGS_BOOST_HEADERS_INCLUDE_DIRS Boost::headers INTERFACE_INCLUDE_DIRECTORIES)
  if(_CBOR_TAGS_BOOST_HEADERS_INCLUDE_DIRS)
    list(APPEND _CBOR_TAGS_BOOST_INCLUDE_DIRS ${_CBOR_TAGS_BOOST_HEADERS_INCLUDE_DIRS})
  endif()
  list(REMOVE_DUPLICATES _CBOR_TAGS_BOOST_INCLUDE_DIRS)
  set(CMAKE_REQUIRED_INCLUDES ${CMAKE_REQUIRED_INCLUDES} ${_CBOR_TAGS_BOOST_INCLUDE_DIRS})
  check_cxx_source_compiles(
    [=[
#include <boost/pfr/core.hpp>
#include <boost/pfr/core_name.hpp>
#include <string_view>
#ifndef BOOST_PFR_CORE_NAME_ENABLED
#error "BOOST_PFR_CORE_NAME_ENABLED is not defined"
#endif
#if !BOOST_PFR_CORE_NAME_ENABLED
#error "BOOST_PFR_CORE_NAME_ENABLED is disabled"
#endif
struct S { int field_name; };
static_assert(boost::pfr::tuple_size_v<S> == 1);
static_assert(boost::pfr::get_name<0, S>() == std::string_view{"field_name"});
int main() { return 0; }
]=]
    CBOR_TAGS_COMPILER_HAS_BOOST_PFR_NAMES)
  set(CMAKE_REQUIRED_INCLUDES "${_CBOR_TAGS_CMAKE_REQUIRED_INCLUDES}")
  unset(_CBOR_TAGS_CMAKE_REQUIRED_INCLUDES)
  unset(_CBOR_TAGS_BOOST_INCLUDE_DIRS)
  unset(_CBOR_TAGS_BOOST_HEADERS_INCLUDE_DIRS)

  if(NOT CBOR_TAGS_COMPILER_HAS_BOOST_PFR_NAMES)
    message(FATAL_ERROR "CBOR_TAGS_USE_BOOST_PFR_NAMES requires Boost.PFR field names "
                        "(<boost/pfr/core_name.hpp>, Boost 1.84 or newer, BOOST_PFR_CORE_NAME_ENABLED).")
  endif()
endif()

if(CBOR_TAGS_USE_MAGIC_ENUM_NAMES)
  find_package(magic_enum 0.9.7 REQUIRED CONFIG)
  if(NOT TARGET magic_enum::magic_enum)
    message(FATAL_ERROR "CBOR_TAGS_USE_MAGIC_ENUM_NAMES requires a magic_enum CMake config that exports magic_enum::magic_enum.")
  endif()

  target_compile_definitions(cbor_tags INTERFACE CBOR_TAGS_USE_MAGIC_ENUM_NAMES=1)
  target_link_libraries(cbor_tags INTERFACE magic_enum::magic_enum)
endif()

# Build options
option(CBOR_TAGS_BUILD_TESTS "Build tests" OFF)
option(CBOR_TAGS_BUILD_INTEROP_TESTS "Build opt-in third-party CBOR interoperability tests" OFF)
option(CBOR_TAGS_BUILD_CLI "Build cborctl" ${CBOR_TAGS_BUILD_TESTS})
option(CBOR_TAGS_BUILD_BENCHMARKS "Build benchmarks" OFF)
option(CBOR_TAGS_BUILD_EXAMPLES "Build examples" OFF)
option(CBOR_TAGS_INSTALL "Install the library" OFF)
option(CBOR_TAGS_TIDY_TARGET "Enable clang-tidy target" OFF)
option(CBOR_TAGS_ENABLE_CPACK "Configure TGZ and ZIP release packages" OFF)
option(CBOR_TAGS_ENABLE_SBOM "Install SPDX SBOM metadata" OFF)
if(CBOR_TAGS_CORE_ONLY AND (CBOR_TAGS_BUILD_CLI OR CBOR_TAGS_BUILD_TESTS OR CBOR_TAGS_BUILD_BENCHMARKS
                           OR CBOR_TAGS_BUILD_EXAMPLES OR CBOR_TAGS_TIDY_TARGET))
  message(FATAL_ERROR "The CLI, tests, benchmarks, examples and clang-tidy target use cbor::tags and require CBOR_TAGS_CORE_ONLY=OFF.")
endif()
if(CBOR_TAGS_BUILD_INTEROP_TESTS AND NOT CBOR_TAGS_BUILD_TESTS)
  message(FATAL_ERROR "CBOR_TAGS_BUILD_INTEROP_TESTS requires CBOR_TAGS_BUILD_TESTS=ON.")
endif()
if(CBOR_TAGS_STL_ONLY AND CBOR_TAGS_BUILD_TOOLS)
  message(FATAL_ERROR "CBOR_TAGS_STL_ONLY uses C++26 std::meta and does not support the legacy fmt-based reflection generator.")
endif()
if(CBOR_TAGS_OFFLINE AND (CBOR_TAGS_BUILD_TESTS OR CBOR_TAGS_BUILD_BENCHMARKS OR CBOR_TAGS_TIDY_TARGET))
  message(FATAL_ERROR "CBOR_TAGS_OFFLINE cannot download the development dependencies for tests, benchmarks or clang-tidy.")
endif()
if(CBOR_TAGS_INSTALL AND CMAKE_VERSION VERSION_LESS 3.25)
  message(FATAL_ERROR "CBOR_TAGS_INSTALL requires CMake 3.25 or newer.")
endif()
if((CBOR_TAGS_ENABLE_CPACK OR CBOR_TAGS_ENABLE_SBOM) AND NOT CBOR_TAGS_INSTALL)
  message(FATAL_ERROR "Release packaging options require CBOR_TAGS_INSTALL=ON.")
endif()
if(CBOR_TAGS_ENABLE_SBOM AND CMAKE_VERSION VERSION_LESS 4.4)
  message(FATAL_ERROR "CBOR_TAGS_ENABLE_SBOM requires CMake 4.4 or newer.")
endif()

# Expected return backend
if(CBOR_TAGS_USE_STD_EXPECTED)
  if(CMAKE_CXX_STANDARD LESS 23)
    message(FATAL_ERROR "CBOR_TAGS_USE_STD_EXPECTED requires CMAKE_CXX_STANDARD=23 or newer.")
  endif()

  include(CheckCXXSourceCompiles)
  check_cxx_source_compiles(
    [=[
#include <expected>
#include <version>
#ifndef __cpp_lib_expected
#error "__cpp_lib_expected is not defined"
#endif
#if __cpp_lib_expected < 202202L
#error "__cpp_lib_expected is too old"
#endif
int main() {
  std::expected<void, int> value{};
  return value.has_value() ? 0 : 1;
}
]=]
    CBOR_TAGS_COMPILER_HAS_STD_EXPECTED)
  if(NOT CBOR_TAGS_COMPILER_HAS_STD_EXPECTED)
    message(FATAL_ERROR "CBOR_TAGS_USE_STD_EXPECTED requires C++23 <expected> with __cpp_lib_expected >= 202202L.")
  endif()
endif()

# Keep the producer and installed package on the same minimum versions.
set(CBOR_TAGS_FMT_MIN_VERSION 11.0.2)
set(CBOR_TAGS_NAMEOF_MIN_VERSION 0.10.4)

# Only the debug printing in the shared config header and the build-time
# reflection generator use fmt outside the visualization extension.
if(NOT CBOR_TAGS_STL_ONLY AND (NOT CBOR_TAGS_CORE_ONLY OR CBOR_TAGS_DEBUG OR CBOR_TAGS_BUILD_TOOLS))
  if(CBOR_TAGS_INSTALL OR CBOR_TAGS_OFFLINE)
    set(CBOR_TAGS_FIND_MODE REQUIRED)
  else()
    set(CBOR_TAGS_FIND_MODE QUIET)
  endif()
  find_package(fmt CONFIG ${CBOR_TAGS_FIND_MODE})
  if(NOT CBOR_TAGS_CORE_ONLY)
    find_package(nameof CONFIG ${CBOR_TAGS_FIND_MODE})
  endif()

  if(NOT CBOR_TAGS_INSTALL AND NOT CBOR_TAGS_OFFLINE)
    if(NOT TARGET fmt::fmt)
      include(cmake/get_cpm.cmake)
      cpmaddpackage("gh:fmtlib/fmt#11.1.2")
    endif()
    if(NOT CBOR_TAGS_CORE_ONLY AND NOT TARGET nameof::nameof)
      include(cmake/get_cpm.cmake)
      cpmaddpackage("gh:Neargye/nameof@0.10.4")
    endif()
  endif()

  if(NOT TARGET fmt::fmt)
    message(FATAL_ERROR "cbor_tags requires a fmt CMake config that exports fmt::fmt.")
  endif()
  if(DEFINED fmt_VERSION AND fmt_VERSION VERSION_LESS ${CBOR_TAGS_FMT_MIN_VERSION})
    message(FATAL_ERROR "cbor_tags requires fmt ${CBOR_TAGS_FMT_MIN_VERSION} or newer.")
  endif()
  if(CBOR_TAGS_DEBUG)
    target_link_libraries(cbor_tags_core INTERFACE fmt::fmt)
  endif()

  if(NOT CBOR_TAGS_CORE_ONLY)
    if(NOT TARGET nameof::nameof)
      message(FATAL_ERROR "cbor_tags requires a nameof CMake config that exports nameof::nameof.")
    endif()
    if(DEFINED nameof_VERSION AND nameof_VERSION VERSION_LESS ${CBOR_TAGS_NAMEOF_MIN_VERSION})
      message(FATAL_ERROR "cbor_tags requires nameof ${CBOR_TAGS_NAMEOF_MIN_VERSION} or newer.")
    endif()
    target_link_libraries(cbor_tags INTERFACE fmt::fmt nameof::nameof)
  endif()
endif()

# Development builds use pinned dependencies, including the project's doctest fork.
if(CBOR_TAGS_BUILD_TESTS OR CBOR_TAGS_BUILD_BENCHMARKS OR CBOR_TAGS_TIDY_TARGET)
  include(cmake/get_cpm.cmake)
endif()

if(CBOR_TAGS_BUILD_CLI OR CBOR_TAGS_BUILD_TOOLS)
  add_subdirectory(tools)
endif()

# Both targets expose the same codec configuration. A link between separate
# export sets would list our own headers as an external dependency in the SBOM.
foreach(codec_target IN LISTS CBOR_TAGS_CODEC_TARGETS)
  set_target_properties(${codec_target} PROPERTIES SPDX_LICENSE "${cbor_tags_SPDX_LICENSE}")
  target_compile_features(${codec_target} INTERFACE cxx_std_20)
  if(CBOR_TAGS_STL_ONLY)
    target_compile_definitions(${codec_target} INTERFACE CBOR_TAGS_STL_ONLY=1)
  endif()
  if(CBOR_TAGS_USE_STD_REFLECTION)
    target_compile_options(${codec_target} INTERFACE $<$<COMPILE_LANGUAGE:CXX>:-std=gnu++26> $<$<COMPILE_LANGUAGE:CXX>:-freflection>)
  endif()
  if(CBOR_TAGS_USE_STD_EXPECTED)
    target_compile_definitions(${codec_target} INTERFACE CBOR_TAGS_USE_STD_EXPECTED=1)
    target_compile_features(${codec_target} INTERFACE cxx_std_23)
  endif()
  if(CBOR_TAGS_USE_BOOST_PFR_NAMES)
    target_compile_definitions(${codec_target} INTERFACE CBOR_TAGS_USE_BOOST_PFR_NAMES=1)
    target_link_libraries(${codec_target} INTERFACE Boost::headers)
  endif()
  if(CBOR_TAGS_BUILD_TOOLS)
    add_dependencies(${codec_target} generate_reflection_module)
  endif()
endforeach()

# Extra options
if(CBOR_TAGS_BUILD_TESTS OR CBOR_TAGS_BUILD_BENCHMARKS OR CBOR_TAGS_BUILD_EXAMPLES)
  include(CTest)
  enable_testing()
  add_library(test_util INTERFACE)
  target_include_directories(test_util INTERFACE ${CMAKE_CURRENT_SOURCE_DIR}/test_util)
endif()

option(CBOR_TAGS_TIDY_TESTS "Run clang-tidy on test sources" OFF)
option(CBOR_TAGS_TIDY_BENCHMARKS "Deprecated/no-op: benchmark sources are excluded from clang-tidy" OFF)
if(CBOR_TAGS_TIDY_TARGET)
  cpmaddpackage(
    NAME clang-tidy.cmake
    VERSION 1.3.0
    GIT_REPOSITORY https://github.com/jkammerland/clang-tidy.cmake.git
    GIT_TAG c36377d201807fc38a588fcc739f3e26aa38a30a)
  add_library(cbor_tags_tidy OBJECT EXCLUDE_FROM_ALL tools/cbor_tags_tidy.cpp)
  target_link_libraries(cbor_tags_tidy PRIVATE cbor::tags)
  if(NOT CBOR_TAGS_STL_ONLY)
    target_link_libraries(cbor_tags_tidy PRIVATE fmt::fmt nameof::nameof)
  endif()

  function(cbor_tags_register_tidy target)
    # Neither target imports modules. An object dependency would build the whole test suite on older CMake.
    set_property(TARGET ${target} PROPERTY CXX_SCAN_FOR_MODULES OFF)

    # The parent directory may leave compile command export disabled.
    target_tidy_sources(${target})
    finalize_clang_tidy_target(${target})

    # Order each analyzer after generation. A dependency on the aggregate alone would let them run in parallel.
    foreach(aggregate IN ITEMS "tidy-${target}" "tidy-${target}-fix")
      if(CBOR_TAGS_BUILD_TOOLS AND TARGET "${aggregate}")
        get_property(
          jobs
          TARGET "${aggregate}"
          PROPERTY MANUALLY_ADDED_DEPENDENCIES)
        foreach(job IN LISTS jobs)
          add_dependencies("${job}" generate_reflection_module)
        endforeach()
      endif()
    endforeach()
  endfunction()
  cbor_tags_register_tidy(cbor_tags_tidy)
endif()

# add tests
if(CBOR_TAGS_BUILD_TESTS)
  add_subdirectory(test)
  if(UNIX)
    find_program(CBOR_TAGS_BASH_EXECUTABLE bash REQUIRED)
    if(CBOR_TAGS_TIDY_TARGET AND CMAKE_GENERATOR STREQUAL "Ninja")
      add_test(NAME embedded_tidy COMMAND ${CBOR_TAGS_BASH_EXECUTABLE} ${CMAKE_CURRENT_LIST_DIR}/test/embedded_tidy_test.sh "${CMAKE_COMMAND}" "${CPM_PATH}" "${CMAKE_BINARY_DIR}")
      set_tests_properties(embedded_tidy PROPERTIES ENVIRONMENT "CC=${CMAKE_C_COMPILER};CXX=${CMAKE_CXX_COMPILER}")
    endif()

    add_test(NAME release_verifier COMMAND ${CBOR_TAGS_BASH_EXECUTABLE} ${CMAKE_CURRENT_LIST_DIR}/test/release_verifier_test.sh)
    add_test(
      NAME target_install_package_release_verifier
      COMMAND ${CBOR_TAGS_BASH_EXECUTABLE} ${CMAKE_CURRENT_LIST_DIR}/test/target_install_package_release_test.sh)
    add_test(
      NAME release_version_consistency
      COMMAND ${CBOR_TAGS_BASH_EXECUTABLE} ${CMAKE_CURRENT_LIST_DIR}/test/release_version_consistency_test.sh)
    add_test(NAME release_checksums COMMAND ${CBOR_TAGS_BASH_EXECUTABLE} ${CMAKE_CURRENT_LIST_DIR}/test/release_checksums_test.sh)
    add_test(
      NAME release_source_input
      COMMAND ${CBOR_TAGS_BASH_EXECUTABLE} ${CMAKE_CURRENT_LIST_DIR}/test/release_source_input_test.sh)
    # The nested consumer configure must use this build's selected compiler.
    set_tests_properties(release_source_input PROPERTIES ENVIRONMENT "CXX=${CMAKE_CXX_COMPILER}")
    if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
      find_program(CBOR_TAGS_GPG_EXECUTABLE gpg)
      find_program(CBOR_TAGS_JQ_EXECUTABLE jq)
      find_program(CBOR_TAGS_SHA256SUM_EXECUTABLE sha256sum)
      find_program(CBOR_TAGS_ZIP_EXECUTABLE zip)
      add_test(
        NAME qnx_toolchain_isolation
        COMMAND
          ${CBOR_TAGS_BASH_EXECUTABLE} ${CMAKE_CURRENT_LIST_DIR}/test/qnx_toolchain_test.sh
          ${CMAKE_COMMAND} ${CMAKE_CURRENT_LIST_DIR}/cmake/toolchains/qnx.cmake ${CMAKE_GENERATOR})
      add_test(
        NAME release_commit_checks
        COMMAND ${CBOR_TAGS_BASH_EXECUTABLE} ${CMAKE_CURRENT_LIST_DIR}/test/release_commit_checks_test.sh)
      if(CBOR_TAGS_GPG_EXECUTABLE)
        add_test(NAME release_trust_anchor COMMAND ${CBOR_TAGS_BASH_EXECUTABLE} ${CMAKE_CURRENT_LIST_DIR}/test/release_trust_anchor_test.sh)
        add_test(NAME release_manifest COMMAND ${CBOR_TAGS_BASH_EXECUTABLE} ${CMAKE_CURRENT_LIST_DIR}/test/release_manifest_test.sh)
        add_test(NAME release_signing_source COMMAND ${CBOR_TAGS_BASH_EXECUTABLE} ${CMAKE_CURRENT_LIST_DIR}/test/release_signing_source_test.sh)
        add_test(NAME release_verifier_integration COMMAND ${CBOR_TAGS_BASH_EXECUTABLE} ${CMAKE_CURRENT_LIST_DIR}/test/release_verifier_integration_test.sh)
        add_test(
          NAME release_asset_verifier_integration
          COMMAND ${CBOR_TAGS_BASH_EXECUTABLE} ${CMAKE_CURRENT_LIST_DIR}/test/release_asset_verifier_integration_test.sh)
        set_tests_properties(release_asset_verifier_integration PROPERTIES SKIP_RETURN_CODE 77)
      endif()
      if(CBOR_TAGS_JQ_EXECUTABLE AND CBOR_TAGS_SHA256SUM_EXECUTABLE)
        add_test(NAME release_state_machine COMMAND ${CBOR_TAGS_BASH_EXECUTABLE} ${CMAKE_CURRENT_LIST_DIR}/test/release_state_test.sh)
      endif()
      if(CBOR_TAGS_ZIP_EXECUTABLE)
        add_test(
          NAME release_zip_timezone
          COMMAND ${CBOR_TAGS_BASH_EXECUTABLE} ${CMAKE_CURRENT_LIST_DIR}/test/release_zip_timezone_test.sh)
      endif()
    endif()
  endif()
endif()

# add benchmarks
if(CBOR_TAGS_BUILD_BENCHMARKS)
  add_subdirectory(benchmarks)
endif()

if(CBOR_TAGS_BUILD_EXAMPLES)
  add_subdirectory(examples)
endif()

if(CBOR_TAGS_INSTALL)
  include(cmake/install.cmake)

  if(CBOR_TAGS_ENABLE_SBOM)
    install(
      SBOM ${PROJECT_NAME}
      EXPORTS ${PROJECT_NAME}
      DESTINATION ${CMAKE_INSTALL_DATADIR}/sbom/${PROJECT_NAME}
      VERSION ${PROJECT_VERSION}
      LICENSE ${cbor_tags_SPDX_LICENSE}
      DESCRIPTION "${PROJECT_DESCRIPTION}"
      HOMEPAGE_URL "${PROJECT_HOMEPAGE_URL}")
  endif()

  install(
    FILES ${CMAKE_CURRENT_LIST_DIR}/LICENSE
    DESTINATION ${CMAKE_INSTALL_DATADIR}/doc/${PROJECT_NAME}
    COMPONENT Development)

  if(CBOR_TAGS_ENABLE_CPACK)
    export_cpack(
      PACKAGE_NAME
      "${PROJECT_NAME}"
      PACKAGE_VERSION
      "${PROJECT_VERSION}"
      PACKAGE_VENDOR
      "jkammerland"
      PACKAGE_CONTACT
      "https://github.com/jkammerland/cbor_tags/issues"
      PACKAGE_DESCRIPTION
      "${PROJECT_DESCRIPTION}"
      PACKAGE_HOMEPAGE_URL
      "${PROJECT_HOMEPAGE_URL}"
      PACKAGE_LICENSE
      "${cbor_tags_SPDX_LICENSE}"
      LICENSE_FILE
      "${CMAKE_CURRENT_LIST_DIR}/LICENSE"
      GENERATORS
      TGZ
      ZIP
      GENERATE_CHECKSUMS
      ON
      ADDITIONAL_CPACK_VARS
      CPACK_PACKAGE_FILE_NAME
      "${PROJECT_NAME}-${PROJECT_VERSION}"
      CPACK_SYSTEM_NAME
      "cmake"
      CPACK_ARCHIVE_UID
      "0"
      CPACK_ARCHIVE_GID
      "0")
  endif()
endif()

# CMake Presets are available for this project
# Run the following commands to see available presets:
message(STATUS "CMake Presets available:")
message(STATUS "  List all presets: cmake --list-presets=all")
message(STATUS "  Configure: cmake --preset=<preset-name>")
message(STATUS "  Build: cmake --build --preset=<preset-name>")
message(STATUS "  Test: ctest --preset=<preset-name>")
message(STATUS "  Workflow: cmake --workflow --preset=<workflow-name>")
message(STATUS "")
message(STATUS "Standard build types: debug, release, relwithdebinfo, minsizerel")
message(STATUS "Analysis presets: coverage, coverage-release, tidy, tidy-fix")
message(STATUS "Profiling presets: profile, profile-release, profile-gprof, pgo-generate, pgo-use")
message(STATUS "Benchmark presets: benchmark-comparison")
message(STATUS "Diagnostic presets (platform-dependent): alsan, alusan, msan, cfihwasan, fullsan")
message(STATUS "Memory-check presets (Linux): valgrind")

# Valgrind MemCheck integration (Linux)
#
# The `valgrind` target runs: `ctest -T MemCheck --output-on-failure`.
# Configure with the `valgrind` preset to set `MEMORYCHECK_COMMAND_OPTIONS`.
find_program(CGEN_VALGRIND_COMMAND valgrind)
if(CGEN_VALGRIND_COMMAND)
  set(CGEN_VALGRIND_LABEL_EXCLUDE_REGEX
      "cmake|package|codegen"
      CACHE STRING "CTest label exclude regex for `valgrind` target (ctest -LE <regex>). Set empty to include everything.")

  set(_cgen_ctest_command "${CMAKE_CTEST_COMMAND}")
  if(NOT _cgen_ctest_command)
    find_program(_cgen_ctest_command ctest)
  endif()

  if(_cgen_ctest_command)
    set(_cgen_valgrind_cmd ${_cgen_ctest_command} -T MemCheck --output-on-failure)
    if(NOT CGEN_VALGRIND_LABEL_EXCLUDE_REGEX STREQUAL "")
      string(REPLACE "|" "\\|" _cgen_valgrind_label_exclude_shell "${CGEN_VALGRIND_LABEL_EXCLUDE_REGEX}")
      list(APPEND _cgen_valgrind_cmd -LE "${_cgen_valgrind_label_exclude_shell}")
    endif()

    add_custom_target(valgrind
      COMMAND ${_cgen_valgrind_cmd}
      WORKING_DIRECTORY "${CMAKE_BINARY_DIR}"
      USES_TERMINAL
    )
    unset(_cgen_valgrind_cmd)
    unset(_cgen_valgrind_label_exclude_shell)
  endif()
  unset(_cgen_ctest_command)
endif()

include(${CMAKE_CURRENT_SOURCE_DIR}/cmake/print_options.cmake)
print_options(DEBUG "^CBOR_TAGS")

# TODO: this is for testing docs
# ~~~
# set(BaseName
#     "binary"
#     CACHE STRING "BaseName chosen by the user at CMake configure time")
# set_property(CACHE BaseName PROPERTY STRINGS binary octal decimal hexadecimal)
# add_subdirectory(doc/test_readme) # TODO:
# ~~~
