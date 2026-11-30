// SPDX-License-Identifier: Apache-2.0
#include <gtest/gtest.h>
#include <unistd.h>

#include <array>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <optional>
#include <phm/runtime/config/settings.hpp>
#include <phm/runtime/state/state_store.hpp>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>

#include "support/fake_clock.hpp"

namespace phm::runtime::state {
namespace {

using namespace std::chrono_literals;

std::string file_text(const std::filesystem::path& path) {
  std::ifstream file{path};
  EXPECT_TRUE(file) << path;
  return {std::istreambuf_iterator<char>{file}, std::istreambuf_iterator<char>{}};
}

std::string fixture(std::string_view relative) {
  return file_text(std::filesystem::path{PHM_RUNTIME_FIXTURE_DIR} / relative);
}

void write_text(const std::filesystem::path& path, std::string_view text) {
  std::ofstream file{path};
  file << text;
  file.close();
  ASSERT_TRUE(file) << path;
}

enum class WriteStep : std::uint8_t {
  temporary,
  sync_file,
  rename,
  sync_directory,
  before_sync_directory
};

class InterruptedWrite final : public FileOps {
 public:
  explicit InterruptedWrite(WriteStep step) : step_{step} {}

  void arm() { armed_ = true; }

  Expected<std::optional<std::string>> read_file(const std::filesystem::path& path) override {
    return posix_->read_file(path);
  }

  Expected<Done> write_file(const std::filesystem::path& path, std::string_view content) override {
    if (armed_ && step_ == WriteStep::temporary) {
      return fail_at(step_, posix_->write_file(path, content.substr(0, content.size() / 2)));
    }
    return posix_->write_file(path, content);
  }

  Expected<Done> fsync_file(const std::filesystem::path& path) override {
    return fail_at(WriteStep::sync_file, posix_->fsync_file(path));
  }

  Expected<Done> rename_file(const std::filesystem::path& from,
                             const std::filesystem::path& to) override {
    return fail_at(WriteStep::rename, posix_->rename_file(from, to));
  }

  Expected<Done> fsync_directory(const std::filesystem::path& path) override {
    if (armed_ && step_ == WriteStep::before_sync_directory) {
      return fail_at(WriteStep::before_sync_directory, Done{});
    }
    return fail_at(WriteStep::sync_directory, posix_->fsync_directory(path));
  }

  Expected<Done> remove_if_exists(const std::filesystem::path& path) override {
    return posix_->remove_if_exists(path);
  }

 private:
  [[nodiscard]] Expected<Done> fail_at(WriteStep completed, Expected<Done> result) {
    if (result && armed_ && step_ == completed) {
      armed_ = false;
      return make_error(Errc::io_failed, "simulated interruption");
    }
    return result;
  }

  WriteStep step_;
  bool armed_ = false;
  std::unique_ptr<FileOps> posix_{make_posix_file_ops()};
};

class StateStoreTest : public ::testing::Test {
 protected:
  void SetUp() override {
    auto pattern = (std::filesystem::temp_directory_path() / "runtime-state-XXXXXX").string();
    ASSERT_NE(::mkdtemp(pattern.data()), nullptr);
    directory_ = pattern;
    options_.state_file = directory_ / "state.json";
    options_.shipped_versions_file = directory_ / "shipped.json";
    options_.lock_timeout = 1ms;
    options_.channels = {
        {.name = "image", .kind = ChannelKind::image, .root_dir = std::nullopt},
        {.name = "app", .kind = ChannelKind::application, .root_dir = directory_ / "app"},
        {.name = "model", .kind = ChannelKind::model, .root_dir = directory_ / "model"}};
  }

  void TearDown() override {
    std::error_code ignored;
    std::filesystem::remove_all(directory_, ignored);
  }

  [[nodiscard]] auto temp_file() const { return directory_ / "state.json.tmp"; }
  [[nodiscard]] const StateStoreOptions& options() const { return options_; }
  [[nodiscard]] const std::filesystem::path& directory() const { return directory_; }
  [[nodiscard]] test::FakeClock& clock() { return clock_; }

 private:
  StateStoreOptions options_;
  std::filesystem::path directory_;
  test::FakeClock clock_{WallTime{1767225600000ms}};
};

Expected<StateDocument> leave_unchanged(const StateDocument& current) { return current; }

Expected<StateDocument> count_model_failure(const StateDocument& current) {
  auto next = current;
  ++next.channels.at("model").failure_count;
  return next;
}

TEST_F(StateStoreTest, FirstBootCreatesConfirmedRecordsFromShippedVersions) {
  write_text(options().shipped_versions_file, fixture("state/shipped_versions.json"));
  const auto expected = decode_state_document(fixture("state/first_boot_expected.json"));
  ASSERT_TRUE(expected);
  const auto store = StateStore::open(options(), clock());
  ASSERT_TRUE(store);
  EXPECT_EQ(store.value()->document(), expected.value());
  const auto on_disk = decode_state_document(file_text(options().state_file));
  ASSERT_TRUE(on_disk);
  EXPECT_EQ(on_disk.value(), expected.value());
}

TEST_F(StateStoreTest, AddsConfiguredChannelsAndRetainsRemovedChannels) {
  const auto minimal = fixture("state/state_minimal.json");
  const auto original = decode_state_document(minimal);
  ASSERT_TRUE(original);
  write_text(options().state_file, minimal);
  write_text(options().shipped_versions_file, fixture("state/shipped_versions.json"));
  auto changed_options = options();
  changed_options.channels.erase(changed_options.channels.begin() + 1);
  const auto store = StateStore::open(changed_options, clock());
  ASSERT_TRUE(store);
  const auto& doc = store.value()->document();
  EXPECT_EQ(doc.revision, original.value().revision + 1);
  EXPECT_EQ(doc.channels.at("app"), original.value().channels.at("app"));
  EXPECT_EQ(doc.channels.at("image").state, ChannelState::confirmed);
  EXPECT_EQ(doc.channels.at("image").safe, Version::parse("4.0.0"));
  EXPECT_EQ(doc.last_all_safe.at("image"), Version::parse("4.0.0"));
  EXPECT_FALSE(doc.last_all_safe.at("model"));
}

TEST_F(StateStoreTest, ReportsMissingShippedDataAndPreservesDamagedState) {
  const auto no_shipped_file = StateStore::open(options(), clock());
  ASSERT_FALSE(no_shipped_file);
  EXPECT_EQ(no_shipped_file.error().code, Errc::not_found);
  write_text(options().shipped_versions_file,
             R"({"format_version":1,"channels":{"app":null,"image":null}})");
  const auto missing_channel = StateStore::open(options(), clock());
  ASSERT_FALSE(missing_channel);
  EXPECT_EQ(missing_channel.error().code, Errc::parse_failed);
  EXPECT_NE(missing_channel.error().message.find("model"), std::string::npos);
  EXPECT_FALSE(std::filesystem::exists(options().state_file));

  write_text(options().shipped_versions_file, fixture("state/shipped_versions.json"));
  write_text(options().state_file, "{");
  const auto damaged = StateStore::open(options(), clock());
  ASSERT_FALSE(damaged);
  EXPECT_EQ(damaged.error().code, Errc::parse_failed);
  EXPECT_EQ(file_text(options().state_file), "{");
}

// GoogleTest assertion macros inflate the measured complexity.
// NOLINTNEXTLINE(readability-function-cognitive-complexity)
TEST_F(StateStoreTest, NoOpAndRejectedChangesLeaveTheFileUnchanged) {
  const auto contents = fixture("state/state_v1.json");
  write_text(options().state_file, contents);
  const auto store = StateStore::open(options(), clock());
  ASSERT_TRUE(store);
  const auto unchanged = store.value()->update(
      [](const StateDocument& current) -> Expected<StateDocument> { return current; });
  ASSERT_TRUE(unchanged);
  EXPECT_EQ(unchanged.value(), store.value()->document());
  EXPECT_EQ(file_text(options().state_file), contents);
  const auto rejected = store.value()->update([](const StateDocument&) -> Expected<StateDocument> {
    return make_error(Errc::invalid_argument, "rejected change");
  });
  ASSERT_FALSE(rejected);
  EXPECT_EQ(rejected.error().code, Errc::invalid_argument);
  EXPECT_EQ(file_text(options().state_file), contents);
}

TEST_F(StateStoreTest, RejectsUnwritableStateBeforeReplacingTheCommittedFile) {
  const auto contents = fixture("state/state_v1.json");
  write_text(options().state_file, contents);
  const auto store = StateStore::open(options(), clock());
  ASSERT_TRUE(store);
  const auto rejected = store.value()->update([](const StateDocument& current) {
    auto next = current;
    next.next_result_id = 0;
    return next;
  });
  ASSERT_FALSE(rejected);
  EXPECT_EQ(rejected.error().code, Errc::io_failed);
  EXPECT_EQ(file_text(options().state_file), contents);
  EXPECT_FALSE(std::filesystem::exists(temp_file()));
}

// GoogleTest assertion macros inflate the measured complexity.
// NOLINTNEXTLINE(readability-function-cognitive-complexity)
TEST_F(StateStoreTest, UpdateReadsNewRevisionAndKeepsUnknownMembers) {
  write_text(options().state_file, fixture("state/state_future.json"));
  const auto first = StateStore::open(options(), clock());
  const auto second = StateStore::open(options(), clock());
  ASSERT_TRUE(first);
  ASSERT_TRUE(second);
  const auto original = first.value()->document();

  const auto first_write = first.value()->update(count_model_failure);
  ASSERT_TRUE(first_write);
  auto expected = count_model_failure(original).value();
  ++expected.revision;
  expected.written_at = clock().wall_now();
  EXPECT_EQ(first_write.value(), expected);

  clock().advance(1s);
  ++expected.channels.at("image").failure_count;
  ++expected.revision;
  expected.written_at = clock().wall_now();
  const auto second_write = second.value()->update([](const StateDocument& current) {
    auto next = current;
    ++next.channels.at("image").failure_count;
    return next;
  });
  ASSERT_TRUE(second_write);
  EXPECT_EQ(second_write.value(), expected);
  const auto persisted = decode_state_document(file_text(options().state_file));
  ASSERT_TRUE(persisted);
  EXPECT_EQ(persisted.value(), expected);
}

// GoogleTest assertion macros inflate the measured complexity.
// NOLINTNEXTLINE(readability-function-cognitive-complexity)
TEST_F(StateStoreTest, ReopensWithTheOldOrNewDocumentAfterEachInterruptedWriteStep) {
  const auto text = fixture("state/state_v1.json");
  const auto old = decode_state_document(text);
  ASSERT_TRUE(old);
  auto next = count_model_failure(old.value()).value();
  ++next.revision;
  next.written_at = clock().wall_now();
  constexpr std::array steps{WriteStep::temporary, WriteStep::sync_file, WriteStep::rename,
                             WriteStep::sync_directory};
  for (const auto step : steps) {
    SCOPED_TRACE(static_cast<int>(step));
    write_text(options().state_file, text);
    auto ops = std::make_unique<InterruptedWrite>(step);
    auto* interruption = ops.get();
    const auto store = StateStore::open(options(), clock(), std::move(ops));
    ASSERT_TRUE(store);
    interruption->arm();
    const auto interrupted = store.value()->update(count_model_failure);
    ASSERT_FALSE(interrupted);
    EXPECT_EQ(interrupted.error().code, Errc::io_failed);
    const bool before_rename = step == WriteStep::temporary || step == WriteStep::sync_file;
    EXPECT_EQ(std::filesystem::exists(temp_file()), before_rename);
    const auto reopened = StateStore::open(options(), clock());
    ASSERT_TRUE(reopened);
    EXPECT_EQ(reopened.value()->document(), before_rename ? old.value() : next);
    EXPECT_FALSE(std::filesystem::exists(temp_file()));
  }
}

// GoogleTest assertion macros inflate the measured complexity.
// NOLINTNEXTLINE(readability-function-cognitive-complexity)
TEST_F(StateStoreTest, RetrySyncsTheDirectoryWhenTheChangeIsAlreadyVisible) {
  write_text(options().state_file, fixture("state/state_v1.json"));
  auto ops = std::make_unique<InterruptedWrite>(WriteStep::before_sync_directory);
  auto* interruption = ops.get();
  const auto store = StateStore::open(options(), clock(), std::move(ops));
  ASSERT_TRUE(store);

  interruption->arm();
  const auto failed = store.value()->update(count_model_failure);
  ASSERT_FALSE(failed);
  EXPECT_EQ(failed.error().code, Errc::io_failed);
  const auto renamed = file_text(options().state_file);

  interruption->arm();
  const auto retry_failed = store.value()->update(leave_unchanged);
  ASSERT_FALSE(retry_failed);
  EXPECT_EQ(retry_failed.error().code, Errc::io_failed);
  const auto retry = store.value()->update(leave_unchanged);
  ASSERT_TRUE(retry);
  EXPECT_EQ(retry.value().revision, 42U);
  EXPECT_EQ(file_text(options().state_file), renamed);
}

// GoogleTest assertion macros inflate the measured complexity.
// NOLINTNEXTLINE(readability-function-cognitive-complexity)
TEST_F(StateStoreTest, BusyOpenLeavesAnInProgressTemporaryFileAlone) {
  const auto original = fixture("state/state_v1.json");
  write_text(options().state_file, original);
  {
    const auto writer = StateFileLock::acquire(options().state_file, 1ms);
    ASSERT_TRUE(writer);
    write_text(temp_file(), "partial write");
    EXPECT_EXIT(
        {
          const auto opener = StateStore::open(options(), clock());
          ::_exit(!opener && opener.error().code == Errc::busy ? EXIT_SUCCESS : EXIT_FAILURE);
        },
        ::testing::ExitedWithCode(EXIT_SUCCESS), "");
    EXPECT_EQ(file_text(temp_file()), "partial write");
    EXPECT_EQ(file_text(options().state_file), original);
  }
  ASSERT_TRUE(StateStore::open(options(), clock()));
  EXPECT_FALSE(std::filesystem::exists(temp_file()));
  EXPECT_EQ(file_text(options().state_file), original);
}

// GoogleTest assertion macros inflate the measured complexity.
// NOLINTNEXTLINE(readability-function-cognitive-complexity)
TEST_F(StateStoreTest, SettingsRequireBothStorePathsBeforeStartup) {
  const auto valid = fixture("config/valid.json");
  for (const std::string_view key : {"state_file", "shipped_versions_file"}) {
    SCOPED_TRACE(key);
    auto incomplete = valid;
    const auto start = incomplete.find("    \"" + std::string{key} + "\":");
    ASSERT_NE(start, std::string::npos);
    const auto end = incomplete.find('\n', start);
    ASSERT_NE(end, std::string::npos);
    incomplete.erase(start, end - start + 1);
    const auto config_file = directory() / "config.json";
    write_text(config_file, incomplete);
    const auto settings = config::load_update_settings(config_file);
    ASSERT_FALSE(settings);
    EXPECT_EQ(settings.error().code, Errc::config_missing);
    EXPECT_NE(settings.error().message.find("update." + std::string{key}), std::string::npos);
    EXPECT_FALSE(std::filesystem::exists(options().state_file));
  }
}

}  // namespace
}  // namespace phm::runtime::state
