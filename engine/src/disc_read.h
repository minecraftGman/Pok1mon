#ifndef DISC_READ_H
#define DISC_READ_H

#include <stddef.h>

/* Error codes returned by disc_read_file(). */
enum {
	DISC_OK            =  0,
	DISC_ERR_NO_DRIVE  = -1,
	DISC_ERR_NOT_FOUND = -2,
	DISC_ERR_TOO_BIG   = -3,
	DISC_ERR_READ      = -4
};

/* Initialises the CD drive. Call once, after ResetGraph(). */
int disc_init(void);

/* Reads a whole file (e.g. "\\GAME.GB;1") into dst. dst must hold at least
 * cap bytes and be 4-byte aligned; the read rounds up to whole 2048-byte
 * sectors, so cap must be a multiple of 2048. */
int disc_read_file(const char *path, void *dst, size_t cap, size_t *out_size);

const char *disc_error_text(int err);

#endif
