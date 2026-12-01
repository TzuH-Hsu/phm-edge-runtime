// SPDX-License-Identifier: Apache-2.0
#include <gtest/gtest.h>

#include <array>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <optional>
#include <phm/runtime/config/settings.hpp>
#include <phm/runtime/service/validation.hpp>
#include <string>
#include <string_view>
#include <system_error>

namespace phm::runtime::config {
namespace {

using namespace std::chrono_literals;

std::filesystem::path valid_fixture() {
  return std::filesystem::path{PHM_RUNTIME_FIXTURE_DIR} / "config/valid.json";
}

std::string read_fixture() {
  std::ifstream file{valid_fixture()};
  return {std::istreambuf_iterator<char>{file}, std::istreambuf_iterator<char>{}};
}

// All settings occupy one fixture line except channels, whose array spans five.
std::string change_setting(std::string config, std::string_view key,
                           std::optional<std::string_view> value = std::nullopt) {
  const auto prefix = "    \"" + std::string{key} + "\": ";
  const auto start = config.find(prefix);
  if (start == std::string::npos) {
    ADD_FAILURE() << "missing fixture setting " << key;
    return config;
  }
  const auto end = config.find('\n', key == "channels" ? config.find("    ],", start) : start);
  if (end == std::string::npos) {
    ADD_FAILURE() << "unterminated fixture setting " << key;
    return config;
  }
  if (value) {
    config.replace(start, end - start, prefix + std::string{*value} + ",");
  } else {
    config.erase(start, end - start + 1);
  }
  return config;
}

std::string json_string(std::string_view text) { return "\"" + std::string{text} + '"'; }

class SettingsTest : public ::testing::Test {
 protected:
  void SetUp() override {
    auto pattern = (std::filesystem::temp_directory_path() / "runtime-settings-XXXXXX").string();
    ASSERT_NE(::mkdtemp(pattern.data()), nullptr);
    dir_ = pattern;
  }

  void TearDown() override {
    std::error_code ignored;
    std::filesystem::remove_all(dir_, ignored);
  }

  [[nodiscard]] std::filesystem::path file_path() const { return dir_ / "config.json"; }

  void expect_error(std::string_view text, Errc code, std::string_view key = "") const {
    write(text);
    const auto result = load_update_settings(file_path());
    ASSERT_FALSE(result);
    EXPECT_EQ(result.error().code, code);
    EXPECT_TRUE(result.error().message.find(key) != std::string::npos) << result.error().message;
  }

  void write(std::string_view text) const {
    std::ofstream file{file_path()};
    file << text;
    ASSERT_TRUE(file);
  }

 private:
  std::filesystem::path dir_;
};

TEST_F(SettingsTest, LoadsUpdateAndProvisioningSettingsAndAcceptsComments) {
  const auto result = load_update_settings(valid_fixture());
  ASSERT_TRUE(result);
  const auto& settings = result.value();
  const UpdateSettings expected{
      .channels =
          {{.name = "image", .kind = ChannelKind::image, .root_dir = std::nullopt},
           {.name = "app", .kind = ChannelKind::application, .root_dir = "/data/channels/app"},
           {.name = "model", .kind = ChannelKind::model, .root_dir = "/data/channels/model"}},
      .source_command = {"/usr/libexec/example-source", "--once"},
      .source_timeout_s = 30s,
      .channel_order = {"image", "app", "model"},
      .state_file = "/data/update/state.json",
      .shipped_versions_file = "/usr/share/phm-runtime/shipped-versions.json",
      .staging_dir = "/data/channels/staging",
      .poll_interval_s = 3600s,
      .retry_initial_s = 60s,
      .retry_max_backoff_s = 3600s,
      .tls_client_cert_file = "/data/tls/client.crt",
      .tls_client_key_file = "/data/tls/client.key",
      .tls_ca_file = "/etc/phm-runtime/ca.pem",
      .registration_file = "/data/registration.json",
      .trust_root_dir = "/etc/phm-runtime/trust",
      .revocation_list_file = "/data/update/revoked.pem",
      .image_compatible = "example-board",
      .image_version_file = "/etc/os-release",
      .trial_period_days = std::chrono::days{7},
      .rollback_after_failures = 3,
      .os_confirm_timeout_s = 86400s,
      .health_check_interval_s = 60s,
      .backlog_wait_max_s = 3600s,
      .heartbeat_interval_s = 30s,
      .warmup_s = 120s,
      .health_zero_run = 20,
      .probe_file = "/run/app/probe.json",
      .application_unit = "app.service",
      .model_reload_signal = "SIGHUP",
      .rescue_log_file = "/data/update/rescue.log",
      .server_url = "https://updates.example.com",
      .download_base_path = "/artifacts/releases/",
  };
  EXPECT_EQ(settings, expected);
}

TEST_F(SettingsTest, EveryUpdateKeyIsRequired) {
  const auto original = read_fixture();
  constexpr auto kRequired = std::to_array<std::string_view>({
      "channels",
      "source_command",
      "source_timeout_s",
      "channel_order",
      "state_file",
      "shipped_versions_file",
      "staging_dir",
      "poll_interval_s",
      "retry_initial_s",
      "retry_max_backoff_s",
      "tls_client_cert_file",
      "tls_client_key_file",
      "tls_ca_file",
      "registration_file",
      "trust_root_dir",
      "revocation_list_file",
      "image_compatible",
      "image_version_file",
      "trial_period_days",
      "rollback_after_failures",
      "os_confirm_timeout_s",
      "health_check_interval_s",
      "heartbeat_interval_s",
      "warmup_s",
      "health_zero_run",
      "backlog_wait_max_s",
      "probe_file",
      "application_unit",
      "model_reload_signal",
      "rescue_log_file",
      "download_base_path",
  });
  for (const auto key : kRequired) {
    SCOPED_TRACE(key);
    expect_error(change_setting(original, key), Errc::config_missing, "update." + std::string{key});
  }
  expect_error(R"({"queue": {}})", Errc::config_missing, "update.channels");
  expect_error(R"({"update": []})", Errc::config_invalid, "update.channels");
}

TEST_F(SettingsTest, RequiresProvisioningServerUrl) {
  const auto config = read_fixture();
  expect_error(change_setting(config, "server_url"), Errc::config_missing,
               "provisioning.server_url");
  const auto no_provisioning = config.substr(config.find("  \"update\""));
  expect_error("{" + no_provisioning, Errc::config_missing, "provisioning.server_url");
  expect_error("{\"provisioning\":null," + no_provisioning, Errc::config_invalid,
               "provisioning.server_url");
}

TEST_F(SettingsTest, PreservesValidHttpsOriginsAndDirectoryPaths) {
  const auto config = read_fixture();
  for (const auto* origin : {"HTTPS://Example.COM:443", "https://192.0.2.1:8443",
                             "https://[2001:db8::1]", "https://[2001:db8::1]:65535"}) {
    write(change_setting(change_setting(config, "server_url", json_string(origin)),
                         "download_base_path", R"("/example/releases%20new/")"));
    const auto result = load_update_settings(file_path());
    ASSERT_TRUE(result);
    EXPECT_EQ(result.value().server_url, origin);
    EXPECT_EQ(result.value().download_base_path, "/example/releases%20new/");
  }
}

TEST_F(SettingsTest, ValidatesProvisionedHttpsOriginWithoutDisclosingItsValue) {
  const auto config = read_fixture();
  constexpr std::array kInvalid{
      "null",
      "42",
      R"("")",
      R"("http://example.com")",
      R"("https://")",
      R"("https://example.com/")",
      R"("https://example.com/artifacts")",
      R"("https://example.com?private")",
      R"("https://example.com#private")",
      R"("https://private@example.com")",
      R"("https://exa mple.com")",
      R"("https://example.com:")",
      R"("https://example.com:+443")",
      R"("https://example.com:65536")",
      R"("https://example.com:0")",
      R"("https://[not-an-address]")",
      R"("https://[::1")",
      R"("https://example.com\u0000")",
  };
  for (const auto* invalid : kInvalid) {
    SCOPED_TRACE(invalid);
    write(change_setting(config, "server_url", invalid));
    const auto result = load_update_settings(file_path());
    ASSERT_FALSE(result);
    EXPECT_EQ(result.error().code, Errc::config_invalid);
    EXPECT_EQ(result.error().message, "invalid provisioning.server_url");
  }
}

TEST_F(SettingsTest, ValidatesDownloadBaseDirectoryWithoutDisclosingItsValue) {
  const auto config = read_fixture();
  constexpr std::array kInvalid{
      "null",
      "42",
      R"("")",
      R"("/")",
      R"("artifacts/")",
      R"("/artifacts")",
      R"("//artifacts/")",
      R"("/artifacts//releases/")",
      R"("/artifacts/./")",
      R"("/artifacts/../")",
      R"("/artifacts/%2e%2e/")",
      R"("/artifacts/%2F/")",
      R"("/artifacts/%5c/")",
      R"("/artifacts/%252f/")",
      R"("/artifacts/%0/")",
      R"("/artifacts/%00/")",
      R"("/artifacts/\u0000/")",
      R"("/artifacts/\\/")",
      R"("/artifacts/?private/")",
      R"("/artifacts/#private/")",
  };
  for (const auto* invalid : kInvalid) {
    SCOPED_TRACE(invalid);
    write(change_setting(config, "download_base_path", invalid));
    const auto result = load_update_settings(file_path());
    ASSERT_FALSE(result);
    EXPECT_EQ(result.error().code, Errc::config_invalid);
    EXPECT_EQ(result.error().message, "invalid update.download_base_path");
  }
}

TEST_F(SettingsTest, ReportsFirstProblemInContractOrder) {
  const auto config = change_setting(read_fixture(), "channel_order");
  expect_error(change_setting(config, "source_timeout_s", "0"), Errc::config_invalid,
               "update.source_timeout_s");
}

TEST_F(SettingsTest, RequiresPositiveInt32Range) {
  const auto config = read_fixture();
  for (const auto* invalid :
       {"0", "-1", R"("60")", "true", "60.0", "2147483648", "18446744073709551615"}) {
    expect_error(change_setting(config, "poll_interval_s", invalid), Errc::config_invalid,
                 "update.poll_interval_s");
  }
  write(change_setting(config, "poll_interval_s", "2147483647"));
  const auto result = load_update_settings(file_path());
  ASSERT_TRUE(result);
  EXPECT_EQ(result.value().poll_interval_s, 2147483647s);
}

TEST_F(SettingsTest, ValidatesChannelNamesAndKinds) {
  const auto config = read_fixture();
  constexpr auto kInvalid = std::to_array<std::string_view>({
      "[]",
      R"([{"name":"image","kind":"image"},{"name":"image2","kind":"image"}])",
      R"([{"name":"model","kind":"model","root_dir":"/old"},
          {"name":"model2","kind":"model","root_dir":"/new"}])",
      R"([{"name":"model","kind":"model","root_dir":"/old"},
          {"name":"model","kind":"application","root_dir":"/new"}])",
      R"([{"name":"app","kind":"wrong"}])",
      R"([{"name":".","kind":"image"}])",
      R"([{"name":"..","kind":"image"}])",
      R"([{"name":"invalid/name","kind":"image"}])",
      R"([{"name":"","kind":"image"}])",
      R"([{"name":"image","kind":"image","root_dir":null}])",
      R"([{"name":"app","kind":"application"}])",
      R"([{"name":"app","kind":"application","root_dir":"channels/app"}])",
  });
  for (const auto invalid : kInvalid) {
    SCOPED_TRACE(invalid);
    expect_error(change_setting(config, "channels", invalid), Errc::config_invalid,
                 "update.channels");
  }
}

TEST_F(SettingsTest, AcceptsAChannelNameOfAtMost64Characters) {
  const auto max_name = std::string(59, 'x') + "A9._-";
  const auto channel_config = [](std::string_view name) {
    return R"([{"name":)" + json_string(name) +
           R"(,"kind":"application","root_dir":"/channels/app"}])";
  };
  const auto config =
      change_setting(read_fixture(), "channel_order", "[" + json_string(max_name) + "]");
  expect_error(change_setting(config, "channels", channel_config(max_name + "x")),
               Errc::config_invalid, "update.channels");
  write(change_setting(config, "channels", channel_config(max_name)));
  ASSERT_TRUE(load_update_settings(file_path()));
}

TEST_F(SettingsTest, RequiresEveryConfiguredChannelExactlyOnceInOrder) {
  const auto config = read_fixture();
  for (const auto* invalid :
       {R"(["image","app"])", R"(["image","app","model","app"])", R"(["image","app","app"])",
        R"(["unknown","app","model"])", R"(["image",1,"model"])"}) {
    expect_error(change_setting(config, "channel_order", invalid), Errc::config_invalid,
                 "update.channel_order");
  }
}

TEST_F(SettingsTest, ValidatesSourceCommandAndPaths) {
  const auto config = read_fixture();
  for (const auto* invalid : {"[]", R"(["tool"])", R"(["/bin/tool",""])", R"(["/bin/tool",false])",
                              R"(["/bin/tool","\u0000"])", R"("/bin/tool")"}) {
    expect_error(change_setting(config, "source_command", invalid), Errc::config_invalid,
                 "update.source_command");
  }
  for (const auto* invalid : {R"("relative")", R"("")", "1", R"("/data/\u0000state")"}) {
    expect_error(change_setting(config, "state_file", invalid), Errc::config_invalid,
                 "update.state_file");
  }
}

TEST_F(SettingsTest, AcceptsValidServiceUnitsThroughSharedValidator) {
  const auto config = read_fixture();
  for (const auto& valid : std::array<std::string, 3>{"app.service", "app@instance.service",
                                                      std::string(247, 'x') + ".service"}) {
    EXPECT_TRUE(service::is_valid_unit_name(valid));
    write(change_setting(config, "application_unit", json_string(valid)));
    ASSERT_TRUE(load_update_settings(file_path()));
  }
}

TEST_F(SettingsTest, RejectsInvalidServiceUnitsThroughSharedValidator) {
  const auto config = read_fixture();
  for (const auto& invalid : std::array<std::string, 6>{"app", ".service", "-app.service",
                                                        std::string(248, 'x') + ".service",
                                                        "a/b.service", "café.service"}) {
    EXPECT_FALSE(service::is_valid_unit_name(invalid));
    expect_error(change_setting(config, "application_unit", json_string(invalid)),
                 Errc::config_invalid, "update.application_unit");
  }
}

TEST_F(SettingsTest, AcceptsAllowedServiceSignalsThroughSharedValidator) {
  const auto config = read_fixture();
  for (const auto* valid :
       {"SIGHUP", "SIGINT", "SIGQUIT", "SIGUSR1", "SIGUSR2", "SIGTERM", "SIGWINCH"}) {
    EXPECT_TRUE(service::is_valid_signal_name(valid));
    write(change_setting(config, "model_reload_signal", json_string(valid)));
    ASSERT_TRUE(load_update_settings(file_path()));
  }
}

TEST_F(SettingsTest, RejectsOtherServiceSignalsThroughSharedValidator) {
  const auto config = read_fixture();
  for (const auto* invalid : {"SIGCONT", "SIGKILL", "HUP", ""}) {
    EXPECT_FALSE(service::is_valid_signal_name(invalid));
    expect_error(change_setting(config, "model_reload_signal", json_string(invalid)),
                 Errc::config_invalid, "update.model_reload_signal");
  }
}

TEST_F(SettingsTest, DistinguishesFileAndParseErrors) {
  const auto missing = load_update_settings(file_path());
  ASSERT_FALSE(missing);
  EXPECT_EQ(missing.error().code, Errc::io_failed);

  const auto unreadable = load_update_settings(file_path().parent_path());
  ASSERT_FALSE(unreadable);
  EXPECT_EQ(unreadable.error().code, Errc::io_failed);

  expect_error(R"({"update": )", Errc::parse_failed);
  expect_error("", Errc::parse_failed);
}

}  // namespace
}  // namespace phm::runtime::config
