#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
# Generate test-only mTLS credentials in the build tree.
set -euo pipefail
out_dir=${1:?usage: generate.sh OUT_DIR}
openssl=${OPENSSL:-openssl}
umask 077
mkdir -p "$out_dir"
cd "$out_dir"
"$openssl" req -x509 -newkey ec -pkeyopt ec_paramgen_curve:P-256 -noenc \
  -subj '/CN=Example Test Root' -days 30 \
  -addext 'basicConstraints=critical,CA:TRUE' -addext 'keyUsage=critical,keyCertSign,cRLSign' \
  -keyout ca.key -out ca.pem
identity() {
  local name=$1 usage=$2 serial=$3
  "$openssl" req -newkey ec -pkeyopt ec_paramgen_curve:P-256 -noenc \
    -subj "/CN=$name" -keyout "$name.key" -out "$name.csr"
  {
    printf 'basicConstraints=critical,CA:FALSE\nkeyUsage=critical,digitalSignature\nextendedKeyUsage=%s\n' "$usage"
    if [[ $usage == serverAuth ]]; then
      printf 'subjectAltName=DNS:localhost,IP:127.0.0.1\n'
    fi
  } > "$name.ext"
  "$openssl" x509 -req -in "$name.csr" -CA ca.pem -CAkey ca.key -set_serial "$serial" \
    -days 30 -extfile "$name.ext" -out "$name.pem"
}
identity server serverAuth 1
identity client clientAuth 2
identity renewed clientAuth 3
rm -f ca.key ./*.csr ./*.ext
