#!/usr/bin/env bash
# Fetches OpenCASCADE Technology at the pinned release commit into ./occt.
set -euo pipefail

REPO_URL="https://github.com/Open-Cascade-SAS/OCCT.git"
TAG="V8_0_2"
COMMIT="83f9abe9477af36e4ca218e1468068aed052779f"
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
DEST="$ROOT/occt"

if [ -d "$DEST/src" ]; then
  existing="$(git -C "$DEST" rev-parse HEAD 2>/dev/null || true)"
  if [ "$existing" = "$COMMIT" ]; then
    echo "OCCT already present at pinned commit $COMMIT"
    exit 0
  fi
  echo "OCCT present at ${existing:-unknown} but pin is $COMMIT; re-fetching"
  rm -rf "$DEST"
fi

echo "Cloning OCCT $TAG ($COMMIT) ..."
git clone --depth 1 --branch "$TAG" "$REPO_URL" "$DEST"

actual="$(git -C "$DEST" rev-parse HEAD)"
if [ "$actual" != "$COMMIT" ]; then
  echo "OCCT commit mismatch: expected $COMMIT, got $actual (tag $TAG moved?)" >&2
  exit 1
fi
echo "OCCT ready at $actual"
