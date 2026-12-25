// SPDX-License-Identifier: Apache-2.0
// phm-run-application <root_dir> [args...]: replaces itself with the program of
// the current application package. It is the fixed ExecStart of the application
// unit, so every start runs the package that is current at that moment.

#include <sysexits.h>
#include <unistd.h>

#include <cerrno>
#include <cstdlib>
#include <exception>
#include <iostream>
#include <iterator>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#include "phm/runtime/service/entrypoint.hpp"

namespace {

using phm::runtime::Errc;

constexpr int kCannotExecute = 126;

int fail(int code, std::string_view reason) {
  std::cerr << "phm-run-application: " << reason << '\n';
  return code;
}

int run(std::span<char*> arguments) {
  if (arguments.size() < 2) {
    return fail(EX_USAGE, "usage: phm-run-application ROOT_DIR [ARGUMENT...]");
  }
  const auto application = phm::runtime::service::resolve_entrypoint(*std::next(arguments.begin()));
  if (!application) {
    const auto& error = application.error();
    const bool unreadable = error.code == Errc::not_found || error.code == Errc::io_failed;
    return fail(unreadable ? EX_NOINPUT : EX_DATAERR, error.message);
  }
  // The program must not read the current link itself: it may already select another package.
  const auto& [package, package_dir, entrypoint] = application.value();
  for (const auto& [name, value] : {
           std::pair{"PHM_PACKAGE_NAME", package.name},
           std::pair{"PHM_PACKAGE_VERSION", package.version.to_string()},
           std::pair{"PHM_PACKAGE_DIR", package_dir.string()},
       }) {
    // NOLINTNEXTLINE(concurrency-mt-unsafe) - this program has one thread.
    if (::setenv(name, value.c_str(), 1) == -1) {
      return fail(EX_OSERR, std::system_category().message(errno));
    }
  }

  auto program = entrypoint.string();
  std::vector<char*> command{program.data()};
  const auto rest = arguments.subspan(2);
  command.insert(command.end(), rest.begin(), rest.end());
  command.push_back(nullptr);
  ::execv(program.c_str(), command.data());
  return fail(kCannotExecute, program + ": " + std::system_category().message(errno));
}

}  // namespace

int main(int argc, char* argv[]) {
  try {
    return run({argv, static_cast<std::size_t>(argc)});
  } catch (const std::exception& error) {
    return fail(EX_SOFTWARE, error.what());
  }
}
