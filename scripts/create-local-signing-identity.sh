#!/bin/bash

set -euo pipefail

identity_name="AutoJankyBorders Local Code Signing"
keychain_path="${AUTOJANKYBORDERS_KEYCHAIN:-$HOME/Library/Keychains/login.keychain-db}"

if security find-identity -v -p codesigning "$keychain_path" 2>/dev/null \
  | grep -Fq "\"$identity_name\""; then
  echo "Signing identity already exists: $identity_name"
  exit 0
fi

if ! command -v openssl >/dev/null 2>&1; then
  echo "OpenSSL is required to create the local signing identity." >&2
  exit 1
fi

temporary_directory="$(mktemp -d)"
trap 'rm -rf "$temporary_directory"' EXIT
export RANDFILE="$temporary_directory/.rnd"

cat > "$temporary_directory/openssl.cnf" <<EOF
[req]
distinguished_name = subject
x509_extensions = extensions
prompt = no

[subject]
CN = $identity_name
O = AutoJankyBorders

[extensions]
basicConstraints = critical,CA:FALSE
keyUsage = critical,digitalSignature
extendedKeyUsage = critical,codeSigning
subjectKeyIdentifier = hash
authorityKeyIdentifier = keyid,issuer
EOF

openssl req -new -newkey rsa:3072 -nodes -x509 -days 3650 \
  -config "$temporary_directory/openssl.cnf" \
  -keyout "$temporary_directory/private-key.pem" \
  -out "$temporary_directory/certificate.pem"

archive_password="$(openssl rand -hex 24)"
openssl pkcs12 -export -legacy \
  -inkey "$temporary_directory/private-key.pem" \
  -in "$temporary_directory/certificate.pem" \
  -name "$identity_name" \
  -passout "pass:$archive_password" \
  -out "$temporary_directory/identity.p12"

security import "$temporary_directory/identity.p12" \
  -k "$keychain_path" \
  -P "$archive_password" \
  -T /usr/bin/codesign

if [ "${AUTOJANKYBORDERS_SKIP_TRUST:-0}" != "1" ]; then
  security add-trusted-cert -r trustRoot -p codeSign \
    -k "$keychain_path" "$temporary_directory/certificate.pem"
fi

if ! security find-identity -v -p codesigning "$keychain_path" \
  | grep -Fq "\"$identity_name\""; then
  echo "The certificate was imported but is not available as a valid code-signing identity." >&2
  exit 1
fi

echo "Created local signing identity: $identity_name"
echo "Keep this identity in your login keychain so future builds retain the same code identity."
