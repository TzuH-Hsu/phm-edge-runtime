// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <array>
#include <string_view>

namespace phm::runtime::test {

// JSON values of `entrypoint` that no check may accept for a package whose
// only executable file is bin/run. The check before the download and the start
// of the application must agree on them.
inline constexpr std::array<std::string_view, 15> kInvalidEntrypoints{
    R"("")",
    R"(".")",
    R"("./bin/run")",
    R"("bin/./run")",
    R"("bin//run")",
    R"("bin/run/")",
    R"("bin/../bin/run")",
    R"("/bin/run")",
    R"("/bin/sh")",
    R"("../bin/run")",
    R"("bin/start")",
    R"("share/config.json")",
    R"("bin/run\u0000suffix")",
    "1",
    "null",
};

}  // namespace phm::runtime::test
