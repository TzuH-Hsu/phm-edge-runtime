// SPDX-License-Identifier: Apache-2.0
#include <gtest/gtest.h>
#include <sys/stat.h>
#include <unistd.h>

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <stop_token>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "support/download_test_fixture.hpp"

namespace phm::runtime::download {
namespace {

using namespace test_support;

// GoogleTest assertion macros inflate the measured complexity.
// NOLINTNEXTLINE(readability-function-cognitive-complexity)
TEST_F(DownloadTest, RequestsManifestPairThenVerifiesTheOpenCandidateBeforePublishing) {
  manifest_pair();
  serve(kPayloadUrl, full(fixture("model_2.2.0/model.bin")));
  gate().on_check([](const auto& final) { EXPECT_FALSE(std::filesystem::exists(final)); });

  expect_status(stage(), StageStatus::staged);
  ASSERT_EQ(requests().size(), 3U);
  EXPECT_EQ(requests().at(0).url, absolute(kManifestUrl));
  EXPECT_EQ(requests().at(1).url, absolute(kSignatureUrl));
  EXPECT_EQ(requests().at(2).url, absolute(kPayloadUrl));
  EXPECT_EQ(gate().attempts(), std::vector{PayloadAttempt::initial});
  EXPECT_EQ(contents(final_path()), "abcd");
  EXPECT_FALSE(std::filesystem::exists(part_path()));
}

TEST_F(DownloadTest, RejectsManifestBeforeRequestingAnyPayload) {
  manifest_pair();
  gate().result({.rejection = ResultCode::rejected_channel, .files = {}});
  const auto result = stage();
  expect_status(result, StageStatus::rejected);
  ASSERT_TRUE(result);
  EXPECT_EQ(result.value().rejection, ResultCode::rejected_channel);
  EXPECT_EQ(requests().size(), 2U);
  EXPECT_TRUE(gate().attempts().empty());
  EXPECT_FALSE(std::filesystem::exists(version_path()));
}

TEST_F(DownloadTest, NoActionDiscardsWithoutResultOrPayloadRequest) {
  manifest_pair();
  gate().result({.rejection = {}, .files = {}, .no_action = true});
  expect_status(stage(), StageStatus::no_action);
  EXPECT_EQ(requests().size(), 2U);
  EXPECT_FALSE(std::filesystem::exists(version_path()));
  const auto terminal = downloader().recover_terminal("model");
  ASSERT_TRUE(terminal);
  EXPECT_FALSE(terminal.value());
}

TEST_F(DownloadTest, ImageStagesOnlyTheBundle) {
  const auto bundle = fixture("image_4.1.0/bundle.raucb");
  serve(kBundleUrl, full(bundle));
  expect_status(image(), StageStatus::staged);
  ASSERT_EQ(requests().size(), 1U);
  EXPECT_EQ(requests().front().url, absolute(kBundleUrl));
  EXPECT_EQ(
      contents(version_path().parent_path().parent_path() / "image" / "4.1.0" / "bundle.raucb"),
      bundle);
}

TEST_F(DownloadTest, ResumesInterrupted200And206ForModelWithNoSignedSize) {
  interrupted_prefix();
  ASSERT_NO_FATAL_FAILURE(reopen());
  auto reply = partial(2, 4, "cd");
  reply.cut_after = 1;
  serve(kPayloadUrl, std::move(reply));
  expect_error(stage(), Errc::network_failed);
  expect_range(2, std::string{kStrongTag});
  EXPECT_EQ(contents(part_path()), "abc");
  EXPECT_TRUE(gate().attempts().empty());

  clock().advance(60s);
  serve(kPayloadUrl, partial(3, 4, "d"));
  expect_status(stage(), StageStatus::staged);
  expect_range(3, std::string{kStrongTag});
  EXPECT_EQ(contents(final_path()), "abcd");
}

TEST_F(DownloadTest, IncompleteTransferMetadataForcesAnUnconditionalRequestAfterReopen) {
  interrupted_prefix();
  std::size_t damaged_entries = 0;
  for (const auto& entry :
       std::filesystem::directory_iterator{version_path() / ".download-state"}) {
    if (entry.path().filename().string().starts_with("transfer-")) {
      write_text(entry.path(), "{}");
      ++damaged_entries;
    }
  }
  ASSERT_GT(damaged_entries, 0U);

  ASSERT_NO_FATAL_FAILURE(reopen());
  serve(kPayloadUrl, full("abcd"));
  expect_status(stage(), StageStatus::staged);
  expect_range(std::nullopt);
  EXPECT_EQ(contents(final_path()), "abcd");
}

TEST_F(DownloadTest, FullResponseToRangeTruncatesBeforeAnInterruptedBody) {
  interrupted_prefix();
  auto reply = full("wxyz", "\"replacement\"");
  reply.cut_after = 1;
  serve(kPayloadUrl, std::move(reply));
  expect_error(stage(), Errc::network_failed);
  expect_range(2, std::string{kStrongTag});
  EXPECT_EQ(contents(part_path()), "w");
  EXPECT_FALSE(std::filesystem::exists(final_path()));
}

TEST_F(DownloadTest, EmptyAborted200ToRangeStillTruncates) {
  interrupted_prefix();
  auto reply = full("", "\"replacement\"");
  reply.cut_after = 0;
  serve(kPayloadUrl, std::move(reply));
  expect_error(stage(), Errc::network_failed);
  expect_range(2, std::string{kStrongTag});
  EXPECT_TRUE(!std::filesystem::exists(part_path()) || contents(part_path()).empty());
}

enum class ResumeCase : std::uint8_t { no_validator, weak_etag, rotated_url };

class RestartFromZeroTest : public DownloadTest, public testing::WithParamInterface<ResumeCase> {};

TEST_P(RestartFromZeroTest, RequiresAUsableValidatorAndRepresentationContinuity) {
  const auto test_case = GetParam();
  std::optional<std::string> tag{std::string{kStrongTag}};
  if (test_case == ResumeCase::no_validator) {
    tag.reset();
  } else if (test_case == ResumeCase::weak_etag) {
    tag = "W/\"weak\"";
  }
  interrupted_prefix(std::move(tag));
  if (test_case == ResumeCase::rotated_url) {
    target().manifest_url = "/api/edge/v1/files/example-model-renewed/manifest.json";
    serve("/api/edge/v1/files/example-model-renewed/manifest.json",
          full(fixture("model_2.2.0/manifest.json")));
    serve("/api/edge/v1/files/example-model-renewed/model.bin", full("abcd"));
  } else {
    serve(kPayloadUrl, full("abcd"));
  }

  expect_status(stage(), StageStatus::staged);
  expect_range(std::nullopt);
  EXPECT_EQ(contents(final_path()), "abcd");
}

INSTANTIATE_TEST_SUITE_P(Representation, RestartFromZeroTest,
                         testing::Values(ResumeCase::no_validator, ResumeCase::weak_etag,
                                         ResumeCase::rotated_url));

enum class BadRange : std::uint8_t { start, end, total, content_length, validator, missing };

class MalformedRangeTest : public DownloadTest, public testing::WithParamInterface<BadRange> {};

TEST_P(MalformedRangeTest, RejectsAndResetsBeforeWriting) {
  interrupted_prefix();
  auto reply = partial(2, 4, "cd");
  switch (GetParam()) {
    case BadRange::start:
      reply.head.content_range = ContentRange{.start = 1, .end = 3, .total = 4};
      break;
    case BadRange::end:
      reply.head.content_range = ContentRange{.start = 2, .end = 2, .total = 4};
      break;
    case BadRange::total:
      reply.head.content_range = ContentRange{.start = 2, .end = 3, .total = 5};
      break;
    case BadRange::content_length:
      reply.head.content_length = 1;
      break;
    case BadRange::validator:
      reply.head.etag = "\"changed\"";
      break;
    case BadRange::missing:
      reply.head.content_range.reset();
      break;
  }
  serve(kPayloadUrl, std::move(reply));

  expect_error(stage(), Errc::network_failed);
  EXPECT_TRUE(!std::filesystem::exists(part_path()) || contents(part_path()).empty());
  EXPECT_TRUE(gate().attempts().empty());
  EXPECT_FALSE(std::filesystem::exists(final_path()));
}

INSTANTIATE_TEST_SUITE_P(ResponseHead, MalformedRangeTest,
                         testing::Values(BadRange::start, BadRange::end, BadRange::total,
                                         BadRange::content_length, BadRange::validator,
                                         BadRange::missing));

TEST_F(DownloadTest, Unsolicited206DoesNotCreateAResumableCandidate) {
  manifest_pair();
  serve(kPayloadUrl, partial(0, 4, "abcd"));
  expect_error(stage(), Errc::network_failed);
  expect_range(std::nullopt);
  EXPECT_TRUE(!std::filesystem::exists(part_path()) || contents(part_path()).empty());
  EXPECT_TRUE(gate().attempts().empty());
}

class RangeFallbackTest : public DownloadTest, public testing::WithParamInterface<int> {};

TEST_P(RangeFallbackTest, Ranged416AllowsExactlyOneUnconditionalRequest) {
  interrupted_prefix();
  serve(kPayloadUrl, error_reply(416));
  const int status = GetParam();
  serve(kPayloadUrl, status == 200 ? full("abcd") : error_reply(status));
  const auto result = stage();
  if (status == 200) {
    expect_status(result, StageStatus::staged);
  } else {
    expect_error(result, Errc::network_failed);
  }
  ASSERT_EQ(requests().size(), 5U);
  EXPECT_EQ(requests().at(3).range_start, 2U);
  expect_range(std::nullopt);
}

INSTANTIATE_TEST_SUITE_P(Status, RangeFallbackTest, testing::Values(200, 416));

TEST_F(DownloadTest, Ranged416ResetsThePrefixEvenWhenRegistrationStopsFallback) {
  interrupted_prefix();
  auto reply = error_reply(416);
  reply.before_head = [this] { registration("retired"); };
  serve(kPayloadUrl, std::move(reply));

  expect_status(stage(), StageStatus::not_in_service);
  EXPECT_EQ(requests().size(), 4U);
  EXPECT_TRUE(!std::filesystem::exists(part_path()) || contents(part_path()).empty());

  registration("active");
  serve(kPayloadUrl, full("abcd"));
  expect_status(stage(), StageStatus::staged);
  expect_range(std::nullopt);
}

TEST_F(DownloadTest, Initial416DoesNotTriggerAnotherRequest) {
  manifest_pair();
  serve(kPayloadUrl, error_reply(416));
  expect_error(stage(), Errc::network_failed);
  EXPECT_EQ(requests().size(), 3U);
  expect_range(std::nullopt);
}

TEST_F(DownloadTest, ShortResponseFramingRetainsPrefixWithoutGettingAHashVerdict) {
  manifest_pair();
  auto reply = full("ab");
  reply.head.content_length = 4;
  serve(kPayloadUrl, std::move(reply));
  expect_error(stage(), Errc::network_failed);
  EXPECT_EQ(contents(part_path()), "ab");
  EXPECT_TRUE(gate().attempts().empty());

  clock().advance(60s);
  serve(kPayloadUrl, partial(2, 4, "cd"));
  expect_status(stage(), StageStatus::staged);
  expect_range(2, std::string{kStrongTag});
}

TEST_F(DownloadTest, SignedSizeOverrunDiscardsCandidateWithoutConsumingHashRefetch) {
  gate().signed_size(4);
  manifest_pair();
  auto reply = full("abcde");
  reply.head.content_length.reset();
  serve(kPayloadUrl, std::move(reply));
  expect_error(stage(), Errc::network_failed);
  EXPECT_FALSE(std::filesystem::exists(final_path()));
  EXPECT_TRUE(!std::filesystem::exists(part_path()) || contents(part_path()).empty());
  EXPECT_TRUE(gate().attempts().empty());

  clock().advance(60s);
  serve(kPayloadUrl, full("abcd"));
  expect_status(stage(), StageStatus::staged);
  expect_range(std::nullopt);
  EXPECT_EQ(gate().attempts(), std::vector{PayloadAttempt::initial});
}

TEST_F(DownloadTest, SignedSizeReachedOnAnInterruptedResponseStillRequiresVerification) {
  gate().signed_size(4);
  manifest_pair();
  auto reply = full("abcd");
  reply.cut_after = 4;
  serve(kPayloadUrl, std::move(reply));
  const auto interrupted = stage();
  if (!interrupted) {
    expect_error(interrupted, Errc::network_failed);
    clock().advance(60s);
    expect_status(stage(), StageStatus::staged);
  } else {
    expect_status(interrupted, StageStatus::staged);
  }
  EXPECT_EQ(requests().size(), 3U);
  EXPECT_EQ(contents(final_path()), "abcd");
  EXPECT_EQ(gate().attempts(), std::vector{PayloadAttempt::initial});
}

TEST_F(DownloadTest, SignedZeroCandidateUsesNoRequestButIsStillVerified) {
  gate().signed_size(0, kEmptySha256);
  manifest_pair();
  expect_status(stage(), StageStatus::staged);
  EXPECT_EQ(requests().size(), 2U);
  EXPECT_EQ(contents(final_path()), "");
  EXPECT_EQ(gate().attempts(), std::vector{PayloadAttempt::initial});
}

TEST_F(DownloadTest, ReadsRegistrationBeforeRequestsAndAtProgressChecks) {
  registration("pending");
  expect_status(stage(), StageStatus::not_in_service);
  expect_status(image(), StageStatus::not_in_service);
  EXPECT_TRUE(requests().empty());

  registration("active");
  manifest_pair();
  auto reply = full("abcd");
  reply.cut_after = 2;
  reply.after_prefix = [this] { registration("retired"); };
  serve(kPayloadUrl, std::move(reply));
  expect_status(stage(), StageStatus::not_in_service);
  EXPECT_EQ(contents(part_path()), "ab");
  EXPECT_TRUE(backoff().may_attempt());

  registration("active");
  serve(kPayloadUrl, partial(2, 4, "cd"));
  expect_status(stage(), StageStatus::staged);
  expect_range(2, std::string{kStrongTag});
}

TEST_F(DownloadTest, CancellationPreservesAResumablePrefixWithoutBackoff) {
  manifest_pair();
  std::stop_source cancel;
  auto reply = full("abcd");
  reply.cut_after = 2;
  reply.after_prefix = [&cancel] { static_cast<void>(cancel.request_stop()); };
  serve(kPayloadUrl, std::move(reply));
  expect_status(stage(cancel.get_token()), StageStatus::stopped);
  EXPECT_EQ(contents(part_path()), "ab");
  EXPECT_TRUE(backoff().may_attempt());

  serve(kPayloadUrl, partial(2, 4, "cd"));
  expect_status(stage(), StageStatus::staged);
  expect_range(2, std::string{kStrongTag});
}

TEST_F(DownloadTest, ReauthenticatesManifestAndRevalidatesReusedFinalFile) {
  manifest_pair();
  serve(kPayloadUrl, full("abcd"));
  expect_status(stage(), StageStatus::staged);
  ASSERT_NO_FATAL_FAILURE(reopen());

  expect_status(stage(), StageStatus::staged);
  EXPECT_EQ(requests().size(), 3U);
  EXPECT_EQ(gate().manifest_checks(), 2);
  EXPECT_EQ(gate().attempts(), (std::vector{PayloadAttempt::initial, PayloadAttempt::initial}));

  write_text(final_path(), "bad!");
  expect_status(stage(), StageStatus::waiting_backoff);
  EXPECT_EQ(requests().size(), 3U);
  EXPECT_FALSE(std::filesystem::exists(final_path()));
}

// GoogleTest assertion macros inflate the measured complexity.
// NOLINTNEXTLINE(readability-function-cognitive-complexity)
TEST_F(DownloadTest, CompletedMismatchWaitsAcrossReopenAndDoesNotPublishFailedBytes) {
  manifest_pair();
  serve(kPayloadUrl, full("bad!"));
  serve(kPayloadUrl, full("bad?"));
  gate().on_check([](const auto& found) { EXPECT_FALSE(std::filesystem::exists(found)); });

  expect_status(stage(), StageStatus::waiting_backoff);
  EXPECT_FALSE(std::filesystem::exists(final_path()));
  EXPECT_FALSE(std::filesystem::exists(part_path()));
  EXPECT_EQ(gate().attempts(), std::vector{PayloadAttempt::initial});

  ASSERT_NO_FATAL_FAILURE(reopen());
  backoff().record_success();  // An unrelated successful poll cannot release the refetch.
  expect_status(stage(), StageStatus::waiting_backoff);
  EXPECT_EQ(requests().size(), 3U);

  clock().advance(60s);
  const auto rejected = stage();
  expect_status(rejected, StageStatus::rejected);
  ASSERT_TRUE(rejected);
  EXPECT_EQ(rejected.value().rejection, ResultCode::rejected_hash);
  EXPECT_EQ(rejected.value().path, "model.bin");
  EXPECT_EQ(requests().size(), 4U);
  expect_range(std::nullopt);
  EXPECT_EQ(gate().attempts(),
            (std::vector{PayloadAttempt::initial, PayloadAttempt::clean_refetch}));
  EXPECT_FALSE(std::filesystem::exists(version_path()));
}

TEST_F(DownloadTest, InterruptedCleanRefetchResumesWithinTheSameHashAttempt) {
  manifest_pair();
  serve(kPayloadUrl, full("bad!"));
  expect_status(stage(), StageStatus::waiting_backoff);

  clock().advance(60s);
  auto reply = full("abcd");
  reply.cut_after = 2;
  serve(kPayloadUrl, std::move(reply));
  expect_error(stage(), Errc::network_failed);
  expect_range(std::nullopt);
  EXPECT_EQ(gate().attempts(), std::vector{PayloadAttempt::initial});

  ASSERT_NO_FATAL_FAILURE(reopen());
  clock().advance(60s);
  serve(kPayloadUrl, partial(2, 4, "cd"));
  expect_status(stage(), StageStatus::staged);
  expect_range(2, std::string{kStrongTag});
  EXPECT_EQ(gate().attempts(),
            (std::vector{PayloadAttempt::initial, PayloadAttempt::clean_refetch}));
  EXPECT_EQ(contents(final_path()), "abcd");
}

TEST_F(DownloadTest, CompletedButTooShortSignedBodyIsAHashAttempt) {
  gate().signed_size(4);
  manifest_pair();
  serve(kPayloadUrl, full("ab"));
  expect_status(stage(), StageStatus::waiting_backoff);
  EXPECT_EQ(gate().attempts(), std::vector{PayloadAttempt::initial});
  EXPECT_FALSE(std::filesystem::exists(final_path()));

  clock().advance(60s);
  serve(kPayloadUrl, full("abcd"));
  expect_status(stage(), StageStatus::staged);
  expect_range(std::nullopt);
  EXPECT_EQ(gate().attempts(),
            (std::vector{PayloadAttempt::initial, PayloadAttempt::clean_refetch}));
}

TEST_F(DownloadTest, SignedZeroMismatchMakesAnUnconditionalRefetch) {
  // A zero-byte candidate still has to match the signed digest.
  gate().signed_size(0);
  manifest_pair();
  expect_status(stage(), StageStatus::waiting_backoff);
  EXPECT_EQ(requests().size(), 2U);

  clock().advance(60s);
  serve(kPayloadUrl, full(""));
  expect_status(stage(), StageStatus::rejected);
  EXPECT_EQ(requests().size(), 3U);
  expect_range(std::nullopt);
  EXPECT_EQ(gate().attempts(),
            (std::vector{PayloadAttempt::initial, PayloadAttempt::clean_refetch}));
}

TEST_F(DownloadTest, LocalReadFailureKeepsTheCompletedCandidateAndTheOriginalAttempt) {
  gate().read_failure(true);
  manifest_pair();
  serve(kPayloadUrl, full("abcd"));
  expect_error(stage(), Errc::io_failed);
  EXPECT_FALSE(std::filesystem::exists(final_path()));
  EXPECT_EQ(contents(part_path()), "abcd");

  ASSERT_NO_FATAL_FAILURE(reopen());
  gate().read_failure(false);
  clock().advance(60s);
  expect_status(stage(), StageStatus::staged);
  EXPECT_EQ(requests().size(), 3U);
  EXPECT_EQ(gate().attempts(), (std::vector{PayloadAttempt::initial, PayloadAttempt::initial}));
}

// GoogleTest assertion macros inflate the measured complexity.
// NOLINTNEXTLINE(readability-function-cognitive-complexity)
TEST_F(DownloadTest, PublicationFailureRecoversCompletedUnknownSizeCandidate) {
  if (::geteuid() == 0) {
    GTEST_SKIP() << "directory permissions cannot prevent publication for root";
  }
  gate().on_check(
      [](const auto& final) { EXPECT_EQ(::chmod(final.parent_path().c_str(), 0500), 0); });
  manifest_pair();
  serve(kPayloadUrl, full("abcd"));
  const auto failed = stage();
  ASSERT_EQ(::chmod(final_path().parent_path().c_str(), 0755), 0);
  expect_error(failed, Errc::io_failed);
  EXPECT_FALSE(std::filesystem::exists(final_path()));
  EXPECT_EQ(contents(part_path()), "abcd");

  ASSERT_NO_FATAL_FAILURE(reopen());
  gate().on_check({});
  clock().advance(60s);
  expect_status(stage(), StageStatus::staged);
  EXPECT_EQ(requests().size(), 3U);
  EXPECT_EQ(contents(final_path()), "abcd");
}

// GoogleTest assertion macros inflate the measured complexity.
// NOLINTNEXTLINE(readability-function-cognitive-complexity)
TEST_F(DownloadTest, RefetchCleanupMustCompleteBeforeRefetchAfterReopen) {
  if (::geteuid() == 0) {
    GTEST_SKIP() << "directory permissions cannot prevent deletion for root";
  }
  gate().on_check(
      [](const auto& final) { EXPECT_EQ(::chmod(final.parent_path().c_str(), 0500), 0); });
  manifest_pair();
  serve(kPayloadUrl, full("bad!"));
  const auto failed = stage();
  ASSERT_EQ(::chmod(final_path().parent_path().c_str(), 0755), 0);
  expect_error(failed, Errc::io_failed);
  EXPECT_FALSE(std::filesystem::exists(final_path()));

  ASSERT_NO_FATAL_FAILURE(reopen());
  gate().on_check({});
  expect_status(stage(), StageStatus::waiting_backoff);
  EXPECT_EQ(requests().size(), 3U);

  clock().advance(60s);
  serve(kPayloadUrl, full("abcd"));
  expect_status(stage(), StageStatus::staged);
  expect_range(std::nullopt);
  EXPECT_EQ(gate().attempts(),
            (std::vector{PayloadAttempt::initial, PayloadAttempt::clean_refetch}));
}

enum class MissingFile : std::uint8_t { manifest, signature, payload, refetch, bundle };

struct UnavailableCase {
  MissingFile file;
  int status;
};

class UnavailableTest : public DownloadTest, public testing::WithParamInterface<UnavailableCase> {
 protected:
  [[nodiscard]] Expected<StageOutcome> stage_missing(UnavailableCase test_case) {
    const auto reply = error_reply(test_case.status);
    if (test_case.file == MissingFile::bundle) {
      serve(kBundleUrl, reply);
      return image();
    }
    if (test_case.file == MissingFile::manifest) {
      serve(kManifestUrl, reply);
      return stage();
    }
    if (test_case.file == MissingFile::signature) {
      serve(kManifestUrl, full(fixture("model_2.2.0/manifest.json")));
      serve(kSignatureUrl, reply);
      return stage();
    }
    manifest_pair();
    if (test_case.file == MissingFile::refetch) {
      serve(kPayloadUrl, full("bad!"));
      expect_status(stage(), StageStatus::waiting_backoff);
      clock().advance(60s);
    }
    serve(kPayloadUrl, reply);
    return stage();
  }
};

state::StateDocument record_result(const state::StateDocument& doc, const TerminalDownload& event) {
  auto next = doc;
  next.unacknowledged_results.push_back({
      .id = next.next_result_id++,
      .channel = event.version.channel,
      .artifact_id = event.version.artifact_id,
      .version = event.version.version,
      .code = event.code,
      .detail = std::nullopt,
  });
  return next;
}

// GoogleTest assertion macros inflate the measured complexity.
// NOLINTNEXTLINE(readability-function-cognitive-complexity)
TEST_P(UnavailableTest, EndsTheAttemptAndRecoversOneResultWithoutBlocklisting) {
  const auto test_case = GetParam();
  const auto failed = stage_missing(test_case);
  expect_status(failed, StageStatus::rejected);
  ASSERT_TRUE(failed);
  EXPECT_EQ(failed.value().rejection, ResultCode::rejected_unavailable);
  const auto calls = requests().size();

  const bool is_bundle = test_case.file == MissingFile::bundle;
  const std::string_view channel = is_bundle ? "image" : "model";
  const auto dir =
      is_bundle ? version_path().parent_path().parent_path() / "image" / "4.1.0" : version_path();
  EXPECT_FALSE(std::filesystem::exists(dir));

  ASSERT_NO_FATAL_FAILURE(reopen());
  const auto recovered = downloader().recover_terminal(channel);
  ASSERT_TRUE(recovered);
  const auto& event = recovered.value();
  if (!event) {
    FAIL() << "terminal result is missing";
  }
  const auto& terminal = *event;
  EXPECT_EQ(terminal.code, ResultCode::rejected_unavailable);
  EXPECT_TRUE(terminal.path.empty());
  EXPECT_EQ(requests().size(), calls);

  int committed = 0;
  const auto commit = [&committed](const state::StateDocument& doc, const TerminalDownload& item) {
    ++committed;
    return record_result(doc, item);
  };

  EXPECT_TRUE(downloader().accept_terminal(terminal, commit));
  EXPECT_TRUE(downloader().accept_terminal(terminal, commit));
  EXPECT_EQ(committed, 1);
  EXPECT_TRUE(state_store().document().blocklist.empty());
  ASSERT_EQ(state_store().document().unacknowledged_results.size(), 1U);
  EXPECT_FALSE(state_store().document().unacknowledged_results.front().detail);
}

INSTANTIATE_TEST_SUITE_P(RequestKinds, UnavailableTest,
                         testing::Values(UnavailableCase{MissingFile::manifest, 404},
                                         UnavailableCase{MissingFile::manifest, 410},
                                         UnavailableCase{MissingFile::signature, 404},
                                         UnavailableCase{MissingFile::signature, 410},
                                         UnavailableCase{MissingFile::payload, 404},
                                         UnavailableCase{MissingFile::payload, 410},
                                         UnavailableCase{MissingFile::refetch, 404},
                                         UnavailableCase{MissingFile::refetch, 410},
                                         UnavailableCase{MissingFile::bundle, 404},
                                         UnavailableCase{MissingFile::bundle, 410}));

// GoogleTest assertion macros inflate the measured complexity.
// NOLINTNEXTLINE(readability-function-cognitive-complexity)
TEST_F(DownloadTest, TerminalCleanupRetriesWithoutAnotherGet) {
  if (::geteuid() == 0) {
    GTEST_SKIP() << "directory permissions cannot prevent cleanup for root";
  }
  manifest_pair();
  auto reply = error_reply(404);
  reply.before_head = [this] { EXPECT_EQ(::chmod(version_path().c_str(), 0500), 0); };
  serve(kPayloadUrl, std::move(reply));
  const auto failed = stage();
  ASSERT_EQ(::chmod(version_path().c_str(), 0755), 0);
  expect_error(failed, Errc::io_failed);
  EXPECT_TRUE(std::filesystem::exists(version_path()));

  ASSERT_NO_FATAL_FAILURE(reopen());
  const auto recovered = downloader().recover_terminal("model");
  ASSERT_TRUE(recovered);
  const auto& event = recovered.value();
  if (!event) {
    FAIL() << "terminal result is missing";
  }
  EXPECT_EQ(event->code, ResultCode::rejected_unavailable);
  EXPECT_FALSE(std::filesystem::exists(version_path()));
  EXPECT_EQ(requests().size(), 3U);
}

// GoogleTest assertion macros inflate the measured complexity.
// NOLINTNEXTLINE(readability-function-cognitive-complexity)
TEST_F(DownloadTest, StaleTerminalReplayAfterAcknowledgementKeepsNewOutcomePending) {
  manifest_pair();
  serve(kPayloadUrl, error_reply(404));
  expect_status(stage(), StageStatus::rejected);

  const auto first = downloader().recover_terminal("model");
  ASSERT_TRUE(first);
  const auto& event = first.value();
  if (!event) {
    FAIL() << "terminal result is missing";
  }
  const auto failed_commit = downloader().accept_terminal(
      *event, [](const auto&, const auto&) -> Expected<state::StateDocument> {
        return make_error(Errc::io_failed, "simulated result commit failure");
      });
  ASSERT_FALSE(failed_commit);
  EXPECT_TRUE(state_store().document().unacknowledged_results.empty());

  ASSERT_NO_FATAL_FAILURE(reopen());
  ASSERT_TRUE(downloader().accept_terminal(*event, record_result));
  ASSERT_TRUE(state_store().update([](const state::StateDocument& doc) {
    auto next = doc;
    next.acknowledged_result_id = next.next_result_id - 1;
    next.unacknowledged_results.clear();
    return next;
  }));

  target().artifact_id = "next-artifact";
  manifest_pair();
  serve(kPayloadUrl, error_reply(410));
  expect_status(stage(), StageStatus::rejected);
  ASSERT_NO_FATAL_FAILURE(reopen());
  EXPECT_TRUE(downloader().accept_terminal(*event, record_result));
  EXPECT_TRUE(state_store().document().unacknowledged_results.empty());

  const auto second = downloader().recover_terminal("model");
  ASSERT_TRUE(second);
  const auto& next_event = second.value();
  if (!next_event) {
    FAIL() << "new terminal result is missing";
  }
  EXPECT_NE(event->revision, next_event->revision);
  EXPECT_EQ(next_event->version.artifact_id, "next-artifact");
}

TEST_F(DownloadTest, RetriesFailedTerminalJournalWriteWithoutRefetchingOrMisattributing) {
  ASSERT_NO_FATAL_FAILURE(manifest_pair());
  auto reply = error_reply(410);
  const auto temp = state_path().string() + ".tmp";
  reply.before_head = [&] { EXPECT_TRUE(std::filesystem::create_directory(temp)); };
  serve(kPayloadUrl, std::move(reply));

  expect_error(stage(), Errc::io_failed);
  ASSERT_EQ(requests().size(), 3U);
  ASSERT_TRUE(std::filesystem::remove(temp));
  clock().advance(10s);
  const auto original = target().artifact_id;
  target().artifact_id = "replacement";
  const auto result = stage();
  expect_status(result, StageStatus::pending_terminal);
  EXPECT_FALSE(result.value().rejection);
  EXPECT_EQ(requests().size(), 3U);
  const auto terminal = downloader().recover_terminal("model");
  ASSERT_TRUE(terminal);
  const auto& pending = terminal.value();
  if (!pending) {
    ADD_FAILURE() << "missing terminal outcome after journal retry";
    return;
  }
  EXPECT_EQ(pending->version.artifact_id, original);
  EXPECT_EQ(pending->code, ResultCode::rejected_unavailable);
  EXPECT_FALSE(std::filesystem::exists(version_path()));
}

TEST_F(DownloadTest, SameVersionReplacementDoesNotReusePreviouslyStagedBytes) {
  interrupted_prefix();
  target().artifact_id = "replacement-artifact";
  manifest_pair();
  serve(kPayloadUrl, full("abcd"));
  expect_status(stage(), StageStatus::staged);
  EXPECT_EQ(requests().size(), 6U);
  expect_range(std::nullopt);
  EXPECT_EQ(contents(final_path()), "abcd");
}

TEST_F(DownloadTest, RejectsBadExplicitTargetUrlsBeforeAnyRequestOrResult) {
  target().signature_url = "https://outside.example.com/api/edge/v1/files/signature";
  expect_error(stage(), Errc::invalid_argument);
  EXPECT_TRUE(requests().empty());
  EXPECT_FALSE(std::filesystem::exists(version_path()));
  const auto recovered = downloader().recover_terminal("model");
  ASSERT_TRUE(recovered);
  EXPECT_FALSE(recovered.value());
}

TEST_F(DownloadTest, ConflictingPartNamePreventsAllPayloadRequests) {
  gate().result({
      .rejection = {},
      .files = {{.path = "model.bin", .size = {}}, {.path = "model.bin.part", .size = {}}},
  });
  manifest_pair();
  expect_error(stage(), Errc::invalid_argument);
  EXPECT_EQ(requests().size(), 2U);
  EXPECT_FALSE(std::filesystem::exists(final_path()));
}

TEST_F(DownloadTest, TypedIdentityDenialLatchesAcrossReopenButOrdinary403DoesNot) {
  manifest_pair();
  auto ordinary = error_reply(403);
  ordinary.error = Errc::network_failed;
  serve(kPayloadUrl, std::move(ordinary));
  expect_error(stage(), Errc::network_failed);

  clock().advance(60s);
  auto denied = error_reply(403);
  denied.error = Errc::edge_not_active;
  serve(kPayloadUrl, std::move(denied));
  expect_status(stage(), StageStatus::not_in_service);
  ASSERT_NO_FATAL_FAILURE(reopen());
  expect_status(stage(), StageStatus::not_in_service);
  EXPECT_EQ(requests().size(), 4U);
}

}  // namespace
}  // namespace phm::runtime::download
