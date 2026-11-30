// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <utility>

#include "phm/runtime/verify/signature_verifier.hpp"

namespace phm::runtime::test {

class FakeSignatureCheck final : public verify::SignatureCheck {
 public:
  explicit FakeSignatureCheck(verify::VerifyResult result) : result_(std::move(result)) {}

  [[nodiscard]] verify::VerifyResult verify(
      std::span<const std::byte> /*content*/,
      std::span<const std::byte> /*signature*/) const override {
    return result_;
  }

 private:
  verify::VerifyResult result_;
};

}  // namespace phm::runtime::test
