# Update manifests

Directory manifests use strict UTF-8 JSON. Sign the original bytes of
`manifest.json` and supply the detached CMS signature in `manifest.json.sig`.
The verifier checks the signature before reading the manifest. It compares the
signed `channel` layer and release certificate subject common name with the
target kind. Application updates use `app` and `phm-release-app`. Model
updates use `model` and `phm-release-model`. State and results use the
configured channel name, which can differ from the signed layer.

Versions use `MAJOR.MINOR.PATCH` without leading zeros, pre-release identifiers
or build metadata. SHA-256 values use 64 lowercase hexadecimal digits.
Recognized numeric fields require JSON integers. Readers ignore unknown members.

## Application

| Member | Value |
| --- | --- |
| `channel` | `"app"`. |
| `name` | Signed release name. It must equal the source target's name. ASCII letters, digits, `.`, `_` and `-` only, neither `.` nor `..`. |
| `version` | Signed version of the application. |
| `min_upgrade_from` | Optional minimum current version. Omit it or use `null` for no minimum. |
| `files` | Array of payload descriptors, in verification order. Each has a `path`, `sha256`, `size` in bytes (unsigned 64-bit integer), and `mode`. |
| `runtime_contract` | Inclusive supported range `{"min": 2, "max": 3}`. Both limits are positive 32-bit integers and `min` is at most `max`. |
| `feature_set_version` | Nonempty array of supported positive 32-bit integers. |
| `min_os_version` | Minimum compatible operating-system version. |
| `files[].mode` | Required JSON string. Use `"0644"` for a non-executable file or `"0755"` for an executable file. |
| `entrypoint` | Required JSON string. A normal-form POSIX relative path matching a normalized `files[].path` with mode `"0755"`. |

The entrypoint must be nonempty and contain no NUL byte. It cannot start
with `/`, and each slash-separated component must be nonempty and different
from `.` and `..`. For example, `bin/run` can match a listed path of
`./bin/run`. Entrypoints such as `./bin/run`, `bin/./run`, `bin//run` and
`bin/run/` are rejected.

After the version and listed-path checks pass, the verifier checks the modes
in file order and then the entrypoint. A failure returns `rejected_manifest`
with the offending field identified and prevents any payload requests.

See the [application manifest fixture](../tests/fixtures/manifest/application-valid.json)
for an example.

## Model

| Member | Value |
| --- | --- |
| `schema_version` | Positive JSON integer. The supported schema is `1`. |
| `channel` | `"model"`. |
| `min_upgrade_from` | Optional minimum current version. Omit it or use `null` for no minimum. A declared value must be below `model.version`. |
| `model.model_id` | Signed release name, with the same rules as an application's `name`. |
| `model.version` | Signed version of the model. |
| `model.path` | Normal-form POSIX relative path to the single payload. |
| `model.sha256` | SHA-256 of that payload. |
| `runtime_contract` | Required runtime contract, a positive 32-bit integer. |
| `input.feature_contract.feature_set_version` | Required feature definition version, a positive 32-bit integer. |

A malformed or missing schema version gives `rejected_manifest`. A valid
unsupported schema gives `rejected_incompatible` before its payload fields
are read and does not create a blocklist entry. The model payload has no signed
size. The application owns validation related to loading the model, including
ONNX opset, IR and tensor specifications.

See the [model manifest fixture](../tests/fixtures/manifest/model-valid.json)
for the fields consumed by the verifier.

## Update policy and payload checks

The signed name and version must match the source target. A target that is the
current artifact ends the attempt without recording a result. Otherwise the verifier
checks the version floor, the blocklist entry for the target identity
(channel, artifact ID and version), and the minimum upgrade version, in that
order. A first installation satisfies a valid minimum upgrade requirement.

Versions compare only between packages with the same name. The minimum upgrade
version does not apply when the current package has another name. When its name
is unknown, the check returns an operational error instead of a decision, so
nothing is downloaded until the caller can identify the current package.

Build the check context from the source target and the persisted channel record.
Set `current`, its name and artifact ID, and the target name's `floor` from the
channel record and bind the blocklist lookup to
the target's configured channel and artifact ID. The checker reads no transport
settings or timeout marks. The image handler owns trial and rollback decisions.

Application paths are normalized by dropping empty components and `.`
components. Model paths must already be in normal form. Paths must be nonempty
relative paths without NUL bytes or `..` components. They must be distinct
after normalization and each must name a file, so a path cannot be a directory
prefix of another path. The paths must avoid the reserved `manifest.json`,
`manifest.json.sig` and temporary `.part` download paths, including their
directory prefixes. Staging and hash verification use no-follow operations to
keep accesses inside the staging directory.

After accepting the signed manifest, select its entry for the completed payload
and call `ManifestChecker::check_staged_file` with a borrowed readable descriptor
for the exact open regular file. Open the candidate without following symlinks,
keep it stable and verify it before publishing it under the signed path.
Reused final files also require verification. The verifier reads from byte zero
and leaves the descriptor open at its original offset.

Each payload must match its signed SHA-256 and any signed size, including zero.
With `PayloadAttempt::initial`, a mismatch returns a non-final `redownload`
with the normalized manifest path. The downloader records the retry for the
staged identity and file, removes the bad candidate and starts a clean refetch
from byte zero. Interrupted transfers continue within the same attempt.
A completed `PayloadAttempt::clean_refetch` mismatch returns `rejected_hash`
with the same normalized path. Missing files and local stat, read or digest
failures are operational errors. The whole-directory check shares these
verification rules for existing payloads. The caller owns publication,
compatibility checks after payload verification, result recording and cleanup.

## Compatibility matrix

`compat::check_compatibility` takes the running image version, the optional
application declaration, and the installed model declarations. For each model
in input order it checks the application's inclusive `runtime_contract`
range and membership in its `feature_set_version` list, in that order. It
then compares the application's required `min_os_version` with the running image
numerically, allowing equality. With no installed application the report is
compatible and there is no application to start. An installed application
still needs a compatible image when no models are installed.

The report lists every failed field with the configured channel name, the
accepted value, and the declared value. Model checks use the signed
`model.version`, top-level `runtime_contract`, and nested
`input.feature_contract.feature_set_version` as parsed by the manifest parser.

`compat::read_active_input` reads each directory channel's
`current -> versions/<name>-<version>` link and the `manifest.json` in that
package directory, where `<name>` is the signed release name. Only an absent `current` link omits the channel. The reader requires
the exact relative target and disallows symlinks below the configured root
apart from `current`. The signed layer must agree with the configured
kind, and the signed name and version with the link. A missing package directory or manifest returns
`not_found`. An unsupported model schema retains the parser's
`unsupported_format` error. The reader uses the same parser as verification.
When retained versions require re-verification, the caller uses
`SignatureVerifier::verify_installed` on each selected version directory with
a verifier opened against the persisted trust policy. This checks the
manifest signature, signer role, and signed layer before compatibility is
evaluated. A trust error blocks startup or activation.

For directory update verification, the caller reads the other channels and
overlays the verified candidate after the payload hashes pass. The replaced
channel's installed declaration can be unreadable. An incompatible report
blocks the switch and records `rejected_incompatible` with null detail and no
blocklist entry. The caller logs each failed field separately. Operational
errors also block the switch and are logged as errors.

The production supervisor must use the actual booted image version and gate
startup and resumed downloads after switch recovery, trial reboot handling,
and any new-image signature recheck. After rollback, the caller must recheck
the matrix before starting the application. A missing image version or failed
manifest read blocks startup. Recovery checks retained combinations and keeps
the application stopped until a compatible combination is verified.

## Image bundle

After RAUC verifies an image bundle, compare its signed `[update]`
`compatible` value with `update.image_compatible`. Use the signed
`[update]` `version` and optional `[meta.update]` `min_upgrade_from` for
the same target-version and update-policy checks before asking RAUC to install.
RAUC handles the image signature and payload integrity.

## Installed packages

`channel::DirectoryChannel` keeps each application or model package in its own
directory and selects one of them with a relative symbolic link:

```text
<root_dir>/versions/<name>-<version>/manifest.json
<root_dir>/versions/<name>-<version>/manifest.json.sig
<root_dir>/versions/<name>-<version>/<listed path>
<root_dir>/current -> versions/<name>-<version>
```

`<name>` and `<version>` are the signed release name and version, so two
packages with the same version stay separate. Staged payloads lose their
`files/` prefix and lie next to the manifest that lists them. Application files
get the `mode` of their manifest entry while they are copied, so a package with
a wrong mode never reaches `versions/`. Every other file is `0644`.

`switch_to` builds the package in `<root_dir>/.partial/`, from copies of the
staged files, syncs it, and renames it into `versions/`. The staged copy stays
unchanged, so staging and an interrupted switch can go on with it. An installed
copy of the same package is replaced unless it is current. A release name may start
with a dot, so nothing in `versions/` is ever treated as temporary. It then writes the
temporary link `.current.new`, syncs `root_dir`, renames the link over
`current`, and syncs `root_dir` again. `root_dir` and the staging directory
must share a file system.

At every point `current` selects either the old or the new complete package. A
failure before the last rename leaves the old link in place. A failure of the
sync after it returns `io_failed` with the new link already visible. The channel
does not undo the rename. Either way the caller keeps its record of the target
and repeats the call, also after a restart. An unexpected `current` entry or an
incomplete package returns `parse_failed` and changes nothing.

The channel checks that the manifest names the package and that every listed
file is present. It does not check signatures, file digests or compatibility,
and does not notify the application. The caller does these, removes the staged
copy after a successful switch, and deletes packages it no longer retains with
`remove`.

## Rolling back

`channel::SwitchCoordinator` completes a switch and rolls packages back, so
that the application only runs with packages that work together. The state file
records each operation before `current` changes, and its result, the blocklist
entry and the new channel record afterwards in one write. After an error or a
restart, `ensure_compatible` finishes what was recorded.

- A rollback returns the channel to its safe package, which can be older than
  the previous one. Nothing is downloaded, and the version floor does not
  apply. The package that failed is blocked and then deleted. Without an
  artifact ID it cannot be blocked, and it stays until the next confirmation.
- A model that the application cannot load only returns to a package that was
  safe before. Without one it stays current, the application keeps running, and
  the unmet health condition `model_load` reports it.
- The caller supplies the check of an installed package: its manifest, its
  signature under the current trust data, and its files. The coordinator runs it
  in the same call before `current` moves and before the application starts,
  also when it resumes an operation after a restart. A damaged copy is recorded
  as `rejected_manifest` with the detail `local_copy` and is not blocked, because
  the release is not at fault. An untrusted one is recorded as
  `rejected_signature` and blocked. Both are deleted, and the channel goes to
  another verified package. If there is none, the application stays stopped. A
  package that cannot be read at that moment is not judged: the call fails and
  can be repeated.
- A safe package on the source's frozen list stays a rollback target, because it
  ran safely on this device. A package that failed here does not.
- When the packages do not work together, the other channels return to
  `last_all_safe`, the last combination in which every channel was safe, with
  the result `rolled_back_dependency`. If that does not work either, one
  channel moves to its highest retained version that does. The coordinator
  looks for a combination first and moves the links after it found one.
- When no retained combination works, no link moves. The coordinator stops the
  application and records `rejected_incompatible` once for each channel that
  fails a check. The report lists the failing fields for the log. The
  application stays stopped until a package arrives that works.
- An application switch and every rollback restart the application once. A model
  switch alone sends `update.model_reload_signal` to its main process. The
  record keeps `restart_pending` until that succeeded.
- After a confirmation the channel keeps the confirmed package and the one
  before it: the next lower version with the same release name, or the package
  in `last_all_safe` after the release name changed. When that is no longer
  known, it keeps all packages with other names until the next confirmation.

State records name packages with the optional members `current_name`,
`safe_name`, `target_name` and `last_all_safe_names`, because versions compare
only within one release name. Without a name, a version selects a package only
when exactly one retained package has it. The coordinator does not move an
image.

## Starting the application

The application runs in a systemd service unit that only the supervisor
starts, stops and restarts. The
[example unit](../packaging/systemd/app.service.example) has a fixed
`ExecStart`, the installed program `phm-run-application`, with the `root_dir`
of the application channel as its argument. At every start this program

1. reads `current` once and reads the manifest in that package directory,
2. checks that the manifest names the directory, and checks `entrypoint` with
   the rule used before the download,
3. checks that the program is a regular file of the package that is not
   reached through a symbolic link, and
4. replaces itself with the program, started by its path in
   `versions/<name>-<version>/`, with the remaining arguments.

A switch during a start therefore cannot mix two packages. The application
gets the package it was started from in its environment and must use it instead
of `current`:

| Variable | Value |
| --- | --- |
| `PHM_PACKAGE_NAME` | Signed release name |
| `PHM_PACKAGE_VERSION` | Signed version |
| `PHM_PACKAGE_DIR` | `<root_dir>/versions/<name>-<version>` |

The working directory and the rest of the environment stay as the unit sets
them. Before the application runs, the exit status tells what failed: `64` no
`root_dir`, `65` an invalid link, manifest, entrypoint or program file, `66`
a link, package or manifest that is missing or cannot be opened, also because it
is a symbolic link, `126` the program could not
be executed. The reason is one line on standard error. The launcher does not
check signatures; the supervisor does this before it starts the unit.

`service::SystemctlServiceManager` runs `systemctl start`, `stop` and
`restart` for the unit, `systemctl kill --kill-whom=main --signal=<signal>` to
notify only its main process, and `systemctl show` to read `ActiveState` and
`NRestarts`. A call returns when systemd has finished the job, so
`TimeoutStartSec=` and `TimeoutStopSec=` of the unit bound it. Success of a
start means only that the launcher was executed: a launcher or application that
exits right after it shows up in the status and the restart count. The signal
needs systemd 252 or later. Refused unit and
signal names never reach a command line.
