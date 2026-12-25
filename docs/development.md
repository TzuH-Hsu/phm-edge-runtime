# Development

How to build and test the `phm-edge-runtime` library, and how the source tree is laid out. Branches, commits and pull requests are covered in [`CONTRIBUTING.md`](../CONTRIBUTING.md).

## Build requirements

| Tool | Version | Used for |
| --- | --- | --- |
| C++ compiler | Any GCC or Clang with C++20 support; CI uses the runner image's GCC | Compiling |
| CMake | 4.3.1 in CI; 3.28 or later locally | Configure and build |
| SQLite 3 | The system's development package (`libsqlite3-dev` on Ubuntu; part of the macOS SDK) | The disk queue's storage, found with `find_package(SQLite3)` |
| OpenSSL | 3.0 or later, with the OpenSSL 3 CLI for test fixtures | Detached CMS signature verification, found with `find_package(OpenSSL)` |
| libcurl | System development package with HTTPS support | Update downloads, found with `find_package(CURL)` |
| Ninja | 1.13.2 in CI | Build |
| clang-format, clang-tidy | LLVM 22, pinned by `LLVM_VERSION` in the Makefile; it prefers `clang-format-22` and `clang-tidy-22` when present, and `make lint-cpp` fails in CI (warns locally) on another release | Formatting and static analysis (`make lint-cpp`) |
| markdownlint-cli2, yamllint, lychee, actionlint, gitleaks, syft, node, python3 | See [`CONTRIBUTING.md`](../CONTRIBUTING.md) | The rest of `make lint` |

The install commands for macOS and Linux are in the README, [Getting started](../README.md#getting-started). The CI versions of CMake and Ninja are pinned in `scripts/tool-pins.yocto`, which follows the Yocto release a device image is built with and is compared with that release's recipes every week.

GoogleTest 1.17.0 is a test-only dependency. CMake uses an installed copy of exactly that version when it finds one; otherwise the first configure downloads the release archive and checks it against the SHA-256 in `cmake/Dependencies.cmake`.

## Common commands

```bash
make setup                  # Check that every tool `make verify` needs is on PATH; installs nothing
make build                  # Configure and build the library and the tests in build/dev
make test                   # Run the unit tests on the plain build and on the ASan/UBSan build
make test-one TEST=Skeleton # Build build/dev and run only the tests whose name matches the ctest -R regex
make verify                 # Lint and test: the gate before every pull request
make clean                  # Remove build/ (the build trees) and nothing else
```

`make lint-cpp` runs clang-format and clang-tidy alone. clang-tidy checks one file per CPU; set `TIDY_JOBS=<n>` to use fewer. The tests get the same checks as the library, with a smaller static analyzer budget (`tests/.clang-tidy`). Test names have the form `<Suite>.<Test>`; `ctest --preset dev -N` lists them.

CMake presets are in `CMakePresets.json`:

| Preset | What it builds | Build directory |
| --- | --- | --- |
| `dev` | Debug, warnings as errors | `build/dev` |
| `asan-ubsan` | The same, plus AddressSanitizer and UndefinedBehaviorSanitizer; undefined behaviour aborts | `build/asan-ubsan` |

A build that does not use a preset (for example a recipe build) has `PHM_RUNTIME_WARNINGS_AS_ERRORS` and `PHM_RUNTIME_SANITIZE` off.

## Layout

```text
include/phm/runtime/   public headers, included as <phm/runtime/...>
src/                   library sources and the library target
tests/unit/            GoogleTest unit tests
tests/fixtures/        test data: queue operations, schema fixtures, SQL-check samples
packaging/systemd/     example unit for the application
cmake/                 compiler warnings, sanitizers, test dependencies
```

- One library target, `phm_edge_runtime`, with the alias `phm_edge_runtime::phm_edge_runtime` for consumers.
- `cmake --install build/dev --prefix <dir>` installs the public headers and the exported target; a consumer calls `find_package(phm_edge_runtime CONFIG REQUIRED)` and links `phm_edge_runtime::phm_edge_runtime`. The project's warning flags are not part of the installed target.
- Namespace `phm::runtime`; a component may use a nested namespace.
- CMake options and cache variables of this project start with `PHM_RUNTIME_`.
- The library is a static library. It links SQLite 3, OpenSSL and libcurl privately and the platform thread library publicly. The installed package configuration resolves these dependencies.
- Components: the disk-backed queue, `phm::runtime::queue::DiskQueue` ([`disk-queue.md`](disk-queue.md)).
- One program, `phm-run-application`, the fixed `ExecStart` of the application unit ([`manifests.md`](manifests.md#starting-the-application)).
- Every SQL statement in `src/` names its columns; `scripts/check-sql.py`, run by `make check`, fails otherwise.
- Every source file starts with `SPDX-License-Identifier: Apache-2.0`.

## Update state

`phm::runtime::state::StateStore` takes the state path, shipped versions path
and channel definitions from update settings. The state directory must exist.
The store holds an exclusive lock while it opens or updates the file. It syncs
the temporary file before renaming it over the committed file, then syncs the
parent directory. Readers can read the committed file directly.

The [state fixture](../tests/fixtures/state/state_v1.json) shows the public
UTF-8 JSON format. Readers accept later format versions and preserve unknown
top-level, channel and `health` members by JSON value on rewrite. Known fields
take precedence. Update the existing `health` record inside
`StateStore::update` to preserve unrelated members under the store lock. The
[shipped versions fixture](../tests/fixtures/state/shipped_versions.json)
shows how to declare a shipped version or an empty channel for initialisation.

`ResultLog` and `Blocklist` change a document inside `StateStore::update`. A
result stays in the log until the caller passes the server's acknowledgement,
and its ID is never used again. Append a final result, add its blocklist entry
and change the channel in the same update. A package is blocked by channel,
artifact ID and version after a failed trial, a manual rollback, or a rejected
signature, channel, manifest or hash. Incompatible, too old and unavailable
packages are not blocked, because the same package can be right later.

`plan_resume` maps a saved record to a recovery action. An image switch with
any saved boot marker field delegates resolution to the image handler. With
all marker fields absent or null, the handler re-verifies the staged bundle
before retrying installation.

The [image trial fixture](../tests/fixtures/state/state_image_trial.json) shows
two additive image-only records. Missing or null records remain absent.

- `image_attempt` identifies the target by channel, artifact ID, version,
  switching revision and source kernel boot UUID. It retains the original
  and target slots and an optional JSON object for evidence supplied by the
  boot chain. Its ordered trial boot ranges use inclusive committed revisions.
  The first range starts at the trial-entry revision. Each later range records
  a verified boot of the same target slot. Record new phase revisions using
  the current revision plus one inside the locked `StateStore::update` callback
  that commits the corresponding phase.
- The attempt holds the accepted switching send and trial ACK, the ACK's
  clock-sync state, the first matching synced observation when needed, and
  the pending timeout mark. A legacy timing scalar does not establish an
  attempt or authorize rollback.
- `image_rollback_intent` retains the outgoing image identity and slot, the
  destination safe image identity and slot, the initiating kernel boot UUID,
  and the result reason. It is independent of the forward boot marker. The
  image handler supplies and verifies the boot evidence and resolves the
  intent before normal image recovery proceeds.

## Signature verification

See the [manifest reference](manifests.md) for the signed fields and checks.

`verify::SignatureVerifier` checks a detached, single-signer DER CMS signature
over the original manifest bytes. The signer must be a leaf issued directly by
an eligible release root. The authenticated image supplies self-signed CA
certificates, concatenated full PEM CRLs and a separate list of retired
SPKI SHA-256 identifiers. Every eligible issuer supplies a signed CRL, including
an empty one when there are no revocations. Directory verification ignores
certificate and CRL validity windows.

Pass those image inputs and a protected persistent policy location to
`SignatureVerifier::create`. The policy records permanent revocations keyed
by issuer SPKI SHA-256 and certificate serial, and retired root keys. Use the
same path from every slot. The policy directory must be owned by the policy
writer and protected from group and other writes. The policy and its sibling
`<policy>.lock` file are private to that writer. Writers acquire an exclusive
`flock` on the sidecar for the full transaction and leave its inode in place
when replacing the policy. A successful update syncs the temporary file,
renames it over the policy and syncs the parent directory. A restart reads only
the official policy path.

Select `PolicyOpen::provision` explicitly for initial provisioning with
approved cumulative inputs. Normal boot uses `PolicyOpen::deployed` and
requires a valid existing policy. If policy preparation fails, report an
operational error, block activation and application startup, and keep recovery
polling and reporting available. Recovery of lost or damaged policy requires
an approved cumulative baseline.

After slot and link recovery, reuse one verifier for the boot and activation
decisions. `verify` returns the raw signer Subject CN for the manifest
checker to compare with the release kind. `verify_installed` reads the
original `manifest.json` and `manifest.json.sig` from a retained version
directory and matches its signed channel and signer role to the layer. Check
current and retained versions before selecting a trusted, compatible
combination. Report `rejected_signature` and disable an installed layer when
none of its versions pass the trust gate.

The signature tests generate their own trust roots, signers, CRLs and detached
signatures using the OpenSSL 3 CLI. To select a specific executable, configure
with `-D PHM_OPENSSL_PROGRAM=/path/to/openssl`.

## Health checks

The [health probe file contract](probe-file.md) defines the application snapshot
and the evidence used by health checks.
