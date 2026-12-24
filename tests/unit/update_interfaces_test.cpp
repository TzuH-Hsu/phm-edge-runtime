// SPDX-License-Identifier: Apache-2.0
#include <gtest/gtest.h>

#include <chrono>
#include <optional>
#include <phm/runtime/update/channel.hpp>
#include <phm/runtime/update/health_check.hpp>
#include <phm/runtime/update/source.hpp>
#include <string>
#include <string_view>
#include <vector>

namespace phm::runtime::update {
namespace {

class FakeSource final : public Source {
 public:
  Expected<TargetAnswer> query_targets(const TargetQuery& /*query*/) override {
    return TargetAnswer{
        .targets = {{.channel = "model",
                     .artifact_id = "art-0043",
                     .name = "example-model",
                     .version = {.major = 2, .minor = 2, .patch = 0},
                     .manifest_url = "https://updates.example.com/a/43/manifest.json",
                     .signature_url = "https://updates.example.com/a/43/manifest.json.sig",
                     .bundle_url = std::nullopt},
                    {.channel = "image",
                     .artifact_id = "art-0050",
                     .name = "example-image",
                     .version = {.major = 4, .minor = 1, .patch = 0},
                     .manifest_url = std::nullopt,
                     .signature_url = std::nullopt,
                     .bundle_url = "https://updates.example.com/a/50/bundle.raucb"}},
        .frozen = {{.channel = "app",
                    .artifact_id = "art-0031",
                    .version = {.major = 1, .minor = 3, .patch = 0}}},
        .timed_out_images = {{.channel = "base",
                              .artifact_id = "art-0049",
                              .version = {.major = 4, .minor = 0, .patch = 0}},
                             {.channel = "base",
                              .artifact_id = "art-0048",
                              .version = {.major = 4, .minor = 0, .patch = 0}}},
        .acknowledged_result_id = 7};
  }
};

class FakeHealthCheck final : public HealthCheck {
 public:
  Expected<health::ProbeData> read_probe() override {
    return health::ProbeData{.format_version = 1,
                             .written_at = WallTime{std::chrono::milliseconds{1'767'226'200'000}}};
  }
};

class FakeChannel final : public Channel {
 public:
  const std::string& name() const override { return name_; }
  ChannelKind kind() const override { return ChannelKind::model; }
  Expected<Done> switch_to(const PackageRef& staged) override {
    calls_.emplace_back("switch_to");
    running_ = staged;
    return Done{};
  }
  Expected<Done> roll_back_to(const PackageRef& safe) override {
    calls_.emplace_back("roll_back_to");
    running_ = safe;
    return Done{};
  }
  Expected<Done> remove(const PackageRef& /*package*/) override {
    calls_.emplace_back("remove");
    return Done{};
  }
  Expected<std::optional<PackageRef>> running_package() const override {
    calls_.emplace_back("running_package");
    return running_;
  }
  const std::vector<std::string_view>& calls() const { return calls_; }

 private:
  std::string name_ = "model";
  std::optional<PackageRef> running_;
  mutable std::vector<std::string_view> calls_;
};

TEST(UpdateInterfaces, ApplicationCanComposeItsOwnImplementations) {
  FakeSource fake_source;
  FakeHealthCheck fake_health;
  FakeChannel fake_channel;
  Source& source = fake_source;
  HealthCheck& health = fake_health;
  Channel& channel = fake_channel;

  const auto targets = source.query_targets({});
  ASSERT_TRUE(targets);
  ASSERT_EQ(targets.value().targets.size(), 2U);
  const auto& target = targets.value().targets.front();
  ASSERT_EQ(target.channel, channel.name());
  EXPECT_EQ(channel.kind(), ChannelKind::model);
  ASSERT_TRUE(channel.switch_to({.name = target.name, .version = target.version}));
  const auto running = channel.running_package();
  ASSERT_TRUE(running);
  EXPECT_EQ(running.value(),
            (PackageRef{.name = "example-model", .version = {.major = 2, .minor = 2, .patch = 0}}));
  const auto probe = health.read_probe();
  ASSERT_TRUE(probe);
  EXPECT_EQ(probe.value().format_version, 1);
  EXPECT_EQ(format_wall_time(probe.value().written_at), "2026-01-01T00:10:00.000Z");
  EXPECT_EQ(fake_channel.calls(), (std::vector<std::string_view>{"switch_to", "running_package"}));
}

}  // namespace
}  // namespace phm::runtime::update
