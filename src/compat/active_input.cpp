// SPDX-License-Identifier: Apache-2.0
#include "compat/active_input.hpp"

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <array>
#include <cerrno>
#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <variant>

#include "phm/runtime/compat/compatibility.hpp"
#include "phm/runtime/package_ref.hpp"
#include "phm/runtime/verify/manifest.hpp"
#include "posix/file_descriptor.hpp"

namespace phm::runtime::compat {
namespace {

namespace fs = std::filesystem;
using posix::FileDescriptor;
using posix::retry_interrupted;

Unexpected<Error> channel_error(Errc code, const config::ChannelSettings& channel,
                                const fs::path& path, std::string_view reason) {
  return make_error(
      code, "channel " + channel.name + " at " + path.string() + ": " + std::string{reason});
}

Unexpected<Error> io_error(const config::ChannelSettings& channel, const fs::path& path,
                           int error) {
  return channel_error(error == ENOENT ? Errc::not_found : Errc::io_failed, channel, path,
                       std::system_category().message(error));
}

FileDescriptor open_entry(int parent, const char* name, int flags) {
  return FileDescriptor{retry_interrupted([&] {
    // NOLINTNEXTLINE(cppcoreguidelines-pro-type-vararg) - POSIX openat without creation.
    return ::openat(parent, name, flags | O_RDONLY | O_CLOEXEC);
  })};
}

struct Root {
  fs::path path;
  FileDescriptor directory;
};

Expected<Root> open_root(const config::ChannelSettings& channel) {
  if (!channel.root_dir || channel.root_dir->empty() ||
      channel.root_dir->native().find('\0') != std::string::npos) {
    return channel_error(Errc::invalid_argument, channel, channel.root_dir.value_or("<unset>"),
                         "expected a configured directory root");
  }
  auto directory = open_entry(AT_FDCWD, channel.root_dir->c_str(), O_DIRECTORY);
  if (directory.get() == -1) {
    return io_error(channel, *channel.root_dir, errno);
  }
  return Root{.path = *channel.root_dir, .directory = std::move(directory)};
}

Expected<std::optional<PackageRef>> current_package(int root,
                                                    const config::ChannelSettings& channel,
                                                    const fs::path& current) {
  // Longer than "versions/" plus the longest path component, so a target that
  // fills the buffer is not a valid one.
  std::array<char, 512> buffer{};
  const auto size = retry_interrupted(
      [&] { return ::readlinkat(root, "current", buffer.data(), buffer.size()); });
  if (size == -1) {
    const int error = errno;
    if (error == ENOENT) {
      return std::optional<PackageRef>{};
    }
    if (error != EINVAL) {
      return io_error(channel, current, error);
    }
  } else {
    const auto length = static_cast<std::size_t>(size);
    const std::string_view target{buffer.data(), length};
    constexpr std::string_view prefix = "versions/";
    if (length < buffer.size() && target.starts_with(prefix)) {
      auto package = PackageRef::parse_directory_name(target.substr(prefix.size()));
      if (package) {
        return package;
      }
    }
  }
  return channel_error(Errc::parse_failed, channel, current,
                       "expected a symbolic link to versions/NAME-MAJOR.MINOR.PATCH");
}

Expected<std::string> read_manifest(int directory, const config::ChannelSettings& channel,
                                    const fs::path& path) {
  const auto file = open_entry(directory, "manifest.json", O_NOFOLLOW | O_NONBLOCK);
  if (file.get() == -1) {
    return io_error(channel, path, errno);
  }
  struct stat status{};
  if (retry_interrupted([&] { return ::fstat(file.get(), &status); }) == -1) {
    return io_error(channel, path, errno);
  }
  if (!S_ISREG(status.st_mode)) {
    return channel_error(Errc::io_failed, channel, path, "expected a regular file");
  }

  std::string content;
  std::array<char, 4096> buffer{};
  for (;;) {
    const auto bytes =
        retry_interrupted([&] { return ::read(file.get(), buffer.data(), buffer.size()); });
    if (bytes == -1) {
      return io_error(channel, path, errno);
    }
    if (bytes == 0) {
      return content;
    }
    content.append(buffer.data(), static_cast<std::size_t>(bytes));
  }
}

Expected<verify::Manifest> load_manifest(int root, const config::ChannelSettings& channel,
                                         const fs::path& root_path, const PackageRef& package) {
  constexpr int directory_flags = O_DIRECTORY | O_NOFOLLOW;
  const auto versions = open_entry(root, "versions", directory_flags);
  if (versions.get() == -1) {
    const int error = errno;
    return io_error(channel, root_path / "versions", error);
  }
  const auto directory_name = package.directory_name();
  const auto directory = open_entry(versions.get(), directory_name.c_str(), directory_flags);
  if (directory.get() == -1) {
    const int error = errno;
    return io_error(channel, root_path / "versions" / directory_name, error);
  }
  const auto path = root_path / "versions" / directory_name / "manifest.json";
  const auto content = read_manifest(directory.get(), channel, path);
  if (!content) {
    return Unexpected{content.error()};
  }
  auto manifest = verify::parse_manifest(content.value(), channel.kind);
  if (!manifest) {
    return channel_error(manifest.error().code, channel, path, manifest.error().message);
  }
  const std::string_view layer = channel.kind == ChannelKind::application ? "app" : "model";
  if (manifest.value().channel != layer || manifest.value().name != package.name ||
      manifest.value().version != package.version) {
    return channel_error(
        Errc::parse_failed, channel, path,
        "signed layer, name or version differs from the installed channel and directory");
  }
  return manifest;
}

}  // namespace

Expected<std::optional<verify::Manifest>> read_active_manifest(
    const config::ChannelSettings& channel) {
  const auto root = open_root(channel);
  if (!root) {
    return Unexpected{root.error()};
  }
  const auto& root_path = root.value().path;
  const auto package =
      current_package(root.value().directory.get(), channel, root_path / "current");
  if (!package) {
    return Unexpected{package.error()};
  }
  if (!package.value()) {
    return std::optional<verify::Manifest>{};
  }
  auto manifest = load_manifest(root.value().directory.get(), channel, root_path, *package.value());
  if (!manifest) {
    return Unexpected{manifest.error()};
  }
  return std::optional{std::move(manifest).value()};
}

Expected<verify::Manifest> read_package_manifest(const config::ChannelSettings& channel,
                                                 const PackageRef& package) {
  const auto root = open_root(channel);
  if (!root) {
    return Unexpected{root.error()};
  }
  return load_manifest(root.value().directory.get(), channel, root.value().path, package);
}

Expected<ApplicationDeclaration> application_declaration(std::string channel,
                                                         const verify::Manifest& manifest) {
  const auto* fields = std::get_if<verify::ApplicationFields>(&manifest.fields);
  if (fields == nullptr) {
    return make_error(Errc::invalid_argument, "expected application fields for channel " + channel);
  }
  return ApplicationDeclaration{.channel = std::move(channel),
                                .version = manifest.version,
                                .runtime_contract_min = fields->runtime_contract.min,
                                .runtime_contract_max = fields->runtime_contract.max,
                                .feature_set_versions = fields->feature_set_version,
                                .min_os_version = fields->min_os_version};
}

Expected<ModelDeclaration> model_declaration(std::string channel,
                                             const verify::Manifest& manifest) {
  const auto* fields = std::get_if<verify::ModelFields>(&manifest.fields);
  if (fields == nullptr) {
    return make_error(Errc::invalid_argument, "expected model fields for channel " + channel);
  }
  return ModelDeclaration{.channel = std::move(channel),
                          .version = manifest.version,
                          .runtime_contract = fields->runtime_contract,
                          .feature_set_version = fields->feature_set_version};
}

Expected<CompatibilityInput> read_active_input(std::span<const config::ChannelSettings> channels,
                                               const Version& image_version) {
  bool has_application = false;
  for (const auto& channel : channels) {
    if (channel.kind == ChannelKind::application && std::exchange(has_application, true)) {
      return channel_error(Errc::invalid_argument, channel, channel.root_dir.value_or("<unset>"),
                           "multiple application channels");
    }
  }

  CompatibilityInput input{.image_version = image_version, .application = {}, .models = {}};
  for (const auto& channel : channels) {
    if (channel.kind == ChannelKind::image) {
      continue;
    }
    const auto manifest = read_active_manifest(channel);
    if (!manifest) {
      return Unexpected{manifest.error()};
    }
    if (!manifest.value()) {
      continue;
    }
    // parse_manifest selected the variant by channel kind before returning it.
    if (channel.kind == ChannelKind::application) {
      input.application = application_declaration(channel.name, *manifest.value()).value();
    } else {
      input.models.push_back(model_declaration(channel.name, *manifest.value()).value());
    }
  }
  return input;
}

}  // namespace phm::runtime::compat
