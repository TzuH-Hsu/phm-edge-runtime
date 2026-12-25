# Health probe file

This document defines the application-to-supervisor health probe contract.
Publish one UTF-8 JSON object at `update.probe_file` at least every
`update.heartbeat_interval_s`. Write a temporary file in the same directory
and rename it over the destination so readers see a complete snapshot.

Set `format_version` to the integer `1`. The format is additive. Readers
accept higher versions and ignore unfamiliar members at every nesting level.
Existing members keep their meaning. A missing or null optional member takes
its default. The reader rejects files over 1,048,576 bytes. Timestamps use
UTC with millisecond precision (`YYYY-MM-DDTHH:MM:SS.mmmZ`). Versions use
`MAJOR.MINOR.PATCH`.

## Members

| Member | Type and default | Meaning |
| --- | --- | --- |
| `format_version` | Integer ≥ 1, required | Probe format version |
| `written_at` | Timestamp or null | Snapshot write time for logging |
| `clock_synced` | Boolean, false | Device clock has synchronised |
| `sampling_active` | Boolean, false | Sampling is currently active |
| `sampling_started` | Boolean or null | Sampling has occurred in this application run |
| `sampling_stopped` | Boolean or null | Registration has deliberately stopped sampling |
| `inference_suspended` | Boolean, false | Legacy indication that inference is skipped |
| `inference_skip` | Object or null | Latest inference skipped due to an eligible sensor failure |
| `running` | Object or null | Running application and model identity |
| `running.application_version` | Version or null | Running application version |
| `running.model_version` | Version or null | Loaded model version |
| `running.model_artifact_id` | Nonempty string or null | Verified identity of the loaded model artifact |
| `model` | Object or null | Timing and output contract of the loaded model |
| `model.window_s`, `model.stride_s` | Positive finite numbers, required inside `model` | Window and stride in seconds, including fractions |
| `model.output_range` | Object or null | Declared bounds of the anomaly score |
| `model_load` | Object or null | Latest finished attempt to load a model |
| `last_reading_at` | Timestamp or null | Last sampling cycle that recorded readings with quality, including sensor errors |
| `last_feature_at` | Timestamp or null | Last completed feature computation |
| `last_inference_at` | Timestamp or null | Last completed inference |
| `recent_outputs` | Array, empty | Inference outputs from oldest to newest |
| `consecutive_zero_outputs` | Unsigned 64-bit integer or null | Trailing count of all-zero outputs |
| `last_queue_write_result` | `ok`, `full`, `failed`, or null | Latest queue append outcome |
| `queue_write_failures_total` | Unsigned 64-bit integer or null | Durable count of actual append failures |
| `last_queue_write_failure_at` | Timestamp or null | Time of the latest actual append failure |
| `last_binding_switch_at` | Timestamp or null | Last input-mapping switch |

### Sampling and inference

Use `sampling_stopped: true` when registration deliberately closes the
sampling gate (pending, retired, or a 409 or 403 response). During a judged
check, explicit stop with inactive sampling waives pipeline and output
checks. Unexplained inactivity or an active probe with explicit
`sampling_started: false` or `sampling_stopped: true` fails the pipeline
check. An active probe with absent legacy additions can establish sampling
start.

Publish a skip only for an inference that was due and skipped because a
required sensor channel had too few valid samples. The event has `reason`
equal to `skip_inference`, a `quality` of `stale`, `timeout`, `crc_error`,
or `out_of_range`, and `at` set to the original skipped cycle time. Clear
it when the cause clears, inference resumes, or the pipeline resets. The
reader discards malformed events and reports them for logging. The legacy
`inference_suspended` flag leaves the checks in force.

During judged checks, a skip qualifies when sampling is active, a model is
loaded, and the event lies in the closed check interval ending at the current
time. It must be at or after the current warm-up began and strictly later
than the latest reported completed inference. A qualifying skip waives
feature, inference and output checks. Reading cadence and the remaining
health conditions still apply. The caller logs the accepted skip and reports
the judged overall result through the heartbeat.

### Model identity and outputs

Use null for `model` when no model is loaded. Report the loaded version and
the artifact ID from verified metadata bound to the resolved directory
that was loaded. Carry that identity with the directory during activation
and rollback. A factory-shipped model without an ID reports its version
and a null ID. A model channel checks the running version and any expected
artifact ID against the recorded current or switching target.

Each output is a nonempty array of numbers. Use null for a nonfinite
value. Every supplied value must be finite for the output check to pass.
When a model is loaded, provide `output_range` with both `min` and `max`.
Each is a finite number or null for an open bound. Two finite bounds
require `min < max`. The first element of each output is the anomaly
score and must fall within the declared bounds, including endpoints.

Two explicit null bounds select the configured all-zero run check.
Retain at least `update.health_zero_run` recent outputs once available.
Reset the trailing count on a nonzero or nonfinite output and on pipeline
reset. A supplied count must cover the visible zero suffix and must match
it exactly when a preceding nonzero output is visible. Without a count,
a visible nonzero output or history reaching the threshold is required to
judge the run. Missing range or empty output history fails the output check.

### Queue failures

Report stored and idempotently stored appends as `ok`. Log capacity
refusals and report them as `full`. Increment the counter only for actual
write failures. Durably record the increment and latest failure timestamp
together before publishing and restore both after restart. The drop record
is separate. If recovery or recording fails, publish the count as unavailable
and log the error. A result of `failed` requires a positive count and valid
failure timestamp.

A judged check with a probe flags an increased count or a failure timestamp
in the closed check interval ending at the current time. The first valid
count seeds the baseline and the timestamp test still applies. Missing,
malformed or regressed evidence fails the queue check and preserves its
baseline. Persist the accepted count in
`health.last_observed_queue_write_failures_total` under the state lock
with the verdict. Reset the baseline only during coordinated
reinitialisation of both persisted counters.

### Model loading

Write `model_load` each time an attempt to load a model has finished, at start
and after every reload request, and keep it until the next attempt.

| Member | Type | Meaning |
| --- | --- | --- |
| `model_load.version` | Version, required | Version of the model that was tried |
| `model_load.artifact_id` | Nonempty string or null | Verified identity of that model |
| `model_load.result` | String, required | `ok`, or `unsupported` when the application cannot use the model |
| `model_load.reason` | String or null | For `unsupported`: `operator_set`, `format_version` or `tensor_spec` |
| `model_load.at` | Timestamp, required | Time the attempt finished |

Report only a model that this application can never load as `unsupported`. One
such report is enough to roll a model in trial back to the safe one, with the
result `rolled_back_load`. The failed model is blocked and deleted.

The report has to name the current model. Always write `artifact_id`, because
two models can share a version. Without it, the reader uses the version when no
other model with that version is installed or blocked. Otherwise it rolls
nothing back and reports the unmet condition `model_load`.

An unsupported model that is safe already, or that has no other safe model to
return to, stays current with the unmet condition `model_load`. The condition
clears when the application reports `ok`. The reader ignores an unknown
`result` and accepts an unknown `reason`. Another malformed member makes the
whole probe unreadable.

## Check timing and results

Set `update.health_check_interval_s` to `update.heartbeat_interval_s` or
a positive integer multiple. Both settings use positive integer seconds.
After boot, application restart, model reload, version switch or
input-mapping change, check only the process until the clock is synced
and sampling is active. Then judge nothing until the longer of
`update.warmup_s` and the window length elapses. Measure elapsed warm-up
on a steady clock. Reading and feature cadence use the check interval.
Inference cadence uses the longer of that interval and the model stride.

Persist unmet conditions as `process_running`, `pipeline_activity`,
`plausible_outputs`, `queue_writes`, `version_consistent:<channel>`,
`combination_compatible`, or `model_load` in `health.unmet`. Use the
durable verdict for recovery and trial confirmation. If a rename succeeds
and directory sync fails, retry syncing the same visible candidate under
the lock and use its original verdict. The production health gate requires
a producer-to-reader integration test before enablement.
