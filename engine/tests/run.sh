#!/usr/bin/env bash
# Host-side unit tests for the code that does not depend on the PS1 SDK.
set -euo pipefail
cd "$(dirname "$0")/.."
out="$(mktemp -d)"
trap 'rm -rf "$out"' EXIT
flags="-g -Wall -Wextra -Werror -Isrc"
cc $flags src/gb_header.c tests/test_gb_header.c -o "$out/test_gb_header"
"$out/test_gb_header"
cc $flags src/gb_emu.c src/gb_cpu.c src/gb_apu.c tests/test_gb_emu.c -o "$out/test_gb_emu"
"$out/test_gb_emu"
cc $flags src/unpack.c tests/test_unpack.c -o "$out/test_unpack"
"$out/test_unpack"
