# SPDX-License-Identifier: Apache-2.0
# The library target phm_edge_runtime (alias phm_edge_runtime::phm_edge_runtime),
# a static library. Public headers live in include/ and are included as
# <phm/runtime/...>; sources and private headers live in this directory and
# include each other as "queue/...".
#
# SQLite 3 (found in the top-level CMakeLists.txt) is linked privately: no
# public header includes <sqlite3.h>. A static library still passes it to the
# consumer's link line, so the installed package configuration finds it too
# (cmake/phm_edge_runtimeConfig.cmake).

add_library(phm_edge_runtime STATIC
  channel/combination_check.cpp
  channel/coordinator_rollback.cpp
  channel/coordinator_state.cpp
  channel/directory_channel.cpp
  channel/switch_coordinator.cpp
  channel/model_load_watch.cpp
  channel/posix_link_ops.cpp
  channel_kind.cpp
  compat/active_input.cpp
  compat/compatibility.cpp
  clock.cpp
  config/settings.cpp
  download/backoff.cpp
  download/curl_transport.cpp
  download/downloader.cpp
  download/poller.cpp
  download/registration.cpp
  download/staging.cpp
  download/staging_fs.cpp
  download/terminal.cpp
  download/transfer.cpp
  error.cpp
  health/health_monitor.cpp
  health/probe_data.cpp
  health/probe_file.cpp
  health/wall_time_json.cpp
  package_ref.cpp
  posix/run_command.cpp
  result_code.cpp
  service/entrypoint.cpp
  service/systemctl_service_manager.cpp
  service/validation.cpp
  state/blocklist.cpp
  state/file_ops.cpp
  state/result_log.cpp
  state/resume.cpp
  state/state_document.cpp
  state/state_store.cpp
  update/command_source.cpp
  update/service_notifier.cpp
  update/source_json.cpp
  verify/file_mode_checks.cpp
  verify/manifest.cpp
  verify/manifest_checks.cpp
  verify/policy_file.cpp
  verify/signature_verifier.cpp
  verify/staged_files.cpp
  version.cpp
  queue/disk_queue.cpp
  queue/schema.cpp
)
add_library(phm_edge_runtime::phm_edge_runtime ALIAS phm_edge_runtime)
target_include_directories(phm_edge_runtime
  PUBLIC
    "$<BUILD_INTERFACE:${PROJECT_SOURCE_DIR}/include>"
    "$<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>"
  PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}"
)
target_compile_features(phm_edge_runtime PUBLIC cxx_std_20)
target_link_libraries(phm_edge_runtime
  PUBLIC Threads::Threads
  # JSON is header-only and private to the library build.
  PRIVATE ${PHM_RUNTIME_SQLITE_TARGET} OpenSSL::Crypto CURL::libcurl "$<BUILD_LOCAL_INTERFACE:nlohmann_json::nlohmann_json>"
)
phm_runtime_set_warnings(phm_edge_runtime)

# The fixed ExecStart of the application unit.
add_executable(phm-run-application launcher/main.cpp)
target_link_libraries(phm-run-application PRIVATE phm_edge_runtime)
phm_runtime_set_warnings(phm-run-application)
install(TARGETS phm-run-application)

# `cmake --install` puts the public headers under <prefix>/include and the
# exported target under <prefix>/lib/cmake/phm_edge_runtime, so a consumer
# uses find_package(phm_edge_runtime CONFIG) and links
# phm_edge_runtime::phm_edge_runtime. The project's warning flags stay out of
# the exported target: they are for this repository's own build.
install(TARGETS phm_edge_runtime EXPORT phm_edge_runtime_targets)
install(FILES "${PROJECT_SOURCE_DIR}/LICENSE" "${PROJECT_SOURCE_DIR}/NOTICE"
  DESTINATION "${CMAKE_INSTALL_DATADIR}/doc/phm_edge_runtime")
install(DIRECTORY "${PROJECT_SOURCE_DIR}/include/" TYPE INCLUDE)
install(EXPORT phm_edge_runtime_targets
  FILE phm_edge_runtimeTargets.cmake
  NAMESPACE phm_edge_runtime::
  DESTINATION "${CMAKE_INSTALL_LIBDIR}/cmake/phm_edge_runtime")
install(FILES "${PROJECT_SOURCE_DIR}/cmake/phm_edge_runtimeConfig.cmake"
  DESTINATION "${CMAKE_INSTALL_LIBDIR}/cmake/phm_edge_runtime")
