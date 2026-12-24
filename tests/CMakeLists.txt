# SPDX-License-Identifier: Apache-2.0
# phm_runtime_add_unit_test(<name> SOURCES <file>... [LIBS <target>...])
#
# Builds a GoogleTest executable and registers each of its tests with ctest,
# named <Suite>.<Test>, so `make test-one TEST=<regex>` can select them.
function(phm_runtime_add_unit_test name)
  cmake_parse_arguments(PARSE_ARGV 1 arg "" "" "SOURCES;LIBS")
  add_executable(${name} ${arg_SOURCES})
  target_link_libraries(${name} PRIVATE ${arg_LIBS} GTest::gtest_main)
  phm_runtime_set_warnings(${name})
  gtest_discover_tests(${name} DISCOVERY_MODE PRE_TEST)
endfunction()

phm_runtime_add_unit_test(skeleton_test
  SOURCES unit/skeleton_test.cpp
  LIBS phm_edge_runtime::phm_edge_runtime
)

# The disk queue tests use the SQLite C API next to the queue (a second
# connection, fixture databases) and the private schema header.
foreach(test_name disk_queue_test disk_queue_schema_test)
  phm_runtime_add_unit_test(${test_name}
    SOURCES unit/${test_name}.cpp
    LIBS phm_edge_runtime::phm_edge_runtime ${PHM_RUNTIME_SQLITE_TARGET}
  )
  target_include_directories(${test_name} PRIVATE "${PROJECT_SOURCE_DIR}/src")
  target_compile_definitions(${test_name} PRIVATE
    PHM_RUNTIME_FIXTURE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/fixtures")
endforeach()

phm_runtime_add_unit_test(common_types_test
  SOURCES unit/common_types_test.cpp
  LIBS phm_edge_runtime::phm_edge_runtime
)
target_include_directories(common_types_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")

phm_runtime_add_unit_test(notify_socket_test
  SOURCES unit/notify_socket_test.cpp
  LIBS phm_edge_runtime::phm_edge_runtime
)

foreach(test_name blocklist_test command_source_test result_log_test settings_test source_json_test update_interfaces_test)
  phm_runtime_add_unit_test(${test_name}
    SOURCES unit/${test_name}.cpp
    LIBS phm_edge_runtime::phm_edge_runtime
  )
endforeach()
foreach(test_name command_source_test settings_test source_json_test)
  target_compile_definitions(${test_name} PRIVATE
    PHM_RUNTIME_FIXTURE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/fixtures")
endforeach()

foreach(test_name state_document_test state_store_test state_resume_test)
  phm_runtime_add_unit_test(${test_name}
    SOURCES unit/${test_name}.cpp
    LIBS phm_edge_runtime::phm_edge_runtime
  )
  target_compile_definitions(${test_name} PRIVATE
    PHM_RUNTIME_FIXTURE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/fixtures")
endforeach()
target_include_directories(state_store_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(state_resume_test PRIVATE nlohmann_json::nlohmann_json)

# Prefer the CLI next to the selected OpenSSL 3 libraries.
find_program(PHM_OPENSSL_PROGRAM openssl HINTS "${OPENSSL_INCLUDE_DIR}/../bin" NO_DEFAULT_PATH)
find_program(PHM_OPENSSL_PROGRAM openssl REQUIRED)
set(signature_fixture_dir "${CMAKE_CURRENT_BINARY_DIR}/fixtures/signature")
add_test(NAME signature_data
  COMMAND "${CMAKE_COMMAND}" -E env "OPENSSL=${PHM_OPENSSL_PROGRAM}"
    "${CMAKE_CURRENT_SOURCE_DIR}/fixtures/signature/generate.sh" "${signature_fixture_dir}")
set_tests_properties(signature_data PROPERTIES FIXTURES_SETUP signature_data)

add_executable(signature_verifier_test unit/signature_verifier_test.cpp)
target_link_libraries(signature_verifier_test PRIVATE phm_edge_runtime::phm_edge_runtime GTest::gtest_main)
target_compile_definitions(signature_verifier_test PRIVATE PHM_TEST_SIGNATURE_DIR="${signature_fixture_dir}")
phm_runtime_set_warnings(signature_verifier_test)
gtest_discover_tests(signature_verifier_test DISCOVERY_MODE PRE_TEST
  PROPERTIES FIXTURES_REQUIRED signature_data)

foreach(test_name manifest_parse_test manifest_checks_test file_mode_checks_test)
  phm_runtime_add_unit_test(${test_name}
    SOURCES unit/${test_name}.cpp
    LIBS phm_edge_runtime::phm_edge_runtime nlohmann_json::nlohmann_json
  )
  target_include_directories(${test_name} PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")
  target_compile_definitions(${test_name} PRIVATE
    PHM_RUNTIME_FIXTURE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/fixtures")
endforeach()

foreach(test_name compatibility_test compatibility_disk_test)
  phm_runtime_add_unit_test(${test_name}
    SOURCES unit/${test_name}.cpp
    LIBS phm_edge_runtime::phm_edge_runtime
  )
endforeach()
target_compile_definitions(compatibility_disk_test PRIVATE
  PHM_RUNTIME_FIXTURE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/fixtures")

foreach(test_name download_backoff_test download_downloader_test download_poller_test
                  download_registration_test download_staging_test)
  phm_runtime_add_unit_test(${test_name}
    SOURCES unit/${test_name}.cpp
    LIBS phm_edge_runtime::phm_edge_runtime
  )
  target_include_directories(${test_name} PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")
  target_compile_definitions(${test_name} PRIVATE
    PHM_RUNTIME_FIXTURE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/fixtures")
endforeach()

foreach(test_name model_load_report_test probe_data_test probe_file_test health_monitor_test)
  phm_runtime_add_unit_test(${test_name}
    SOURCES unit/${test_name}.cpp
    LIBS phm_edge_runtime::phm_edge_runtime
  )
  target_include_directories(${test_name} PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")
  target_compile_definitions(${test_name} PRIVATE
    PHM_RUNTIME_FIXTURE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/fixtures")
endforeach()

find_package(OpenSSL 3.0 REQUIRED COMPONENTS SSL)
set(download_tls_dir "${CMAKE_CURRENT_BINARY_DIR}/fixtures/download_tls")
add_test(NAME download_tls
  COMMAND "${CMAKE_COMMAND}" -E env "OPENSSL=${PHM_OPENSSL_PROGRAM}"
    "${CMAKE_CURRENT_SOURCE_DIR}/fixtures/download/tls/generate.sh" "${download_tls_dir}")
set_tests_properties(download_tls PROPERTIES FIXTURES_SETUP download_tls)

add_executable(download_transport_test unit/download_transport_test.cpp)
target_link_libraries(download_transport_test PRIVATE
  phm_edge_runtime::phm_edge_runtime OpenSSL::SSL GTest::gtest_main)
target_compile_definitions(download_transport_test PRIVATE PHM_TEST_DOWNLOAD_TLS_DIR="${download_tls_dir}")
phm_runtime_set_warnings(download_transport_test)
gtest_discover_tests(download_transport_test DISCOVERY_MODE PRE_TEST
  PROPERTIES FIXTURES_REQUIRED download_tls)

phm_runtime_add_unit_test(directory_channel_test
  SOURCES unit/directory_channel_test.cpp
  LIBS phm_edge_runtime::phm_edge_runtime
)

foreach(test_name switch_coordinator_test model_load_watch_test)
  phm_runtime_add_unit_test(${test_name}
    SOURCES unit/${test_name}.cpp
    LIBS phm_edge_runtime::phm_edge_runtime
  )
  target_compile_definitions(${test_name} PRIVATE
    PHM_RUNTIME_FIXTURE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/fixtures")
  target_include_directories(${test_name} PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")
endforeach()

phm_runtime_add_unit_test(service_manager_test
  SOURCES unit/service_manager_test.cpp
  LIBS phm_edge_runtime::phm_edge_runtime
)
target_compile_definitions(service_manager_test PRIVATE
  PHM_RUNTIME_FIXTURE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/fixtures")

phm_runtime_add_unit_test(entrypoint_test
  SOURCES unit/entrypoint_test.cpp
  LIBS phm_edge_runtime::phm_edge_runtime
)
target_include_directories(entrypoint_test PRIVATE
  "${CMAKE_CURRENT_SOURCE_DIR}" "${PROJECT_SOURCE_DIR}/src")
target_compile_definitions(entrypoint_test PRIVATE
  PHM_TEST_LAUNCHER="$<TARGET_FILE:phm-run-application>")
add_dependencies(entrypoint_test phm-run-application)

