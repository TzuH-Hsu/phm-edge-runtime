#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
# Generates the signature test data into OUT_DIR at test time. Test-only keys and
# certificates with invented names; nothing this script writes is committed.
set -euo pipefail
OUT_DIR=${1:?usage: generate.sh OUT_DIR}
OPENSSL=${OPENSSL:-openssl}
umask 077
mkdir -p "$OUT_DIR"
cd "$OUT_DIR"
# Build fixtures in a fresh private directory and discard its keys even on failure.
fixture_dir=$PWD
scratch=$(mktemp -d "$fixture_dir/generation.XXXXXX")
trap 'rm -rf "$scratch"' EXIT
cd "$scratch"

key() { "$OPENSSL" genpkey -algorithm EC -pkeyopt ec_paramgen_curve:P-256 -out "$1.key"; }

ca_conf() {  # $1 = CA name
  mkdir -p "$1.ca/new"
  : > "$1.ca/index.txt"
  echo 1000 > "$1.ca/serial"
  echo 1000 > "$1.ca/crlnumber"
  cat > "$1.ca/ca.cnf" <<CNF
[ca]
default_ca = this_ca
[this_ca]
dir = $PWD/$1.ca
database = \$dir/index.txt
serial = \$dir/serial
crlnumber = \$dir/crlnumber
new_certs_dir = \$dir/new
certificate = $PWD/$1.pem
private_key = $PWD/$1.key
default_md = sha256
policy = any
unique_subject = no
copy_extensions = none
x509_extensions = signer_ext
[crl_scope]
issuingDistributionPoint = critical,@scope
[scope]
onlysomereasons = keyCompromise
[crl_indirect]
issuingDistributionPoint = critical,@indirect
[indirect]
indirectCRL = TRUE
[crl_delta]
2.5.29.27 = critical, DER:02:01:01
[intermediate_ext]
basicConstraints = critical, CA:TRUE
keyUsage = critical, keyCertSign, cRLSign
subjectKeyIdentifier = hash
authorityKeyIdentifier = keyid
[any]
commonName = supplied
[signer_ext]
basicConstraints = critical, CA:FALSE
keyUsage = critical, digitalSignature
subjectKeyIdentifier = hash
authorityKeyIdentifier = keyid
CNF
}

root() {  # $1 = name
  key "$1"
  "$OPENSSL" req -x509 -new -key "$1.key" -subj "/CN=Example Test Root ${2:-$1}" -days 3650 -sha256 \
    -addext "basicConstraints=critical,CA:TRUE" -addext "keyUsage=critical,keyCertSign,cRLSign" \
    -out "$1.pem"
  ca_conf "$1"
}

signer() {  # $1 = name, $2 = CA, $3 = Subject CN, $4 = notBefore, $5 = notAfter
  key "$1"
  "$OPENSSL" req -new -key "$1.key" -subj "/CN=$3" -out "$1.csr"
  "$OPENSSL" ca -batch -notext -config "$2.ca/ca.cnf" -startdate "$4" -enddate "$5" \
    -in "$1.csr" -out "$1.pem"
}

root root-a
root root-b
root root-x
root root-wrong-key root-a
root intermediate
signer signer-a       root-a phm-release-model 20260101000000Z 20360101000000Z
signer signer-b       root-b phm-release-model 20260101000000Z 20360101000000Z
signer signer-app     root-a phm-release-app 20260101000000Z 20360101000000Z
signer signer-x       root-x phm-release-model 20260101000000Z 20360101000000Z
signer signer-revoked root-a phm-release-model 20260101000000Z 20360101000000Z
signer signer-expired root-a phm-release-model 20200101000000Z 20210101000000Z
signer signer-future  root-a phm-release-model 20400101000000Z 20500101000000Z

"$OPENSSL" x509 -in signer-revoked.pem -noout -serial | cut -d= -f2 > root-b.ca/serial
signer signer-collision root-b phm-release-model 20260101000000Z 20360101000000Z
"$OPENSSL" req -new -key intermediate.key -subj "/CN=Example Test Intermediate" \
  -out intermediate.csr
"$OPENSSL" ca -batch -notext -config root-a.ca/ca.cnf -extensions intermediate_ext \
  -startdate 20260101000000Z -enddate 20360101000000Z -in intermediate.csr -out intermediate.pem
signer signer-intermediate intermediate phm-release-model 20260101000000Z 20360101000000Z

crl() {
  local issuer=$1 output=$2
  shift 2
  "$OPENSSL" ca -config "$issuer.ca/ca.cnf" -gencrl \
    -crl_lastupdate 20250101000000Z -crl_nextupdate 20250102000000Z -out "$output" "$@"
}
crl root-a root-a-before.crl.pem
crl root-wrong-key wrong-key.crl.pem
"$OPENSSL" ca -config root-a.ca/ca.cnf -revoke signer-revoked.pem
crl root-a root-a.crl.pem
crl root-b root-b.crl.pem
crl root-a scoped.crl.pem -crlexts crl_scope
crl root-a indirect.crl.pem -crlexts crl_indirect
crl root-a delta.crl.pem -crlexts crl_delta
"$OPENSSL" ca -config root-a.ca/ca.cnf -revoke signer-expired.pem -crl_reason certificateHold
crl root-a hold.crl.pem

mkdir -p trust-one trust-two trust-b trust-empty trust-leaf
cp signer-a.pem trust-leaf/
cp root-a.pem trust-one/
cp root-b.pem trust-b/
cp root-a.pem root-b.pem trust-two/
cat root-a.pem root-b.pem > roots.pem
cat root-a.crl.pem root-b.crl.pem > revocation-list.pem
cat root-a-before.crl.pem root-b.crl.pem > crls-before-revocation.pem
: > retired-none.txt
: > empty.crl.pem
"$OPENSSL" x509 -in root-a.pem -pubkey -noout | "$OPENSSL" pkey -pubin -outform DER |
  "$OPENSSL" dgst -sha256 -r | cut -d' ' -f1 > retired-a.txt

cat > manifest.json <<'JSON'
{
  "schema_version": 1,
  "channel": "model",
  "min_upgrade_from": null,
  "runtime_contract": 3,
  "model": {
    "model_id": "example-model",
    "version": "2.2.0",
    "path": "model.bin",
    "sha256": "88d4266fd4e6338d13b845fcf289579d209c897823b9217da3e161936f031589"
  },
  "input": {
    "feature_contract": {
      "feature_set_version": 2
    }
  }
}
JSON
sed 's/"2\.2\.0"/"2.2.1"/' manifest.json > manifest-tampered.json
printf '%s\n' '{"channel":"app","version":"2.2.0"}' > manifest-app.json

sign() {  # $1 = signer name, $2 = output file, $3 = optional manifest file
  "$OPENSSL" cms -sign -binary -md sha256 -in "${3:-manifest.json}" -signer "$1.pem" -inkey "$1.key" \
    -outform DER -out "$2"
}
sign signer-a       sig-root-a.der
sign signer-b       sig-root-b.der
sign signer-app     sig-app.der
sign signer-app     sig-app-manifest.der manifest-app.json
sign signer-x       sig-unrelated.der
sign signer-revoked sig-revoked.der
sign signer-collision sig-serial-collision.der
"$OPENSSL" cms -sign -binary -md sha256 -in manifest.json -signer signer-intermediate.pem \
  -inkey signer-intermediate.key -certfile intermediate.pem -outform DER -out sig-intermediate.der
sign signer-expired sig-expired.der
sign signer-future  sig-not-yet-valid.der
"$OPENSSL" cms -sign -binary -md sha256 -nodetach -in manifest.json -signer signer-a.pem \
  -inkey signer-a.key -outform DER -out sig-attached.der

"$OPENSSL" cms -sign -binary -md sha256 -in manifest.json \
  -signer signer-a.pem -inkey signer-a.key -signer signer-b.pem -inkey signer-b.key \
  -outform DER -out sig-multiple.der
"$OPENSSL" cms -cmsout -inform DER -in sig-root-a.der -outform PEM -out sig-pem.pem

rm -f ./*.csr ./*.key
rm -rf ./*.ca
cp -R . "$fixture_dir"
