// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <phm/runtime/state/state_document.hpp>

namespace phm::runtime::state {

enum class ResumeAction : std::uint8_t {
  none,
  resume_download,
  verify_again,
  finish_switch,
  resolve_image_boot,
  image_install_interrupted,
  continue_trial,
};

// Image boot resolution is delegated whenever any waiting-for-boot field is present.
// Without a marker, the image handler re-verifies the staged bundle before reinstalling.
[[nodiscard]] ResumeAction plan_resume(const ChannelRecord& record);

// After a completed directory switch, enter trial and count one failure.
// All other actions leave the record unchanged.
[[nodiscard]] ChannelRecord record_after_resume(const ChannelRecord& record, ResumeAction action);

}  // namespace phm::runtime::state
