cmake_minimum_required(VERSION 3.21)

project(
	pkmn-ps1-engine
	LANGUAGES    C CXX ASM
	VERSION      0.1.0
	DESCRIPTION  "Native PlayStation 1 engine for Pokemon Red/Blue (reads the user's ROM from the disc)"
)

psn00bsdk_add_executable(engine GPREL
	src/main.c
	src/disc_read.c
	src/gb_header.c
	src/gb_emu.c
)
