#include "disc_read.h"

#include <stdint.h>
#include <psxcd.h>

#define SECTOR_SIZE 2048

int disc_init(void) {
	return CdInit() ? DISC_OK : DISC_ERR_NO_DRIVE;
}

int disc_read_file(const char *path, void *dst, size_t cap, size_t *out_size) {
	CdlFILE file;
	if (!CdSearchFile(&file, path))
		return DISC_ERR_NOT_FOUND;

	size_t size    = (size_t) file.size;
	size_t sectors = (size + SECTOR_SIZE - 1) / SECTOR_SIZE;
	if (sectors * SECTOR_SIZE > cap)
		return DISC_ERR_TOO_BIG;

	CdControl(CdlSetloc, &file.pos, 0);
	if (!CdRead((int) sectors, (uint32_t *) dst, CdlModeSpeed))
		return DISC_ERR_READ;
	if (CdReadSync(0, 0) < 0)
		return DISC_ERR_READ;

	*out_size = size;
	return DISC_OK;
}

const char *disc_error_text(int err) {
	switch (err) {
	case DISC_OK:            return "ok";
	case DISC_ERR_NO_DRIVE:  return "CD drive not ready";
	case DISC_ERR_NOT_FOUND: return "GAME.GB not found on disc";
	case DISC_ERR_TOO_BIG:   return "GAME.GB is too large";
	case DISC_ERR_READ:      return "disc read error";
	default:                 return "unknown error";
	}
}
