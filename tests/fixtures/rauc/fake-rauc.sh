#!/bin/sh
# SPDX-License-Identifier: Apache-2.0
# Test double for rauc and systemctl. It logs its arguments and answers as told by
# variables that only this script reads.
printf '%s\n' "$*" >> "${FAKE_LOG:?}"
[ -n "${FAKE_STDOUT:-}" ] && printf '%s' "$FAKE_STDOUT"
[ -n "${FAKE_SIGNAL:-}" ] && kill -s "$FAKE_SIGNAL" $$
[ -n "${FAKE_STDERR:-}" ] && printf '%b' "$FAKE_STDERR" >&2
exit "${FAKE_EXIT:-0}"
