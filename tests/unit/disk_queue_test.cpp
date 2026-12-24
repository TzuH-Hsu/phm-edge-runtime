// SPDX-License-Identifier: Apache-2.0
// Behaviour of DiskQueue: order, removal, the span bound, the drop record,
// limits, error results and waking a waiting consumer.
#include <gtest/gtest.h>
#include <sqlite3.h>

#include <barrier>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <future>
#include <ios>
#include <optional>
#include <phm/runtime/queue/disk_queue.hpp>
#include <span>
#include <stop_token>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "disk_queue_support.hpp"

namespace phm::runtime::queue::test {
namespace {

using std::chrono::milliseconds;
using std::chrono::seconds;

// open() takes no default span: a call with the path alone does not compile.
template <typename Path>
concept OpenableWithoutSpan = requires(const Path& path) { DiskQueue::open(path); };
static_assert(!OpenableWithoutSpan<std::filesystem::path>);

// The fixture's members are shared with the TEST_F bodies, as GoogleTest intends.
// NOLINTBEGIN(cppcoreguidelines-non-private-member-variables-in-classes,misc-non-private-member-variables-in-classes)
class DiskQueueTest : public ::testing::Test {
 protected:
  void SetUp() override {
    queue_ = open_queue(dir_.database());
    ASSERT_NE(queue_, nullptr);
    rows_ = load_operations();
    ASSERT_EQ(rows_.size(), 14U);
  }

  void reopen_with_busy_timeout(int busy_timeout_ms) {
    queue_.reset();
    auto queue = DiskQueueAccess::open(dir_.database(), busy_timeout_ms);
    ASSERT_TRUE(queue) << queue.error().sqlite_code << ": " << queue.error().message;
    queue_ = std::move(queue).value();
  }

  [[nodiscard]] std::vector<StoredItem> all_items() const {
    auto items = queue_->peek_batch(100);
    EXPECT_TRUE(items.has_value());
    return items ? items.value() : std::vector<StoredItem>{};
  }

  TempDir dir_;
  std::unique_ptr<DiskQueue> queue_;
  std::vector<OperationRow> rows_;
};
// NOLINTEND(cppcoreguidelines-non-private-member-variables-in-classes,misc-non-private-member-variables-in-classes)

TEST_F(DiskQueueTest, NewQueueIsEmpty) {
  EXPECT_EQ(queue_->watermark().value(), (Watermark{0, 0, std::nullopt}));
  EXPECT_EQ(queue_->drop_record().value(), (DropRecord{false, 0, std::nullopt, std::nullopt}));
  EXPECT_FALSE(queue_->is_full().value());
  EXPECT_EQ(queue_->peek_head().value(), std::nullopt);
  EXPECT_TRUE(queue_->peek_batch(5).value().empty());
}

TEST_F(DiskQueueTest, StatusReportsCapacityAndDropsTogether) {
  const auto empty = queue_->status().value();
  EXPECT_EQ(empty.watermark, Watermark{});
  EXPECT_EQ(empty.drop_record, DropRecord{});

  run_rows(*queue_, rows_, 0, 4);
  const auto at_capacity = queue_->status().value();
  EXPECT_EQ(at_capacity.watermark, queue_->watermark().value());
  EXPECT_FALSE(at_capacity.drop_record.full);

  run_rows(*queue_, rows_, 4, 7);
  const auto full = queue_->status().value();
  EXPECT_EQ(full.watermark, (Watermark{5, 13, at_ms(kT0)}));
  EXPECT_EQ(full.drop_record, (DropRecord{true, 2, at_ms(kT0 + 62'000), at_ms(kT0 + 63'000)}));

  run_rows(*queue_, rows_, 7, 10);
  const auto recovered = queue_->status().value();
  EXPECT_EQ(recovered.watermark, queue_->watermark().value());
  EXPECT_EQ(recovered.drop_record,
            (DropRecord{false, 2, at_ms(kT0 + 62'000), at_ms(kT0 + 63'000)}));
}

// NOLINTNEXTLINE(readability-function-cognitive-complexity)
TEST_F(DiskQueueTest, WritesSucceedWhileStatusIsReadContinuously) {
  constexpr std::int64_t kCycles = 200;
  const auto anchor = queue_->enqueue(new_item("anchor", kT0 + 61'000, hex_bytes("01")));
  ASSERT_TRUE(anchor) << anchor.error().sqlite_code << ": " << anchor.error().message;
  ASSERT_EQ(anchor.value(), EnqueueOutcome::stored);

  // With the anchor present, each cycle fills the queue and records a drop.
  const auto payload = hex_bytes("0203");
  std::barrier start{2};
  auto writer = std::async(std::launch::async, [&]() -> std::optional<QueueError> {
    start.arrive_and_wait();
    for (std::int64_t i = 0; i < kCycles; ++i) {
      const auto stored = queue_->enqueue(new_item("changing", kT0 + i, payload));
      if (!stored) {
        return stored.error();
      }
      const auto removed = queue_->remove_as_dropped("changing");
      if (!removed) {
        return removed.error();
      }
    }
    return std::nullopt;
  });

  start.arrive_and_wait();
  // Read at least once, and once more after the writer finishes.
  for (bool writer_done = false; !writer_done;) {
    writer_done = writer.wait_for(milliseconds{0}) == std::future_status::ready;
    const auto status = queue_->status();
    ASSERT_TRUE(status) << status.error().sqlite_code << ": " << status.error().message;
  }

  if (const auto error = writer.get(); error.has_value()) {
    FAIL() << error->sqlite_code << ": " << error->message;
  }
}

// GoogleTest assertion macros add branches to the snapshot checks.
// NOLINTNEXTLINE(readability-function-cognitive-complexity)
TEST_F(DiskQueueTest, StatusSeesOnlyCommittedStatesDuringEnqueueAndRemove) {
  const auto payload = hex_bytes("01");
  constexpr auto kAnchorTime = kT0 + 61'000;
  const auto anchor = queue_->enqueue(new_item("anchor", kAnchorTime, payload));
  ASSERT_TRUE(anchor) << anchor.error().sqlite_code << ": " << anchor.error().message;
  ASSERT_EQ(anchor.value(), EnqueueOutcome::stored);

  const auto observe_write = [this](auto write, auto expected_outcome, const QueueStatus& before,
                                    const QueueStatus& after) {
    // Let one commit race each read. Wait for both operations before starting
    // the next round so a stream of commits cannot contend with the same read.
    std::barrier start{2};
    auto writer = std::async(std::launch::async, [&] {
      start.arrive_and_wait();
      return write();
    });
    start.arrive_and_wait();
    const auto status = queue_->status();
    const auto outcome = writer.get();

    ASSERT_TRUE(outcome) << "write: " << outcome.error().sqlite_code << ": "
                         << outcome.error().message;
    ASSERT_EQ(outcome.value(), expected_outcome);
    ASSERT_TRUE(status) << "status: " << status.error().sqlite_code << ": "
                        << status.error().message;
    const auto& snapshot = status.value();
    const bool is_before =
        snapshot.watermark == before.watermark && snapshot.drop_record == before.drop_record;
    const bool is_after =
        snapshot.watermark == after.watermark && snapshot.drop_record == after.drop_record;
    EXPECT_TRUE(is_before || is_after)
        << "item_count=" << snapshot.watermark.item_count
        << ", payload_bytes=" << snapshot.watermark.payload_bytes << ", full=" << std::boolalpha
        << snapshot.drop_record.full << ", dropped_total=" << snapshot.drop_record.dropped_total;
  };

  const auto changing_payload = hex_bytes("0203");
  constexpr std::int64_t kCycles = 200;
  const Watermark anchor_only{.item_count = 1, .payload_bytes = 1, .oldest = at_ms(kAnchorTime)};
  for (std::int64_t i = 0; i < kCycles; ++i) {
    SCOPED_TRACE(i);
    const auto previous_drop = i == 0 ? std::nullopt : std::optional{at_ms(kT0 + i - 1)};
    const auto dropped_at = at_ms(kT0 + i);
    const QueueStatus before{.watermark = anchor_only,
                             .drop_record = {.full = false,
                                             .dropped_total = i,
                                             .dropped_from = previous_drop,
                                             .dropped_to = previous_drop}};
    const QueueStatus full{.watermark = {.item_count = 2, .payload_bytes = 3, .oldest = dropped_at},
                           .drop_record = {.full = true,
                                           .dropped_total = i,
                                           .dropped_from = previous_drop,
                                           .dropped_to = previous_drop}};
    const QueueStatus after{.watermark = anchor_only,
                            .drop_record = {.full = false,
                                            .dropped_total = i + 1,
                                            .dropped_from = dropped_at,
                                            .dropped_to = dropped_at}};
    ASSERT_NO_FATAL_FAILURE(observe_write(
        [&] { return queue_->enqueue(new_item("changing", kT0 + i, changing_payload)); },
        EnqueueOutcome::stored, before, full));
    ASSERT_NO_FATAL_FAILURE(observe_write([&] { return queue_->remove_as_dropped("changing"); },
                                          RemoveOutcome::removed, full, after));
  }

  const auto status = queue_->status();
  ASSERT_TRUE(status) << status.error().sqlite_code << ": " << status.error().message;
  EXPECT_EQ(status.value().watermark, anchor_only);
  EXPECT_EQ(status.value().drop_record,
            (DropRecord{false, kCycles, at_ms(kT0 + kCycles - 1), at_ms(kT0 + kCycles - 1)}));
}

TEST_F(DiskQueueTest, FixtureRowsGiveTheExpectedResults) {
  run_rows(*queue_, rows_, 0, rows_.size());
}

TEST_F(DiskQueueTest, ItemsAreReadInWriteOrderAndReadingRemovesNothing) {
  run_rows(*queue_, rows_, 0, 5);
  EXPECT_EQ(queue_->watermark().value(), (Watermark{5, 13, at_ms(kT0)}));
  EXPECT_EQ(queue_->peek_head().value(), stored_item("item-0001", kT0, "00"));
  const std::vector<StoredItem> expected{
      stored_item("item-0001", kT0, "00"),
      stored_item("item-0002", kT0 + 30'000, "0001ff00"),
      stored_item("item-0003", std::nullopt, ""),
      stored_item("item-0004", kT0 + 60'000, "7b2276223a317d"),
      stored_item("item-0005", kT0 + 61'000, "ff"),
  };
  EXPECT_EQ(queue_->peek_batch(10).value(), expected);
  // Reading again returns the same items: nothing was removed.
  EXPECT_EQ(queue_->peek_batch(10).value(), expected);
  EXPECT_EQ(queue_->watermark().value().item_count, 5);
}

TEST_F(DiskQueueTest, BatchReadReturnsAtMostNItemsFromTheHead) {
  run_rows(*queue_, rows_, 0, 5);
  EXPECT_EQ(keys_of(queue_->peek_batch(2).value()),
            (std::vector<std::string>{"item-0001", "item-0002"}));
  EXPECT_EQ(queue_->peek_batch(10).value().size(), 5U);
  const auto zero = queue_->peek_batch(0);
  ASSERT_FALSE(zero.has_value());
  EXPECT_EQ(zero.error().code, QueueErrc::invalid_argument);
}

TEST_F(DiskQueueTest, BatchOfOneOnAQueueOfOne) {
  const auto payload = hex_bytes("01");
  ASSERT_EQ(queue_->enqueue(new_item("item-0001", kT0, payload)).value(), EnqueueOutcome::stored);
  EXPECT_EQ(queue_->peek_batch(1).value(),
            (std::vector<StoredItem>{stored_item("item-0001", kT0, "01")}));
}

TEST_F(DiskQueueTest, OnlyTheDeletedItemDisappears) {
  run_rows(*queue_, rows_, 0, 5);
  ASSERT_EQ(queue_->remove("item-0003").value(), RemoveOutcome::removed);
  EXPECT_EQ(keys_of(all_items()),
            (std::vector<std::string>{"item-0001", "item-0002", "item-0004", "item-0005"}));
}

TEST_F(DiskQueueTest, SpanEqualToTheBoundIsNotFull) {
  run_rows(*queue_, rows_, 0, 4);  // T0 .. T0+60 s: exactly the span
  EXPECT_FALSE(queue_->is_full().value());
  run_rows(*queue_, rows_, 4, 5);  // row 5 is stored and widens the span to 61 s
  EXPECT_TRUE(queue_->is_full().value());
}

TEST_F(DiskQueueTest, FullQueueRefusesNonExemptItemsAndKeepsTheStoredOnes) {
  run_rows(*queue_, rows_, 0, 5);
  const auto before = all_items();
  run_rows(*queue_, rows_, 5, 7);  // rows 6 and 7: rejected_full
  EXPECT_EQ(all_items(), before);
  EXPECT_EQ(queue_->drop_record().value(),
            (DropRecord{true, 2, at_ms(kT0 + 62'000), at_ms(kT0 + 63'000)}));
  run_rows(*queue_, rows_, 7, 8);  // row 8: an exempt item is stored while full
  EXPECT_EQ(all_items().size(), 6U);
  EXPECT_EQ(queue_->drop_record().value().dropped_total, 2);
}

TEST_F(DiskQueueTest, DuplicateKeyWhileFullIsAlreadyStoredAndNotADrop) {
  run_rows(*queue_, rows_, 0, 9);  // row 9: item-0002 again
  const auto items = all_items();
  ASSERT_GE(items.size(), 2U);
  EXPECT_EQ(items.at(1), stored_item("item-0002", kT0 + 30'000, "0001ff00"));
  EXPECT_EQ(queue_->drop_record().value().dropped_total, 2);
}

TEST_F(DiskQueueTest, EndStateMatchesTheFixture) {
  run_rows(*queue_, rows_, 0, rows_.size());
  EXPECT_EQ(keys_of(all_items()), (std::vector<std::string>{"item-0002", "item-0003", "item-0005",
                                                            "item-0008", "item-0009"}));
  EXPECT_EQ(queue_->watermark().value(), (Watermark{5, 10, at_ms(kT0 + 30'000)}));
  EXPECT_EQ(queue_->drop_record().value(),
            (DropRecord{false, 3, at_ms(kT0 + 60'000), at_ms(kT0 + 60'000)}));
}

TEST_F(DiskQueueTest, StoringAnExemptItemDoesNotEndTheDropPeriod) {
  run_rows(*queue_, rows_, 0, 7);  // a period T0+62 s .. T0+63 s is open
  const auto exempt = hex_bytes("aa");
  ASSERT_EQ(queue_->enqueue(new_item("item-0100", std::nullopt, exempt)).value(),
            EnqueueOutcome::stored);
  // The next refusal extends the open period instead of starting a new one.
  const auto payload = hex_bytes("bb");
  ASSERT_EQ(queue_->enqueue(new_item("item-0101", kT0 + 64'000, payload)).value(),
            EnqueueOutcome::rejected_full);
  EXPECT_EQ(queue_->drop_record().value(),
            (DropRecord{true, 3, at_ms(kT0 + 62'000), at_ms(kT0 + 64'000)}));
}

TEST_F(DiskQueueTest, RemoveAsDroppedOnAnExemptItemChangesNothing) {
  run_rows(*queue_, rows_, 0, 3);
  const auto before = all_items();
  const auto result = queue_->remove_as_dropped("item-0003");
  ASSERT_FALSE(result.has_value());
  EXPECT_EQ(result.error().code, QueueErrc::exempt_not_droppable);
  EXPECT_EQ(all_items(), before);
  EXPECT_EQ(queue_->drop_record().value().dropped_total, 0);
}

TEST_F(DiskQueueTest, RemovingItemsCanEndTheFullState) {
  run_rows(*queue_, rows_, 0, 5);
  ASSERT_TRUE(queue_->is_full().value());
  ASSERT_EQ(queue_->remove("item-0001").value(), RemoveOutcome::removed);
  EXPECT_FALSE(queue_->is_full().value());
}

// GoogleTest's assertion macros count as branches; the test itself is linear.
// NOLINTNEXTLINE(readability-function-cognitive-complexity)
TEST_F(DiskQueueTest, ArbitraryBytesRoundTripUnchanged) {
  std::vector<std::byte> every_value;
  for (int b = 0; b <= 0xff; ++b) {
    every_value.push_back(static_cast<std::byte>(b));
  }
  const auto zeros = hex_bytes("000000ff00");
  const std::vector<std::byte> empty;
  ASSERT_EQ(queue_->enqueue(new_item("bytes-all", kT0, every_value)).value(),
            EnqueueOutcome::stored);
  ASSERT_EQ(queue_->enqueue(new_item("bytes-zero", kT0, zeros)).value(), EnqueueOutcome::stored);
  ASSERT_EQ(queue_->enqueue(new_item("bytes-empty", std::nullopt, empty)).value(),
            EnqueueOutcome::stored);
  const auto items = all_items();
  ASSERT_EQ(items.size(), 3U);
  EXPECT_EQ(items.at(0).payload, every_value);
  EXPECT_EQ(items.at(1).payload, zeros);
  EXPECT_TRUE(items.at(2).payload.empty());
  EXPECT_EQ(queue_->watermark().value().payload_bytes, 256 + 5);
}

TEST_F(DiskQueueTest, KeyLimits) {
  const auto payload = hex_bytes("01");
  const std::string longest(kMaxKeyBytes, 'k');
  const std::string too_long(kMaxKeyBytes + 1, 'k');
  EXPECT_EQ(queue_->enqueue(new_item(longest, kT0, payload)).value(), EnqueueOutcome::stored);
  EXPECT_EQ(queue_->enqueue(new_item(too_long, kT0, payload)).error().code,
            QueueErrc::invalid_argument);
  EXPECT_EQ(queue_->enqueue(new_item("", kT0, payload)).error().code, QueueErrc::invalid_argument);
  EXPECT_EQ(queue_->remove("").error().code, QueueErrc::invalid_argument);
  EXPECT_EQ(queue_->remove_as_dropped(too_long).error().code, QueueErrc::invalid_argument);
  EXPECT_EQ(all_items().size(), 1U);
}

// kMaxPayloadBytes is checked against a real row: the longest key with the
// largest payload is written, one byte more is refused before any write.
// Needs about 2 GB of memory and 1 GB of disk.
// NOLINTNEXTLINE(readability-function-cognitive-complexity)
TEST_F(DiskQueueTest, LargestPayloadIsWritableAndOneByteMoreIsInvalid) {
  const std::vector<std::byte> payload(kMaxPayloadBytes + 1, std::byte{0x5a});
  const std::span<const std::byte> largest{payload.data(), kMaxPayloadBytes};
  const std::string key(kMaxKeyBytes, 'k');
  const std::string other_key(kMaxKeyBytes, 'o');
  const auto stored =
      queue_->enqueue(NewItem{.key = key, .timestamp = at_ms(kT0), .payload = largest});
  ASSERT_TRUE(stored.has_value()) << stored.error().message;
  EXPECT_EQ(stored.value(), EnqueueOutcome::stored);
  const auto too_large =
      queue_->enqueue(NewItem{.key = other_key, .timestamp = at_ms(kT0), .payload = payload});
  ASSERT_FALSE(too_large.has_value());
  EXPECT_EQ(too_large.error().code, QueueErrc::invalid_argument);
  const auto depth = queue_->watermark().value();
  EXPECT_EQ(depth.item_count, 1);
  EXPECT_EQ(depth.payload_bytes, static_cast<std::int64_t>(kMaxPayloadBytes));
}

TEST_F(DiskQueueTest, KeysAreComparedByteForByte) {
  const auto payload = hex_bytes("01");
  const std::string with_zero{"key\0a", 5};
  const std::string other_zero{"key\0b", 5};
  EXPECT_EQ(queue_->enqueue(new_item(with_zero, kT0, payload)).value(), EnqueueOutcome::stored);
  EXPECT_EQ(queue_->enqueue(new_item(other_zero, kT0, payload)).value(), EnqueueOutcome::stored);
  EXPECT_EQ(queue_->enqueue(new_item("key", kT0, payload)).value(), EnqueueOutcome::stored);
  EXPECT_EQ(keys_of(all_items()), (std::vector<std::string>{with_zero, other_zero, "key"}));
}

TEST_F(DiskQueueTest, ARemovedKeyCanBeUsedAgainAndGoesToTheTail) {
  const auto payload = hex_bytes("01");
  ASSERT_EQ(queue_->enqueue(new_item("item-0001", kT0, payload)).value(), EnqueueOutcome::stored);
  ASSERT_EQ(queue_->enqueue(new_item("item-0002", kT0, payload)).value(), EnqueueOutcome::stored);
  ASSERT_EQ(queue_->remove("item-0001").value(), RemoveOutcome::removed);
  ASSERT_EQ(queue_->enqueue(new_item("item-0001", kT0, payload)).value(), EnqueueOutcome::stored);
  EXPECT_EQ(keys_of(all_items()), (std::vector<std::string>{"item-0002", "item-0001"}));
}

TEST_F(DiskQueueTest, EnqueueWaitsForAnotherWriter) {
  constexpr int kLongBusyTimeoutMs = 30'000;
  ASSERT_NO_FATAL_FAILURE(reopen_with_busy_timeout(kLongBusyTimeoutMs));
  const RawConnection other(dir_.database());
  other.exec("BEGIN IMMEDIATE");

  std::promise<void> started;
  auto writer = std::async(std::launch::async, [this, &started] {
    const auto payload = hex_bytes("01");
    started.set_value();
    return queue_->enqueue(new_item("item-0001", kT0, payload));
  });
  started.get_future().wait();
  EXPECT_EQ(writer.wait_for(milliseconds{50}), std::future_status::timeout);
  other.exec("ROLLBACK");

  const auto result = writer.get();
  ASSERT_TRUE(result) << result.error().sqlite_code << ": " << result.error().message;
  EXPECT_EQ(result.value(), EnqueueOutcome::stored);
  EXPECT_EQ(keys_of(all_items()), (std::vector<std::string>{"item-0001"}));
}

// GoogleTest's assertion macros count as branches; the test itself is linear.
// NOLINTNEXTLINE(readability-function-cognitive-complexity)
TEST_F(DiskQueueTest, LockedDatabaseIsWriteFailedNotRejectedFull) {
  ASSERT_NO_FATAL_FAILURE(reopen_with_busy_timeout(kShortBusyTimeoutMs));
  const auto payload = hex_bytes("01");
  // Make the queue full first, so a wrong answer would be rejected_full.
  ASSERT_EQ(queue_->enqueue(new_item("item-0001", kT0, payload)).value(), EnqueueOutcome::stored);
  ASSERT_EQ(queue_->enqueue(new_item("item-0002", kT0 + 61'000, payload)).value(),
            EnqueueOutcome::stored);
  ASSERT_TRUE(queue_->is_full().value());
  const auto before = all_items();
  {
    const RawConnection other(dir_.database());
    other.exec("BEGIN EXCLUSIVE");
    const auto start = std::chrono::steady_clock::now();
    const auto result = queue_->enqueue(new_item("item-0100", kT0, payload));
    // Allow for timer granularity when checking that the busy handler waited.
    EXPECT_GE(std::chrono::steady_clock::now() - start, milliseconds{kShortBusyTimeoutMs - 10});
    ASSERT_FALSE(result.has_value());
    EXPECT_EQ(result.error().code, QueueErrc::write_failed);
    EXPECT_EQ(result.error().sqlite_code, SQLITE_BUSY);
    EXPECT_EQ(result.error().message, sqlite3_errstr(SQLITE_BUSY));
    const auto removed = queue_->remove("item-0001");
    ASSERT_FALSE(removed.has_value());
    EXPECT_EQ(removed.error().code, QueueErrc::write_failed);
    // Reads do not wait for the other connection's write transaction.
    EXPECT_EQ(all_items(), before);
    other.exec("ROLLBACK");
  }
  EXPECT_EQ(queue_->drop_record().value().dropped_total, 0);
  EXPECT_EQ(all_items(), before);
}

TEST(DiskQueueOpen, SpanOfZeroOrLessIsInvalidAndCreatesNoFile) {
  const TempDir dir;
  for (const seconds span : {seconds{0}, seconds{-1}}) {
    const auto queue = DiskQueue::open(dir.database(), span);
    ASSERT_FALSE(queue.has_value());
    EXPECT_EQ(queue.error().code, QueueErrc::invalid_argument);
    EXPECT_FALSE(std::filesystem::exists(dir.database()));
  }
}

TEST(DiskQueueOpen, FileThatIsNotADatabaseIsOpenFailed) {
  const TempDir dir;
  {
    std::ofstream out(dir.database(), std::ios::binary);
    out << "this is not a database\n";
  }
  const auto queue = DiskQueue::open(dir.database(), kSpan);
  ASSERT_FALSE(queue.has_value());
  EXPECT_EQ(queue.error().code, QueueErrc::open_failed);
  EXPECT_EQ(queue.error().sqlite_code, SQLITE_NOTADB);
}

TEST(DiskQueueOpen, MissingDirectoryIsOpenFailed) {
  const TempDir dir;
  const auto queue = DiskQueue::open(dir.path() / "missing" / "queue.db", kSpan);
  ASSERT_FALSE(queue.has_value());
  EXPECT_EQ(queue.error().code, QueueErrc::open_failed);
}

TEST_F(DiskQueueTest, WaitReturnsAtOnceWhenItemsAreStored) {
  const auto payload = hex_bytes("01");
  ASSERT_EQ(queue_->enqueue(new_item("item-0001", kT0, payload)).value(), EnqueueOutcome::stored);
  const std::stop_source never;
  EXPECT_EQ(queue_->wait_for_items(never.get_token(), milliseconds{0}).value(),
            WaitOutcome::items_available);
}

TEST_F(DiskQueueTest, WaitTimesOutOnAnEmptyQueue) {
  const std::stop_source never;
  EXPECT_EQ(queue_->wait_for_items(never.get_token(), milliseconds{20}).value(),
            WaitOutcome::timed_out);
}

TEST_F(DiskQueueTest, WaitReturnsWhenStopIsRequested) {
  // request_stop() is not const in every standard library.
  // NOLINTNEXTLINE(misc-const-correctness)
  std::stop_source stop;
  auto waiter = std::async(std::launch::async, [this, token = stop.get_token()] {
    return queue_->wait_for_items(token, std::chrono::hours{1});
  });
  stop.request_stop();
  ASSERT_EQ(waiter.wait_for(seconds{30}), std::future_status::ready);
  EXPECT_EQ(waiter.get().value(), WaitOutcome::stop_requested);
}

TEST_F(DiskQueueTest, WaitingConsumerIsWokenByACommittedWrite) {
  const std::stop_source never;
  std::promise<void> started;
  auto waiter = std::async(std::launch::async, [this, &started, token = never.get_token()] {
    started.set_value();
    return queue_->wait_for_items(token, std::chrono::hours{1});
  });
  started.get_future().wait();
  const auto payload = hex_bytes("01");
  ASSERT_EQ(queue_->enqueue(new_item("item-0001", kT0, payload)).value(), EnqueueOutcome::stored);
  // The timeout is an hour: only the wake-up can make the waiter return in time.
  ASSERT_EQ(waiter.wait_for(seconds{30}), std::future_status::ready);
  EXPECT_EQ(waiter.get().value(), WaitOutcome::items_available);
}

// GoogleTest's assertion macros count as branches.
// NOLINTNEXTLINE(readability-function-cognitive-complexity)
TEST_F(DiskQueueTest, OneWriterAndOneSenderKeepTheOrder) {
  constexpr int kItems = 200;
  std::jthread writer([this] {
    const auto payload = hex_bytes("01");
    for (int i = 0; i < kItems; ++i) {
      const std::string key = "item-" + std::to_string(i);
      ASSERT_EQ(queue_->enqueue(new_item(key, std::nullopt, payload)).value(),
                EnqueueOutcome::stored);
    }
  });
  std::vector<std::string> received;
  const std::stop_source never;
  while (received.size() < static_cast<std::size_t>(kItems)) {
    ASSERT_EQ(queue_->wait_for_items(never.get_token(), seconds{30}).value(),
              WaitOutcome::items_available);
    // Keep the result alive: the loop must not iterate over a temporary's member.
    const auto batch = queue_->peek_batch(16);
    ASSERT_TRUE(batch.has_value());
    for (const auto& item : batch.value()) {
      ASSERT_EQ(queue_->remove(item.key).value(), RemoveOutcome::removed);
      received.push_back(item.key);
    }
  }
  writer.join();
  for (int i = 0; i < kItems; ++i) {
    EXPECT_EQ(received.at(static_cast<std::size_t>(i)), "item-" + std::to_string(i));
  }
  EXPECT_EQ(queue_->watermark().value(), (Watermark{0, 0, std::nullopt}));
}

}  // namespace
}  // namespace phm::runtime::queue::test
