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
| `written_at` | Timestamp or null | Snapshot write time, for logging and for the age check in [Uploads before downloads](#uploads-before-downloads) |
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
| `last_reading_at` | Timestamp or null | Last sampling cycle that recorded readings with quality, including sensor errors |
| `last_feature_at` | Timestamp or null | Last completed feature computation |
| `last_inference_at` | Timestamp or null | Last completed inference |
| `recent_outputs` | Array, empty | Inference outputs from oldest to newest |
| `consecutive_zero_outputs` | Unsigned 64-bit integer or null | Trailing count of all-zero outputs |
| `last_queue_write_result` | `ok`, `full`, `failed`, or null | Latest queue append outcome |
| `queue_write_failures_total` | Unsigned 64-bit integer or null | Durable count of actual append failures |
| `last_queue_write_failure_at` | Timestamp or null | Time of the latest actual append failure |
| `last_binding_switch_at` | Timestamp or null | Last input-mapping switch |
| `link` | Object, none | Connection of the application to the server |
| `link.up` | Boolean, required inside `link` | The connection is up |
| `link.up_since` | Timestamp or null, required inside `link` | Start of the current up period; null while the connection is down |
| `upload_backlog` | Object, none | Uploads that wait for delivery |
| `upload_backlog.oldest_pending_queued_at` | Timestamp or null, required inside `upload_backlog` | When the oldest upload that the server has not acknowledged was queued; null when none is pending |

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

### Uploads before downloads

After the connection comes back, `update::BacklogGate` holds the start of a
download until the uploads that were waiting at that moment are delivered,
because both use the same connection. The backlog counts as delivered when
`oldest_pending_queued_at` is null or later than `link.up_since`, so uploads
queued after the reconnect never extend the wait. Set `link.up_since` anew
each time the connection comes back.

The gate does not hold a download when any of these is true:

- the application is stopped because no installed version is compatible,
- the connection is down: the download meets that itself and backs off,
- the probe file cannot be read, has no `written_at` or one older than two
  health check intervals, or has no valid `link` and `upload_backlog`, or
  `link.up` is true without `link.up_since`: a broken application must not
  block its replacement,
- `written_at` or `link.up_since` is more than 5 seconds in the future, for
  example because the clock was set back: its age cannot be judged, or
- `update.backlog_wait_max_s` has passed since `link.up_since`.

Evaluate the gate before every call that starts or resumes a download, and
again at the latest one health check interval after a hold. It does not delay
queries for a target or the switch to a version that is already staged. Log
each change of the reason, and each reconnect that the gate reports.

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
