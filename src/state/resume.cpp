// SPDX-License-Identifier: Apache-2.0
#include <cstdint>
#include <limits>
#include <phm/runtime/state/resume.hpp>

namespace phm::runtime::state {

ResumeAction plan_resume(const ChannelRecord& record) {
  switch (record.state) {
    case ChannelState::downloading:
      return ResumeAction::resume_download;
    case ChannelState::verifying:
      return ResumeAction::verify_again;
    case ChannelState::switching:
      if (record.kind != ChannelKind::image) {
        return ResumeAction::finish_switch;
      }
      if (record.awaiting_boot_slot || record.awaiting_boot_id || record.awaiting_marked_at) {
        return ResumeAction::resolve_image_boot;
      }
      return ResumeAction::image_install_interrupted;
    case ChannelState::trial:
      return ResumeAction::continue_trial;
    case ChannelState::confirmed:
      return ResumeAction::none;
  }
  return ResumeAction::none;
}

ChannelRecord record_after_resume(const ChannelRecord& record, ResumeAction action) {
  if (action != ResumeAction::finish_switch) {
    return record;
  }
  auto next = record;
  next.state = ChannelState::trial;
  next.current = record.target;
  next.current_artifact_id = record.target_artifact_id;
  next.current_name = record.target_name;
  next.target.reset();
  next.target_name.reset();
  next.target_artifact_id.reset();
  next.trial_started_at.reset();
  next.applied_at.reset();
  next.awaiting_boot_slot.reset();
  if (next.failure_count < std::numeric_limits<std::uint32_t>::max()) {
    ++next.failure_count;
  }
  return next;
}

}  // namespace phm::runtime::state
