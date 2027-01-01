/* The format is that of LZ4 blocks: a token with a literal count and a match length, the
 * literals, and a 16-bit distance back. It ends with literals, when the output is full. */
#include "unpack.h"

int unpack(uint8_t *dst, size_t dst_len, const uint8_t *src, size_t src_len) {
	uint8_t *out = dst, *end = dst + dst_len;
	const uint8_t *in = src, *in_end = src + src_len;
	for (;;) {
		const uint8_t *from;
		size_t n, distance;
		unsigned token, b;
		if (in >= in_end) return 0;
		token = *in++;

		n = token >> 4;
		if (n == 15)
			do {
				if (in >= in_end) return 0;
				n += b = *in++;
			} while (b == 255);
		if (n > (size_t)(end - out) || n > (size_t)(in_end - in)) return 0;
		while (n--) *out++ = *in++;
		if (out == end) return 1;

		if (in_end - in < 2) return 0;
		distance = in[0] | (size_t)in[1] << 8;
		in += 2;
		n = token & 15;
		if (n == 15)
			do {
				if (in >= in_end) return 0;
				n += b = *in++;
			} while (b == 255);
		n += 4;
		if (!distance || distance > (size_t)(out - dst) || n > (size_t)(end - out)) return 0;
		from = out - distance;
		while (n--) *out++ = *from++;
		if (out == end) return 1;
	}
}
