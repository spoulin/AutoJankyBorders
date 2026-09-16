#!/bin/bash

set -euo pipefail

repository_directory="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
formula="spoulin/autojankyborders/autojankyborders"

if ! security find-identity -v -p codesigning 2>/dev/null \
  | grep -Fq '"AutoJankyBorders Local Code Signing"'; then
  "$repository_directory/scripts/create-local-signing-identity.sh"
fi

brew services stop autojankyborders 2>/dev/null || true
brew upgrade --fetch-HEAD "$formula"
"$repository_directory/scripts/sign-installed-binary.sh"
brew services start autojankyborders

echo "AutoJankyBorders was updated, signed, and restarted."
