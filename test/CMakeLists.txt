cmake_minimum_required(VERSION 3.25)
project(tests VERSION 1.0.0)

if(NOT TARGET fmt::fmt)
  cpmaddpackage("gh:fmtlib/fmt#11.1.2")
endif()
if(NOT TARGET magic_enum::magic_enum)
  cpmaddpackage("gh:Neargye/magic_enum@0.9.7")
endif()
if(NOT TARGET nameof::nameof)
  cpmaddpackage("gh:Neargye/nameof@0.10.4")
endif()
cpmaddpackage("gh:jkammerland/doctest@1.0.4")

include(CheckCXXCompilerFlag)
include(CheckCXXSourceCompiles)
check_cxx_source_compiles("#include <boost/circular_buffer.hpp>
#include <boost/container/static_vector.hpp>
int main() {}" CBOR_TAGS_TEST_HAS_BOOST_CAPACITY)
check_cxx_source_compiles("#include <version>
#if !defined(__cpp_lib_inplace_vector) || __cpp_lib_inplace_vector < 202406L
#error inplace_vector unavailable
#endif
#include <inplace_vector>
int main() { std::inplace_vector<int, 4> v; v.push_back(1); }" CBOR_TAGS_TEST_HAS_INPLACE_VECTOR)
message(STATUS "Capacity tests: Boost containers=${CBOR_TAGS_TEST_HAS_BOOST_CAPACITY}, std::inplace_vector=${CBOR_TAGS_TEST_HAS_INPLACE_VECTOR} (empty means unavailable)")

# add executables more if needed
add_executable(tests)

# add target_sources, all .cpp files in this directory
file(GLOB_RECURSE TEST_SOURCES CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/*.cpp)
target_sources(tests PRIVATE ${TEST_SOURCES})

# Clang can pass the required alignment of suspended locals to promise
# allocation. Exercise that path in the resource tests on supported hosts.
if(CMAKE_CXX_COMPILER_ID STREQUAL "Clang" AND NOT MSVC)
  check_cxx_compiler_flag("-fcoro-aligned-allocation" CBOR_TAGS_TEST_HAS_CORO_ALIGNED_ALLOCATION)
  if(CBOR_TAGS_TEST_HAS_CORO_ALIGNED_ALLOCATION)
    set_source_files_properties(test_resumable_memory.cpp PROPERTIES
      COMPILE_OPTIONS "-fcoro-aligned-allocation"
      COMPILE_DEFINITIONS "CBOR_TAGS_TEST_ALIGNED_COROUTINE_ALLOCATION=1")
  endif()
endif()

# add test include directories
target_link_libraries(tests PUBLIC test_util)

# add link libraries
target_link_libraries(tests PRIVATE cbor::tags doctest::doctest fmt::fmt nameof::nameof magic_enum::magic_enum)
target_compile_definitions(tests PRIVATE $<$<PLATFORM_ID:QNX>:DOCTEST_CONFIG_USE_STD_HEADERS>)
if(TARGET cbor_tags_cwt_openssl)
  target_link_libraries(tests PRIVATE cbor::cwt_openssl)
  target_compile_definitions(tests PRIVATE CBOR_TAGS_TEST_HAS_CWT_OPENSSL=1)
endif()

# Some test files go over MSVC's default limit of sections per object file
if(MSVC)
  target_compile_options(tests PRIVATE /bigobj)
endif()

# Enable ASAN for linux and macos
option(CBOR_TAGS_ENABLE_ASAN "Enable ASAN in tests, DEFAULT=OFF" OFF)
if(CBOR_TAGS_ENABLE_ASAN)
  if(UNIX OR APPLE)
    message(STATUS "ASAN enabled in tests")
    target_compile_options(tests PRIVATE -fsanitize=address -fno-omit-frame-pointer)
    target_link_options(tests PRIVATE -fsanitize=address)
  else()
    # Decline audibly rather than reporting a sanitizer that was never applied.
    message(WARNING "CBOR_TAGS_ENABLE_ASAN=ON is not supported for ${CMAKE_CXX_COMPILER_ID} on this platform; "
                    "tests will be built WITHOUT AddressSanitizer")
  endif()
endif()

if(CBOR_TAGS_TIDY_TARGET AND CBOR_TAGS_TIDY_TESTS)
  message(STATUS "Tidy enabled in tests")
  cbor_tags_register_tidy(tests)
endif()

# add tests for ctest
add_test(NAME tests COMMAND tests "--test-suite-exclude=expected/*,cbor_wire/*,roundtrip/aggregate_decode,roundtrip/std_expected,roundtrip/container_interoperability,roundtrip/std_value_wrappers,roundtrip/fixed_text_spans,roundtrip/any_headers,roundtrip/headers_visualization,roundtrip/traversal,roundtrip/message,roundtrip/cwt*")

add_test(NAME container_item_shape_wire COMMAND tests "--test-suite=cbor_wire/container_item_shape")
set_tests_properties(container_item_shape_wire PROPERTIES LABELS "cbor-wire")

# A codec that only has decode(T &), from every place a decoder gets to a T
add_test(NAME codec_first_byte_wire COMMAND tests "--test-suite=cbor_wire/codec_first_byte")
set_tests_properties(codec_first_byte_wire PROPERTIES LABELS "cbor-wire")

# Build these consumers separately so a compiler rejecting one API does not
# prevent the other tests from running. Only one build may use Ninja at a time.
function(add_consumer_test NAME)
  add_executable(${NAME} EXCLUDE_FROM_ALL ${NAME}.cc)
  target_link_libraries(${NAME} PRIVATE cbor::tags ${ARGN})
  add_custom_target(run_${NAME} COMMAND ${NAME} DEPENDS ${NAME} VERBATIM)
  add_test(NAME ${NAME} COMMAND ${CMAKE_COMMAND} --build "${CMAKE_BINARY_DIR}" --config $<CONFIG> --target run_${NAME})
  set_tests_properties(${NAME} PROPERTIES RUN_SERIAL TRUE)
endfunction()

add_consumer_test(test_resumable_commit_view)
add_consumer_test(test_cddl_tagged_pointee fmt::fmt nameof::nameof)
if(CBOR_TAGS_USE_STD_REFLECTION)
  add_consumer_test(test_reflection_native_array)
endif()

# Reject only unbounded zero-input iterations, including nested count loops.
foreach(SHAPE ARRAY_EMPTY ARRAY_NESTED_EMPTY ARRAY_TUPLE_EMPTY ARRAY_NESTED_TUPLE_EMPTY MAP_EMPTY
    OPTIONAL_ARRAY_EMPTY VARIANT_ARRAY_EMPTY)
  string(TOLOWER "container_zero_input_${SHAPE}_compile_fails" TEST_NAME)
  add_executable(${TEST_NAME} EXCLUDE_FROM_ALL container_item_shape_compile_fail.cc)
  target_compile_definitions(${TEST_NAME} PRIVATE CBOR_CONTAINER_${SHAPE})
  target_link_libraries(${TEST_NAME} PRIVATE cbor::tags)
  add_test(NAME ${TEST_NAME} COMMAND ${CMAKE_COMMAND}
    "-DBUILD_DIR=${CMAKE_BINARY_DIR}" "-DTEST_TARGET=${TEST_NAME}" "-DCONFIG=$<CONFIG>"
    "-DPASS_REGEX=Zero-byte container entries require an explicit count bound"
    -P "${CMAKE_CURRENT_SOURCE_DIR}/expect_compile_failure.cmake")
  set_tests_properties(${TEST_NAME} PROPERTIES LABELS "compile-fail")
endforeach()

# Expected is a standalone value/error abstraction; keep its tests separate from
# codec roundtrips and CBOR wire fixtures.
add_test(NAME expected_contract COMMAND tests "--test-suite=expected/contract")
set_tests_properties(expected_contract PROPERTIES LABELS "expected")

function(add_expected_compile_fail CASE DIAGNOSTIC)
  string(TOLOWER "expected_${CASE}_compile_fails" TEST_NAME)
  add_executable(${TEST_NAME} EXCLUDE_FROM_ALL expected_compile_fail.cc)
  target_include_directories(${TEST_NAME} PRIVATE "${PROJECT_SOURCE_DIR}/../include")
  target_compile_features(${TEST_NAME} PRIVATE cxx_std_20)
  target_compile_definitions(${TEST_NAME} PRIVATE EXPECTED_${CASE})
  add_test(NAME ${TEST_NAME} COMMAND ${CMAKE_COMMAND}
    "-DBUILD_DIR=${CMAKE_BINARY_DIR}" "-DTEST_TARGET=${TEST_NAME}" "-DCONFIG=$<CONFIG>"
    "-DPASS_REGEX=${DIAGNOSTIC}" -P "${CMAKE_CURRENT_SOURCE_DIR}/expect_compile_failure.cmake")
  set_tests_properties(${TEST_NAME} PROPERTIES LABELS "expected;compile-fail")
endfunction()
foreach(CASE REFERENCE ARRAY TAG)
  add_expected_compile_fail(INVALID_VALUE_${CASE} "expected requires a non-array object or void value type")
endforeach()
foreach(CASE CONST VOID UNEXPECTED)
  add_expected_compile_fail(INVALID_ERROR_${CASE} "expected requires a valid unexpected error type")
endforeach()
add_expected_compile_fail(INVALID_UNEXPECTED_REFERENCE "unexpected requires an unqualified non-array object error type")
add_expected_compile_fail(AND_THEN_NOT_EXPECTED "and_then must return an expected")
add_expected_compile_fail(AND_THEN_ERROR_TYPE "and_then must preserve the error type")
add_expected_compile_fail(OR_ELSE_VALUE_TYPE "or_else must preserve the value type")
add_expected_compile_fail(TRANSFORM_REFERENCE "transform must produce a valid expected value type")
add_expected_compile_fail(TRANSFORM_ERROR_VOID "transform_error must produce a valid error type")
add_expected_compile_fail(VALUE_MOVE_ONLY_ERROR "value requires a copy-constructible error type")

# Deliberately use only source includes: this also checks the standalone public
# header with no generated config, linked dependencies, or C++23 library support.
add_executable(test_expected_no_exceptions expected_no_exceptions.cc)
target_include_directories(test_expected_no_exceptions PRIVATE "${PROJECT_SOURCE_DIR}/../include")
set_target_properties(test_expected_no_exceptions PROPERTIES CXX_STANDARD 20 CXX_EXTENSIONS OFF)
if(MSVC)
  target_compile_options(test_expected_no_exceptions PRIVATE /EHs-c-)
  target_compile_definitions(test_expected_no_exceptions PRIVATE _HAS_EXCEPTIONS=0)
else()
  target_compile_options(test_expected_no_exceptions PRIVATE -fno-exceptions)
endif()
add_dependencies(tests test_expected_no_exceptions)
add_test(NAME expected_no_exceptions COMMAND test_expected_no_exceptions)
add_test(NAME expected_no_exceptions_terminate COMMAND ${CMAKE_COMMAND}
  "-DPROGRAM=$<TARGET_FILE:test_expected_no_exceptions>" "-DMSVC_NO_EXCEPTIONS=${MSVC}"
  -P "${CMAKE_CURRENT_SOURCE_DIR}/expected_no_exceptions.cmake")
set_tests_properties(expected_no_exceptions expected_no_exceptions_terminate PROPERTIES LABELS "expected")

add_test(NAME aggregate_decode_wire COMMAND tests "--test-suite=cbor_wire/aggregate_decode")
set_tests_properties(aggregate_decode_wire PROPERTIES LABELS "cbor-wire")
add_test(NAME aggregate_decode_roundtrip COMMAND tests "--test-suite=roundtrip/aggregate_decode")
set_tests_properties(aggregate_decode_roundtrip PROPERTIES LABELS "roundtrip")
add_test(NAME container_interoperability_wire COMMAND tests "--test-suite=cbor_wire/container_interoperability")
set_tests_properties(container_interoperability_wire PROPERTIES LABELS "cbor-wire")
add_test(NAME container_interoperability_roundtrip COMMAND tests "--test-suite=roundtrip/container_interoperability")
set_tests_properties(container_interoperability_roundtrip PROPERTIES LABELS "roundtrip")
add_test(NAME fixed_text_spans_wire COMMAND tests "--test-suite=cbor_wire/fixed_text_spans")
set_tests_properties(fixed_text_spans_wire PROPERTIES LABELS "cbor-wire")
add_test(NAME float_array_encoding_wire COMMAND tests "--test-suite=cbor_wire/float_arrays")
set_tests_properties(float_array_encoding_wire PROPERTIES LABELS "cbor-wire")
add_test(NAME fixed_text_spans_roundtrip COMMAND tests "--test-suite=roundtrip/fixed_text_spans")
set_tests_properties(fixed_text_spans_roundtrip PROPERTIES LABELS "roundtrip")

include(CheckCXXSourceCompiles)
check_cxx_source_compiles("#include <memory>
#include <version>
#if !defined(__cpp_lib_indirect) || __cpp_lib_indirect < 202502L || !defined(__cpp_lib_polymorphic) || __cpp_lib_polymorphic < 202502L
#error C++26 value wrappers unavailable
#endif
struct value { int number{}; };
int main() { std::indirect<int> a(1); std::polymorphic<value> b; }" CBOR_TAGS_TEST_HAS_STD_VALUE_WRAPPERS)
option(CBOR_TAGS_TEST_REQUIRE_STD_VALUE_WRAPPERS "Require C++26 value-wrapper integration coverage" OFF)
if(CBOR_TAGS_TEST_REQUIRE_STD_VALUE_WRAPPERS AND NOT CBOR_TAGS_TEST_HAS_STD_VALUE_WRAPPERS)
  message(FATAL_ERROR "This integration job requires C++26 std::indirect and std::polymorphic")
endif()
message(STATUS "C++26 value-wrapper tests=${CBOR_TAGS_TEST_HAS_STD_VALUE_WRAPPERS} (empty means unavailable)")

if(CBOR_TAGS_TEST_HAS_STD_VALUE_WRAPPERS)
  add_test(NAME std_value_wrappers_wire COMMAND tests "--test-suite=cbor_wire/std_value_wrappers")
  set_tests_properties(std_value_wrappers_wire PROPERTIES LABELS "cbor-wire")
  add_test(NAME std_value_wrappers_roundtrip COMMAND tests "--test-suite=roundtrip/std_value_wrappers")
  set_tests_properties(std_value_wrappers_roundtrip PROPERTIES LABELS "roundtrip")
  function(add_value_wrapper_compile_fail TEST_NAME SHAPE OPERATION DIAGNOSTIC)
    add_executable(${TEST_NAME} EXCLUDE_FROM_ALL std_value_wrapper_compile_fail.cc)
    target_compile_definitions(${TEST_NAME} PRIVATE CBOR_VALUE_${SHAPE} CBOR_VALUE_${OPERATION})
    target_link_libraries(${TEST_NAME} PRIVATE cbor::tags fmt::fmt nameof::nameof)
    add_test(NAME ${TEST_NAME} COMMAND ${CMAKE_COMMAND}
      "-DBUILD_DIR=${CMAKE_BINARY_DIR}" "-DTEST_TARGET=${TEST_NAME}" "-DCONFIG=$<CONFIG>"
      "-DPASS_REGEX=${DIAGNOSTIC}" -P "${CMAKE_CURRENT_SOURCE_DIR}/expect_compile_failure.cmake")
  endfunction()
  foreach(SHAPE EMPTY TAG_HEADER GROUP_EMPTY_MEMBER)
    foreach(OPERATION ENCODE DECODE)
      string(TOLOWER "std_indirect_${SHAPE}_${OPERATION}_compile_fails" TEST_NAME)
      add_value_wrapper_compile_fail(${TEST_NAME} ${SHAPE} ${OPERATION} "std::indirect payload must encode exactly one CBOR item")
    endforeach()
  endforeach()
  foreach(SHAPE VARIANT OPTIONAL_VARIANT NESTED_VARIANT)
    foreach(OPERATION ENCODE DECODE)
      string(TOLOWER "std_indirect_${SHAPE}_${OPERATION}_compile_fails" TEST_NAME)
      add_value_wrapper_compile_fail(${TEST_NAME} ${SHAPE} ${OPERATION} "std::indirect variant alternatives require an explicit application wire variant")
    endforeach()
    string(TOLOWER "cddl_std_indirect_${SHAPE}_compile_fails" TEST_NAME)
    add_value_wrapper_compile_fail(${TEST_NAME} ${SHAPE} CDDL "CDDL variants containing wire-type customizations require an explicit wire variant")
  endforeach()
  add_value_wrapper_compile_fail(cddl_std_indirect_header_compile_fails TAG_HEADER CDDL "CDDL wire type must describe a complete CBOR item")
  add_value_wrapper_compile_fail(polymorphic_duplicate_wire_tags_compile_fails DUPLICATE_TAGS DECODE "Multiple types match against major type 6")
  foreach(OPERATION ENCODE DECODE)
    string(TOLOWER "polymorphic_variant_${OPERATION}_compile_fails" TEST_NAME)
    add_value_wrapper_compile_fail(${TEST_NAME} POLYMORPHIC_VARIANT ${OPERATION} "polymorphic variant alternatives require the explicit animal_wire variant")
  endforeach()
  add_value_wrapper_compile_fail(cddl_polymorphic_variant_compile_fails POLYMORPHIC_VARIANT CDDL "CDDL variants containing wire-type customizations require an explicit wire variant")
endif()

if(CMAKE_CXX_STANDARD GREATER_EQUAL 23)
  include(CheckCXXSourceCompiles)
  check_cxx_source_compiles(
    "#include <expected>\nint main() { std::expected<int, int> value; return *value; }"
    CBOR_TAGS_TEST_HAS_STD_EXPECTED)
  if(CBOR_TAGS_TEST_HAS_STD_EXPECTED)
    add_test(NAME expected_std_parity COMMAND tests "--test-suite=expected/std_parity")
    set_tests_properties(expected_std_parity PROPERTIES LABELS "expected")
    add_test(NAME std_expected_wire COMMAND tests "--test-suite=cbor_wire/std_expected")
    set_tests_properties(std_expected_wire PROPERTIES LABELS "cbor-wire")
    add_test(NAME std_expected_roundtrip COMMAND tests "--test-suite=roundtrip/std_expected")
    set_tests_properties(std_expected_roundtrip PROPERTIES LABELS "roundtrip")
    foreach(ROUTE HEADER_ROOT HEADER_GROUP HEADER_ARRAY TAG_VARIANT BOUNDED_CONTAINER INDEFINITE_CONTAINER)
      string(TOLOWER "std_expected_${ROUTE}_compile_fails" TEST_NAME)
      add_executable(${TEST_NAME} EXCLUDE_FROM_ALL std_expected_dispatch_compile_fail.cc)
      target_compile_definitions(${TEST_NAME} PRIVATE CBOR_EXPECTED_${ROUTE})
      target_link_libraries(${TEST_NAME} PRIVATE cbor::tags)
      add_test(NAME ${TEST_NAME} COMMAND ${CMAKE_COMMAND}
        "-DBUILD_DIR=${CMAKE_BINARY_DIR}" "-DTEST_TARGET=${TEST_NAME}" "-DCONFIG=$<CONFIG>"
        "-DPASS_REGEX=std::expected value payload must encode exactly one CBOR item"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/expect_compile_failure.cmake")
    endforeach()
    foreach(SHAPE EMPTY_VALUE EMPTY_ERROR OPTIONAL_EMPTY CONTAINER_EMPTY BOUNDED_EMPTY GROUP_EMPTY_MEMBER TAG_HEADER CONVERTING_MIXIN GENERIC_MIXIN GENERIC_ARRAY_MIXIN MUTABLE_MIXIN CONST_MIXIN)
      foreach(OPERATION ENCODE DECODE)
        if((SHAPE STREQUAL "MUTABLE_MIXIN" AND OPERATION STREQUAL "DECODE") OR
           (SHAPE STREQUAL "CONST_MIXIN" AND OPERATION STREQUAL "ENCODE"))
          continue()
        endif()
        string(TOLOWER "std_expected_${SHAPE}_${OPERATION}_compile_fails" TEST_NAME)
        add_executable(${TEST_NAME} EXCLUDE_FROM_ALL std_expected_payload_compile_fail.cc)
        target_compile_definitions(${TEST_NAME} PRIVATE CBOR_TAGS_EXPECTED_${SHAPE} CBOR_TAGS_EXPECTED_${OPERATION})
        target_link_libraries(${TEST_NAME} PRIVATE cbor::tags)
        add_test(
          NAME ${TEST_NAME}
          COMMAND
            ${CMAKE_COMMAND}
            "-DBUILD_DIR=${CMAKE_BINARY_DIR}"
            "-DTEST_TARGET=${TEST_NAME}"
            "-DCONFIG=$<CONFIG>"
            "-DPASS_REGEX=std::expected (value|error) payload must encode exactly one CBOR item"
            -P
            "${CMAKE_CURRENT_SOURCE_DIR}/expect_compile_failure.cmake")
      endforeach()
    endforeach()
  endif()
endif()

# Keep this suite reachable when a branch excludes wire tests from the unit run.
add_test(NAME byte_views_wire COMMAND tests --test-suite=cbor_wire/byte_views)
set_tests_properties(byte_views_wire PROPERTIES LABELS "cbor-wire")

add_test(NAME container_capacity_wire COMMAND tests "--test-suite=cbor_wire/container_capacity")
set_tests_properties(container_capacity_wire PROPERTIES LABELS "cbor-wire")

add_test(NAME any_headers_wire COMMAND tests "--test-suite=cbor_wire/any_headers,cbor_wire/headers_visualization")
set_tests_properties(any_headers_wire PROPERTIES LABELS "cbor-wire")
add_test(NAME any_headers_roundtrip COMMAND tests "--test-suite=roundtrip/any_headers,roundtrip/headers_visualization")
set_tests_properties(any_headers_roundtrip PROPERTIES LABELS "roundtrip")
add_test(NAME status_errors_wire COMMAND tests "--test-suite=cbor_wire/status_errors")
set_tests_properties(status_errors_wire PROPERTIES LABELS "cbor-wire")
add_test(NAME sinks_wire COMMAND tests "--test-suite=cbor_wire/sinks")
set_tests_properties(sinks_wire PROPERTIES LABELS "cbor-wire")
foreach(CASE IN ITEMS BOUNDED EMPTY_ELEMENT EMPTY_ENTRY)
  foreach(DECODER IN ITEMS ONE_SHOT RESUMABLE)
    string(TOLOWER "sink_${CASE}_${DECODER}_compile_fails" TEST_NAME)
    add_executable(${TEST_NAME} EXCLUDE_FROM_ALL sink_compile_fail.cc)
    target_compile_definitions(${TEST_NAME} PRIVATE CBOR_TAGS_SINK_${CASE} CBOR_TAGS_SINK_${DECODER})
    target_link_libraries(${TEST_NAME} PRIVATE cbor::tags)
    if(CASE STREQUAL "BOUNDED")
      set(DIAGNOSTIC "sinks take no size bounds")
    elseif(CASE STREQUAL "EMPTY_ELEMENT")
      set(DIAGNOSTIC "as_array_sink elements must consume input")
    else()
      set(DIAGNOSTIC "as_map_sink entries must consume input")
    endif()
    add_test(NAME ${TEST_NAME} COMMAND ${CMAKE_COMMAND}
      "-DBUILD_DIR=${CMAKE_BINARY_DIR}" "-DTEST_TARGET=${TEST_NAME}" "-DCONFIG=$<CONFIG>"
      "-DPASS_REGEX=${DIAGNOSTIC}" -P "${CMAKE_CURRENT_SOURCE_DIR}/expect_compile_failure.cmake")
    set_tests_properties(${TEST_NAME} PROPERTIES LABELS "compile-fail")
  endforeach()
endforeach()
foreach(CASE IN ITEMS NOT_NOEXCEPT NOT_CONST NOT_BOOL)
  string(TOLOWER "capacity_report_${CASE}_compile_fails" TEST_NAME)
  add_executable(${TEST_NAME} EXCLUDE_FROM_ALL capacity_report_compile_fail.cc)
  target_compile_definitions(${TEST_NAME} PRIVATE CBOR_TAGS_CAPACITY_${CASE})
  target_link_libraries(${TEST_NAME} PRIVATE cbor::tags test_util)
  add_test(NAME ${TEST_NAME} COMMAND ${CMAKE_COMMAND}
    "-DBUILD_DIR=${CMAKE_BINARY_DIR}" "-DTEST_TARGET=${TEST_NAME}" "-DCONFIG=$<CONFIG>"
    "-DPASS_REGEX=at_capacity\\(\\) must be a const noexcept member returning bool" -P "${CMAKE_CURRENT_SOURCE_DIR}/expect_compile_failure.cmake")
  set_tests_properties(${TEST_NAME} PROPERTIES LABELS "compile-fail")
endforeach()
foreach(CASE IN ITEMS VECTOR STRUCT)
  string(TOLOWER "resumable_retry_composite_${CASE}_compile_fails" TEST_NAME)
  add_executable(${TEST_NAME} EXCLUDE_FROM_ALL resumable_retry_composite_compile_fail.cc)
  target_compile_definitions(${TEST_NAME} PRIVATE CBOR_TAGS_RETRY_${CASE})
  target_link_libraries(${TEST_NAME} PRIVATE cbor::tags)
  add_test(NAME ${TEST_NAME} COMMAND ${CMAKE_COMMAND}
    "-DBUILD_DIR=${CMAKE_BINARY_DIR}" "-DTEST_TARGET=${TEST_NAME}" "-DCONFIG=$<CONFIG>"
    "-DPASS_REGEX=retry\\(value\\) only takes values the decoder reads in one piece" -P "${CMAKE_CURRENT_SOURCE_DIR}/expect_compile_failure.cmake")
  set_tests_properties(${TEST_NAME} PROPERTIES LABELS "compile-fail")
endforeach()
foreach(CASE IN ITEMS ORDINARY RESUMABLE)
  string(TOLOWER "wrap_as_array_decode_temporary_${CASE}_compile_fails" TEST_NAME)
  add_executable(${TEST_NAME} EXCLUDE_FROM_ALL wrap_as_array_decode_temporary_compile_fail.cc)
  target_compile_definitions(${TEST_NAME} PRIVATE CBOR_TAGS_WRAP_ARRAY_${CASE})
  target_link_libraries(${TEST_NAME} PRIVATE cbor::tags)
  add_test(NAME ${TEST_NAME} COMMAND ${CMAKE_COMMAND}
    "-DBUILD_DIR=${CMAKE_BINARY_DIR}" "-DTEST_TARGET=${TEST_NAME}" "-DCONFIG=$<CONFIG>"
    "-DPASS_REGEX=decoding wrap_as_array requires lvalues or bounds adapters that borrow lvalues" -P "${CMAKE_CURRENT_SOURCE_DIR}/expect_compile_failure.cmake")
  set_tests_properties(${TEST_NAME} PROPERTIES LABELS "compile-fail")
endforeach()
foreach(CASE IN ITEMS ADL_ENCODE ADL_TRANSCODE MEMBER_TRANSCODE MIXIN_ENCODE MIXIN_BEFORE_MEMBER MIXIN_CONST_ELEMENT)
  string(TOLOWER "resumable_encode_hook_${CASE}_compile_fails" TEST_NAME)
  add_executable(${TEST_NAME} EXCLUDE_FROM_ALL resumable_encode_hook_compile_fail.cc)
  target_compile_definitions(${TEST_NAME} PRIVATE CBOR_TAGS_ENCODE_HOOK_${CASE})
  target_link_libraries(${TEST_NAME} PRIVATE cbor::tags)
  add_test(NAME ${TEST_NAME} COMMAND ${CMAKE_COMMAND}
    "-DBUILD_DIR=${CMAKE_BINARY_DIR}" "-DTEST_TARGET=${TEST_NAME}" "-DCONFIG=$<CONFIG>"
    "-DPASS_REGEX=resumable hook only takes a mutable value and would be skipped for a const one" -P "${CMAKE_CURRENT_SOURCE_DIR}/expect_compile_failure.cmake")
  set_tests_properties(${TEST_NAME} PROPERTIES LABELS "compile-fail")
endforeach()
foreach(CASE IN ITEMS ENCODE MUTABLE_ENCODE PLAIN_ENCODE DECODE PLAIN_DECODE VARIANT_DECODE)
  string(TOLOWER "resumable_missing_codec_hook_${CASE}_compile_fails" TEST_NAME)
  string(REGEX REPLACE "^.*_" "" DIRECTION "${CASE}")
  string(TOLOWER "${DIRECTION}" DIRECTION)
  add_executable(${TEST_NAME} EXCLUDE_FROM_ALL resumable_missing_codec_hook_compile_fail.cc)
  target_compile_definitions(${TEST_NAME} PRIVATE CBOR_TAGS_MISSING_CODEC_HOOK_${CASE})
  target_link_libraries(${TEST_NAME} PRIVATE cbor::tags)
  add_test(NAME ${TEST_NAME} COMMAND ${CMAKE_COMMAND}
    "-DBUILD_DIR=${CMAKE_BINARY_DIR}" "-DTEST_TARGET=${TEST_NAME}" "-DCONFIG=$<CONFIG>"
    "-DPASS_REGEX=an installed codec defines ${DIRECTION} for this type and has no resumable hook" -P "${CMAKE_CURRENT_SOURCE_DIR}/expect_compile_failure.cmake")
  set_tests_properties(${TEST_NAME} PROPERTIES LABELS "compile-fail")
endforeach()

# A mixin without the codec base. What has to keep compiling runs as a test,
# each case is a value the resumable side would handle without asking the mixin.
add_executable(resumable_plain_codec_compile resumable_plain_codec_compile.cc)
target_link_libraries(resumable_plain_codec_compile PRIVATE cbor::tags)
add_test(NAME resumable_plain_codec_compile COMMAND resumable_plain_codec_compile)

foreach(CASE IN ITEMS ENCODE MUTABLE_ENCODE CONTAINER_ENCODE DECODE CONTAINER_DECODE OPTIONAL_DECODE OPTIONAL_CONTAINER_DECODE
                      HEADER_DECODE TAG_DECODE)
  string(TOLOWER "resumable_plain_codec_${CASE}_compile_fails" TEST_NAME)
  string(REGEX REPLACE "^.*_" "" DIRECTION "${CASE}")
  string(TOLOWER "${DIRECTION}" DIRECTION)
  add_executable(${TEST_NAME} EXCLUDE_FROM_ALL resumable_plain_codec_compile.cc)
  target_compile_definitions(${TEST_NAME} PRIVATE CBOR_TAGS_PLAIN_CODEC_${CASE})
  target_link_libraries(${TEST_NAME} PRIVATE cbor::tags)
  add_test(NAME ${TEST_NAME} COMMAND ${CMAKE_COMMAND}
    "-DBUILD_DIR=${CMAKE_BINARY_DIR}" "-DTEST_TARGET=${TEST_NAME}" "-DCONFIG=$<CONFIG>"
    "-DPASS_REGEX=an installed codec without the codec base defines ${DIRECTION} for this type" -P "${CMAKE_CURRENT_SOURCE_DIR}/expect_compile_failure.cmake")
  set_tests_properties(${TEST_NAME} PROPERTIES LABELS "compile-fail")
endforeach()
foreach(CASE IN ITEMS MEMBER_ENCODE RETURN_ENCODE RVALUE_ENCODE RVALUE_DECODE RVALUE_DECODE_OPTIONAL RETURN_DECODE RVALUE_TRANSCODE_DECODE RVALUE_TRANSCODE_ENCODE)
  string(TOLOWER "resumable_hook_signature_${CASE}_compile_fails" TEST_NAME)
  add_executable(${TEST_NAME} EXCLUDE_FROM_ALL resumable_hook_signature_compile_fail.cc)
  target_compile_definitions(${TEST_NAME} PRIVATE CBOR_TAGS_HOOK_SIGNATURE_${CASE})
  target_link_libraries(${TEST_NAME} PRIVATE cbor::tags)
  if(CASE MATCHES "ENCODE$")
    set(DIAGNOSTIC "this type has a resumable encode hook that is never called")
  else()
    set(DIAGNOSTIC "this type has a resumable decode hook that is never called")
  endif()
  add_test(NAME ${TEST_NAME} COMMAND ${CMAKE_COMMAND}
    "-DBUILD_DIR=${CMAKE_BINARY_DIR}" "-DTEST_TARGET=${TEST_NAME}" "-DCONFIG=$<CONFIG>"
    "-DPASS_REGEX=${DIAGNOSTIC}" -P "${CMAKE_CURRENT_SOURCE_DIR}/expect_compile_failure.cmake")
  set_tests_properties(${TEST_NAME} PROPERTIES LABELS "compile-fail")
endforeach()
add_test(NAME integer_arguments_wire COMMAND tests "--test-suite=cbor_wire/integer_arguments")
set_tests_properties(integer_arguments_wire PROPERTIES LABELS "cbor-wire")
add_test(NAME traversal_wire COMMAND tests "--test-suite=cbor_wire/traversal")
set_tests_properties(traversal_wire PROPERTIES LABELS "cbor-wire")
add_test(NAME traversal_roundtrip COMMAND tests "--test-suite=roundtrip/traversal")
set_tests_properties(traversal_roundtrip PROPERTIES LABELS "roundtrip")

add_executable(traversal_callback_result_compile_fails EXCLUDE_FROM_ALL traversal_callback_result_compile_fail.cc)
target_link_libraries(traversal_callback_result_compile_fails PRIVATE cbor::tags)
add_test(
  NAME traversal_callback_result_compile_fails
  COMMAND
    ${CMAKE_COMMAND}
    "-DBUILD_DIR=${CMAKE_BINARY_DIR}"
    "-DTEST_TARGET=traversal_callback_result_compile_fails"
    "-DCONFIG=$<CONFIG>"
    "-DPASS_REGEX=walk_item visitor must return exactly void or status_code"
    -P
    "${CMAKE_CURRENT_SOURCE_DIR}/expect_compile_failure.cmake")
add_test(NAME cwt_wire COMMAND tests "--test-suite=cbor_wire/cwt*")
set_tests_properties(cwt_wire PROPERTIES LABELS "cbor-wire")
add_test(NAME cwt_roundtrip COMMAND tests "--test-suite=roundtrip/cwt*")
set_tests_properties(cwt_roundtrip PROPERTIES LABELS "roundtrip")
foreach(STORAGE IN ITEMS OWNED VIEW)
  foreach(OPERATION IN ITEMS ENCODE DECODE)
    string(TOLOWER "cwt_missing_codec_${STORAGE}_${OPERATION}_compile_fails" TEST_NAME)
    add_executable(${TEST_NAME} EXCLUDE_FROM_ALL cwt_missing_codec_compile_fail.cc)
    target_compile_definitions(${TEST_NAME} PRIVATE CBOR_TAGS_CWT_${STORAGE} CBOR_TAGS_CWT_${OPERATION})
    target_link_libraries(${TEST_NAME} PRIVATE cbor::tags)
    add_test(NAME ${TEST_NAME} COMMAND ${CMAKE_COMMAND}
      "-DBUILD_DIR=${CMAKE_BINARY_DIR}" "-DTEST_TARGET=${TEST_NAME}" "-DCONFIG=$<CONFIG>"
      "-DPASS_REGEX=CWT types require codec::cwt" -P "${CMAKE_CURRENT_SOURCE_DIR}/expect_compile_failure.cmake")
    set_tests_properties(${TEST_NAME} PROPERTIES LABELS "cwt;compile-fail")
  endforeach()
endforeach()
foreach(CASE IN ITEMS DUPLICATE TEMPORARY BOOLEAN MISSING_ENCODER MISSING_DECODER
                      EMPTY_ENCODER EMPTY_DECODER OPTIONAL_EMPTY_ENCODER OPTIONAL_EMPTY_DECODER
                      NAMED_EMPTY_ENCODER NAMED_EMPTY_DECODER
                      ARRAY_RANGE_TAG_ENCODER MAP_RANGE_TAG_KEY_ENCODER MAP_RANGE_TAG_VALUE_ENCODER
                      WRAPPED_EMPTY_GENERIC_ENCODER NESTED_RANGE_TAG_ENCODER
                      ARRAY_HEADER_ENCODER ARRAY_HEADER_DECODER WRAPPED_EMPTY_ENCODER WRAPPED_EMPTY_DECODER)
  if(CASE MATCHES "^NAMED_" AND NOT CBOR_TAGS_USE_STD_REFLECTION AND NOT CBOR_TAGS_USE_BOOST_PFR_NAMES)
    continue()
  endif()
  string(TOLOWER "cwt_fields_${CASE}_compile_fails" TEST_NAME)
  add_executable(${TEST_NAME} EXCLUDE_FROM_ALL cwt_fields_compile_fail.cc)
  target_compile_definitions(${TEST_NAME} PRIVATE CWT_FIELDS_${CASE})
  target_link_libraries(${TEST_NAME} PRIVATE cbor::tags)
  if(CASE STREQUAL "DUPLICATE")
    set(DIAGNOSTIC "CWT fields require unique labels")
  elseif(CASE MATCHES "MISSING")
    set(DIAGNOSTIC "CWT fields require codec::cwt")
  elseif(CASE MATCHES "EMPTY|ARRAY_HEADER|RANGE_TAG")
    set(DIAGNOSTIC "CWT field value must (encode|decode) exactly one CBOR item")
  else()
    # MSVC inserts "overloaded" in the no-matching-function diagnostic.
    set(DIAGNOSTIC "no matching (overloaded )?function")
  endif()
  add_test(NAME ${TEST_NAME} COMMAND ${CMAKE_COMMAND}
    "-DBUILD_DIR=${CMAKE_BINARY_DIR}" "-DTEST_TARGET=${TEST_NAME}" "-DCONFIG=$<CONFIG>"
    "-DPASS_REGEX=${DIAGNOSTIC}" -P "${CMAKE_CURRENT_SOURCE_DIR}/expect_compile_failure.cmake")
  set_tests_properties(${TEST_NAME} PROPERTIES LABELS "cwt;compile-fail")
endforeach()
# A writable container in countersign0's third place could be storage or AAD.
add_executable(cwt_countersign0_ambiguous_bytes_compile_fails EXCLUDE_FROM_ALL cwt_countersign0_storage_compile_fail.cc)
target_link_libraries(cwt_countersign0_ambiguous_bytes_compile_fails PRIVATE cbor::tags)
add_test(NAME cwt_countersign0_ambiguous_bytes_compile_fails COMMAND ${CMAKE_COMMAND}
  "-DBUILD_DIR=${CMAKE_BINARY_DIR}" "-DTEST_TARGET=cwt_countersign0_ambiguous_bytes_compile_fails" "-DCONFIG=$<CONFIG>"
  "-DPASS_REGEX=deleted function" -P "${CMAKE_CURRENT_SOURCE_DIR}/expect_compile_failure.cmake")
set_tests_properties(cwt_countersign0_ambiguous_bytes_compile_fails PROPERTIES LABELS "cwt;compile-fail")

add_test(NAME encoded_item_views_wire COMMAND tests "--test-suite=cbor_wire/encoded_item_views")
set_tests_properties(encoded_item_views_wire PROPERTIES LABELS "cbor-wire")
add_test(NAME segments_wire COMMAND tests "--test-suite=cbor_wire/segments")
set_tests_properties(segments_wire PROPERTIES LABELS "cbor-wire")


add_executable(test_smart_ptr_allocation_failure test_smart_ptr_allocation_failure.cc)
target_link_libraries(test_smart_ptr_allocation_failure PRIVATE cbor::tags)
add_test(NAME test_smart_ptr_allocation_failure COMMAND test_smart_ptr_allocation_failure)
add_dependencies(tests test_smart_ptr_allocation_failure)

if(CBOR_TAGS_USE_STD_REFLECTION OR NOT CBOR_TAGS_USE_BOOST_PFR_NAMES)
  function(add_reflection_compile_fail_test TEST_NAME SOURCE_FILE DIAGNOSTIC)
    add_executable(${TEST_NAME} EXCLUDE_FROM_ALL ${SOURCE_FILE})
    target_link_libraries(${TEST_NAME} PRIVATE cbor::tags)
    add_test(
      NAME ${TEST_NAME}
      COMMAND
        ${CMAKE_COMMAND}
        "-DBUILD_DIR=${CMAKE_BINARY_DIR}"
        "-DTEST_TARGET=${TEST_NAME}"
        "-DCONFIG=$<CONFIG>"
        "-DPASS_REGEX=${DIAGNOSTIC}"
        -P
        "${CMAKE_CURRENT_SOURCE_DIR}/expect_compile_failure.cmake")
  endfunction()

  add_reflection_compile_fail_test(
    reflection_bit_field_compile_fails
    reflection_bit_field_compile_fail.cc
    "Automatic reflection does not support bit-fields")
endif()

if(NOT CBOR_TAGS_USE_STD_REFLECTION AND NOT CBOR_TAGS_USE_BOOST_PFR_NAMES)
  add_reflection_compile_fail_test(
    reflection_unsafe_lvalue_probe_compile_fails
    reflection_unsafe_lvalue_probe_compile_fail.cc
    "Could not reflect this non-empty aggregate")
  add_reflection_compile_fail_test(
    reflection_generated_range_overflow_compile_fails
    reflection_generated_range_overflow_compile_fail.cc
    "Could not reflect this non-empty aggregate")

  # This 25-member fixture exercises the checked-in 24-member limit even
  # when the build generates a larger range for other consumers.
  target_include_directories(reflection_generated_range_overflow_compile_fails BEFORE PRIVATE "${PROJECT_SOURCE_DIR}/../include")
endif()

function(add_codec_customization_compile_fail_test TEST_NAME SOURCE_FILE COMPILE_DEFINITION PASS_REGEX)
  add_executable(${TEST_NAME} EXCLUDE_FROM_ALL ${SOURCE_FILE})
  target_compile_definitions(${TEST_NAME} PRIVATE ${COMPILE_DEFINITION})
  target_link_libraries(${TEST_NAME} PRIVATE cbor::tags)
  add_test(
    NAME ${TEST_NAME}
    COMMAND
      ${CMAKE_COMMAND}
      "-DBUILD_DIR=${CMAKE_BINARY_DIR}"
      "-DTEST_TARGET=${TEST_NAME}"
      "-DCONFIG=$<CONFIG>"
      "-DPASS_REGEX=${PASS_REGEX}"
      -P
      "${CMAKE_CURRENT_SOURCE_DIR}/expect_compile_failure.cmake")
  set_tests_properties(${TEST_NAME} PROPERTIES LABELS "compile-fail")
endfunction()

function(add_dynamic_bounded_size_compile_fail_test TEST_NAME SOURCE_FILE PASS_REGEX)
  add_executable(${TEST_NAME} EXCLUDE_FROM_ALL ${SOURCE_FILE})
  target_link_libraries(${TEST_NAME} PRIVATE cbor::tags fmt::fmt nameof::nameof)
  add_test(
    NAME ${TEST_NAME}
    COMMAND
      ${CMAKE_COMMAND}
      "-DBUILD_DIR=${CMAKE_BINARY_DIR}"
      "-DTEST_TARGET=${TEST_NAME}"
      "-DCONFIG=$<CONFIG>"
      "-DPASS_REGEX=${PASS_REGEX}"
      -P
      "${CMAKE_CURRENT_SOURCE_DIR}/expect_compile_failure.cmake")
endfunction()

function(add_custom_codec_1_compile_fail_test TEST_NAME SOURCE_FILE PASS_REGEX)
  add_executable(${TEST_NAME} EXCLUDE_FROM_ALL ${SOURCE_FILE})
  target_link_libraries(${TEST_NAME} PRIVATE cbor::tags)
  add_test(
    NAME ${TEST_NAME}
    COMMAND
      ${CMAKE_COMMAND}
      "-DBUILD_DIR=${CMAKE_BINARY_DIR}"
      "-DTEST_TARGET=${TEST_NAME}"
      "-DCONFIG=$<CONFIG>"
      "-DPASS_REGEX=${PASS_REGEX}"
      -P
      "${CMAKE_CURRENT_SOURCE_DIR}/expect_compile_failure.cmake")
endfunction()

add_codec_customization_compile_fail_test(
  incompatible_member_encode_result_compile_fails
  incompatible_codec_result_compile_fail.cc
  CBOR_TAGS_INCOMPATIBLE_MEMBER_ENCODE
  "custom encode/transcode must return a result")
add_codec_customization_compile_fail_test(
  incompatible_member_decode_result_compile_fails
  incompatible_codec_result_compile_fail.cc
  CBOR_TAGS_INCOMPATIBLE_MEMBER_DECODE
  "custom decode/transcode must return a result")
add_codec_customization_compile_fail_test(
  incompatible_free_encode_result_compile_fails
  incompatible_codec_result_compile_fail.cc
  CBOR_TAGS_INCOMPATIBLE_FREE_ENCODE
  "custom encode/transcode must return a result")
add_codec_customization_compile_fail_test(
  incompatible_free_decode_result_compile_fails
  incompatible_codec_result_compile_fail.cc
  CBOR_TAGS_INCOMPATIBLE_FREE_DECODE
  "custom decode/transcode must return a result")

foreach(DIRECTION IN ITEMS encode decode)
  string(TOUPPER "${DIRECTION}" MODE)
  add_codec_customization_compile_fail_test(
    ambiguous_${DIRECTION}_hooks_compile_fails
    ambiguous_codec_compile_fail.cc
    CBOR_TAGS_AMBIGUOUS_${MODE}
    "provide exactly one ${DIRECTION} or transcode customization")
endforeach()

foreach(CASE IN ITEMS ENCODE DECODE RESUMABLE_ENCODE RESUMABLE_DECODE REFLECTED VARIANT CDDL CUSTOM_1)
  string(TOLOWER "ambiguous_tag_${CASE}_compile_fails" TEST_NAME)
  add_codec_customization_compile_fail_test(
    ${TEST_NAME}
    ambiguous_tag_compile_fail.cc
    CBOR_TAGS_AMBIGUOUS_TAG_${CASE}
    "provide at most one cbor_tag source")
endforeach()

add_dynamic_bounded_size_compile_fail_test(
  dynamic_bounded_size_cddl_compile_fails
  dynamic_bounded_size_cddl_compile_fail.cc
  "dynamic_bounded_size cannot be represented by type-based CDDL")
add_dynamic_bounded_size_compile_fail_test(
  dynamic_bounded_size_variant_decode_compile_fails
  dynamic_bounded_size_variant_decode_compile_fail.cc
  "dynamic_bounded_size cannot be decoded as a variant alternative")
add_dynamic_bounded_size_compile_fail_test(
  dynamic_bounded_size_optional_decode_compile_fails
  dynamic_bounded_size_optional_decode_compile_fail.cc
  "generic optional decoding cannot create its bounds")
add_dynamic_bounded_size_compile_fail_test(
  dynamic_bounded_size_container_decode_compile_fails
  dynamic_bounded_size_container_decode_compile_fail.cc
  "generic container decoding cannot create its bounds")
add_dynamic_bounded_size_compile_fail_test(
  dynamic_bounded_size_nested_compile_fails
  dynamic_bounded_size_nested_compile_fail.cc
  "bounded size wrappers cannot directly contain another bounded size wrapper")

add_custom_codec_1_compile_fail_test(
  custom_codec_1_zero_width_dynamic_range_compile_fails
  custom_codec_1_zero_width_dynamic_range_compile_fail.cc
  "codec::custom_1 dynamically sized ranges cannot contain zero-width values")
add_custom_codec_1_compile_fail_test(
  custom_codec_1_zero_width_dynamic_array_compile_fails
  custom_codec_1_zero_width_dynamic_array_compile_fail.cc
  "codec::custom_1 dynamically sized ranges cannot contain zero-width values")
add_custom_codec_1_compile_fail_test(
  custom_codec_1_zero_width_dynamic_range_decode_compile_fails
  custom_codec_1_zero_width_dynamic_range_decode_compile_fail.cc
  "codec::custom_1 dynamically sized ranges cannot contain zero-width values")
add_custom_codec_1_compile_fail_test(
  custom_codec_1_zero_width_dynamic_span_compile_fails
  custom_codec_1_zero_width_dynamic_span_compile_fail.cc
  "codec::custom_1 dynamically sized ranges cannot contain zero-width values")
add_custom_codec_1_compile_fail_test(
  custom_codec_1_zero_width_dynamic_map_compile_fails
  custom_codec_1_zero_width_dynamic_map_compile_fail.cc
  "codec::custom_1 dynamically sized maps cannot contain zero-width entries")

if(CMAKE_SIZEOF_VOID_P EQUAL 8)
  add_dynamic_bounded_size_compile_fail_test(
    typed_array_static_bounds_compile_fails
    typed_array_static_bounds_compile_fail.cc
    "bounded_size typed-array maximum byte size overflows uint64_t")
endif()

add_executable(cddl_empty_tuple_compile_fails EXCLUDE_FROM_ALL cddl_empty_tuple_compile_fail.cc)
target_link_libraries(cddl_empty_tuple_compile_fails PRIVATE cbor::tags)
add_test(NAME cddl_empty_tuple_compile_fails COMMAND ${CMAKE_COMMAND}
  "-DBUILD_DIR=${CMAKE_BINARY_DIR}" "-DTEST_TARGET=cddl_empty_tuple_compile_fails" "-DCONFIG=$<CONFIG>"
  "-DPASS_REGEX=empty tuple has no CBOR data item shape"
  -P "${CMAKE_CURRENT_SOURCE_DIR}/expect_compile_failure.cmake")
set_tests_properties(cddl_empty_tuple_compile_fails PROPERTIES LABELS "compile-fail")

add_executable(cddl_shared_ptr_variant_tag_compile_fails EXCLUDE_FROM_ALL cddl_shared_ptr_variant_tag_compile_fail.cc)
target_link_libraries(cddl_shared_ptr_variant_tag_compile_fails PRIVATE cbor::tags fmt::fmt nameof::nameof)
add_test(
  NAME cddl_shared_ptr_variant_tag_compile_fails
  COMMAND
    ${CMAKE_COMMAND}
    "-DBUILD_DIR=${CMAKE_BINARY_DIR}"
    "-DTEST_TARGET=cddl_shared_ptr_variant_tag_compile_fails"
    "-DCONFIG=$<CONFIG>"
    "-DPASS_REGEX=CDDL pointer variant alternatives overlap on the CBOR wire"
    -P
    "${CMAKE_CURRENT_SOURCE_DIR}/expect_compile_failure.cmake")

function(add_smart_ptr_cddl_compile_fail_test TEST_NAME SOURCE_FILE PASS_REGEX)
  add_executable(${TEST_NAME} EXCLUDE_FROM_ALL ${SOURCE_FILE})
  target_link_libraries(${TEST_NAME} PRIVATE cbor::tags fmt::fmt nameof::nameof)
  add_test(
    NAME ${TEST_NAME}
    COMMAND
      ${CMAKE_COMMAND}
      "-DBUILD_DIR=${CMAKE_BINARY_DIR}"
      "-DTEST_TARGET=${TEST_NAME}"
      "-DCONFIG=$<CONFIG>"
      "-DPASS_REGEX=${PASS_REGEX}"
      -P
      "${CMAKE_CURRENT_SOURCE_DIR}/expect_compile_failure.cmake")
endfunction()

add_smart_ptr_cddl_compile_fail_test(
  cddl_shared_ptr_variant_tag29_compile_fails
  cddl_shared_ptr_variant_tag29_compile_fail.cc
  "CDDL pointer variant alternatives overlap on the CBOR wire")
add_smart_ptr_cddl_compile_fail_test(
  cddl_shared_ptr_variant_any_tag_compile_fails
  cddl_shared_ptr_variant_any_tag_compile_fail.cc
  "CDDL pointer variant alternatives overlap on the CBOR wire")
add_smart_ptr_cddl_compile_fail_test(
  cddl_shared_ptr_variant_nested_any_tag_compile_fails
  cddl_shared_ptr_variant_nested_any_tag_compile_fail.cc
  "CDDL pointer variant alternatives overlap on the CBOR wire")
add_smart_ptr_cddl_compile_fail_test(
  cddl_unique_ptr_nested_null_compile_fails
  cddl_unique_ptr_nested_null_compile_fail.cc
  "CDDL unique pointer cannot use T when T also has a CBOR null state")
add_smart_ptr_cddl_compile_fail_test(
  cddl_unique_ptr_variant_overlap_compile_fails
  cddl_unique_ptr_variant_overlap_compile_fail.cc
  "CDDL pointer variant alternatives overlap on the CBOR wire")
add_smart_ptr_cddl_compile_fail_test(
  cddl_optional_smart_ptr_compile_fails
  cddl_optional_smart_ptr_compile_fail.cc
  "CDDL std::optional<T> cannot contain a smart pointer null state because both empty states use CBOR null")
add_executable(cddl_variant_duplicate_tags_compile_fails EXCLUDE_FROM_ALL cddl_variant_duplicate_tags_compile_fail.cc)
target_link_libraries(cddl_variant_duplicate_tags_compile_fails PRIVATE cbor::tags fmt::fmt nameof::nameof)
add_test(
  NAME cddl_variant_duplicate_tags_compile_fails
  COMMAND
    ${CMAKE_COMMAND}
    "-DBUILD_DIR=${CMAKE_BINARY_DIR}"
    "-DTEST_TARGET=cddl_variant_duplicate_tags_compile_fails"
    "-DCONFIG=$<CONFIG>"
    "-DPASS_REGEX=CDDL for variant alternatives with duplicate or catch-all CBOR tag matches is unsupported"
    -P
    "${CMAKE_CURRENT_SOURCE_DIR}/expect_compile_failure.cmake")

add_executable(cddl_variant_traits_duplicate_tags_compile_fails EXCLUDE_FROM_ALL cddl_variant_traits_duplicate_tags_compile_fail.cc)
target_link_libraries(cddl_variant_traits_duplicate_tags_compile_fails PRIVATE cbor::tags fmt::fmt nameof::nameof)
add_test(
  NAME cddl_variant_traits_duplicate_tags_compile_fails
  COMMAND
    ${CMAKE_COMMAND}
    "-DBUILD_DIR=${CMAKE_BINARY_DIR}"
    "-DTEST_TARGET=cddl_variant_traits_duplicate_tags_compile_fails"
    "-DCONFIG=$<CONFIG>"
    "-DPASS_REGEX=CDDL for variant alternatives with duplicate or catch-all CBOR tag matches is unsupported"
    -P
    "${CMAKE_CURRENT_SOURCE_DIR}/expect_compile_failure.cmake")

foreach(DECODER IN ITEMS ONE_SHOT RESUMABLE)
  string(TOLOWER "variant_bool_enum_${DECODER}_compile_fails" TEST_NAME)
  add_executable(${TEST_NAME} EXCLUDE_FROM_ALL variant_bool_enum_compile_fail.cc)
  target_compile_definitions(${TEST_NAME} PRIVATE CBOR_TAGS_VARIANT_${DECODER})
  target_link_libraries(${TEST_NAME} PRIVATE cbor::tags)
  add_test(NAME ${TEST_NAME} COMMAND ${CMAKE_COMMAND}
    "-DBUILD_DIR=${CMAKE_BINARY_DIR}" "-DTEST_TARGET=${TEST_NAME}" "-DCONFIG=$<CONFIG>"
    "-DPASS_REGEX=Multiple types match against major type 7 \\(boolean\\)" -P "${CMAKE_CURRENT_SOURCE_DIR}/expect_compile_failure.cmake")
  set_tests_properties(${TEST_NAME} PROPERTIES LABELS "compile-fail")
endforeach()

add_executable(variant_traits_throwing_index_compile_fails EXCLUDE_FROM_ALL variant_traits_throwing_index_compile_fail.cc)
target_link_libraries(variant_traits_throwing_index_compile_fails PRIVATE cbor::tags)
add_test(
  NAME variant_traits_throwing_index_compile_fails
  COMMAND
    ${CMAKE_COMMAND}
    "-DBUILD_DIR=${CMAKE_BINARY_DIR}"
    "-DTEST_TARGET=variant_traits_throwing_index_compile_fails"
    "-DCONFIG=$<CONFIG>"
    "-DPASS_REGEX=variant_traits::index must be declared noexcept"
    -P
    "${CMAKE_CURRENT_SOURCE_DIR}/expect_compile_failure.cmake")

add_executable(cddl_variant_ref_duplicate_tags_compile_fails EXCLUDE_FROM_ALL cddl_variant_ref_duplicate_tags_compile_fail.cc)
target_link_libraries(cddl_variant_ref_duplicate_tags_compile_fails PRIVATE cbor::tags fmt::fmt nameof::nameof)
add_test(
  NAME cddl_variant_ref_duplicate_tags_compile_fails
  COMMAND
    ${CMAKE_COMMAND}
    "-DBUILD_DIR=${CMAKE_BINARY_DIR}"
    "-DTEST_TARGET=cddl_variant_ref_duplicate_tags_compile_fails"
    "-DCONFIG=$<CONFIG>"
    "-DPASS_REGEX=CDDL for variant alternatives with duplicate or catch-all CBOR tag matches is unsupported"
    -P
    "${CMAKE_CURRENT_SOURCE_DIR}/expect_compile_failure.cmake")

add_executable(cddl_variant_nested_duplicate_tags_compile_fails EXCLUDE_FROM_ALL cddl_variant_nested_duplicate_tags_compile_fail.cc)
target_link_libraries(cddl_variant_nested_duplicate_tags_compile_fails PRIVATE cbor::tags fmt::fmt nameof::nameof)
add_test(
  NAME cddl_variant_nested_duplicate_tags_compile_fails
  COMMAND
    ${CMAKE_COMMAND}
    "-DBUILD_DIR=${CMAKE_BINARY_DIR}"
    "-DTEST_TARGET=cddl_variant_nested_duplicate_tags_compile_fails"
    "-DCONFIG=$<CONFIG>"
    "-DPASS_REGEX=CDDL for variant alternatives with duplicate or catch-all CBOR tag matches is unsupported"
    -P
    "${CMAKE_CURRENT_SOURCE_DIR}/expect_compile_failure.cmake")

add_executable(cddl_variant_structural_duplicate_tags_compile_fails EXCLUDE_FROM_ALL cddl_variant_structural_duplicate_tags_compile_fail.cc)
target_link_libraries(cddl_variant_structural_duplicate_tags_compile_fails PRIVATE cbor::tags fmt::fmt nameof::nameof)
add_test(
  NAME cddl_variant_structural_duplicate_tags_compile_fails
  COMMAND
    ${CMAKE_COMMAND}
    "-DBUILD_DIR=${CMAKE_BINARY_DIR}"
    "-DTEST_TARGET=cddl_variant_structural_duplicate_tags_compile_fails"
    "-DCONFIG=$<CONFIG>"
    "-DPASS_REGEX=CDDL for variant alternatives with duplicate or catch-all CBOR tag matches is unsupported"
    -P
    "${CMAKE_CURRENT_SOURCE_DIR}/expect_compile_failure.cmake")

add_executable(cddl_variant_nested_any_tag_compile_fails EXCLUDE_FROM_ALL cddl_variant_nested_any_tag_compile_fail.cc)
target_link_libraries(cddl_variant_nested_any_tag_compile_fails PRIVATE cbor::tags fmt::fmt nameof::nameof)
add_test(
  NAME cddl_variant_nested_any_tag_compile_fails
  COMMAND
    ${CMAKE_COMMAND}
    "-DBUILD_DIR=${CMAKE_BINARY_DIR}"
    "-DTEST_TARGET=cddl_variant_nested_any_tag_compile_fails"
    "-DCONFIG=$<CONFIG>"
    "-DPASS_REGEX=CDDL for variant alternatives with duplicate or catch-all CBOR tag matches is unsupported"
    -P
    "${CMAKE_CURRENT_SOURCE_DIR}/expect_compile_failure.cmake")

add_executable(cddl_variant_optional_duplicate_tags_compile_fails EXCLUDE_FROM_ALL cddl_variant_optional_duplicate_tags_compile_fail.cc)
target_link_libraries(cddl_variant_optional_duplicate_tags_compile_fails PRIVATE cbor::tags fmt::fmt nameof::nameof)
add_test(
  NAME cddl_variant_optional_duplicate_tags_compile_fails
  COMMAND
    ${CMAKE_COMMAND}
    "-DBUILD_DIR=${CMAKE_BINARY_DIR}"
    "-DTEST_TARGET=cddl_variant_optional_duplicate_tags_compile_fails"
    "-DCONFIG=$<CONFIG>"
    "-DPASS_REGEX=CDDL for variant alternatives with duplicate or catch-all CBOR tag matches is unsupported"
    -P
    "${CMAKE_CURRENT_SOURCE_DIR}/expect_compile_failure.cmake")

add_executable(cddl_variant_any_tag_compile_fails EXCLUDE_FROM_ALL cddl_variant_any_tag_compile_fail.cc)
target_link_libraries(cddl_variant_any_tag_compile_fails PRIVATE cbor::tags fmt::fmt nameof::nameof)
add_test(
  NAME cddl_variant_any_tag_compile_fails
  COMMAND
    ${CMAKE_COMMAND}
    "-DBUILD_DIR=${CMAKE_BINARY_DIR}"
    "-DTEST_TARGET=cddl_variant_any_tag_compile_fails"
    "-DCONFIG=$<CONFIG>"
    "-DPASS_REGEX=CDDL for variant alternatives with duplicate or catch-all CBOR tag matches is unsupported"
    -P
    "${CMAKE_CURRENT_SOURCE_DIR}/expect_compile_failure.cmake")

add_executable(cddl_variant_static_tag_compile_fails EXCLUDE_FROM_ALL cddl_variant_static_tag_compile_fail.cc)
target_link_libraries(cddl_variant_static_tag_compile_fails PRIVATE cbor::tags fmt::fmt nameof::nameof)
add_test(
  NAME cddl_variant_static_tag_compile_fails
  COMMAND
    ${CMAKE_COMMAND}
    "-DBUILD_DIR=${CMAKE_BINARY_DIR}"
    "-DTEST_TARGET=cddl_variant_static_tag_compile_fails"
    "-DCONFIG=$<CONFIG>"
    "-DPASS_REGEX=CDDL for variant alternatives with duplicate or catch-all CBOR tag matches is unsupported"
    -P
    "${CMAKE_CURRENT_SOURCE_DIR}/expect_compile_failure.cmake")

add_executable(cddl_variant_dynamic_tag_compile_fails EXCLUDE_FROM_ALL cddl_variant_dynamic_tag_compile_fail.cc)
target_link_libraries(cddl_variant_dynamic_tag_compile_fails PRIVATE cbor::tags fmt::fmt nameof::nameof)
add_test(
  NAME cddl_variant_dynamic_tag_compile_fails
  COMMAND
    ${CMAKE_COMMAND}
    "-DBUILD_DIR=${CMAKE_BINARY_DIR}"
    "-DTEST_TARGET=cddl_variant_dynamic_tag_compile_fails"
    "-DCONFIG=$<CONFIG>"
    "-DPASS_REGEX=CDDL for variant alternatives with dynamic CBOR tags is unsupported"
    -P
    "${CMAKE_CURRENT_SOURCE_DIR}/expect_compile_failure.cmake")

foreach(POSITION IN ITEMS FIRST LAST)
  foreach(OPERATION IN ITEMS DECODE CDDL)
    string(TOLOWER "smart_ptr_dynamic_tag_${POSITION}_${OPERATION}_compile_fails" TEST_NAME)
    add_smart_ptr_cddl_compile_fail_test(${TEST_NAME} smart_ptr_dynamic_tag_compile_fail.cc
      "[Pp]ointer variant alternatives overlap on the CBOR wire|variant alternatives with dynamic CBOR tags")
    target_compile_definitions(${TEST_NAME} PRIVATE SMART_PTR_${POSITION} SMART_PTR_${OPERATION})
  endforeach()
endforeach()

foreach(OVERLAP IN ITEMS UINT NULL)
  foreach(POSITION IN ITEMS FIRST LAST)
    foreach(OPERATION IN ITEMS DECODE CDDL)
      string(TOLOWER "smart_ptr_nested_variant_${OVERLAP}_${POSITION}_${OPERATION}_compile_fails" TEST_NAME)
      add_smart_ptr_cddl_compile_fail_test(${TEST_NAME} smart_ptr_nested_variant_compile_fail.cc
                                          "[Pp]ointer variant alternatives overlap on the CBOR wire")
      target_compile_definitions(${TEST_NAME} PRIVATE SMART_PTR_${OVERLAP} SMART_PTR_${POSITION} SMART_PTR_${OPERATION})
    endforeach()
  endforeach()
endforeach()

add_executable(smart_ptr_variant_unique_value_compile_fails EXCLUDE_FROM_ALL smart_ptr_variant_unique_value_compile_fail.cc)
target_link_libraries(smart_ptr_variant_unique_value_compile_fails PRIVATE cbor::tags)
add_test(
  NAME smart_ptr_variant_unique_value_compile_fails
  COMMAND
    ${CMAKE_COMMAND}
    "-DBUILD_DIR=${CMAKE_BINARY_DIR}"
    "-DTEST_TARGET=smart_ptr_variant_unique_value_compile_fails"
    "-DCONFIG=$<CONFIG>"
    "-DPASS_REGEX=Pointer variant alternatives overlap on the CBOR wire"
    -P
    "${CMAKE_CURRENT_SOURCE_DIR}/expect_compile_failure.cmake")

add_executable(smart_ptr_variant_array_compile_fails EXCLUDE_FROM_ALL smart_ptr_variant_array_compile_fail.cc)
target_link_libraries(smart_ptr_variant_array_compile_fails PRIVATE cbor::tags)
add_test(
  NAME smart_ptr_variant_array_compile_fails
  COMMAND
    ${CMAKE_COMMAND}
    "-DBUILD_DIR=${CMAKE_BINARY_DIR}"
    "-DTEST_TARGET=smart_ptr_variant_array_compile_fails"
    "-DCONFIG=$<CONFIG>"
    "-DPASS_REGEX=Pointer variant alternatives overlap on the CBOR wire"
    -P
    "${CMAKE_CURRENT_SOURCE_DIR}/expect_compile_failure.cmake")

add_executable(
  smart_ptr_variant_aggregate_array_compile_fails
  EXCLUDE_FROM_ALL
  smart_ptr_variant_aggregate_array_compile_fail.cc)
target_link_libraries(smart_ptr_variant_aggregate_array_compile_fails PRIVATE cbor::tags)
add_test(
  NAME smart_ptr_variant_aggregate_array_compile_fails
  COMMAND
    ${CMAKE_COMMAND}
    "-DBUILD_DIR=${CMAKE_BINARY_DIR}"
    "-DTEST_TARGET=smart_ptr_variant_aggregate_array_compile_fails"
    "-DCONFIG=$<CONFIG>"
    "-DPASS_REGEX=Pointer variant alternatives overlap on the CBOR wire"
    -P
    "${CMAKE_CURRENT_SOURCE_DIR}/expect_compile_failure.cmake")

add_executable(
  smart_ptr_variant_shared_ptr_vector_array_compile_fails
  EXCLUDE_FROM_ALL
  smart_ptr_variant_shared_ptr_vector_array_compile_fail.cc)
target_link_libraries(smart_ptr_variant_shared_ptr_vector_array_compile_fails PRIVATE cbor::tags)
add_test(
  NAME smart_ptr_variant_shared_ptr_vector_array_compile_fails
  COMMAND
    ${CMAKE_COMMAND}
    "-DBUILD_DIR=${CMAKE_BINARY_DIR}"
    "-DTEST_TARGET=smart_ptr_variant_shared_ptr_vector_array_compile_fails"
    "-DCONFIG=$<CONFIG>"
    "-DPASS_REGEX=variants containing shared pointers require an explicit application codec"
    -P
    "${CMAKE_CURRENT_SOURCE_DIR}/expect_compile_failure.cmake")

add_executable(smart_ptr_variant_shared_pointer_compile_fails EXCLUDE_FROM_ALL smart_ptr_variant_shared_pointer_compile_fail.cc)
target_link_libraries(smart_ptr_variant_shared_pointer_compile_fails PRIVATE cbor::tags)
add_test(
  NAME smart_ptr_variant_shared_pointer_compile_fails
  COMMAND
    ${CMAKE_COMMAND}
    "-DBUILD_DIR=${CMAKE_BINARY_DIR}"
    "-DTEST_TARGET=smart_ptr_variant_shared_pointer_compile_fails"
    "-DCONFIG=$<CONFIG>"
    "-DPASS_REGEX=variants containing shared pointers require an explicit application codec"
    -P
    "${CMAKE_CURRENT_SOURCE_DIR}/expect_compile_failure.cmake")

add_executable(
  smart_ptr_variant_composed_codec_compile_fails
  EXCLUDE_FROM_ALL
  smart_ptr_variant_composed_codec_compile_fail.cc)
target_link_libraries(smart_ptr_variant_composed_codec_compile_fails PRIVATE cbor::tags)
add_test(
  NAME smart_ptr_variant_composed_codec_compile_fails
  COMMAND
    ${CMAKE_COMMAND}
    "-DBUILD_DIR=${CMAKE_BINARY_DIR}"
    "-DTEST_TARGET=smart_ptr_variant_composed_codec_compile_fails"
    "-DCONFIG=$<CONFIG>"
    "-DPASS_REGEX=unique pointer variant alternatives must have codec-independent CBOR wire shapes"
    -P
    "${CMAKE_CURRENT_SOURCE_DIR}/expect_compile_failure.cmake")

# A codec that only has decode(T &) for what a pointer in the variant points at
add_executable(
  smart_ptr_variant_first_byte_codec_compile_fails
  EXCLUDE_FROM_ALL
  smart_ptr_variant_first_byte_codec_compile_fail.cc)
target_link_libraries(smart_ptr_variant_first_byte_codec_compile_fails PRIVATE cbor::tags)
add_test(
  NAME smart_ptr_variant_first_byte_codec_compile_fails
  COMMAND
    ${CMAKE_COMMAND}
    "-DBUILD_DIR=${CMAKE_BINARY_DIR}"
    "-DTEST_TARGET=smart_ptr_variant_first_byte_codec_compile_fails"
    "-DCONFIG=$<CONFIG>"
    "-DPASS_REGEX=unique pointer variant alternatives must have codec-independent CBOR wire shapes"
    -P
    "${CMAKE_CURRENT_SOURCE_DIR}/expect_compile_failure.cmake")

add_executable(smart_ptr_nested_null_compile_fails EXCLUDE_FROM_ALL smart_ptr_nested_null_compile_fail.cc)
target_link_libraries(smart_ptr_nested_null_compile_fails PRIVATE cbor::tags)
add_test(
  NAME smart_ptr_nested_null_compile_fails
  COMMAND
    ${CMAKE_COMMAND}
    "-DBUILD_DIR=${CMAKE_BINARY_DIR}"
    "-DTEST_TARGET=smart_ptr_nested_null_compile_fails"
    "-DCONFIG=$<CONFIG>"
    "-DPASS_REGEX=unique pointer cannot encode a pointee that also has a CBOR null state"
    -P
    "${CMAKE_CURRENT_SOURCE_DIR}/expect_compile_failure.cmake")

foreach(SHAPE IN ITEMS AGGREGATE TUPLE OPTIONAL)
  foreach(OPERATION IN ITEMS ENCODE DECODE CDDL)
    string(TOLOWER "smart_ptr_transparent_null_${SHAPE}_${OPERATION}_compile_fails" TEST_NAME)
    if(SHAPE STREQUAL "OPTIONAL")
      set(DIAGNOSTIC "both empty states use CBOR null")
    else()
      set(DIAGNOSTIC "also has a CBOR null state")
    endif()
    add_smart_ptr_cddl_compile_fail_test(${TEST_NAME} smart_ptr_transparent_null_compile_fail.cc "${DIAGNOSTIC}")
    target_compile_definitions(${TEST_NAME} PRIVATE SMART_PTR_${SHAPE} SMART_PTR_${OPERATION})
  endforeach()
endforeach()

foreach(OPERATION IN ITEMS DECODE CDDL)
  string(TOLOWER "smart_ptr_transparent_null_variant_${OPERATION}_compile_fails" TEST_NAME)
  add_smart_ptr_cddl_compile_fail_test(${TEST_NAME} smart_ptr_transparent_null_compile_fail.cc
                                      "[Pp]ointer variant alternatives overlap on the CBOR wire")
  target_compile_definitions(${TEST_NAME} PRIVATE SMART_PTR_VARIANT SMART_PTR_${OPERATION})
endforeach()

add_executable(smart_ptr_optional_pointer_compile_fails EXCLUDE_FROM_ALL smart_ptr_optional_pointer_compile_fail.cc)
target_link_libraries(smart_ptr_optional_pointer_compile_fails PRIVATE cbor::tags)
add_test(
  NAME smart_ptr_optional_pointer_compile_fails
  COMMAND
    ${CMAKE_COMMAND}
    "-DBUILD_DIR=${CMAKE_BINARY_DIR}"
    "-DTEST_TARGET=smart_ptr_optional_pointer_compile_fails"
    "-DCONFIG=$<CONFIG>"
    "-DPASS_REGEX=std::optional<T> cannot contain a unique pointer null state because both empty states use CBOR null"
    -P
    "${CMAKE_CURRENT_SOURCE_DIR}/expect_compile_failure.cmake")

add_executable(smart_ptr_optional_shared_pointer_compile_fails EXCLUDE_FROM_ALL smart_ptr_optional_shared_pointer_compile_fail.cc)
target_link_libraries(smart_ptr_optional_shared_pointer_compile_fails PRIVATE cbor::tags)
add_test(
  NAME smart_ptr_optional_shared_pointer_compile_fails
  COMMAND
    ${CMAKE_COMMAND}
    "-DBUILD_DIR=${CMAKE_BINARY_DIR}"
    "-DTEST_TARGET=smart_ptr_optional_shared_pointer_compile_fails"
    "-DCONFIG=$<CONFIG>"
    "-DPASS_REGEX=std::optional<T> cannot contain a smart pointer null state because both empty states use CBOR null"
    -P
    "${CMAKE_CURRENT_SOURCE_DIR}/expect_compile_failure.cmake")

foreach(SHAPE IN ITEMS empty tag_header inline_empty tagged_empty)
  foreach(OPERATION IN ITEMS encode decode)
    set(TEST_NAME "smart_ptr_${SHAPE}_pointee_${OPERATION}_compile_fails")
    add_executable(${TEST_NAME} EXCLUDE_FROM_ALL shared_ptr_pointee_compile_fail.cc)
    string(TOUPPER "${SHAPE}" SHAPE_NAME)
    target_compile_definitions(${TEST_NAME} PRIVATE CBOR_TAGS_${SHAPE_NAME})
    target_link_libraries(${TEST_NAME} PRIVATE cbor::tags)
    if(OPERATION STREQUAL "decode")
      target_compile_definitions(${TEST_NAME} PRIVATE CBOR_TAGS_DECODE)
    endif()
    add_test(NAME ${TEST_NAME} COMMAND ${CMAKE_COMMAND}
      "-DBUILD_DIR=${CMAKE_BINARY_DIR}" "-DTEST_TARGET=${TEST_NAME}" "-DCONFIG=$<CONFIG>"
      "-DPASS_REGEX=smart pointer pointee must encode exactly one CBOR item"
      -P "${CMAKE_CURRENT_SOURCE_DIR}/expect_compile_failure.cmake")
  endforeach()
endforeach()

add_executable(smart_ptr_simple_null_compile_fails EXCLUDE_FROM_ALL smart_ptr_simple_null_compile_fail.cc)
target_link_libraries(smart_ptr_simple_null_compile_fails PRIVATE cbor::tags)
add_test(
  NAME smart_ptr_simple_null_compile_fails
  COMMAND
    ${CMAKE_COMMAND}
    "-DBUILD_DIR=${CMAKE_BINARY_DIR}"
    "-DTEST_TARGET=smart_ptr_simple_null_compile_fails"
    "-DCONFIG=$<CONFIG>"
    "-DPASS_REGEX=unique pointer cannot encode a pointee that also has a CBOR null state"
    -P
    "${CMAKE_CURRENT_SOURCE_DIR}/expect_compile_failure.cmake")

add_executable(
  cddl_smart_ptr_empty_pointee_compile_fails
  EXCLUDE_FROM_ALL
  cddl_smart_ptr_empty_pointee_compile_fail.cc)
target_link_libraries(cddl_smart_ptr_empty_pointee_compile_fails PRIVATE cbor::tags)
add_test(
  NAME cddl_smart_ptr_empty_pointee_compile_fails
  COMMAND
    ${CMAKE_COMMAND}
    "-DBUILD_DIR=${CMAKE_BINARY_DIR}"
    "-DTEST_TARGET=cddl_smart_ptr_empty_pointee_compile_fails"
    "-DCONFIG=$<CONFIG>"
    "-DPASS_REGEX=CDDL smart pointer pointee must encode exactly one CBOR item"
    -P
    "${CMAKE_CURRENT_SOURCE_DIR}/expect_compile_failure.cmake")

add_executable(
  cddl_smart_ptr_tag_header_pointee_compile_fails
  EXCLUDE_FROM_ALL
  cddl_smart_ptr_tag_header_pointee_compile_fail.cc)
target_link_libraries(cddl_smart_ptr_tag_header_pointee_compile_fails PRIVATE cbor::tags)
add_test(
  NAME cddl_smart_ptr_tag_header_pointee_compile_fails
  COMMAND
    ${CMAKE_COMMAND}
    "-DBUILD_DIR=${CMAKE_BINARY_DIR}"
    "-DTEST_TARGET=cddl_smart_ptr_tag_header_pointee_compile_fails"
    "-DCONFIG=$<CONFIG>"
    "-DPASS_REGEX=CDDL smart pointer pointee must encode exactly one CBOR item"
    -P
    "${CMAKE_CURRENT_SOURCE_DIR}/expect_compile_failure.cmake")

add_executable(
  smart_ptr_group_empty_member_compile_fails
  EXCLUDE_FROM_ALL
  smart_ptr_group_empty_member_compile_fail.cc)
target_link_libraries(smart_ptr_group_empty_member_compile_fails PRIVATE cbor::tags)
add_test(
  NAME smart_ptr_group_empty_member_compile_fails
  COMMAND
    ${CMAKE_COMMAND}
    "-DBUILD_DIR=${CMAKE_BINARY_DIR}"
    "-DTEST_TARGET=smart_ptr_group_empty_member_compile_fails"
    "-DCONFIG=$<CONFIG>"
    "-DPASS_REGEX=smart pointer pointee must encode exactly one CBOR item"
    -P
    "${CMAKE_CURRENT_SOURCE_DIR}/expect_compile_failure.cmake")

function(add_typed_array_variant_compile_fail_test TEST_NAME SOURCE_FILE)
  add_executable(${TEST_NAME} EXCLUDE_FROM_ALL ${SOURCE_FILE})
  target_link_libraries(${TEST_NAME} PRIVATE cbor::tags)
  add_test(
    NAME ${TEST_NAME}
    COMMAND
      ${CMAKE_COMMAND}
      "-DBUILD_DIR=${CMAKE_BINARY_DIR}"
      "-DTEST_TARGET=${TEST_NAME}"
      "-DCONFIG=$<CONFIG>"
      "-DPASS_REGEX=Multiple types match against major type 6 \\(tag\\)"
      -P
      "${CMAKE_CURRENT_SOURCE_DIR}/expect_compile_failure.cmake")
endfunction()

add_typed_array_variant_compile_fail_test(typed_array_variant_static_tag_compile_fails typed_array_variant_static_tag_compile_fail.cc)
add_typed_array_variant_compile_fail_test(typed_array_variant_any_tag_compile_fails typed_array_variant_any_tag_compile_fail.cc)
add_typed_array_variant_compile_fail_test(typed_array_variant_duplicate_tag_compile_fails typed_array_variant_duplicate_tag_compile_fail.cc)

add_test(NAME typed_array_destinations_wire COMMAND tests "--test-suite=cbor_wire/typed_array_destinations")
set_tests_properties(typed_array_destinations_wire PROPERTIES LABELS "cbor-wire")

add_test(NAME bulk_input_bounds_wire COMMAND tests "--test-suite=cbor_wire/bulk_input_bounds")
set_tests_properties(bulk_input_bounds_wire PROPERTIES LABELS "cbor-wire")

add_test(NAME message_roundtrip COMMAND tests "--test-suite=roundtrip/message")
set_tests_properties(message_roundtrip PROPERTIES LABELS "roundtrip")

add_test(NAME transcoder_byte_counts_wire COMMAND tests "--test-suite=cbor_wire/transcoder_byte_counts")
set_tests_properties(transcoder_byte_counts_wire PROPERTIES LABELS "cbor-wire")

add_codec_customization_compile_fail_test(ref_view_shared_ptr_compile_fails
  ref_view_payload_compile_fail.cc CBOR_TAGS_SHARED_PTR "smart pointer pointee must encode exactly one CBOR item")
add_codec_customization_compile_fail_test(marker_proxy_resumable_encode_compile_fails
  ref_view_payload_compile_fail.cc CBOR_TAGS_MARKER_PROXY "external tag metadata requires a complete CBOR payload")
target_compile_definitions(marker_proxy_resumable_encode_compile_fails PRIVATE CBOR_TAGS_RESUMABLE_ENCODE)
add_codec_customization_compile_fail_test(projected_proxy_resumable_encode_compile_fails
  ref_view_payload_compile_fail.cc CBOR_TAGS_PROJECTED_PROXY "external tag metadata requires a complete CBOR payload")
target_compile_definitions(projected_proxy_resumable_encode_compile_fails PRIVATE CBOR_TAGS_RESUMABLE_ENCODE)

foreach(OPERATION IN ITEMS ENCODE RESUMABLE_ENCODE)
  string(TOLOWER "ref_view_external_tag_${OPERATION}_compile_fails" TEST_NAME)
  add_codec_customization_compile_fail_test(${TEST_NAME}
    ref_view_payload_compile_fail.cc CBOR_TAGS_${OPERATION} "external tag metadata requires a complete CBOR payload")

  string(TOLOWER "const_indefinite_projection_${OPERATION}_compile_fails" TEST_NAME)
  add_codec_customization_compile_fail_test(${TEST_NAME}
    ref_view_payload_compile_fail.cc CBOR_TAGS_${OPERATION} "external tag metadata requires a complete CBOR payload")
  target_compile_definitions(${TEST_NAME} PRIVATE CBOR_TAGS_CONST_PROJECTION)

  if(CBOR_TAGS_USE_STD_REFLECTION OR CBOR_TAGS_USE_BOOST_PFR_NAMES)
    string(TOLOWER "ref_view_named_map_${OPERATION}_compile_fails" TEST_NAME)
    add_codec_customization_compile_fail_test(${TEST_NAME}
      ref_view_payload_compile_fail.cc CBOR_TAGS_${OPERATION} "as_named_map field values must encode exactly one CBOR item")
    target_compile_definitions(${TEST_NAME} PRIVATE CBOR_TAGS_NAMED_MAP)
  endif()
endforeach()

foreach(OPERATION IN ITEMS ENCODE DECODE RESUMABLE_ENCODE RESUMABLE_DECODE CDDL CDDL_HEADER CDDL_ARRAY CDDL_MAP CDDL_BREAK)
  string(TOLOWER "external_tag_empty_${OPERATION}_compile_fails" TEST_NAME)
  add_executable(${TEST_NAME} EXCLUDE_FROM_ALL external_tag_empty_compile_fail.cc)
  target_link_libraries(${TEST_NAME} PRIVATE cbor::tags)
  target_compile_definitions(${TEST_NAME} PRIVATE CBOR_TAGS_${OPERATION})
  if(OPERATION MATCHES "^CDDL")
    target_compile_definitions(${TEST_NAME} PRIVATE CBOR_TAGS_SCHEMA_TEST)
  endif()
  add_test(NAME ${TEST_NAME} COMMAND ${CMAKE_COMMAND}
    "-DBUILD_DIR=${CMAKE_BINARY_DIR}" "-DTEST_TARGET=${TEST_NAME}" "-DCONFIG=$<CONFIG>"
    "-DPASS_REGEX=external tag metadata requires a complete CBOR payload"
    -P "${CMAKE_CURRENT_SOURCE_DIR}/expect_compile_failure.cmake")
endforeach()

add_test(NAME custom_class_tags_wire COMMAND tests "--test-suite=cbor_wire/custom_class_tags")
set_tests_properties(custom_class_tags_wire PROPERTIES LABELS "cbor-wire")

function(add_byte_count_compile_fail CASE DIAGNOSTIC)
  string(TOLOWER "transcoder_byte_count_${CASE}_compile_fails" TEST_NAME)
  add_executable(${TEST_NAME} EXCLUDE_FROM_ALL transcoder_byte_count_compile_fail.cc)
  target_compile_definitions(${TEST_NAME} PRIVATE CBOR_BYTE_COUNT_${CASE})
  target_link_libraries(${TEST_NAME} PRIVATE cbor::tags)
  add_test(NAME ${TEST_NAME} COMMAND ${CMAKE_COMMAND}
    "-DBUILD_DIR=${CMAKE_BINARY_DIR}" "-DTEST_TARGET=${TEST_NAME}" "-DCONFIG=$<CONFIG>"
    "-DPASS_REGEX=${DIAGNOSTIC}" -P "${CMAKE_CURRENT_SOURCE_DIR}/expect_compile_failure.cmake")
  set_tests_properties(${TEST_NAME} PROPERTIES LABELS "compile-fail")
endfunction()

add_byte_count_compile_fail(VIEW_CONFLICT "byte-count returns cannot be combined with return_consumed_bytes")
add_byte_count_compile_fail(CUSTOM_VIEW_CONFLICT "byte-count returns cannot be combined with return_consumed_bytes")
add_byte_count_compile_fail(UNSIZED_OUTPUT "byte-count encoder results require sized byte output buffers")

# Instantiate the public decoder call to verify readonly wrappers are encode-only.
foreach(CASE CONST_VECTOR CONST_SPAN CONST_VECTOR_BE CONST_SPAN_BE CONST_LIST CONST_LIST_BE CONST_VIEW)
  string(TOLOWER "typed_array_destination_${CASE}_compile_fails" TEST_NAME)
  add_executable(${TEST_NAME} EXCLUDE_FROM_ALL typed_array_destination_compile_fail.cc)
  target_compile_definitions(${TEST_NAME} PRIVATE CBOR_TYPED_DEST_${CASE})
  target_link_libraries(${TEST_NAME} PRIVATE cbor::tags)
  add_test(NAME ${TEST_NAME} COMMAND ${CMAKE_COMMAND}
    "-DBUILD_DIR=${CMAKE_BINARY_DIR}" "-DTEST_TARGET=${TEST_NAME}" "-DCONFIG=$<CONFIG>"
    "-DPASS_REGEX=deleted|encode-only|no matching|no member named"
    -P "${CMAKE_CURRENT_SOURCE_DIR}/expect_compile_failure.cmake")
  set_tests_properties(${TEST_NAME} PROPERTIES LABELS "compile-fail")
endforeach()

function(add_bounded_fixed_string_compile_fail_test TEST_NAME COMPILE_DEFINITION)
  add_executable(${TEST_NAME} EXCLUDE_FROM_ALL cddl_bounded_fixed_string_compile_fail.cc)
  target_compile_definitions(${TEST_NAME} PRIVATE ${COMPILE_DEFINITION})
  target_link_libraries(${TEST_NAME} PRIVATE cbor::tags fmt::fmt nameof::nameof)
  add_test(
    NAME ${TEST_NAME}
    COMMAND
      ${CMAKE_COMMAND}
      "-DBUILD_DIR=${CMAKE_BINARY_DIR}"
      "-DTEST_TARGET=${TEST_NAME}"
      "-DCONFIG=$<CONFIG>"
      "-DPASS_REGEX=bounded_size fixed string extent must be inside the configured CDDL size bounds"
      -P
      "${CMAKE_CURRENT_SOURCE_DIR}/expect_compile_failure.cmake")
endfunction()

add_bounded_fixed_string_compile_fail_test(
  cddl_bounded_fixed_byte_array_compile_fails
  CBOR_TAGS_BOUNDED_FIXED_BYTE_ARRAY)
add_bounded_fixed_string_compile_fail_test(
  cddl_bounded_fixed_text_span_compile_fails
  CBOR_TAGS_BOUNDED_FIXED_TEXT_SPAN)

if(CBOR_TAGS_USE_STD_REFLECTION OR CBOR_TAGS_USE_BOOST_PFR_NAMES)
  foreach(OPERATION IN ITEMS ENCODE DECODE RESUMABLE_ENCODE RESUMABLE_DECODE)
    string(TOLOWER "named_map_zero_item_${OPERATION}_compile_fails" TEST_NAME)
    add_executable(${TEST_NAME} EXCLUDE_FROM_ALL named_map_zero_item_compile_fail.cc)
    target_link_libraries(${TEST_NAME} PRIVATE cbor::tags)
    target_compile_definitions(${TEST_NAME} PRIVATE CBOR_TAGS_${OPERATION})
    add_test(NAME ${TEST_NAME} COMMAND ${CMAKE_COMMAND}
      "-DBUILD_DIR=${CMAKE_BINARY_DIR}" "-DTEST_TARGET=${TEST_NAME}" "-DCONFIG=$<CONFIG>"
      "-DPASS_REGEX=as_named_map field values must encode exactly one CBOR item"
      -P "${CMAKE_CURRENT_SOURCE_DIR}/expect_compile_failure.cmake")
  endforeach()

  function(add_named_map_duplicate_keys_compile_fail_test TEST_NAME COMPILE_DEFINITION)
    add_executable(${TEST_NAME} EXCLUDE_FROM_ALL named_map_duplicate_keys_compile_fail.cc)
    target_compile_definitions(${TEST_NAME} PRIVATE ${COMPILE_DEFINITION})
    target_link_libraries(${TEST_NAME} PRIVATE cbor::tags fmt::fmt nameof::nameof)
    add_test(
      NAME ${TEST_NAME}
      COMMAND
        ${CMAKE_COMMAND}
        "-DBUILD_DIR=${CMAKE_BINARY_DIR}"
        "-DTEST_TARGET=${TEST_NAME}"
        "-DCONFIG=$<CONFIG>"
        "-DPASS_REGEX=fixed field names must be unique after flattening as_named_group members"
        -P
        "${CMAKE_CURRENT_SOURCE_DIR}/expect_compile_failure.cmake")
  endfunction()

  add_named_map_duplicate_keys_compile_fail_test(named_map_duplicate_keys_encode_compile_fails CBOR_TAGS_DUPLICATE_KEYS_ENCODE)
  add_named_map_duplicate_keys_compile_fail_test(named_map_duplicate_keys_decode_compile_fails CBOR_TAGS_DUPLICATE_KEYS_DECODE)
  add_named_map_duplicate_keys_compile_fail_test(named_map_duplicate_keys_cddl_compile_fails CBOR_TAGS_DUPLICATE_KEYS_CDDL)

  function(add_named_map_extension_fields_compile_fail_test TEST_NAME SHAPE_DEFINITION COMPILE_DEFINITION)
    add_executable(${TEST_NAME} EXCLUDE_FROM_ALL named_map_extension_fields_compile_fail.cc)
    target_compile_definitions(${TEST_NAME} PRIVATE ${SHAPE_DEFINITION} ${COMPILE_DEFINITION})
    target_link_libraries(${TEST_NAME} PRIVATE cbor::tags fmt::fmt nameof::nameof)
    add_test(
      NAME ${TEST_NAME}
      COMMAND
        ${CMAKE_COMMAND}
        "-DBUILD_DIR=${CMAKE_BINARY_DIR}"
        "-DTEST_TARGET=${TEST_NAME}"
        "-DCONFIG=$<CONFIG>"
        "-DPASS_REGEX=at most one as_named_extension field after flattening as_named_group members"
        -P
        "${CMAKE_CURRENT_SOURCE_DIR}/expect_compile_failure.cmake")
  endfunction()

  foreach(SHAPE ROOT_ROOT ROOT_GROUP GROUP_GROUP)
    string(TOLOWER "${SHAPE}" SHAPE_NAME)
    add_named_map_extension_fields_compile_fail_test(
      named_map_extension_fields_${SHAPE_NAME}_encode_compile_fails
      CBOR_TAGS_EXTENSION_FIELDS_${SHAPE}
      CBOR_TAGS_EXTENSION_FIELDS_ENCODE)
    add_named_map_extension_fields_compile_fail_test(
      named_map_extension_fields_${SHAPE_NAME}_decode_compile_fails
      CBOR_TAGS_EXTENSION_FIELDS_${SHAPE}
      CBOR_TAGS_EXTENSION_FIELDS_DECODE)
    add_named_map_extension_fields_compile_fail_test(
      named_map_extension_fields_${SHAPE_NAME}_cddl_compile_fails
      CBOR_TAGS_EXTENSION_FIELDS_${SHAPE}
      CBOR_TAGS_EXTENSION_FIELDS_CDDL)
  endforeach()
endif()

add_executable(test_decode_stack_floor test_decode_stack_floor.cc)
target_link_libraries(test_decode_stack_floor PRIVATE cbor::tags)
if(MSVC)
  target_link_options(test_decode_stack_floor PRIVATE /STACK:8388608)
elseif(CMAKE_SYSTEM_NAME STREQUAL "QNX")
  target_link_options(test_decode_stack_floor PRIVATE "LINKER:-z,stack-size=8388608")
endif()
add_test(NAME test_decode_stack_floor COMMAND test_decode_stack_floor)
set_tests_properties(test_decode_stack_floor PROPERTIES LABELS resource TIMEOUT 10)

check_cxx_compiler_flag("-funsigned-char" CBOR_TAGS_HAS_FUNSIGNED_CHAR)
if(CBOR_TAGS_HAS_FUNSIGNED_CHAR)
  add_executable(test_unsigned_char test_unsigned_char.cc)
  target_compile_options(test_unsigned_char PRIVATE -funsigned-char)
  target_link_libraries(test_unsigned_char PRIVATE cbor::tags test_util)
  add_test(NAME test_unsigned_char COMMAND test_unsigned_char)
endif()

add_executable(test_smart_ptr_expected_classification test_smart_ptr_expected_classification.cc)
target_link_libraries(test_smart_ptr_expected_classification PRIVATE cbor::tags)
set_target_properties(
  test_smart_ptr_expected_classification
  PROPERTIES CXX_STANDARD 23
             CXX_STANDARD_REQUIRED ON
             CXX_EXTENSIONS OFF)
add_test(NAME test_smart_ptr_expected_classification COMMAND test_smart_ptr_expected_classification)
add_dependencies(tests test_smart_ptr_expected_classification)

add_executable(test_smart_ptr_decode_allocations test_smart_ptr_decode_allocations.cc)
target_link_libraries(test_smart_ptr_decode_allocations PRIVATE cbor::tags)
add_test(NAME test_smart_ptr_decode_allocations COMMAND test_smart_ptr_decode_allocations)
add_dependencies(tests test_smart_ptr_decode_allocations)

add_executable(test_resumable_typed_array_allocations test_resumable_typed_array_allocations.cc)
target_link_libraries(test_resumable_typed_array_allocations PRIVATE cbor::tags)
add_test(NAME test_resumable_typed_array_allocations COMMAND test_resumable_typed_array_allocations)
add_dependencies(tests test_resumable_typed_array_allocations)

# Counts throws by defining __cxa_throw itself, which needs the ELF lookup order.
if(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND NOT CBOR_TAGS_ENABLE_ASAN)
  add_executable(test_resumable_exceptions test_resumable_exceptions.cc)
  target_link_libraries(test_resumable_exceptions PRIVATE cbor::tags ${CMAKE_DL_LIBS})
  add_test(NAME test_resumable_exceptions COMMAND test_resumable_exceptions)
  add_dependencies(tests test_resumable_exceptions)
endif()

if(TARGET cborctl)
  add_test(
    NAME cborctl
    COMMAND
      ${CMAKE_COMMAND}
      "-DCLI=$<TARGET_FILE:cborctl>"
      "-DCLI_SIZEOF_SIZE_T=${CMAKE_SIZEOF_VOID_P}"
      "-DWORK=${CMAKE_CURRENT_BINARY_DIR}/cborctl"
      -P
      "${CMAKE_CURRENT_SOURCE_DIR}/test_cli.cmake")
endif()

if(CBOR_TAGS_BUILD_INTEROP_TESTS)
  add_subdirectory(interop)
endif()

include(CheckCXXSourceCompiles)
set(CBOR_TAGS_TEST_BOOST_ROOT "" CACHE PATH "Optional Boost header root for container integration tests")
option(CBOR_TAGS_TEST_REQUIRE_RECENT_BOOST "Require Boost 1.92 container integration coverage" OFF)
set(CMAKE_REQUIRED_INCLUDES "${CBOR_TAGS_TEST_BOOST_ROOT}")
check_cxx_source_compiles("#include <boost/container/slist.hpp>
int main() {}" CBOR_TAGS_TEST_HAS_BOOST_CONTAINERS)
check_cxx_source_compiles("#include <boost/version.hpp>
#include <boost/container/hub.hpp>
#include <boost/container/segtor.hpp>
static_assert(BOOST_VERSION >= 109200);
int main() {}" CBOR_TAGS_TEST_HAS_RECENT_BOOST)
unset(CMAKE_REQUIRED_INCLUDES)
if(CBOR_TAGS_TEST_REQUIRE_RECENT_BOOST AND NOT CBOR_TAGS_TEST_HAS_RECENT_BOOST)
  message(FATAL_ERROR "This integration job requires Boost 1.92 with hub and segtor")
endif()
message(STATUS "Container tests: Boost=${CBOR_TAGS_TEST_HAS_BOOST_CONTAINERS}, Boost 1.92=${CBOR_TAGS_TEST_HAS_RECENT_BOOST} (empty means unavailable)")
foreach(FEATURE flat_set flat_map inplace_vector hive)
  check_cxx_source_compiles("#include <version>
#ifndef __cpp_lib_${FEATURE}
#error ${FEATURE} unavailable
#endif
#include <${FEATURE}>
int main() {}" CBOR_TAGS_TEST_HAS_STD_${FEATURE})
  message(STATUS "Container tests: std::${FEATURE}=${CBOR_TAGS_TEST_HAS_STD_${FEATURE}} (empty means unavailable)")
endforeach()
if(CBOR_TAGS_TEST_BOOST_ROOT)
  target_include_directories(tests SYSTEM PRIVATE "${CBOR_TAGS_TEST_BOOST_ROOT}")
endif()

# Match the compiler diagnostic. The target and source names also contain "nodiscard".
set(NODISCARD_DIAGNOSTIC "C4834:|[[]-W(error=|error,-W)unused-(result|value)[]]")

# The calls themselves must diagnose ignored results, independent of expected's attributes.
add_executable(transcoder_nodiscard_compile transcoder_nodiscard_compile.cc)
target_link_libraries(transcoder_nodiscard_compile PRIVATE cbor::tags)
add_test(NAME transcoder_nodiscard_compile COMMAND transcoder_nodiscard_compile)

foreach(DIRECTION ENCODE DECODE)
  string(TOLOWER "transcoder_nodiscard_${DIRECTION}_compile_fails" TEST_NAME)
  add_executable(${TEST_NAME} EXCLUDE_FROM_ALL transcoder_nodiscard_compile.cc)
  target_compile_definitions(${TEST_NAME} PRIVATE CBOR_NODISCARD_${DIRECTION})
  target_link_libraries(${TEST_NAME} PRIVATE cbor::tags)
  # clang-cl uses Clang diagnostics even with the MSVC command-line frontend.
  if(CMAKE_CXX_COMPILER_ID STREQUAL "MSVC")
    target_compile_options(${TEST_NAME} PRIVATE /we4834)
  else()
    target_compile_options(${TEST_NAME} PRIVATE -Werror=unused-result)
  endif()
  add_test(NAME ${TEST_NAME} COMMAND ${CMAKE_COMMAND}
    "-DBUILD_DIR=${CMAKE_BINARY_DIR}" "-DTEST_TARGET=${TEST_NAME}" "-DCONFIG=$<CONFIG>"
    "-DPASS_REGEX=${NODISCARD_DIAGNOSTIC}" -P "${CMAKE_CURRENT_SOURCE_DIR}/expect_compile_failure.cmake")
  set_tests_properties(${TEST_NAME} PROPERTIES LABELS "compile-fail")
endforeach()

# Coroutine semantic and literal-wire checks remain distinct.
add_test(NAME resumable_wire COMMAND tests "--test-suite=cbor_wire/resumable")
add_test(NAME resumable_bulk_wire COMMAND tests "--test-suite=cbor_wire/resumable_bulk")
set_tests_properties(resumable_wire PROPERTIES LABELS "cbor-wire")
add_test(NAME resumable_typed_array_wire COMMAND tests "--test-suite=cbor_wire/resumable_typed_array")
set_tests_properties(resumable_typed_array_wire PROPERTIES LABELS "cbor-wire")
add_executable(test_resumable_compile test_resumable_compile.cc)
target_link_libraries(test_resumable_compile PRIVATE cbor::tags)
add_test(NAME resumable_compile COMMAND test_resumable_compile)

# Exercise debug-only caller preconditions in isolated processes, including in
# Release test builds. Other source tests continue using the build's normal mode.
add_executable(test_resumable_source_preconditions resumable_source_preconditions.cc)
target_link_libraries(test_resumable_source_preconditions PRIVATE cbor::tags)
if(MSVC)
  target_compile_options(test_resumable_source_preconditions PRIVATE /UNDEBUG)
else()
  target_compile_options(test_resumable_source_preconditions PRIVATE -UNDEBUG)
endif()
foreach(CASE descriptor-removal tail-shrink)
  if(CASE STREQUAL "descriptor-removal")
    set(DIAGNOSTIC "CBOR source descriptors cannot be removed")
  else()
    set(DIAGNOSTIC "CBOR source tail cannot shrink")
  endif()
  add_test(NAME resumable_precondition_${CASE} COMMAND ${CMAKE_COMMAND}
    "-DPROGRAM=$<TARGET_FILE:test_resumable_source_preconditions>" "-DCASE=${CASE}"
    "-DDIAGNOSTIC=${DIAGNOSTIC}"
    -P "${CMAKE_CURRENT_SOURCE_DIR}/resumable_source_preconditions.cmake")
endforeach()

add_executable(resumable_zero_input_compile_fails EXCLUDE_FROM_ALL test_resumable_compile.cc)
target_compile_definitions(resumable_zero_input_compile_fails PRIVATE CBOR_RESUMABLE_UNBOUNDED_ZERO_INPUT)
target_link_libraries(resumable_zero_input_compile_fails PRIVATE cbor::tags)
add_test(NAME resumable_zero_input_compile_fails COMMAND ${CMAKE_COMMAND}
  "-DBUILD_DIR=${CMAKE_BINARY_DIR}" "-DTEST_TARGET=resumable_zero_input_compile_fails" "-DCONFIG=$<CONFIG>"
  "-DPASS_REGEX=Zero-byte container entries require an explicit count bound"
  -P "${CMAKE_CURRENT_SOURCE_DIR}/expect_compile_failure.cmake")
set_tests_properties(resumable_zero_input_compile_fails PROPERTIES LABELS "compile-fail")

# Neither a direct empty group nor a record containing it can advance a sequence.
foreach(CASE 1 2)
  set(TEST_NAME "resumable_empty_generator_${CASE}_compile_fails")
  add_executable(${TEST_NAME} EXCLUDE_FROM_ALL test_resumable_compile.cc)
  target_compile_definitions(${TEST_NAME} PRIVATE CBOR_RESUMABLE_EMPTY_GENERATOR=${CASE})
  target_link_libraries(${TEST_NAME} PRIVATE cbor::tags)
  add_test(NAME ${TEST_NAME} COMMAND ${CMAKE_COMMAND}
    "-DBUILD_DIR=${CMAKE_BINARY_DIR}" "-DTEST_TARGET=${TEST_NAME}" "-DCONFIG=$<CONFIG>"
    "-DPASS_REGEX=Generator values must consume input"
    -P "${CMAKE_CURRENT_SOURCE_DIR}/expect_compile_failure.cmake")
  set_tests_properties(${TEST_NAME} PROPERTIES LABELS "compile-fail")
endforeach()

# Retry declarations authorize the selected customization and direction only.
add_executable(resumable_retry_compile resumable_retry_compile.cc)
target_link_libraries(resumable_retry_compile PRIVATE cbor::tags)
add_test(NAME resumable_retry_compile COMMAND resumable_retry_compile)

function(add_resumable_retry_failure_from SOURCE CASE DIAGNOSTIC)
  string(TOLOWER "resumable_retry_${CASE}_compile_fails" TEST_NAME)
  add_executable(${TEST_NAME} EXCLUDE_FROM_ALL ${SOURCE})
  target_compile_definitions(${TEST_NAME} PRIVATE ${ARGN})
  target_link_libraries(${TEST_NAME} PRIVATE cbor::tags)
  if(CASE STREQUAL "NODISCARD")
    # clang-cl uses Clang diagnostics even with the MSVC command-line frontend.
    if(CMAKE_CXX_COMPILER_ID STREQUAL "MSVC")
      target_compile_options(${TEST_NAME} PRIVATE /we4834)
    else()
      target_compile_options(${TEST_NAME} PRIVATE -Werror=unused-result -Werror=unused-value)
    endif()
  endif()
  add_test(NAME ${TEST_NAME} COMMAND ${CMAKE_COMMAND}
    "-DBUILD_DIR=${CMAKE_BINARY_DIR}" "-DTEST_TARGET=${TEST_NAME}" "-DCONFIG=$<CONFIG>"
    "-DPASS_REGEX=${DIAGNOSTIC}" -P "${CMAKE_CURRENT_SOURCE_DIR}/expect_compile_failure.cmake")
  set_tests_properties(${TEST_NAME} PROPERTIES LABELS "compile-fail")
endfunction()

function(add_resumable_retry_failure CASE DIAGNOSTIC)
  add_resumable_retry_failure_from(resumable_retry_compile.cc ${CASE} "${DIAGNOSTIC}" ${ARGN})
endfunction()

add_executable(resumable_conversion_retry resumable_conversion_retry.cc)
target_link_libraries(resumable_conversion_retry PRIVATE cbor::tags)
add_test(NAME resumable_conversion_retry COMMAND resumable_conversion_retry)
# A static conversion still needs declarations for all viable codecs, even
# when the closer overload carries its own declaration.
foreach(CASE WEAK_ENCODE WEAK_TEMPORARY CORE_CONVERSION STATIC_WINNER_ENCODE)
  add_resumable_retry_failure_from(resumable_conversion_retry.cc ${CASE}
    "retrying an encode customization requires a resumable hook or resumable_retry_traits encode opt-in" CBOR_RETRY_${CASE})
endforeach()
add_resumable_retry_failure_from(resumable_conversion_retry.cc STATIC_ENCODE
  "retrying an encode customization requires a resumable hook or resumable_retry_traits encode opt-in"
  CBOR_RETRY_STATIC_ENCODE CBOR_RETRY_CORE_CONVERSION)
foreach(CASE WEAK_DECODE STATIC_DIRECT RVALUE_INFO STATIC_WINNER_DECODE)
  add_resumable_retry_failure_from(resumable_conversion_retry.cc ${CASE}
    "retrying a decode customization requires a resumable hook or resumable_retry_traits decode opt-in" CBOR_RETRY_${CASE})
endforeach()

foreach(CASE MEMBER_DECODE ADL MIXIN_DIRECT MIXIN_HEADER MIXIN_TAG ENUM_DIRECT ENUM_FORWARD PLAIN_ENUM_FORWARD ENUM_HEADER ENUM_MUTABLE_HEADER ENUM_HIDDEN PLAIN OBSERVER_DECODE VARIANT_OBSERVER VIEW_OVERRIDE)
  add_resumable_retry_failure(${CASE} "retrying a decode customization requires a resumable hook or resumable_retry_traits decode opt-in" CBOR_RETRY_${CASE})
endforeach()
add_resumable_retry_failure(MEMBER_ENCODE "retrying an encode customization requires a resumable hook or resumable_retry_traits encode opt-in" CBOR_RETRY_MEMBER_ENCODE)
add_resumable_retry_failure(OBSERVER_ENCODE "retrying an encode customization requires a resumable hook or resumable_retry_traits encode opt-in" CBOR_RETRY_OBSERVER_ENCODE)
add_resumable_retry_failure(ITEM_OBSERVER_ENCODE "retrying an encode customization requires a resumable hook or resumable_retry_traits encode opt-in" CBOR_RETRY_ITEM_OBSERVER_ENCODE)
add_resumable_retry_failure(DERIVED_ITEM_OBSERVER_ENCODE "retrying an encode customization requires a resumable hook or resumable_retry_traits encode opt-in" CBOR_RETRY_DERIVED_ITEM_OBSERVER_ENCODE)
add_resumable_retry_failure(DERIVED_STREAM_ENCODE "built-in ranges must model std::ranges::forward_range" CBOR_RETRY_DERIVED_STREAM_ENCODE)
add_resumable_retry_failure(SEGMENT_OBSERVER_ENCODE "retrying an encode customization requires a resumable hook or resumable_retry_traits encode opt-in" CBOR_RETRY_SEGMENT_OBSERVER_ENCODE)
add_resumable_retry_failure(METADATA_OBSERVER "retrying an encode customization requires a resumable hook or resumable_retry_traits encode opt-in" CBOR_RETRY_METADATA_OBSERVER)
add_resumable_retry_failure(BASE_CLASS_ENCODE "retrying an encode customization requires a resumable hook or resumable_retry_traits encode opt-in" CBOR_RETRY_BASE_CLASS_ENCODE)
add_resumable_retry_failure(BASE_CLASS_DECODE "retrying a decode customization requires a resumable hook or resumable_retry_traits decode opt-in" CBOR_RETRY_BASE_CLASS_DECODE)
add_resumable_retry_failure(BASE_CLASS_OBSERVED_ENCODE "retrying an encode customization requires a resumable hook or resumable_retry_traits encode opt-in" CBOR_RETRY_BASE_CLASS_ENCODE CBOR_RETRY_DECLARED_OBSERVER)
add_resumable_retry_failure(BASE_CLASS_OBSERVED_DECODE "retrying a decode customization requires a resumable hook or resumable_retry_traits decode opt-in" CBOR_RETRY_BASE_CLASS_DECODE CBOR_RETRY_DECLARED_OBSERVER)

# Whole-call retries must be able to start every built-in range over.
foreach(CASE ARRAY MAP TEXT BYTES BOUNDED CONTAINER NESTED)
  add_resumable_retry_failure_from(resumable_range_retry_compile_fail.cc RANGE_${CASE}
    "built-in ranges must model std::ranges::forward_range" CBOR_RETRY_RANGE_${CASE})
endforeach()

# Built-in delegation cannot authorize a nested custom encoder.
foreach(CASE MUTABLE_ENCODE BOUNDED_ENCODE TAGGED_TUPLE_ENCODE ENUM_ENCODE ENUM_HIDDEN_ENCODE ENUM_TEMPORARY_ENCODE TYPED_TAG_ENCODE)
  add_resumable_retry_failure(${CASE} "retrying an encode customization requires a resumable hook or resumable_retry_traits encode opt-in" CBOR_RETRY_${CASE})
endforeach()

# The ordinary encoder can dispatch an implicit array header through a mixin.
foreach(CASE RECORD TUPLE TAGGED_TUPLE TAGGED_RECORD INACTIVE CONVERTING)
  add_resumable_retry_failure(GROUP_${CASE}_ENCODE "retrying an encode customization requires a resumable hook or resumable_retry_traits encode opt-in" CBOR_RETRY_GROUP_${CASE})
endforeach()

set(NESTED_RETRY_CASES RANGE OPTIONAL VARIANT TUPLE RECORD MAP_KEY MAP_VALUE)
set(NESTED_RETRY_INDEX 0)
foreach(CASE IN LISTS NESTED_RETRY_CASES)
  math(EXPR NESTED_RETRY_INDEX "${NESTED_RETRY_INDEX} + 1")
  add_resumable_retry_failure(NESTED_${CASE}_ENCODE "retrying an encode customization requires a resumable hook or resumable_retry_traits encode opt-in" CBOR_RETRY_NESTED_ENCODE=${NESTED_RETRY_INDEX})
endforeach()

# A declaration for a file-local type that is only used one way must not warn.
# Clang is the one that does, about the flag nobody used. GCC with this flag
# goes through the headers too and finds constants that have nothing to do with it.
add_executable(resumable_one_way_retry_compile resumable_one_way_retry_compile.cc)
target_link_libraries(resumable_one_way_retry_compile PRIVATE cbor::tags)
if(CMAKE_CXX_COMPILER_ID MATCHES "Clang" AND NOT MSVC)
  target_compile_options(resumable_one_way_retry_compile PRIVATE -Werror=unused-const-variable)
endif()
add_test(NAME resumable_one_way_retry_compile COMMAND resumable_one_way_retry_compile)

# The same with declarations that only have the flag they need.
add_executable(resumable_one_flag_retry_compile resumable_one_way_retry_compile.cc)
target_compile_definitions(resumable_one_flag_retry_compile PRIVATE CBOR_TAGS_RETRY_ONE_FLAG)
target_link_libraries(resumable_one_flag_retry_compile PRIVATE cbor::tags)
if(CMAKE_CXX_COMPILER_ID MATCHES "Clang" AND NOT MSVC)
  target_compile_options(resumable_one_flag_retry_compile PRIVATE -Werror=unused-const-variable)
endif()
add_test(NAME resumable_one_flag_retry_compile COMMAND resumable_one_flag_retry_compile)

# A flag that was left out is false, so the other direction still needs its opt-in.
add_executable(resumable_retry_missing_flag_compile_fails EXCLUDE_FROM_ALL resumable_one_way_retry_compile.cc)
target_compile_definitions(resumable_retry_missing_flag_compile_fails PRIVATE CBOR_TAGS_RETRY_ONE_FLAG CBOR_TAGS_RETRY_MISSING_FLAG)
target_link_libraries(resumable_retry_missing_flag_compile_fails PRIVATE cbor::tags)
add_test(NAME resumable_retry_missing_flag_compile_fails COMMAND ${CMAKE_COMMAND}
  "-DBUILD_DIR=${CMAKE_BINARY_DIR}" "-DTEST_TARGET=resumable_retry_missing_flag_compile_fails" "-DCONFIG=$<CONFIG>"
  "-DPASS_REGEX=retrying a decode customization requires a resumable hook or resumable_retry_traits decode opt-in"
  -P "${CMAKE_CURRENT_SOURCE_DIR}/expect_compile_failure.cmake")
set_tests_properties(resumable_retry_missing_flag_compile_fails PROPERTIES LABELS "compile-fail")
add_resumable_retry_failure(NODISCARD "${NODISCARD_DIAGNOSTIC}" CBOR_RETRY_NODISCARD)

foreach(DIRECTION ENCODE DECODE)
  foreach(STORAGE SOURCE STORAGE)
    foreach(OPTIONS OPTIONS DEFAULT)
      add_resumable_retry_failure(SHARED_${DIRECTION}_${STORAGE}_${OPTIONS}
        "codec::shared_ptr does not support resumable operations"
        CBOR_RETRY_SHARED CBOR_RETRY_${DIRECTION} CBOR_RETRY_${STORAGE} CBOR_RETRY_${OPTIONS})
    endforeach()
  endforeach()
endforeach()
