#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "unpack.h"

int main(void) {
	/* 3 literals, then 6 bytes from distance 3, then 1 literal. */
	static const uint8_t good[] = {0x32, 'a', 'b', 'c', 3, 0, 0x10, '!'};
	static const uint8_t far[] = {0x32, 'a', 'b', 'c', 4, 0, 0x10, '!'};
	uint8_t out[400], packed[24];
	size_t i;
	assert(unpack(out, 10, good, sizeof(good)) && !memcmp(out, "abcabcabc!", 10));
	assert(unpack(out, 9, good, sizeof(good))); /* may end on a match */
	assert(!unpack(out, 11, good, sizeof(good)));
	assert(!unpack(out, 8, good, sizeof(good)));
	for (i = 0; i < sizeof(good); i++) assert(!unpack(out, 10, good, i));
	assert(!unpack(out, 10, far, sizeof(far)));
	/* Extended lengths: 1 literal, a match of 4 + 15 + 255 + 25 = 299. */
	memcpy(packed, (const uint8_t[]){0x1F, 'x', 1, 0, 255, 25}, 6);
	assert(unpack(out, 300, packed, 6));
	for (i = 0; i < 300; i++) assert(out[i] == 'x');
	puts("unpack tests passed");
	return 0;
}
