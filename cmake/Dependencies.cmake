# SPDX-License-Identifier: Apache-2.0
include(FetchContent)

find_package(nlohmann_json 3.12.0 QUIET)
if(NOT nlohmann_json_FOUND)
  set(JSON_Install OFF)
  set(JSON_SystemInclude ON)
  FetchContent_Declare(
    nlohmann_json
    URL https://github.com/nlohmann/json/releases/download/v3.12.0/json.tar.xz
    URL_HASH SHA256=42f6e95cad6ec532fd372391373363b62a14af6d771056dbfc86160e6dfff7aa
    DOWNLOAD_EXTRACT_TIMESTAMP ON
  )
  FetchContent_MakeAvailable(nlohmann_json)
endif()

if(NOT BUILD_TESTING)
  return()
endif()

# Third-party dependencies of the test build.
#
# GoogleTest is a test-only dependency: it is not linked into the library and
# is not delivered with it. An installed GoogleTest of the pinned version (for
# example from an SDK sysroot) is used when present; otherwise the release
# archive is downloaded and verified against the hash below. A sanitized build
# always builds GoogleTest from source, so the test framework is instrumented
# like the code under test.
#
# The version and the archive's sha256 are read from scripts/tool-pins.yocto,
# the one place they are written: the weekly scripts/check-local-pins.sh
# compares that row with the googletest recipe of the pinned Yocto release.

if(PHM_RUNTIME_SANITIZE)
  set(FETCHCONTENT_TRY_FIND_PACKAGE_MODE NEVER)
endif()

set(_phm_pins "${CMAKE_CURRENT_LIST_DIR}/../scripts/tool-pins.yocto")
file(STRINGS "${_phm_pins}" _phm_gtest_row REGEX "^googletest[ \t]")
if(NOT _phm_gtest_row MATCHES "^googletest[ \t]+([0-9][0-9.]*)[ \t]+[^ \t]+[ \t]+([0-9a-f]+)[ \t]*$")
  message(FATAL_ERROR "${_phm_pins}: expected one row 'googletest <version> <recipe> <sha256>'")
endif()
set(PHM_RUNTIME_GTEST_VERSION ${CMAKE_MATCH_1})
set(_phm_gtest_sha256 ${CMAKE_MATCH_2})
string(LENGTH "${_phm_gtest_sha256}" _phm_gtest_sha256_length)
if(NOT _phm_gtest_sha256_length EQUAL 64)
  message(FATAL_ERROR "${_phm_pins}: the googletest sha256 must be 64 hex digits")
endif()

FetchContent_Declare(
  googletest
  URL https://github.com/google/googletest/releases/download/v${PHM_RUNTIME_GTEST_VERSION}/googletest-${PHM_RUNTIME_GTEST_VERSION}.tar.gz
  URL_HASH SHA256=${_phm_gtest_sha256}
  DOWNLOAD_EXTRACT_TIMESTAMP ON
  FIND_PACKAGE_ARGS ${PHM_RUNTIME_GTEST_VERSION} EXACT NAMES GTest
)

set(INSTALL_GTEST OFF CACHE BOOL "" FORCE)
set(BUILD_GMOCK ON CACHE BOOL "" FORCE)

FetchContent_MakeAvailable(googletest)

include(GoogleTest)
