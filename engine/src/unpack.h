/* Decompressor for the ROM (compressor: src/pack.rs in the builder). */
#ifndef UNPACK_H
#define UNPACK_H

#include <stddef.h>
#include <stdint.h>

/* Unpacks exactly dst_len bytes. Returns 1, or 0 if the data is damaged. The two may
 * overlap if src ends far enough behind dst. */
int unpack(uint8_t *dst, size_t dst_len, const uint8_t *src, size_t src_len);

#endif
