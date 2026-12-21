/* Regression test for Huff_CopyTree: a copy of a Huffman tree must be the
 * tree that the same updates would have made in its place, byte for byte,
 * and must decode what the original encodes. MSG_initHuffman copies the
 * network messages' decompressor from their compressor this way. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "q_shared.h"
#include "qcommon.h"

static int failures;

#define CHECK(cond, msg) do { if (!(cond)) { printf("FAIL %s\n", msg); failures++; } } while (0)

/* skewed toward small values, as message bytes are, every value seen */
static byte huffman_test_symbol(unsigned *seed)
{
	*seed = *seed * 1103515245u + 12345u;
	return (byte)(((*seed >> 16) & 0xff) >> ((*seed >> 8) & 3));
}

int main(void)
{
	static huffman_t h;
	static huff_t expected, elsewhere;
	static byte plain[4096], packed[8192];
	unsigned seed = 1;
	int i, offset, ch, ok;

	Huff_Init(&h);
	for (i = 0; i < 256; i++) {
		Huff_addRef(&h.compressor, (byte)i);
		Huff_addRef(&h.decompressor, (byte)i);
	}
	for (i = 0; i < 200000; i++) {
		byte s = huffman_test_symbol(&seed);
		Huff_addRef(&h.compressor, s);
		Huff_addRef(&h.decompressor, s);
	}

	/* in place of the decompressor, as MSG_initHuffman does */
	memcpy(&expected, &h.decompressor, sizeof(expected));
	Huff_CopyTree(&h.decompressor, &h.compressor);
	h.decompressor.ltail = &h.decompressor.nodeList[0];
	CHECK(!memcmp(&expected, &h.decompressor, sizeof(expected)),
		"a copied tree differs from the one the same updates make");

	/* and somewhere else: it decodes what the compressor encodes */
	Huff_CopyTree(&elsewhere, &h.compressor);
	for (i = 0; i < (int)sizeof(plain); i++)
		plain[i] = huffman_test_symbol(&seed);
	memset(packed, 0, sizeof(packed));
	offset = 0;
	for (i = 0; i < (int)sizeof(plain); i++)
		Huff_offsetTransmit(&h.compressor, plain[i], packed, &offset, (int)sizeof(packed) * 8);
	ok = 1;
	offset = 0;
	for (i = 0; i < (int)sizeof(plain) && ok; i++) {
		Huff_offsetReceive(elsewhere.tree, &ch, packed, &offset, (int)sizeof(packed) * 8);
		ok = ch == plain[i];
	}
	CHECK(ok, "a copied tree does not decode what the original encodes");

	if (failures)
		return 1;
	printf("ok   Huffman trees copy exactly\n");
	return 0;
}
