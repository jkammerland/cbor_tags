include(GNUInstallDirs)
include(CMakePackageConfigHelpers)

set(CBOR_TAGS_INSTALL_ADDITIONAL_TARGETS cbor_tags_cwt)
if(TARGET cbor_tags_cwt_openssl)
  list(APPEND CBOR_TAGS_INSTALL_ADDITIONAL_TARGETS cbor_tags_cwt_openssl)
endif()

# Emit only the dependencies enabled in this package.
set(CBOR_TAGS_DEPENDENCIES "")
if(NOT CBOR_TAGS_STL_ONLY)
  string(APPEND CBOR_TAGS_DEPENDENCIES "find_dependency(fmt CONFIG)\nfind_dependency(nameof CONFIG)\n")
endif()
if(CBOR_TAGS_USE_BOOST_PFR_NAMES)
  string(APPEND CBOR_TAGS_DEPENDENCIES "find_dependency(Boost 1.84 CONFIG)\n")
endif()
if(CBOR_TAGS_USE_MAGIC_ENUM_NAMES)
  string(APPEND CBOR_TAGS_DEPENDENCIES "find_dependency(magic_enum 0.9.7 CONFIG)\n")
endif()
if(TARGET cbor_tags_cwt_openssl)
  string(APPEND CBOR_TAGS_DEPENDENCIES "find_dependency(OpenSSL COMPONENTS Crypto)\n")
endif()

# Release builds use the helper from the signed immutable v7.1.0 release.
if(CBOR_TAGS_ENABLE_CPACK OR CBOR_TAGS_ENABLE_SBOM)
  if(CBOR_TAGS_OFFLINE)
    find_package(target_install_package 7.1.0 EXACT CONFIG REQUIRED)
  else()
    include("${CMAKE_CURRENT_LIST_DIR}/get_cpm.cmake")
    cpmaddpackage(
      NAME target_install_package_release
      URL https://github.com/jkammerland/target_install_package.cmake/releases/download/v7.1.0/target_install_package-7.1.0-cmake.tar.gz
      URL_HASH SHA256=e248e05d4b0c1ce8e9649fc83331a548487fa0be86aab2e331f27a2cd6609e31
      DOWNLOAD_ONLY YES)
    find_package(
      target_install_package 7.1.0 EXACT CONFIG REQUIRED
      PATHS "${target_install_package_release_SOURCE_DIR}/usr/share/cmake/target_install_package"
      NO_DEFAULT_PATH)
  endif()

  target_install_package(
    cbor_tags NAMESPACE cbor:: ALIAS_NAME tags
    CONFIG_TEMPLATE "${CMAKE_CURRENT_LIST_DIR}/cbor_tagsConfig.cmake.in"
    ADDITIONAL_TARGETS ${CBOR_TAGS_INSTALL_ADDITIONAL_TARGETS})
  return()
endif()

# Ordinary installs need only CMake and share the release package config.
set(CBOR_TAGS_CONFIG_DIR "${CMAKE_INSTALL_DATADIR}/cmake/cbor_tags")
set_target_properties(cbor_tags PROPERTIES EXPORT_NAME tags)
install(TARGETS cbor_tags ${CBOR_TAGS_INSTALL_ADDITIONAL_TARGETS}
        EXPORT cbor_tags FILE_SET HEADERS COMPONENT Development)
install(EXPORT cbor_tags FILE cbor_tagsTargets.cmake NAMESPACE cbor::
        DESTINATION "${CBOR_TAGS_CONFIG_DIR}" COMPONENT Development)

set(ARG_EXPORT_NAME cbor_tags)
set(PACKAGE_COMPONENT_DEPENDENCIES_CONTENT "set(cbor_tags_Development_FOUND TRUE)")
configure_package_config_file(
  "${CMAKE_CURRENT_LIST_DIR}/cbor_tagsConfig.cmake.in"
  "${PROJECT_BINARY_DIR}/cbor_tagsConfig.cmake"
  INSTALL_DESTINATION "${CBOR_TAGS_CONFIG_DIR}")
write_basic_package_version_file(
  "${PROJECT_BINARY_DIR}/cbor_tagsConfigVersion.cmake"
  COMPATIBILITY SameMajorVersion)
install(FILES "${PROJECT_BINARY_DIR}/cbor_tagsConfig.cmake" "${PROJECT_BINARY_DIR}/cbor_tagsConfigVersion.cmake"
        DESTINATION "${CBOR_TAGS_CONFIG_DIR}" COMPONENT Development)
