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

## Image bundle

After RAUC verifies an image bundle, compare its signed `[update]`
`compatible` value with `update.image_compatible`. Use the signed
`[update]` `version` and optional `[meta.update]` `min_upgrade_from` for
the same target-version and update-policy checks before asking RAUC to install.
RAUC handles the image signature and payload integrity.
