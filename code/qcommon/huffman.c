/*
===========================================================================
Copyright (C) 1999-2005 Id Software, Inc.

This file is part of Quake III Arena source code.

Quake III Arena source code is free software; you can redistribute it
and/or modify it under the terms of the GNU General Public License as
published by the Free Software Foundation; either version 2 of the License,
or (at your option) any later version.

Quake III Arena source code is distributed in the hope that it will be
useful, but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
GNU General Public License for more details.

You should have received a copy of the GNU General Public License
along with Quake III Arena source code; if not, write to the Free Software
Foundation, Inc., 51 Franklin St, Fifth Floor, Boston, MA  02110-1301  USA
===========================================================================
*/

/* This is based on the Adaptive Huffman algorithm described in Sayood's Data
 * Compression book.  The ranks are not actually stored, but implicitly defined
 * by the location of a node within a doubly-linked list */

#include "q_shared.h"
#include "qcommon.h"

static int			bloc = 0;

void	Huff_putBit( int bit, byte *fout, int *offset) {
	bloc = *offset;
	if ((bloc&7) == 0) {
		fout[(bloc>>3)] = 0;
	}
	fout[(bloc>>3)] |= bit << (bloc&7);
	bloc++;
	*offset = bloc;
}

int		Huff_getBloc(void)
{
	return bloc;
}

void	Huff_setBloc(int _bloc)
{
	bloc = _bloc;
}

int		Huff_getBit( byte *fin, int *offset) {
	int t;
	bloc = *offset;
	t = (fin[(bloc>>3)] >> (bloc&7)) & 0x1;
	bloc++;
	*offset = bloc;
	return t;
}

/* Add a bit to the output file (buffered) */
static void add_bit (char bit, byte *fout) {
	if ((bloc&7) == 0) {
		fout[(bloc>>3)] = 0;
	}
	fout[(bloc>>3)] |= bit << (bloc&7);
	bloc++;
}

/* Receive one bit from the input file (buffered) */
static int get_bit (byte *fin) {
	int t;
	t = (fin[(bloc>>3)] >> (bloc&7)) & 0x1;
	bloc++;
	return t;
}

static node_t **get_ppnode(huff_t* huff) {
	node_t **tppnode;
	if (!huff->freelist) {
		return &(huff->nodePtrs[huff->blocPtrs++]);
	} else {
		tppnode = huff->freelist;
		huff->freelist = (node_t **)*tppnode;
		return tppnode;
	}
}

static void free_ppnode(huff_t* huff, node_t **ppnode) {
	*ppnode = (node_t *)huff->freelist;
	huff->freelist = ppnode;
}

/* Swap the location of these two nodes in the tree */
static void swap (huff_t* huff, node_t *node1, node_t *node2) { 
	node_t *par1, *par2;

	par1 = node1->parent;
	par2 = node2->parent;

	if (par1) {
		if (par1->left == node1) {
			par1->left = node2;
		} else {
	      par1->right = node2;
		}
	} else {
		huff->tree = node2;
	}

	if (par2) {
		if (par2->left == node2) {
			par2->left = node1;
		} else {
			par2->right = node1;
		}
	} else {
		huff->tree = node1;
	}
  
	node1->parent = par2;
	node2->parent = par1;
}

/* Swap these two nodes in the linked list (update ranks) */
static void swaplist(node_t *node1, node_t *node2) {
	node_t *par1;

	par1 = node1->next;
	node1->next = node2->next;
	node2->next = par1;

	par1 = node1->prev;
	node1->prev = node2->prev;
	node2->prev = par1;

	if (node1->next == node1) {
		node1->next = node2;
	}
	if (node2->next == node2) {
		node2->next = node1;
	}
	if (node1->next) {
		node1->next->prev = node1;
	}
	if (node2->next) {
		node2->next->prev = node2;
	}
	if (node1->prev) {
		node1->prev->next = node1;
	}
	if (node2->prev) {
		node2->prev->next = node2;
	}
}

/* Do the increments */
static void increment(huff_t* huff, node_t *node) {
	node_t *lnode;

	if (!node) {
		return;
	}

	if (node->next != NULL && node->next->weight == node->weight) {
	    lnode = *node->head;
		if (lnode != node->parent) {
			swap(huff, lnode, node);
		}
		swaplist(lnode, node);
	}
	if (node->prev && node->prev->weight == node->weight) {
		*node->head = node->prev;
	} else {
	    *node->head = NULL;
		free_ppnode(huff, node->head);
	}
	node->weight++;
	if (node->next && node->next->weight == node->weight) {
		node->head = node->next->head;
	} else { 
		node->head = get_ppnode(huff);
		*node->head = node;
	}
	if (node->parent) {
		increment(huff, node->parent);
		if (node->prev == node->parent) {
			swaplist(node, node->parent);
			if (*node->head == node) {
				*node->head = node->parent;
			}
		}
	}
}

void Huff_addRef(huff_t* huff, byte ch) {
	node_t *tnode, *tnode2;
	if (huff->loc[ch] == NULL) { /* if this is the first transmission of this node */
		tnode = &(huff->nodeList[huff->blocNode++]);
		tnode2 = &(huff->nodeList[huff->blocNode++]);

		tnode2->symbol = INTERNAL_NODE;
		tnode2->weight = 1;
		tnode2->next = huff->lhead->next;
		if (huff->lhead->next) {
			huff->lhead->next->prev = tnode2;
			if (huff->lhead->next->weight == 1) {
				tnode2->head = huff->lhead->next->head;
			} else {
				tnode2->head = get_ppnode(huff);
				*tnode2->head = tnode2;
			}
		} else {
			tnode2->head = get_ppnode(huff);
			*tnode2->head = tnode2;
		}
		huff->lhead->next = tnode2;
		tnode2->prev = huff->lhead;
 
		tnode->symbol = ch;
		tnode->weight = 1;
		tnode->next = huff->lhead->next;
		if (huff->lhead->next) {
			huff->lhead->next->prev = tnode;
			if (huff->lhead->next->weight == 1) {
				tnode->head = huff->lhead->next->head;
			} else {
				/* this should never happen */
				tnode->head = get_ppnode(huff);
				*tnode->head = tnode2;
		    }
		} else {
			/* this should never happen */
			tnode->head = get_ppnode(huff);
			*tnode->head = tnode;
		}
		huff->lhead->next = tnode;
		tnode->prev = huff->lhead;
		tnode->left = tnode->right = NULL;
 
		if (huff->lhead->parent) {
			if (huff->lhead->parent->left == huff->lhead) { /* lhead is guaranteed to by the NYT */
				huff->lhead->parent->left = tnode2;
			} else {
				huff->lhead->parent->right = tnode2;
			}
		} else {
			huff->tree = tnode2; 
		}
 
		tnode2->right = tnode;
		tnode2->left = huff->lhead;
 
		tnode2->parent = huff->lhead->parent;
		huff->lhead->parent = tnode->parent = tnode2;
     
		huff->loc[ch] = tnode;
 
		increment(huff, tnode2->parent);
	} else {
		increment(huff, huff->loc[ch]);
	}
}

/* Get a symbol */
int Huff_Receive (node_t *node, int *ch, byte *fin) {
	while (node && node->symbol == INTERNAL_NODE) {
		if (get_bit(fin)) {
			node = node->right;
		} else {
			node = node->left;
		}
	}
	if (!node) {
		return 0;
//		Com_Error(ERR_DROP, "Illegal tree!");
	}
	return (*ch = node->symbol);
}

/* Get a symbol */
void Huff_offsetReceive (node_t *node, int *ch, byte *fin, int *offset, int maxoffset) {
	bloc = *offset;
	while (node && node->symbol == INTERNAL_NODE) {
		if (bloc >= maxoffset) {
			*ch = 0;
			*offset = maxoffset + 1;
			return;
		}
		if (get_bit(fin)) {
			node = node->right;
		} else {
			node = node->left;
		}
	}
	if (!node) {
		*ch = 0;
		return;
//		Com_Error(ERR_DROP, "Illegal tree!");
	}
	*ch = node->symbol;
	*offset = bloc;
}

/* Send the prefix code for this node */
static void send(node_t *node, node_t *child, byte *fout, int maxoffset) {
	if (node->parent) {
		send(node->parent, node, fout, maxoffset);
	}
	if (child) {
		if (bloc >= maxoffset) {
			bloc = maxoffset + 1;
			return;
		}
		if (node->right == child) {
			add_bit(1, fout);
		} else {
			add_bit(0, fout);
		}
	}
}

/* Send a symbol */
void Huff_transmit (huff_t *huff, int ch, byte *fout, int maxoffset) {
	int i;
	if (huff->loc[ch] == NULL) { 
		/* node_t hasn't been transmitted, send a NYT, then the symbol */
		Huff_transmit(huff, NYT, fout, maxoffset);
		for (i = 7; i >= 0; i--) {
			add_bit((char)((ch >> i) & 0x1), fout);
		}
	} else {
		send(huff->loc[ch], NULL, fout, maxoffset);
	}
}

void Huff_offsetTransmit (huff_t *huff, int ch, byte *fout, int *offset, int maxoffset) {
	bloc = *offset;
	send(huff->loc[ch], NULL, fout, maxoffset);
	*offset = bloc;
}

#define HUFF_CODE_MOST	24		/* so that one fits in 32 bits from any place in a byte */

void Huff_MakeCodes( huffCodes_t *codes, huff_t *huff ) {
	int		ch, i;

	Com_Memset( codes, 0, sizeof( *codes ) );
	codes->tree = huff;
	for ( ch = 0; ch < HMAX; ch++ ) {
		const node_t	*node = huff->loc[ch];
		unsigned		code = 0;
		int				length = 0;

		for ( ; node && node->parent; node = node->parent ) {
			code = code << 1 | ( node->parent->right == node );
			length++;
		}
		if ( !length || length > HUFF_CODE_MOST )
			continue;
		codes->code[ch] = code;
		codes->length[ch] = (byte)length;
		if ( length <= HUFF_LOOKUP_BITS )
			for ( i = code; i < 1 << HUFF_LOOKUP_BITS; i += 1 << length )
				codes->symbol[i] = (unsigned short)( ch | length << 9 );
	}
}

/* 24 at most. A byte that is begun is cleared, as Huff_putBit does it. */
void Huff_putBits( unsigned value, int bits, byte *fout, int *offset ) {
	const int	shift = *offset & 7;
	byte		*out = fout + ( *offset >> 3 );
	int			left = shift + bits;

	*offset += bits;
	value <<= shift;
	if ( shift ) {
		*out++ |= (byte)value;
		value >>= 8;
		left -= 8;
	}
	for ( ; left > 0; left -= 8, value >>= 8 )
		*out++ = (byte)value;
}

unsigned Huff_getBits( int bits, const byte *fin, int *offset ) {
	const int	shift = *offset & 7;
	const byte	*in = fin + ( *offset >> 3 );
	unsigned	value = in[0];

	if ( shift + bits > 8 )
		value |= in[1] << 8;
	if ( shift + bits > 16 )
		value |= in[2] << 16;
	*offset += bits;
	return value >> shift & ( ( 1u << bits ) - 1 );
}

void Huff_putSymbol( const huffCodes_t *codes, int ch, byte *fout, int *offset, int maxoffset ) {
	const int	length = codes->length[ch];

	if ( length && *offset + length <= maxoffset )
		Huff_putBits( codes->code[ch], length, fout, offset );
	else
		Huff_offsetTransmit( codes->tree, ch, fout, offset, maxoffset );
}

int Huff_getSymbol( const huffCodes_t *codes, byte *fin, int *offset, int maxoffset ) {
	int		ch, at = *offset;

	/* (all of the bits have to be there to look) */
	if ( at + HUFF_LOOKUP_BITS <= maxoffset ) {
		const int	found = codes->symbol[Huff_getBits( HUFF_LOOKUP_BITS, fin, &at )];

		if ( found ) {
			*offset += found >> 9;
			return found & 511;
		}
	}
	Huff_offsetReceive( codes->tree->tree, &ch, fin, offset, maxoffset );
	return ch;
}

void Huff_Decompress(msg_t *mbuf, int offset) {
	int			ch, cch, i, j, size;
	byte		seq[65536];
	byte*		buffer;
	huff_t		huff;

	size = mbuf->cursize - offset;
	buffer = mbuf->data + offset;

	if ( size <= 0 ) {
		return;
	}

	Com_Memset(&huff, 0, sizeof(huff_t));
	// Initialize the tree & list with the NYT node 
	huff.tree = huff.lhead = huff.ltail = huff.loc[NYT] = &(huff.nodeList[huff.blocNode++]);
	huff.tree->symbol = NYT;
	huff.tree->weight = 0;
	huff.lhead->next = huff.lhead->prev = NULL;
	huff.tree->parent = huff.tree->left = huff.tree->right = NULL;

	cch = buffer[0]*256 + buffer[1];
	// don't overflow with bad messages
	if ( cch > mbuf->maxsize - offset ) {
		cch = mbuf->maxsize - offset;
	}
	bloc = 16;

	for ( j = 0; j < cch; j++ ) {
		ch = 0;
		// don't overflow reading from the messages
		// FIXME: would it be better to have an overflow check in get_bit ?
		if ( (bloc >> 3) > size ) {
			seq[j] = 0;
			break;
		}
		Huff_Receive(huff.tree, &ch, buffer);				/* Get a character */
		if ( ch == NYT ) {								/* We got a NYT, get the symbol associated with it */
			ch = 0;
			for ( i = 0; i < 8; i++ ) {
				ch = (ch<<1) + get_bit(buffer);
			}
		}
    
		seq[j] = ch;									/* Write symbol */

		Huff_addRef(&huff, (byte)ch);								/* Increment node */
	}
	mbuf->cursize = cch + offset;
	Com_Memcpy(mbuf->data + offset, seq, cch);
}

extern 	int oldsize;

void Huff_Compress(msg_t *mbuf, int offset) {
	int			i, ch, size;
	byte		seq[65536];
	byte*		buffer;
	huff_t		huff;

	size = mbuf->cursize - offset;
	buffer = mbuf->data + offset;

	if (size<=0) {
		return;
	}

	Com_Memset(&huff, 0, sizeof(huff_t));
	// Add the NYT (not yet transmitted) node into the tree/list */
	huff.tree = huff.lhead = huff.loc[NYT] =  &(huff.nodeList[huff.blocNode++]);
	huff.tree->symbol = NYT;
	huff.tree->weight = 0;
	huff.lhead->next = huff.lhead->prev = NULL;
	huff.tree->parent = huff.tree->left = huff.tree->right = NULL;

	seq[0] = (size>>8);
	seq[1] = size&0xff;

	bloc = 16;

	for (i=0; i<size; i++ ) {
		ch = buffer[i];
		Huff_transmit(&huff, ch, seq, size<<3);						/* Transmit symbol */
		Huff_addRef(&huff, (byte)ch);								/* Do update */
	}

	bloc += 8;												// next byte

	mbuf->cursize = (bloc>>3) + offset;
	Com_Memcpy(mbuf->data+offset, seq, (bloc>>3));
}

/* Makes dst a copy of src. Every pointer in a huff_t points into the same
 * huff_t, so each moves by as far as dst is from src. */
#define HUFF_MOVED( p ) ( (p) ? (void *)( (byte *)(p) + delta ) : NULL )
void Huff_CopyTree(huff_t *dst, const huff_t *src) {
	ptrdiff_t	delta = (const byte *)dst - (const byte *)src;
	int			i;

	Com_Memcpy(dst, src, sizeof(*dst));
	dst->tree     = (node_t *)HUFF_MOVED(src->tree);
	dst->lhead    = (node_t *)HUFF_MOVED(src->lhead);
	dst->ltail    = (node_t *)HUFF_MOVED(src->ltail);
	dst->freelist = (node_t **)HUFF_MOVED(src->freelist);
	for (i = 0; i < HMAX + 1; i++) {
		dst->loc[i] = (node_t *)HUFF_MOVED(src->loc[i]);
	}
	for (i = 0; i < 768; i++) {
		const node_t	*s = &src->nodeList[i];
		node_t			*d = &dst->nodeList[i];

		d->left   = (node_t *)HUFF_MOVED(s->left);
		d->right  = (node_t *)HUFF_MOVED(s->right);
		d->parent = (node_t *)HUFF_MOVED(s->parent);
		d->next   = (node_t *)HUFF_MOVED(s->next);
		d->prev   = (node_t *)HUFF_MOVED(s->prev);
		d->head   = (node_t **)HUFF_MOVED(s->head);
		/* a free slot holds the next free slot, also inside src */
		dst->nodePtrs[i] = (node_t *)HUFF_MOVED(src->nodePtrs[i]);
	}
}
#undef HUFF_MOVED

static short Huff_Index(const huff_t *huff, const void *p) {
	const byte	*b = (const byte *)p;

	if (!p) {
		return 0;
	}
	if (b >= (const byte *)huff->nodeList && b < (const byte *)(huff->nodeList + 768)) {
		return (short)((const node_t *)p - huff->nodeList + 1);
	}
	return (short)-((node_t *const *)p - huff->nodePtrs + 1);
}

static void *Huff_Pointer(huff_t *huff, short index) {
	if (index > 0) {
		return &huff->nodeList[index - 1];
	}
	if (index < 0) {
		return &huff->nodePtrs[-index - 1];
	}
	return NULL;
}

/* Keeps a tree as data, every pointer in it as an index (huffTable_t). */
void Huff_SaveTree(huffTable_t *table, const huff_t *huff) {
	int	i;

	Com_Memset(table, 0, sizeof(*table));
	table->tree     = Huff_Index(huff, huff->tree);
	table->lhead    = Huff_Index(huff, huff->lhead);
	table->ltail    = Huff_Index(huff, huff->ltail);
	table->freelist = Huff_Index(huff, huff->freelist);
	table->blocNode = (short)huff->blocNode;
	table->blocPtrs = (short)huff->blocPtrs;
	for (i = 0; i < HMAX + 1; i++) {
		table->loc[i] = Huff_Index(huff, huff->loc[i]);
	}
	for (i = 0; i < 768; i++) {
		const node_t		*n = &huff->nodeList[i];
		huffTableNode_t		*t = &table->nodes[i];

		/* a slot holds a node, or on the free list the next free slot */
		table->nodePtrs[i] = Huff_Index(huff, huff->nodePtrs[i]);
		t->left   = Huff_Index(huff, n->left);
		t->right  = Huff_Index(huff, n->right);
		t->parent = Huff_Index(huff, n->parent);
		t->next   = Huff_Index(huff, n->next);
		t->prev   = Huff_Index(huff, n->prev);
		t->head   = Huff_Index(huff, n->head);
		t->symbol = (short)n->symbol;
		t->weight = n->weight;
	}
}

/* Makes the tree Huff_SaveTree kept, as it was. */
void Huff_LoadTree(huff_t *huff, const huffTable_t *table) {
	int	i;

	Com_Memset(huff, 0, sizeof(*huff));
	huff->tree     = (node_t *)Huff_Pointer(huff, table->tree);
	huff->lhead    = (node_t *)Huff_Pointer(huff, table->lhead);
	huff->ltail    = (node_t *)Huff_Pointer(huff, table->ltail);
	huff->freelist = (node_t **)Huff_Pointer(huff, table->freelist);
	huff->blocNode = table->blocNode;
	huff->blocPtrs = table->blocPtrs;
	for (i = 0; i < HMAX + 1; i++) {
		huff->loc[i] = (node_t *)Huff_Pointer(huff, table->loc[i]);
	}
	for (i = 0; i < 768; i++) {
		const huffTableNode_t	*t = &table->nodes[i];
		node_t					*n = &huff->nodeList[i];

		huff->nodePtrs[i] = (node_t *)Huff_Pointer(huff, table->nodePtrs[i]);
		n->left   = (node_t *)Huff_Pointer(huff, t->left);
		n->right  = (node_t *)Huff_Pointer(huff, t->right);
		n->parent = (node_t *)Huff_Pointer(huff, t->parent);
		n->next   = (node_t *)Huff_Pointer(huff, t->next);
		n->prev   = (node_t *)Huff_Pointer(huff, t->prev);
		n->head   = (node_t **)Huff_Pointer(huff, t->head);
		n->symbol = t->symbol;
		n->weight = t->weight;
	}
}

void Huff_Init(huffman_t *huff) {

	Com_Memset(&huff->compressor, 0, sizeof(huff_t));
	Com_Memset(&huff->decompressor, 0, sizeof(huff_t));

	// Initialize the tree & list with the NYT node 
	huff->decompressor.tree = huff->decompressor.lhead = huff->decompressor.ltail = huff->decompressor.loc[NYT] = &(huff->decompressor.nodeList[huff->decompressor.blocNode++]);
	huff->decompressor.tree->symbol = NYT;
	huff->decompressor.tree->weight = 0;
	huff->decompressor.lhead->next = huff->decompressor.lhead->prev = NULL;
	huff->decompressor.tree->parent = huff->decompressor.tree->left = huff->decompressor.tree->right = NULL;

	// Add the NYT (not yet transmitted) node into the tree/list */
	huff->compressor.tree = huff->compressor.lhead = huff->compressor.loc[NYT] =  &(huff->compressor.nodeList[huff->compressor.blocNode++]);
	huff->compressor.tree->symbol = NYT;
	huff->compressor.tree->weight = 0;
	huff->compressor.lhead->next = huff->compressor.lhead->prev = NULL;
	huff->compressor.tree->parent = huff->compressor.tree->left = huff->compressor.tree->right = NULL;
}

