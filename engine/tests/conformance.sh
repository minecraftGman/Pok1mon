#!/usr/bin/env bash
# Runs public Game Boy test ROMs against the emulator core: blargg's CPU, timing and sound
# tests and Matt Currie's dmg-acid2 picture test. They are downloaded into the directory
# given (default: a temporary one). Needs git, curl and a C compiler, not the PS1 SDK.
set -euo pipefail
cd "$(dirname "$0")/.."
dir="${1:-$(mktemp -d)}"
mkdir -p "$dir"

roms="$dir/gb-test-roms"
if [ ! -d "$roms" ]; then
	git clone -q https://github.com/retrio/gb-test-roms "$roms"
	git -C "$roms" checkout -q c240dd7d700e5c0b00a7bbba52b53e4ee67b5f15
fi
acid="$dir/dmg-acid2.gb"
[ -f "$acid" ] || curl -fsSL -o "$acid" \
	https://github.com/mattcurrie/dmg-acid2/releases/download/v1.0/dmg-acid2.gb

cc -O2 -Wall -Wextra -Werror -Isrc src/gb_emu.c src/gb_cpu.c src/gb_apu.c tests/run_rom.c -o "$dir/run_rom"

failed=0
check() { # name, frames, expected text, rom
	if "$dir/run_rom" "$4" "$2" | grep -q "$3"; then
		echo "ok    $1"
	else
		echo "FAIL  $1"
		failed=1
	fi
}
check cpu_instrs   3600 "Passed all tests" "$roms/cpu_instrs/cpu_instrs.gb"
check instr_timing 800  "Passed"           "$roms/instr_timing/instr_timing.gb"
for t in "$roms"/mem_timing/individual/*.gb; do
	check "mem_timing/$(basename "$t" .gb)" 600 "Passed" "$t"
done
# 09, 10 and 12 cover the CPU touching wave RAM in the middle of a note, which this
# emulator does not reproduce.
for n in 01 02 03 04 05 06 07 08 11; do
	t=$(echo "$roms"/dmg_sound/rom_singles/"$n"-*.gb)
	check "dmg_sound/$(basename "$t" .gb)" 2000 "Passed" "$t"
done
check dmg-acid2 30 "picture b312e6f6" "$acid"
exit $failed
