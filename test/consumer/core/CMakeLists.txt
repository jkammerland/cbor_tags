cmake_minimum_required(VERSION 3.25)
project(core_consumer LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# A full installation must also permit a component-only consumer.
set(CMAKE_DISABLE_FIND_PACKAGE_fmt ON)
set(CMAKE_DISABLE_FIND_PACKAGE_nameof ON)
find_package(cbor_tags CONFIG REQUIRED COMPONENTS core)
if(TARGET cbor::tags OR TARGET fmt::fmt OR TARGET nameof::nameof)
  message(FATAL_ERROR "The core component imported visualization dependencies")
endif()

add_executable(core_consumer ../source_archive/main.cc)
target_link_libraries(core_consumer PRIVATE cbor::core)

# Compile the installed public headers independently. Shadow diagnostic headers
# so an unrelated system installation cannot hide a transitive dependency.
if(CHECK_PUBLIC_HEADERS)
  foreach(dependency fmt/base.h fmt/core.h fmt/format.h nameof.hpp)
    file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/blocked/${dependency}" "#error Core depends on ${dependency}\n")
  endforeach()

  get_target_property(headers cbor::core HEADER_SET)
  get_target_property(include_dir cbor::core HEADER_DIRS)
  add_library(core_headers OBJECT)
  target_include_directories(core_headers PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/blocked")
  target_link_libraries(core_headers PRIVATE cbor::core)

  foreach(header IN LISTS headers)
    file(RELATIVE_PATH public_name "${include_dir}" "${header}")
    # These two optional codecs explicitly require C++23 and C++26 respectively.
    if(public_name MATCHES "/detail/|/codec/std_(expected|indirect)\\.h$")
      continue()
    endif()

    set(source "${CMAKE_CURRENT_BINARY_DIR}/headers/${public_name}.cc")
    file(WRITE "${source}" "#include <${public_name}>\n")
    target_sources(core_headers PRIVATE "${source}")
  endforeach()
endif()
