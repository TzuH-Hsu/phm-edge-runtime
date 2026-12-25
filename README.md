# phm-edge-runtime

<p align="center">
  <strong>Runtime building blocks for Linux edge devices. Implemented: a disk-backed queue. Planned: layered update (A/B base image, signed artifact delivery, atomic switch with health-check rollback) and watchdog.</strong>
</p>

<p align="center">
  <a href="https://github.com/TzuH-Hsu/phm-edge-runtime/actions/workflows/ci.yml"><img alt="CI" src="https://github.com/TzuH-Hsu/phm-edge-runtime/actions/workflows/ci.yml/badge.svg?branch=main"></a>
  <img alt="Status" src="https://img.shields.io/badge/Status-Early-orange">
  <a href="LICENSE"><img alt="License Apache 2.0" src="https://img.shields.io/badge/License-Apache%202.0-D22128"></a>
  <img alt="Planned: A/B + RAUC" src="https://img.shields.io/badge/Planned-A%2FB%20%2B%20RAUC-006b75">
  <img alt="Platform: Linux" src="https://img.shields.io/badge/Platform-Linux-0e8a16">
</p>

Field-deployed edge devices fail at the worst possible moment: mid-update, with nobody on site. `phm-edge-runtime` is designed to separate what changes rarely from what changes often, and to make every switch reversible.

**Implemented today:** a disk-backed queue (`phm::runtime::queue::DiskQueue`, stored in SQLite). **Planned:** everything below.

- **Base image** (planned) — A/B partitions, updated through RAUC. Rarely touched.
- **Application and model artifacts** (planned) — independent channels. Pull from a registry, verify the signature, switch atomically, roll back automatically when the health check fails.
- **Watchdog** (planned) — the hardware watchdog as the last line of defence.

The reason for the split is simple: a model ships far more often than an operating system, and a model update must never require rebuilding an image.

> **Status: early.** The API is not stable; expect breaking changes before `v1.0`. The code is C++20 and builds with CMake.

## Why not just ship a whole image every time

Whole-image updates are simpler and they are the right answer for many fleets. They stop being the right answer when the thing that changes most often is a 20 MB model artifact and the image is 800 MB, when the link to the device is a metered or intermittent one, and when a failed boot means a site visit. At that point the deployment unit has to become the artifact, and the runtime has to own the switch.

## Scope

| In scope | Out of scope |
| --- | --- |
| Disk-backed queue (implemented) | |
| Channel abstraction: source, verification, atomic switch, health check, rollback (planned) | Board support and image recipes (that is the Yocto layer's job) |
| Base image channel (A/B, RAUC) (planned) | Building the artifacts themselves |
| Application and model artifact channels (planned) | Anything specific to one deployment or site |
| Version matrix and compatibility rejection (planned) | Telemetry and application logic |
| Watchdog integration (planned) | |

## Getting started

Tagged versions are published on [GitHub Releases](https://github.com/TzuH-Hsu/phm-edge-runtime/releases); these steps build from source, from a fresh clone to green tests and a first local run. What each `make` target does, where the build options live and how the source tree is laid out are in [`docs/development.md`](docs/development.md).

### 1. Required tools

| Tool | Version | Where the version is set |
| --- | --- | --- |
| C++ compiler | GCC or Clang with C++20; CI uses the runner image's GCC | `CMakeLists.txt` (`CMAKE_CXX_STANDARD`) |
| CMake | 3.28 or later; CI installs the pinned version | `CMakeLists.txt` (minimum), [`scripts/tool-pins.yocto`](scripts/tool-pins.yocto) (CI pin) |
| Ninja | CI installs the pinned version | [`scripts/tool-pins.yocto`](scripts/tool-pins.yocto) |
| clang-format, clang-tidy | LLVM 22; CI uses the runner image's `clang-format-22` and `clang-tidy-22`, and `make lint-cpp` fails in CI on any other release | [`Makefile`](Makefile) (`LLVM_VERSION`) |
| SQLite 3 | The system's development package (headers and library) | `find_package(SQLite3)` in [`CMakeLists.txt`](CMakeLists.txt) |
| OpenSSL | 3.0 or later, development package with libcrypto and the OpenSSL 3 CLI for tests | `find_package(OpenSSL)` in [`CMakeLists.txt`](CMakeLists.txt) |
| libcurl | System development package with HTTPS support | `find_package(CURL)` in [`CMakeLists.txt`](CMakeLists.txt) |
| nlohmann/json | 3.12.0 or later compatible version | [`cmake/Dependencies.cmake`](cmake/Dependencies.cmake) |
| GoogleTest | Exact pinned version, fetched by the first configure | [`cmake/Dependencies.cmake`](cmake/Dependencies.cmake) |
| markdownlint-cli2, yamllint, lychee, actionlint, gitleaks | CI installs the pinned versions | [`scripts/install-ci-tools.sh`](scripts/install-ci-tools.sh) |
| syft | CI installs the pinned version | [`scripts/tool-pins.extra`](scripts/tool-pins.extra) |
| Node.js | 22 or later (markdownlint-cli2 needs it); CI uses the current LTS | [`.github/workflows/ci.yml`](.github/workflows/ci.yml) |
| Python | 3.11 or later | Defaults to `python3`. Select another interpreter with `PYTHON`, for example `make check PYTHON=python3.12`. |

### 2. Get the source

```bash
git clone https://github.com/TzuH-Hsu/phm-edge-runtime.git && cd phm-edge-runtime
```

The repository has no submodules.

### 3. Set up the environment once

Install the tools, then run `make setup`.

macOS (the compiler and SQLite come with the Xcode Command Line Tools). Install Python 3.11 or later separately.

```bash
brew install cmake ninja llvm yamllint lychee actionlint gitleaks syft node python openssl@3
npm install -g markdownlint-cli2
export PATH="$(brew --prefix llvm)/bin:$PATH"
export OPENSSL_ROOT_DIR="$(brew --prefix openssl@3)"
```

Linux x86_64 (Ubuntu 26.04, as in CI). Install Node.js 22 or later first, for example with nvm, so that `npm install -g` needs no `sudo`:

```bash
sudo apt-get update && sudo apt-get install -y build-essential curl unzip pipx clang-format-22 clang-tidy-22 libsqlite3-dev libssl-dev libcurl4-openssl-dev openssl
ALLOW_LOCAL_INSTALL=1 make ci-tools
export PATH="$HOME/.local/bin:$PATH"
```

`make ci-tools` is the installer CI runs and installs the versions CI pins: the binaries into `/usr/local/bin` (with `sudo` when that directory is not writable), markdownlint-cli2 with `npm install -g` and yamllint with `pipx` into `~/.local/bin`.

On either system, an `export PATH=…` line lasts only for the current shell; add it to your shell's startup file (for example `~/.zshrc` or `~/.bashrc`) so that a new terminal still finds the tools.

```bash
make setup
```

`make setup` checks that every tool `make verify` runs is on `PATH`, prints `ok: every tool make verify needs is on PATH` or the missing ones, and installs nothing.

### 4. Build

```bash
make build
```

Configures the `dev` preset and builds the library and the tests in `build/dev`; the first configure fetches GoogleTest and nlohmann/json if the required packages are unavailable locally and verifies the archives against their pinned SHA-256 hashes.

### 5. Run the tests

```bash
make test
make test-one TEST=Skeleton
```

`make test` runs every unit test on the plain build and on the AddressSanitizer/UndefinedBehaviorSanitizer build; `make test-one` builds `build/dev` and runs only the tests whose `<Suite>.<Test>` name matches the `ctest -R` regular expression.

### 6. Run it locally

```bash
build/dev/tests/disk_queue_test
```

The repository builds the library, its test programs and one small program, `phm-run-application`, which starts the installed application package ([`docs/manifests.md`](docs/manifests.md#starting-the-application)). `disk_queue_test` runs the disk-backed queue ([`docs/disk-queue.md`](docs/disk-queue.md)) against SQLite files in the system's temporary directory and removes them afterwards; it ends with `[  PASSED  ]` and exits with status 0. `build/dev/tests/skeleton_test` compiles every public header on its own.

### 7. Before opening a pull request

```bash
make verify
```

Runs every lint (`make lint`) and both test builds (`make test`), the same as CI; branch and pull request rules are in [Contributing](#contributing).

### 8. Common problems

- **`make ci-tools` stops with `installs from a linux x86_64 release asset`** — it downloads Linux x86_64 release binaries; on macOS or another architecture, install the tools with your package manager as in step 3.
- **The first `make build` or `make test` fails while downloading GoogleTest** — the first configure of each build tree downloads it from `github.com`, so that host must be reachable (set `https_proxy` if you are behind a proxy); later configures reuse the download until `make clean`.
- **`make lint-cpp` reports formatting that CI accepts, or the reverse** — clang-format releases format differently; use the pinned LLVM release (step 1); `make lint-cpp` warns when the one it found differs.

Everything else, including the CMake presets and how to list the test names, is in [`docs/development.md`](docs/development.md).

## Contributing

Branch, commit and open a PR as described in [`AGENTS.md`](AGENTS.md) (canonical) and [`CONTRIBUTING.md`](CONTRIBUTING.md): branch names, Conventional Commits and how the PR body states its relation to an issue are defined there. `main` is protected: PR required, `ci` must pass.

Two rules are specific to this repository and non-negotiable:

- **No deployment-specific content** — no organisation names, site names, equipment models, data samples or project codenames, anywhere, including tests and fixtures.
- **No dependency on a downstream project** — applications depend on this library, never the reverse.

Contributions are provided under Apache-2.0 by default ([§5](LICENSE)). No CLA.

## Security

Signature verification and rollback are the security surface of this library. Report vulnerabilities privately — see [`SECURITY.md`](SECURITY.md). Please do not open a public issue for a suspected vulnerability.

## License

[Apache-2.0](LICENSE). Copyright 2026 Tzu-Hsuan Hsu. Attribution requirements are in [`NOTICE`](NOTICE).
