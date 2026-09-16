#!/bin/bash

set -euo pipefail

identity_name="${AUTOJANKYBORDERS_SIGNING_IDENTITY:-AutoJankyBorders Local Code Signing}"
signing_identifier="com.spoulin.autojankyborders"
binary_path="${1:-$(brew --prefix)/opt/autojankyborders/bin/borders}"

if [ ! -x "$binary_path" ]; then
  echo "AutoJankyBorders executable not found: $binary_path" >&2
  exit 1
fi

if ! security find-identity -v -p codesigning 2>/dev/null \
  | grep -Fq "\"$identity_name\""; then
  echo "Code-signing identity not found: $identity_name" >&2
  echo "Run scripts/create-local-signing-identity.sh first." >&2
  exit 1
fi

resolved_binary="$(realpath "$binary_path")"
codesign --force \
  --sign "$identity_name" \
  --identifier "$signing_identifier" \
  --timestamp=none \
  "$resolved_binary"

codesign --verify --strict --verbose=2 "$resolved_binary"
echo "Signed: $resolved_binary"
codesign --display --requirements - "$resolved_binary" 2>&1
