// SPDX-License-Identifier: Apache-2.0
#include <gtest/gtest.h>

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <system_error>
#include <vector>

#include "phm/runtime/channel/rauc_client.hpp"

namespace phm::runtime::channel {
namespace {

namespace fs = std::filesystem;

std::string read(const fs::path& path) {
  std::ifstream file{path};
  return {std::istreambuf_iterator<char>{file}, std::istreambuf_iterator<char>{}};
}

std::string fixture(const std::string& name) {
  return read(fs::path{PHM_RUNTIME_FIXTURE_DIR} / "rauc" / (name + ".json"));
}

template <typename T>
void expect_error(const Expected<T>& result, Errc code) {
  ASSERT_FALSE(result);
  EXPECT_EQ(result.error().code, code) << result.error().message;
}

// The script reads its answer from the environment of the test process.
// NOLINTBEGIN(concurrency-mt-unsafe) - these tests have one thread.
class RaucCommandClientTest : public ::testing::Test {
 protected:
  void SetUp() override {
    auto pattern = (fs::temp_directory_path() / "rauc-client-XXXXXX").string();
    ASSERT_NE(::mkdtemp(pattern.data()), nullptr);
    directory_ = pattern;
    bundle_ = directory_ / "bundle.raucb";
    std::ofstream{bundle_} << "bundle";
    set("FAKE_LOG", (directory_ / "log").string());
  }

  void TearDown() override {
    for (const auto* name :
         {"FAKE_LOG", "FAKE_STDOUT", "FAKE_STDERR", "FAKE_EXIT", "FAKE_SIGNAL"}) {
      EXPECT_EQ(::unsetenv(name), 0);
    }
    std::error_code error;
    fs::remove_all(directory_, error);
    EXPECT_FALSE(error);
  }

  static void set(const char* name, const std::string& value) {
    ASSERT_EQ(::setenv(name, value.c_str(), 1), 0);
  }

  [[nodiscard]] std::string log() const { return read(directory_ / "log"); }
  [[nodiscard]] const fs::path& bundle() const { return bundle_; }
  [[nodiscard]] RaucCommandClient& client() { return client_; }

  static fs::path program() { return fs::path{PHM_RUNTIME_FIXTURE_DIR} / "rauc/fake-rauc.sh"; }

 private:
  fs::path directory_;
  fs::path bundle_;
  RaucCommandClient client_{program()};
};
// NOLINTEND(concurrency-mt-unsafe)

TEST_F(RaucCommandClientTest, ReadsTheManifestOfABundle) {
  set("FAKE_STDOUT", fixture("info-4.1.0"));
  auto info = client().info(bundle());
  ASSERT_TRUE(info) << info.error().message;
  EXPECT_EQ(info.value(), (verify::BundleManifest{.compatible = "example-image",
                                                  .version = "4.1.0",
                                                  .min_upgrade_from = "4.0.0"}));
  EXPECT_EQ(log(), "info --output-format=json-2 " + bundle().string() + "\n");

  set("FAKE_STDOUT", R"({"update":{"compatible":"example-image","version":"latest"},"meta":{}})");
  info = client().info(bundle());
  ASSERT_TRUE(info) << info.error().message;
  EXPECT_EQ(info.value(), (verify::BundleManifest{.compatible = "example-image",
                                                  .version = "latest",
                                                  .min_upgrade_from = {}}))
      << "the manifest check judges the version";

  // RAUC leaves out a version that the bundle does not have.
  set("FAKE_STDOUT", R"({"update":{"compatible":"example-image"}})");
  info = client().info(bundle());
  ASSERT_TRUE(info) << info.error().message;
  EXPECT_EQ(info.value(),
            (verify::BundleManifest{
                .compatible = "example-image", .version = "", .min_upgrade_from = {}}));
}

// A refused bundle is blocked, so a local fault must not look like one.
TEST_F(RaucCommandClientTest, TellsARefusedBundleFromALocalFault) {
  set("FAKE_EXIT", "1");
  for (const auto* const message :
       {"signature verification failed: certificate verify error (unable to get local issuer "
        "certificate)",
        "signature verification failed: content verify error",
        "Reading bundle: /staging/b.raucb\nInvalid bundle format: Signature size is 0",
        "Invalid bundle format: Signature data is no valid CMS",
        "Failed to load manifest: Missing key 'compatible'"}) {
    SCOPED_TRACE(message);
    set("FAKE_STDERR", std::string{message} + "\n");
    const auto refused = client().info(bundle());
    ASSERT_TRUE(refused) << refused.error().message;
    EXPECT_FALSE(refused.value());
  }

  for (const auto* const message :
       {"", "Unknown output format: 'json-2'.", "No keyring file or directory provided",
        "failed to load CA file '/etc/rauc/keyring.pem' and/or directory '(null)'",
        "Failed to initialize context: Key file does not start with a group",
        "Invalid bundle format: Failed to read signature from bundle: Input/output error",
        "signature verification failed: certificate verify error (certificate is not yet valid)",
        "signature verification failed: certificate verify error (certificate has expired)",
        "signature verification failed: certificate verify error (unable to get certificate CRL)"}) {
    SCOPED_TRACE(message);
    set("FAKE_STDERR", std::string{message} + "\n");
    expect_error(client().info(bundle()), Errc::external_command_failed);
  }
  set("FAKE_EXIT", "127");
  set("FAKE_STDERR", "signature verification failed: content verify error\n");
  expect_error(client().info(bundle()), Errc::external_command_failed);

  expect_error(client().info(bundle().parent_path() / "missing.raucb"), Errc::io_failed);
  expect_error(client().info(bundle().parent_path()), Errc::io_failed);
  set("FAKE_SIGNAL", "KILL");
  expect_error(client().info(bundle()), Errc::external_command_failed);
  expect_error(RaucCommandClient{"/nonexistent/rauc"}.info(bundle()),
               Errc::external_command_failed);
}

TEST_F(RaucCommandClientTest, RefusesAnInfoItCannotRead) {
  for (const auto* const output :
       {"", "no json", "[]", R"({"update":{"version":"4.1.0"}})",
        R"({"update":{"compatible":"","version":"4.1.0"}})",
        // The older format has these members at the top level.
        R"({"compatible":"example-image","version":"4.1.0"})",
        R"({"update":{"compatible":"a","version":"4.1.0"},"meta":{"update":{"min_upgrade_from":4}}})"}) {
    SCOPED_TRACE(output);
    set("FAKE_STDOUT", output);
    expect_error(client().info(bundle()), Errc::parse_failed);
  }
}

TEST_F(RaucCommandClientTest, ReadsTheSlots) {
  set("FAKE_STDOUT", fixture("status-after-install"));
  const auto status = client().status();
  ASSERT_TRUE(status) << status.error().message;
  const std::vector<RaucSlot> slots{{.name = "rootfs.0",
                                     .slot_class = "rootfs",
                                     .bootname = "A",
                                     .state = SlotState::booted,
                                     .boot_status = SlotBootStatus::good},
                                    {.name = "rootfs.1",
                                     .slot_class = "rootfs",
                                     .bootname = "B",
                                     .state = SlotState::inactive,
                                     .boot_status = SlotBootStatus::good},
                                    {.name = "data.0",
                                     .slot_class = "data",
                                     .bootname = {},
                                     .state = SlotState::active,
                                     .boot_status = {}}};
  EXPECT_EQ(status.value(),
            (RaucSlotStatus{.booted = "A", .boot_primary = "rootfs.1", .slots = slots}));
  EXPECT_EQ(log(), "status --output-format=json\n");
}

TEST_F(RaucCommandClientTest, KeepsAnUndecidedBootStateUndecided) {
  set("FAKE_STDOUT", R"({"booted":"A","boot_primary":null,"slots":[
      {"rootfs.0":{"class":"rootfs","bootname":"A","state":"booted","boot_status":"bad"}},
      {"rootfs.1":{"class":"rootfs","bootname":"B","state":"inactive","boot_status":"new"}}]})");
  const auto status = client().status();
  ASSERT_TRUE(status) << status.error().message;
  EXPECT_FALSE(status.value().boot_primary);
  EXPECT_EQ(status.value().slots.at(0).boot_status, SlotBootStatus::bad);
  EXPECT_EQ(status.value().slots.at(1).boot_status, SlotBootStatus::unknown);
}

TEST_F(RaucCommandClientTest, RefusesAStatusItCannotRead) {
  for (const auto* const output :
       {"", R"({"slots":[]})", R"({"booted":"A"})", R"({"booted":"A","slots":[{}]})",
        R"({"booted":"A","slots":["rootfs.0"]})",
        R"({"booted":"A","slots":[{"rootfs.0":{"class":"rootfs","state":"asleep"}}]})",
        R"({"booted":"A","slots":[{"rootfs.0":{"state":"booted"}}]})"}) {
    SCOPED_TRACE(output);
    set("FAKE_STDOUT", output);
    expect_error(client().status(), Errc::parse_failed);
  }
  set("FAKE_EXIT", "1");
  expect_error(client().status(), Errc::external_command_failed);
}

TEST_F(RaucCommandClientTest, RunsOneCommandPerChange) {
  EXPECT_TRUE(client().install(bundle()));
  EXPECT_TRUE(client().mark_booted_good());
  EXPECT_TRUE(client().mark_active("rootfs.1"));
  EXPECT_TRUE(SystemctlRebooter{program()}.request_reboot());
  EXPECT_EQ(log(), "install " + bundle().string() +
                       "\nstatus mark-good booted\nstatus mark-active rootfs.1\nreboot\n");
}

TEST_F(RaucCommandClientTest, ReportsAFailedChange) {
  set("FAKE_EXIT", "3");
  set("FAKE_STDERR", "no space left\nmore\n");
  const auto installed = client().install(bundle());
  expect_error(installed, Errc::external_command_failed);
  EXPECT_TRUE(installed.error().message.ends_with("exit status 3: no space left"))
      << installed.error().message;
  expect_error(client().mark_booted_good(), Errc::external_command_failed);
  expect_error(client().mark_active("rootfs.1"), Errc::external_command_failed);
  expect_error(SystemctlRebooter{program()}.request_reboot(), Errc::external_command_failed);
}

TEST_F(RaucCommandClientTest, ActivatesOnlyASlotGivenByName) {
  for (const auto* const name :
       {"", "other", "booted", "B", "rootfs.", ".1", "rootfs.1.2", "--rootfs.1", "root fs.1"}) {
    SCOPED_TRACE(name);
    expect_error(client().mark_active(name), Errc::invalid_argument);
  }
  EXPECT_EQ(log(), "");
}

}  // namespace
}  // namespace phm::runtime::channel
