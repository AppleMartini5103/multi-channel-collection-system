#!/usr/bin/env bash
# Makes the certificates of a TEST setup: one self-signed CA, and a certificate for the status
# server and for the broker signed by it. For a closed test network only: the keys are not
# protected by a password and the CA is nobody's but yours.
#
#   tools/make_test_certs.sh [output_dir]        default: certs
#
# Output
#   ca.crt                    give this to the collector (tls.ca_file) and to the server (--tls-ca)
#   server.crt, server.key    status server (--tls-cert, --tls-key)
#   broker.crt, broker.key    MQTT broker
#   ca.key                    signs new certificates. keep it out of every container
#
# The certificates name localhost, 127.0.0.1 and the service names of compose.yaml (server,
# broker). A collector that reaches them under another name or address will refuse them: add
# the name to SERVER_NAMES / BROKER_NAMES below and run the script again.
# Needs the openssl command (Git for Windows ships one).
set -euo pipefail

OUTPUT_DIR="${1:-certs}"
DAYS=365
SERVER_NAMES="DNS:localhost,DNS:server,IP:127.0.0.1"
BROKER_NAMES="DNS:localhost,DNS:broker,IP:127.0.0.1"

if ! command -v openssl > /dev/null 2>&1; then
    echo "[ERROR] openssl was not found on PATH" >&2
    exit 1
fi
# Git Bash would rewrite the "/CN=..." subjects into Windows paths
export MSYS_NO_PATHCONV=1

mkdir -p "$OUTPUT_DIR"
cd "$OUTPUT_DIR"

echo "[1/3] CA"
openssl req -x509 -newkey rsa:2048 -nodes -sha256 -days "$DAYS" \
    -keyout ca.key -out ca.crt -subj "/CN=collection-system test CA" \
    -addext "basicConstraints=critical,CA:TRUE" -addext "keyUsage=critical,keyCertSign,cRLSign" 2> /dev/null

issue() {
    local name="$1" names="$2"
    openssl req -newkey rsa:2048 -nodes -sha256 -keyout "$name.key" -out "$name.csr" -subj "/CN=$name" 2> /dev/null
    printf 'subjectAltName=%s\nbasicConstraints=CA:FALSE\nkeyUsage=digitalSignature,keyEncipherment\nextendedKeyUsage=serverAuth\n' \
        "$names" > "$name.ext"
    openssl x509 -req -in "$name.csr" -CA ca.crt -CAkey ca.key -CAcreateserial -sha256 -days "$DAYS" \
        -extfile "$name.ext" -out "$name.crt" 2> /dev/null
    rm -f "$name.csr" "$name.ext"
    openssl verify -CAfile ca.crt "$name.crt" > /dev/null
}

echo "[2/3] status server ($SERVER_NAMES)"
issue server "$SERVER_NAMES"
echo "[3/3] broker ($BROKER_NAMES)"
issue broker "$BROKER_NAMES"
rm -f ca.srl
# the containers read the keys as another user
chmod 644 server.key broker.key 2> /dev/null || true

echo "[OK] certificates are in $OUTPUT_DIR, valid for $DAYS days"
