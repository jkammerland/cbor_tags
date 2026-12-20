include(GNUInstallDirs)
include(CMakePackageConfigHelpers)

set(CBOR_TAGS_CONFIG_DIR "${CMAKE_INSTALL_DATADIR}/cmake/cbor_tags")
if(CBOR_TAGS_CORE_ONLY)
  set(CBOR_TAGS_PACKAGE_TARGET cbor_tags_core)
else()
  # Importing just the core must not create targets with unresolved dependencies.
  install(TARGETS cbor_tags_core EXPORT cbor_tagsCore FILE_SET HEADERS COMPONENT Development)
  install(EXPORT cbor_tagsCore FILE cbor_tagsCoreTargets.cmake NAMESPACE cbor::
          DESTINATION "${CBOR_TAGS_CONFIG_DIR}" COMPONENT Development)

  set(CBOR_TAGS_PACKAGE_TARGET cbor_tags)
  set(CBOR_TAGS_INSTALL_ADDITIONAL_TARGETS cbor_tags_cwt)
  if(TARGET cbor_tags_cwt_openssl)
    list(APPEND CBOR_TAGS_INSTALL_ADDITIONAL_TARGETS cbor_tags_cwt_openssl)
  endif()
endif()

# Emit only the dependencies enabled in this package. The generated debug
# header and named reflection affect all users of the encoder and decoder.
set(CBOR_TAGS_CORE_DEPENDENCIES "")
if(CBOR_TAGS_USE_BOOST_PFR_NAMES)
  string(APPEND CBOR_TAGS_CORE_DEPENDENCIES "find_dependency(Boost 1.84 CONFIG)\n")
endif()
if(CBOR_TAGS_DEBUG AND NOT CBOR_TAGS_STL_ONLY)
  string(APPEND CBOR_TAGS_CORE_DEPENDENCIES "_cbor_tags_dependency(fmt fmt::fmt ${CBOR_TAGS_FMT_MIN_VERSION} CONFIG)\n")
endif()

set(CBOR_TAGS_DEPENDENCIES "")
if(NOT CBOR_TAGS_STL_ONLY AND NOT CBOR_TAGS_CORE_ONLY)
  if(NOT CBOR_TAGS_DEBUG)
    string(APPEND CBOR_TAGS_DEPENDENCIES "_cbor_tags_dependency(fmt fmt::fmt ${CBOR_TAGS_FMT_MIN_VERSION} CONFIG)\n")
  endif()
  string(APPEND CBOR_TAGS_DEPENDENCIES "_cbor_tags_dependency(nameof nameof::nameof ${CBOR_TAGS_NAMEOF_MIN_VERSION} CONFIG)\n")
endif()
if(CBOR_TAGS_USE_MAGIC_ENUM_NAMES)
  string(APPEND CBOR_TAGS_DEPENDENCIES "_cbor_tags_dependency(magic_enum magic_enum::magic_enum \"\" 0.9.7 CONFIG)\n")
endif()
if(TARGET cbor_tags_cwt_openssl)
  string(APPEND CBOR_TAGS_DEPENDENCIES "_cbor_tags_dependency(OpenSSL OpenSSL::Crypto \"\" COMPONENTS Crypto)\n")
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
    ${CBOR_TAGS_PACKAGE_TARGET} NAMESPACE cbor:: EXPORT_NAME cbor_tags ARCH_INDEPENDENT
    CONFIG_TEMPLATE "${CMAKE_CURRENT_LIST_DIR}/cbor_tagsConfig.cmake.in"
    ADDITIONAL_TARGETS ${CBOR_TAGS_INSTALL_ADDITIONAL_TARGETS})
  # A parent project may defer generation until our dependency variables
  # have gone out of scope. Emit the config in the directory that owns them.
  finalize_package(EXPORT_NAME cbor_tags)
  return()
endif()

# Ordinary installs need only CMake and share the release package config.
install(TARGETS ${CBOR_TAGS_PACKAGE_TARGET} ${CBOR_TAGS_INSTALL_ADDITIONAL_TARGETS}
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
  COMPATIBILITY SameMajorVersion ARCH_INDEPENDENT)
install(FILES "${PROJECT_BINARY_DIR}/cbor_tagsConfig.cmake" "${PROJECT_BINARY_DIR}/cbor_tagsConfigVersion.cmake"
        DESTINATION "${CBOR_TAGS_CONFIG_DIR}" COMPONENT Development)
