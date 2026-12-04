#!/usr/bin/env bash
# download the official prebuilt ps3dev nightly (Path A) for verification
set -euo pipefail
TAG=${1:-nightly-2026-11-16}
DEST=${2:-/usr/local/src/ps3dev-prebuilt}
mkdir -p "$DEST"
cd "$DEST"
URL="https://github.com/ps3dev/ps3dev/releases/download/$TAG/ps3dev-linux-X64.tar.gz"
echo "downloading $URL"
curl -L --fail --retry 3 --retry-delay 5 -o "ps3dev-linux-X64-$TAG.tar.gz" "$URL"
ls -l "ps3dev-linux-X64-$TAG.tar.gz"
sha256sum "ps3dev-linux-X64-$TAG.tar.gz"
echo "done"
