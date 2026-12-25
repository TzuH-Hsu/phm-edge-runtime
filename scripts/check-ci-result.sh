#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
# check-ci-result.sh — tests `make ci-result`, the verdict of the required check.
#
# Runs the target with every result GitHub can give a job, and with none.
#
# Exit status: 0 if only `success` passes, 1 otherwise.

set -euo pipefail

cd "$(dirname "$0")/.."

passes() {
  CHECKS_RESULT="$1" "${MAKE:-make}" --no-print-directory ci-result >/dev/null 2>&1
}

if ! passes success; then
  echo "FAIL: make ci-result rejects the result 'success'"
  exit 1
fi

for result in failure cancelled skipped ""; do
  if passes "$result"; then
    echo "FAIL: make ci-result accepts the result '$result'"
    exit 1
  fi
done

if env -u CHECKS_RESULT "${MAKE:-make}" --no-print-directory ci-result >/dev/null 2>&1; then
  echo "FAIL: make ci-result passes without CHECKS_RESULT"
  exit 1
fi

echo "OK: make ci-result passes for 'success' only"
