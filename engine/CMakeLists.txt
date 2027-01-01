cmake_minimum_required(VERSION 3.21)

project(
	pkmn-ps1-engine
	LANGUAGES    C CXX ASM
	VERSION      1.0.0
	DESCRIPTION  "Native PlayStation 1 engine for Pokemon Red/Blue (reads the user's ROM from the disc)"
)

# The engine sits high in memory, with the ROM below it (see src/main.c and the builder's
# src/pack.rs). That takes the SDK's linker script with a different start address.
file(READ ${PSN00BSDK_LDSCRIPTS}/exe.ld LDSCRIPT)
string(REPLACE "ORIGIN = 0x80010000, LENGTH = 0x7f0000" "ORIGIN = 0x80150000, LENGTH = 0x0a0000" MOVED "${LDSCRIPT}")
if(MOVED STREQUAL LDSCRIPT)
	message(FATAL_ERROR "The SDK's exe.ld is not the one this expects")
endif()
file(WRITE ${CMAKE_CURRENT_BINARY_DIR}/ldscripts/exe.ld "${MOVED}")
set(PSN00BSDK_LDSCRIPTS ${CMAKE_CURRENT_BINARY_DIR}/ldscripts)

psn00bsdk_add_executable(engine GPREL
	src/main.c
	src/irq.c
	src/video.c
	src/spu_out.c
	src/save_card.c
	src/unpack.c
	src/gb_header.c
	src/gb_emu.c
	src/gb_cpu.c
	src/gb_apu.c
)

target_compile_options(engine PRIVATE -Wall -Wextra -fno-strict-aliasing)

# The interpreter is one function that jumps through a table. These passes would
# duplicate its shared dispatch into every handler, which overflows the PS1's 4 KiB
# instruction cache.
set_source_files_properties(src/gb_cpu.c PROPERTIES COMPILE_OPTIONS
	"-fno-gcse;-fno-reorder-blocks-and-partition")
