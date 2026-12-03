#!/bin/sh
set -eu
ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
BUILD_ROOT="$ROOT/build"
DEPS_DIR="$BUILD_ROOT/deps/ca-bundle"
mkdir -p "$DEPS_DIR"
for tool in curl sha256sum wc grep mktemp mv tr awk; do
    command -v "$tool" >/dev/null 2>&1 || {
        printf 'Missing required tool: %s\n' "$tool" >&2
        exit 1
    }
done
TMP_DIR=$(mktemp -d "$BUILD_ROOT/.ca-bundle.XXXXXX")
cleanup() { rm -rf "$TMP_DIR"; }
trap cleanup EXIT HUP INT TERM

# Pin one reviewed Mozilla-derived extract. Fetching its .sha256 sidecar in a
# separate request can race a CDN/cache update and compare different versions.
# This digest is for curl.se/ca/cacert.pem with Mozilla data dated 2026-12-03.
EXPECTED_SHA256="e356a5219f234da64b8589947e3a6f1ed9fc0906358c8d354d804bf3c0ff2f12"
EXPECTED_MOZILLA_DATE="Thu Dec  3 04:12:02 2026 GMT"
curl --fail --location --retry 3 --retry-all-errors https://curl.se/ca/cacert.pem --output "$TMP_DIR/cacert.pem"

actual_sha256=$(sha256sum "$TMP_DIR/cacert.pem" | awk '{print $1}')
if [ "$actual_sha256" != "$EXPECTED_SHA256" ]; then
    printf 'Mozilla CA bundle SHA-256 mismatch.\nExpected: %s\nActual:   %s\n' "$EXPECTED_SHA256" "$actual_sha256" >&2
    printf 'Downloaded bundle provenance header:\n'
    sed -n '1,8p' "$TMP_DIR/cacert.pem"
    printf 'Downloaded bundle byte count: '
    wc -c < "$TMP_DIR/cacert.pem"
    exit 1
fi
size=$(wc -c < "$TMP_DIR/cacert.pem" | tr -d ' ')
cert_count=$(grep -c '^-----BEGIN CERTIFICATE-----$' "$TMP_DIR/cacert.pem" || true)
if [ "$size" -lt 100000 ] || [ "$size" -gt 524288 ] || [ "$cert_count" -lt 80 ] || [ "$cert_count" -gt 250 ]; then
    printf 'CA bundle outside expected bounds (%s bytes, %s certs).\n' "$size" "$cert_count" >&2
    exit 1
fi
grep -Fq "Certificate data from Mozilla as of: $EXPECTED_MOZILLA_DATE" "$TMP_DIR/cacert.pem" || {
    printf 'Mozilla CA bundle date marker does not match the pinned release.\n' >&2
    exit 1
}
grep -q '^-----END CERTIFICATE-----$' "$TMP_DIR/cacert.pem"
mv "$TMP_DIR/cacert.pem" "$DEPS_DIR/cacert.pem"
printf 'Verified pinned Mozilla CA bundle: %s bytes, %s certificates, SHA-256 %s\n' "$size" "$cert_count" "$actual_sha256"
