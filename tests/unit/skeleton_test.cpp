// SPDX-License-Identifier: Apache-2.0
// Includes every public header, so each one is compiled with the project
// warnings and checked by clang-tidy on its own.
#include <gtest/gtest.h>

#include <phm/runtime/channel_kind.hpp>
#include <phm/runtime/clock.hpp>
#include <phm/runtime/config/settings.hpp>
#include <phm/runtime/download/backoff.hpp>
#include <phm/runtime/download/downloader.hpp>
#include <phm/runtime/download/http_transport.hpp>
#include <phm/runtime/download/poller.hpp>
#include <phm/runtime/download/registration.hpp>
#include <phm/runtime/download/staging.hpp>
#include <phm/runtime/error.hpp>
#include <phm/runtime/health/probe_data.hpp>
#include <phm/runtime/package_ref.hpp>
#include <phm/runtime/queue/disk_queue.hpp>
#include <phm/runtime/result.hpp>
#include <phm/runtime/result_code.hpp>
#include <phm/runtime/runtime.hpp>
#include <phm/runtime/service/validation.hpp>
#include <phm/runtime/state/result_record.hpp>
#include <phm/runtime/state/resume.hpp>
#include <phm/runtime/state/state_document.hpp>
#include <phm/runtime/state/state_store.hpp>
#include <phm/runtime/update/channel.hpp>
#include <phm/runtime/update/command_source.hpp>
#include <phm/runtime/update/health_check.hpp>
#include <phm/runtime/update/service_notifier.hpp>
#include <phm/runtime/update/source.hpp>
#include <phm/runtime/update/source_json.hpp>
#include <phm/runtime/verify/signature_verifier.hpp>
#include <phm/runtime/version.hpp>

TEST(Skeleton, PublicHeadersCompile) { SUCCEED(); }
