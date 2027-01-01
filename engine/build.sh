#!/usr/bin/env bash
# Local engine build. Requires PSn00bSDK (https://github.com/Lameguy64/PSn00bSDK/releases)
# and cmake + ninja. Set PSN00BSDK to the SDK folder, e.g. ~/psn00bsdk/PSn00bSDK-0.24-Linux
set -euo pipefail
: "${PSN00BSDK:?set PSN00BSDK to your PSn00bSDK install folder}"
export PSN00BSDK_LIBS="$PSN00BSDK/lib/libpsn00b"
export PATH="$PSN00BSDK/bin:$PATH"
cd "$(dirname "$0")"

bash tests/run.sh

# The resulting PS-X EXE is then embedded by Cargo into the desktop builder.

cmake --preset default
cmake --build build
echo "Built: $(pwd)/build/engine.exe  (the Rust builder embeds this on its next 'cargo build')"
