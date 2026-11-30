// SPDX-License-Identifier: Apache-2.0
#include <gtest/gtest.h>

#include <fstream>
#include <map>
#include <nlohmann/json.hpp>
#include <phm/runtime/state/resume.hpp>
#include <string>
#include <string_view>

namespace phm::runtime::state {
namespace {

using Json = nlohmann::json;

ResumeAction expected_action(const Json& test_case) {
  const std::map<std::string, ResumeAction, std::less<>> actions{
      {"none", ResumeAction::none},
      {"resume_download", ResumeAction::resume_download},
      {"verify_again", ResumeAction::verify_again},
      {"finish_switch", ResumeAction::finish_switch},
      {"resolve_image_boot", ResumeAction::resolve_image_boot},
      {"image_install_interrupted", ResumeAction::image_install_interrupted},
      {"continue_trial", ResumeAction::continue_trial},
  };
  return actions.at(test_case.at("action").get<std::string>());
}

Expected<StateDocument> decode_record(const Json& record) {
  const Json state{{"format_version", 1}, {"revision", 0}, {"channels", {{"channel", record}}}};
  return decode_state_document(state.dump());
}

void check_recovery(const Json& test_case) {
  SCOPED_TRACE(test_case.dump());
  const auto decoded = decode_record(test_case.at("record"));
  ASSERT_TRUE(decoded);
  const auto round_trip = decode_state_document(encode_state_document(decoded.value()));
  ASSERT_TRUE(round_trip);
  EXPECT_EQ(round_trip.value(), decoded.value());

  const auto& record = round_trip.value().channels.at("channel");
  const auto action = plan_resume(record);
  EXPECT_EQ(action, expected_action(test_case));

  auto expected_record = test_case.at("record");
  expected_record.merge_patch(test_case.at("after"));
  const auto expected = decode_record(expected_record);
  ASSERT_TRUE(expected);
  EXPECT_EQ(record_after_resume(record, action), expected.value().channels.at("channel"));
}

TEST(StateResume, PlansAndRecordsEachRecoveryCase) {
  std::ifstream file{PHM_RUNTIME_FIXTURE_DIR "/state/resume_cases.json"};
  ASSERT_TRUE(file.is_open());
  const auto cases = Json::parse(file);
  ASSERT_FALSE(cases.empty());
  for (const auto& test_case : cases) {
    check_recovery(test_case);
  }
}

}  // namespace
}  // namespace phm::runtime::state
