// SPDX-License-Identifier: Apache-2.0
#include <gtest/gtest.h>

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <phm/runtime/health/probe_file.hpp>
#include <string>
#include <string_view>
#include <system_error>

namespace phm::runtime::health {
namespace {

class ProbeFileTest : public ::testing::Test {
 protected:
  void SetUp() override {
    auto pattern = (std::filesystem::temp_directory_path() / "probe-test-XXXXXX").string();
    ASSERT_NE(::mkdtemp(pattern.data()), nullptr);
    directory_ = pattern;
    path_ = directory_ / "probe.json";
  }

  void TearDown() override {
    std::error_code error;
    std::filesystem::remove_all(directory_, error);
    EXPECT_FALSE(error);
  }

  void publish(std::string_view contents) const {
    const auto temporary = directory_ / "probe.tmp";
    std::ofstream writer(temporary, std::ios::binary);
    writer << contents;
    writer.close();
    ASSERT_TRUE(writer);
    std::filesystem::rename(temporary, path_);
  }

  [[nodiscard]] const std::filesystem::path& path() const { return path_; }
  [[nodiscard]] const std::filesystem::path& directory() const { return directory_; }

 private:
  std::filesystem::path directory_;
  std::filesystem::path path_;
};

TEST_F(ProbeFileTest, OpensTheCurrentFileOnEachRead) {
  ProbeFile reader{path()};
  ASSERT_NO_FATAL_FAILURE(publish(R"({"format_version":1,"clock_synced":false})"));
  const auto before = reader.read_probe();
  ASSERT_TRUE(before);
  EXPECT_FALSE(before.value().clock_synced);

  ASSERT_NO_FATAL_FAILURE(publish(R"({"format_version":2,"clock_synced":true})"));
  const auto after = reader.read_probe();
  ASSERT_TRUE(after);
  EXPECT_TRUE(after.value().clock_synced);
  EXPECT_EQ(after.value().format_version, 2);
}

TEST_F(ProbeFileTest, DistinguishesMissingAndUnreadablePaths) {
  const auto missing = ProbeFile{path()}.read_probe();
  ASSERT_FALSE(missing);
  EXPECT_EQ(missing.error().code, Errc::not_found);
  EXPECT_NE(missing.error().message.find(path().string()), std::string::npos);

  const auto directory_read = ProbeFile{directory()}.read_probe();
  ASSERT_FALSE(directory_read);
  EXPECT_EQ(directory_read.error().code, Errc::io_failed);
  EXPECT_NE(directory_read.error().message.find(directory().string()), std::string::npos);
}

TEST_F(ProbeFileTest, EnforcesSizeLimitAndNamesPathForParseErrors) {
  ProbeFile reader{path()};
  std::string at_limit = R"({"format_version":1})";
  at_limit.resize(kMaxProbeFileBytes, ' ');
  ASSERT_NO_FATAL_FAILURE(publish(at_limit));
  EXPECT_TRUE(reader.read_probe());

  ASSERT_NO_FATAL_FAILURE(publish(at_limit + ' '));
  const auto too_large = reader.read_probe();
  ASSERT_FALSE(too_large);
  EXPECT_EQ(too_large.error().code, Errc::parse_failed);
  EXPECT_NE(too_large.error().message.find(path().string()), std::string::npos);

  ASSERT_NO_FATAL_FAILURE(publish(R"({"format_version":0})"));
  const auto unsupported = reader.read_probe();
  ASSERT_FALSE(unsupported);
  EXPECT_EQ(unsupported.error().code, Errc::unsupported_format);
  EXPECT_NE(unsupported.error().message.find(path().string()), std::string::npos);
}

}  // namespace
}  // namespace phm::runtime::health
