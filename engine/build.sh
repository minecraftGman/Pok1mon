#!/usr/bin/env bash
# Local engine build. Requires PSn00bSDK (https://github.com/Lameguy64/PSn00bSDK/releases)
# and cmake + ninja. Set PSN00BSDK to the SDK folder, e.g. ~/psn00bsdk/PSn00bSDK-0.24-Linux
set -euo pipefail
: "${PSN00BSDK:?set PSN00BSDK to your PSn00bSDK install folder}"
export PSN00BSDK_LIBS="$PSN00BSDK/lib/libpsn00b"
export PATH="$PSN00BSDK/bin:$PATH"
cd "$(dirname "$0")"

# host-side unit test for the ROM header parser
cc -Wall -Wextra -Isrc src/gb_header.c tests/test_gb_header.c -o /tmp/test_gb_header && /tmp/test_gb_header

cmake --preset default
cmake --build build
echo "Built: $(pwd)/build/engine.exe  (the Rust builder embeds this on its next 'cargo build')"
