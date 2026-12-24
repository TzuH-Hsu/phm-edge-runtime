// SPDX-License-Identifier: Apache-2.0
#include <gtest/gtest.h>

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <limits>
#include <optional>
#include <phm/runtime/verify/manifest.hpp>
#include <string>
#include <string_view>
#include <vector>

namespace phm::runtime::verify {
namespace {

std::string read_fixture(std::string_view filename) {
  std::ifstream file{std::filesystem::path{PHM_RUNTIME_FIXTURE_DIR} / "manifest" / filename};
  EXPECT_TRUE(file);
  return {std::istreambuf_iterator<char>{file}, std::istreambuf_iterator<char>{}};
}

std::string changed(std::string json, std::string_view before, std::string_view after) {
  const auto index = json.find(before);
  if (index == std::string::npos) {
    ADD_FAILURE() << "missing fixture fragment " << before;
    return json;
  }
  json.replace(index, before.size(), after);
  return json;
}

void expect_failure(std::string_view json, ChannelKind kind, Errc code, std::string_view member) {
  const auto result = parse_manifest(json, kind);
  ASSERT_FALSE(result);
  EXPECT_EQ(result.error().code, code);
  EXPECT_NE(result.error().message.find(member), std::string::npos) << result.error().message;
}

TEST(ManifestParseTest, ReadsApplicationFieldsAndOrderedFiles) {
  const auto result =
      parse_manifest(read_fixture("application-valid.json"), ChannelKind::application);
  ASSERT_TRUE(result);
  const auto& manifest = result.value();
  EXPECT_EQ(manifest.channel, "app");
  EXPECT_EQ(manifest.name, "example-app");
  EXPECT_EQ(manifest.version, (Version{1, 4, 0}));
  EXPECT_EQ(manifest.min_upgrade_from, (Version{1, 3, 0}));
  ASSERT_EQ(manifest.files.size(), 2);
  EXPECT_EQ(manifest.files.front().path, "bin/run");
  EXPECT_EQ(manifest.files.front().size, 4);
  EXPECT_EQ(manifest.files.front().mode, (RawField{true, "0755"}));
  EXPECT_EQ(manifest.files.back().path, "share/config.json");
  EXPECT_EQ(manifest.files.back().size, 3);
  EXPECT_EQ(manifest.files.back().mode, (RawField{true, "0644"}));

  const auto* fields = std::get_if<ApplicationFields>(&manifest.fields);
  ASSERT_NE(fields, nullptr);
  EXPECT_EQ(fields->runtime_contract, (ContractRange{2, 3}));
  EXPECT_EQ(fields->feature_set_version, (std::vector<std::uint32_t>{1, 2}));
  EXPECT_EQ(fields->min_os_version, (Version{4, 0, 0}));
  EXPECT_EQ(fields->entrypoint, (RawField{true, "bin/run"}));
}

TEST(ManifestParseTest, ReadsModelPayloadWithoutExpectedSizeOrApplicationAliases) {
  const auto fixture = read_fixture("model-valid.json");
  const auto json = changed(fixture, R"("schema_version": 1,)",
                            R"("schema_version": 1, "files": null, "version": false,)");
  const auto result = parse_manifest(json, ChannelKind::model);
  ASSERT_TRUE(result);
  const auto& manifest = result.value();
  EXPECT_EQ(manifest.channel, "model");
  EXPECT_EQ(manifest.name, "example-model");
  EXPECT_EQ(manifest.version, (Version{2, 2, 0}));
  EXPECT_EQ(manifest.min_upgrade_from, std::nullopt);
  ASSERT_EQ(manifest.files.size(), 1);
  EXPECT_EQ(manifest.files.front().path, "model.bin");
  EXPECT_EQ(manifest.files.front().sha256,
            "88d4266fd4e6338d13b845fcf289579d209c897823b9217da3e161936f031589");
  EXPECT_EQ(manifest.files.front().size, std::nullopt);
  EXPECT_EQ(manifest.files.front().mode, std::nullopt);
  const auto* fields = std::get_if<ModelFields>(&manifest.fields);
  ASSERT_NE(fields, nullptr);
  EXPECT_EQ(*fields, (ModelFields{3, 2}));

  const auto flat_alias = changed(json, R"("version": false,)", R"("version": "2.2.0",)");
  expect_failure(changed(flat_alias,
                         R"("version": "2.2.0",)"
                         "\n    \"path\"",
                         R"("path")"),
                 ChannelKind::model, Errc::parse_failed, "model.version");
}

TEST(ManifestParseTest, DistinguishesUnsupportedSchemaBeforeReadingItsPayload) {
  expect_failure(R"({"channel":"model","schema_version":2,"model":false})", ChannelKind::model,
                 Errc::unsupported_format, "schema_version");
  for (const std::string_view json :
       {R"({"channel":"model"})", R"({"channel":"model","schema_version":0})",
        R"({"channel":"model","schema_version":-1})", R"({"channel":"model","schema_version":1.0})",
        R"({"channel":"model","schema_version":"1"})"}) {
    expect_failure(json, ChannelKind::model, Errc::parse_failed, "schema_version");
  }
}

TEST(ManifestParseTest, RejectsIllTypedModelFieldsAndUpgradeVersion) {
  const auto fixture = read_fixture("model-valid.json");
  expect_failure(changed(fixture, R"("runtime_contract": 3,)", ""), ChannelKind::model,
                 Errc::parse_failed, "runtime_contract");
  expect_failure(changed(fixture, R"("feature_set_version": 2)", R"("feature_set_version": 0)"),
                 ChannelKind::model, Errc::parse_failed,
                 "input.feature_contract.feature_set_version");
  expect_failure(changed(fixture, R"("min_upgrade_from": null)", R"("min_upgrade_from": false)"),
                 ChannelKind::model, Errc::parse_failed, "min_upgrade_from");
  expect_failure(changed(fixture, R"("path": "model.bin")", R"("path": null)"), ChannelKind::model,
                 Errc::parse_failed, "model.path");
}

TEST(ManifestParseTest, RequiresAReleaseNameThatIsOnePathComponent) {
  const auto app = read_fixture("application-valid.json");
  const auto model = read_fixture("model-valid.json");
  expect_failure(changed(app, R"("name": "example-app",)", ""), ChannelKind::application,
                 Errc::parse_failed, "name");
  expect_failure(changed(model, R"("model_id": "example-model",)", ""), ChannelKind::model,
                 Errc::parse_failed, "model.model_id");
  for (const std::string_view name : {R"("")", R"("..")", R"("a/b")", "1", "null"}) {
    expect_failure(changed(app, R"("example-app")", name), ChannelKind::application,
                   Errc::parse_failed, "name");
    expect_failure(changed(model, R"("example-model")", name), ChannelKind::model,
                   Errc::parse_failed, "model.model_id");
  }
}

TEST(ManifestParseTest, PreservesOptionalRawApplicationFields) {
  const auto fixture = read_fixture("application-valid.json");
  const auto json = changed(changed(fixture, R"("entrypoint": "bin/run")", R"("entrypoint": null)"),
                            R"("mode": "0755")", R"("mode": { "x" : 1 })");
  const auto parsed = parse_manifest(json, ChannelKind::application);
  ASSERT_TRUE(parsed);
  EXPECT_EQ(std::get<ApplicationFields>(parsed.value().fields).entrypoint,
            (RawField{false, "null"}));
  ASSERT_FALSE(parsed.value().files.empty());
  EXPECT_EQ(parsed.value().files.front().mode, (RawField{false, R"({"x":1})"}));

  const auto without_fields =
      changed(changed(fixture, R"("entrypoint": "bin/run",)", ""), R"(, "mode": "0755")", "");
  const auto parsed_without_fields = parse_manifest(without_fields, ChannelKind::application);
  ASSERT_TRUE(parsed_without_fields);
  EXPECT_EQ(std::get<ApplicationFields>(parsed_without_fields.value().fields).entrypoint,
            std::nullopt);
  ASSERT_FALSE(parsed_without_fields.value().files.empty());
  EXPECT_EQ(parsed_without_fields.value().files.front().mode, std::nullopt);
}

TEST(ManifestParseTest, IdentifiesMalformedApplicationMembers) {
  const auto fixture = read_fixture("application-valid.json");
  expect_failure(changed(fixture, R"("version": "1.4.0",)", ""), ChannelKind::application,
                 Errc::parse_failed, "version");
  for (const std::string_view version :
       {R"("1.4")", R"("v1.4.0")", R"("01.4.0")", R"("1.4.0-rc1")"}) {
    expect_failure(changed(fixture, R"("1.4.0")", version), ChannelKind::application,
                   Errc::parse_failed, "version");
  }
  expect_failure(changed(fixture, R"("4.0.0")", R"("4.0")"), ChannelKind::application,
                 Errc::parse_failed, "min_os_version");
  expect_failure(changed(fixture, R"("1.3.0")", "1"), ChannelKind::application, Errc::parse_failed,
                 "min_upgrade_from");
  expect_failure(changed(fixture, R"("min": 2)", R"("min": 4)"), ChannelKind::application,
                 Errc::parse_failed, "runtime_contract");
  expect_failure(changed(fixture, "[1, 2]", "[]"), ChannelKind::application, Errc::parse_failed,
                 "feature_set_version");
  expect_failure(changed(fixture, "[1, 2]", "[1, 4294967296]"), ChannelKind::application,
                 Errc::parse_failed, "feature_set_version[1]");
  expect_failure(changed(fixture, "b5004f26", "B5004f26"), ChannelKind::application,
                 Errc::parse_failed, "files[0].sha256");
  for (const std::string_view size : {"-1", "1.0", "18446744073709551616", "null"}) {
    expect_failure(changed(fixture, R"("size": 4)", std::string{R"("size": )"} + std::string{size}),
                   ChannelKind::application, Errc::parse_failed, "files[0].size");
  }
}

TEST(ManifestParseTest, ReadsFullUnsignedSizeAndAbsentUpgradeVersion) {
  const auto fixture = read_fixture("application-valid.json");
  const auto json = changed(changed(fixture, R"("min_upgrade_from": "1.3.0",)", ""), R"("size": 4)",
                            R"("size": 18446744073709551615)");
  const auto result = parse_manifest(json, ChannelKind::application);
  ASSERT_TRUE(result);
  EXPECT_EQ(result.value().min_upgrade_from, std::nullopt);
  ASSERT_FALSE(result.value().files.empty());
  EXPECT_EQ(result.value().files.front().size, std::numeric_limits<std::uint64_t>::max());
}

TEST(ManifestParseTest, RequiresStrictJsonObjectAndDirectoryChannelKind) {
  const auto fixture = read_fixture("application-valid.json");
  expect_failure("// comment\n" + fixture, ChannelKind::application, Errc::parse_failed, "JSON");
  expect_failure(fixture + '\0' + "trailing", ChannelKind::application, Errc::parse_failed, "JSON");
  expect_failure("[]", ChannelKind::application, Errc::parse_failed, "JSON");
  expect_failure(fixture, ChannelKind::image, Errc::invalid_argument, "kind");
}

TEST(ManifestParseTest, NormalisesOnlyRelativePosixComponents) {
  EXPECT_EQ(normalise_listed_path("./bin//run"), "bin/run");
  EXPECT_EQ(normalise_listed_path("bin/run/"), "bin/run");
  EXPECT_EQ(normalise_listed_path("bin/.hidden"), "bin/.hidden");
  EXPECT_EQ(normalise_listed_path("bin/..."), "bin/...");
}

TEST(ManifestParseTest, RejectsInvalidPosixPaths) {
  for (const std::string_view path : {"", ".", "./.", "/", "/file", "../file", "bin/../file"}) {
    EXPECT_EQ(normalise_listed_path(path), std::nullopt) << path;
  }
  EXPECT_EQ(normalise_listed_path(std::string_view{"bin\0run", 7}), std::nullopt);
}

}  // namespace
}  // namespace phm::runtime::verify
