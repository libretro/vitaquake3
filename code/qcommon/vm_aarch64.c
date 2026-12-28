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


/* ARM64 compiler for QVM bytecode.
 *
 * As vm_x86_64.c, which says more: a function of the program becomes a function
 * here, with its values in registers. They go to the operand stack in memory
 * where code comes together or parts, before a call, and when the registers run
 * out. A program that does not keep to the rules in vm_jit.c (VM_JitAnalyze) is
 * interpreted.
 *
 * What a program does is what it does in the interpreter: loads and stores have
 * the mask, but for those in the function's frame, which is in the data; integers
 * wrap, division by zero gives 0, shift counts are mod 32; single-precision
 * floats have no fused multiply-add; float to int is a cast to long and then int
 * (fcvtzs to 64 bits). CALL writes the same return position into the frame.
 *
 * Registers while VM code runs:
 *   x19  VM data image
 *   w20  VM program stack; x24 is where that is in the image
 *   x21  operand stack; w22 how much of it the callers have in use, 0-255;
 *        x27 the slot after those: this function's value 0
 *   x23  vm->instructionPointers: native address of each instruction
 *   x25  the vm_t
 *   x26  as far as sp may go down
 *   w28  jumps left until it is taken for a loop without end
 *   w0-w15 and s0-s7 hold values; x16 and x17 are for what is in between
 *
 * Code is generated once, when the VM is loaded, into a heap buffer, then
 * copied into executable memory (vm_jit.c), with the instruction cache
 * flushed for it. If any of that fails, the VM is interpreted. */

#include "vm_local.h"
#include "vm_jit.h"

#if !defined( NO_VM_COMPILED ) && defined( __aarch64__ )

#include <stdlib.h>
#include <string.h>
#include <stddef.h>

/* the entry frame: 256 ints, and room for a function's values that starts at the
 * last of them */
#define VMJIT_FRAME		( ( ( 256 + VMJIT_MAX_DEPTH + 4 ) * 4 + 15 ) & ~15 )
/* calls inside of one another, of 16 bytes each */
#define VMJIT_CALL_DEPTH	1024

#define VMJIT_VALUE_REGS	0xffff
#define VMJIT_VALUE_FLOATS	0xff
#define VMJIT_NUM_FLOATS	8

/* registers */
#define R_IP0	16
#define R_IP1	17
#define R_IMAGE	19
#define R_PS	20
#define R_OPS	21
#define R_OPI	22
#define R_TABLE	23
#define R_FRAME	24
#define R_VM	25
#define R_LIMIT	26
#define R_SLOT	27
#define R_LOOPS	28
#define R_ZR	31
#define R_SP	31

/* conditions */
#define C_EQ	0
#define C_NE	1
#define C_HS	2
#define C_LO	3
#define C_MI	4
#define C_HI	8
#define C_LS	9
#define C_GE	10
#define C_LT	11
#define C_GT	12
#define C_LE	13

typedef struct {
	int		pos;		/* of the instruction word in the buffer */
	int		target;		/* instruction index, or VMJIT_TO_* */
} vmjitPatch_t;

#define VMJIT_TO_ERROR		-1
#define VMJIT_TO_SYSCALL	-2
#define VMJIT_TO_NEAR_ERROR	-3	/* a b to the error stub, after the function */

typedef struct {
	vmjitValues_t	v;		/* the operand stack; first, as what writes a value gets this */

	unsigned	*buf;		/* instruction words */
	int		len;
	int		cap;
	qboolean	overflow;

	int		*insOfs;	/* word offset of each instruction; -1 if nothing jumps there */
	int		count;

	vmjitPatch_t	*patches;
	int		numPatches;
	int		capPatches;

	int		errorOfs;
	int		syscallOfs;

	/* the function that is being compiled */
	int		mask;		/* vm->dataMask */
	int		first, end;	/* its instructions */
	int		frame;		/* what its ENTER takes */
	int		firstPatch;
	qboolean	isFar;		/* too long for the range of a b.cond */
} vmjitState_t;

/* what VM_JitDestroy needs: at the start of the executable buffer */
typedef struct {
	vmjitExec_t	mem;
} vmjitHeader_t;

/*
=================
Emission
=================
*/

static void VM_JitWord( vmjitState_t *st, unsigned w ) {
	if ( st->len >= st->cap ) {
		int cap = st->cap * 2;
		unsigned *buf = (unsigned *)realloc( st->buf, cap * sizeof( unsigned ) );

		if ( !buf ) {
			st->overflow = qtrue;
			st->len = 0;
			return;
		}
		st->buf = buf;
		st->cap = cap;
	}
	st->buf[st->len++] = w;
}

/* a branch to an instruction or a stub, filled in later */
static void VM_JitBranchTo( vmjitState_t *st, unsigned op, int target ) {
	if ( st->numPatches >= st->capPatches ) {
		int cap = st->capPatches ? st->capPatches * 2 : 1024;
		vmjitPatch_t *p = (vmjitPatch_t *)realloc( st->patches, cap * sizeof( *p ) );

		if ( !p ) {
			st->overflow = qtrue;
			return;
		}
		st->patches = p;
		st->capPatches = cap;
	}
	st->patches[st->numPatches].pos = st->len;
	st->patches[st->numPatches].target = target;
	st->numPatches++;
	VM_JitWord( st, op );
}

#define VM_JitB( st, target )	VM_JitBranchTo( st, 0x14000000, target )
#define VM_JitBl( st, target )	VM_JitBranchTo( st, 0x94000000, target )

#define VM_JitB( st, target )	VM_JitBranchTo( st, 0x14000000, target )
#define VM_JitBl( st, target )	VM_JitBranchTo( st, 0x94000000, target )

/* a branch that has a condition, op: a b.cond, cbz or cbnz, of which another bit
 * makes it the opposite; within the function, or to the error stub */
static void VM_JitBranchIf( vmjitState_t *st, unsigned op, unsigned opposite, int target ) {
	if ( st->isFar ) {
		VM_JitWord( st, ( op ^ opposite ) | ( 2 << 5 ) );	/* past the b */
		VM_JitB( st, target );
	} else {
		VM_JitBranchTo( st, op, target == VMJIT_TO_ERROR ? VMJIT_TO_NEAR_ERROR : target );
	}
}

static void VM_JitBCond( vmjitState_t *st, int cond, int target ) {
	VM_JitBranchIf( st, 0x54000000 | (unsigned)cond, 1, target );
}

/* a branch over what comes next, to where VM_JitHere is called */
static int VM_JitSkip( vmjitState_t *st, unsigned op ) {
	VM_JitWord( st, op );
	return st->len - 1;
}

static void VM_JitHere( vmjitState_t *st, int from ) {
	unsigned n = (unsigned)( st->len - from );

	if ( st->overflow )
		return;
	if ( ( st->buf[from] & 0x7c000000 ) == 0x14000000 )
		st->buf[from] |= n & 0x3ffffff;			/* b */
	else if ( ( st->buf[from] & 0x7e000000 ) == 0x36000000 )
		st->buf[from] |= ( n & 0x3fff ) << 5;		/* tbz, tbnz */
	else
		st->buf[from] |= ( n & 0x7ffff ) << 5;		/* b.cond, cbz, cbnz */
}

/* wd = v */
static void VM_JitMovW( vmjitState_t *st, int rd, int v ) {
	unsigned u = (unsigned)v;

	if ( ( u >> 16 ) == 0 ) {
		VM_JitWord( st, 0x52800000 | ( ( u & 0xffff ) << 5 ) | (unsigned)rd );		/* movz */
	} else if ( ( ~u >> 16 ) == 0 ) {
		VM_JitWord( st, 0x12800000 | ( ( ~u & 0xffff ) << 5 ) | (unsigned)rd );		/* movn */
	} else {
		VM_JitWord( st, 0x52800000 | ( ( u & 0xffff ) << 5 ) | (unsigned)rd );		/* movz */
		VM_JitWord( st, 0x72a00000 | ( ( u >> 16 ) << 5 ) | (unsigned)rd );		/* movk, lsl 16 */
	}
}

/* xd = a pointer */
static void VM_JitMovX( vmjitState_t *st, int rd, const void *p ) {
	unsigned long long u = (unsigned long long)(size_t)p;
	int hw;

	VM_JitWord( st, 0xd2800000 | ( (unsigned)( u & 0xffff ) << 5 ) | (unsigned)rd );	/* movz */
	for ( hw = 1; hw < 4; hw++ )
		VM_JitWord( st, 0xf2800000 | ( (unsigned)hw << 21 )
			| ( (unsigned)( ( u >> ( hw * 16 ) ) & 0xffff ) << 5 ) | (unsigned)rd );	/* movk */
}

/* 32-bit register forms: op wd, wn, wm */
static void VM_JitRrr( vmjitState_t *st, unsigned op, int rd, int rn, int rm ) {
	VM_JitWord( st, op | ( (unsigned)rm << 16 ) | ( (unsigned)rn << 5 ) | (unsigned)rd );
}

#define OP_ADDW		0x0b000000
#define OP_SUBW		0x4b000000
#define OP_ANDW		0x0a000000
#define OP_ORRW		0x2a000000
#define OP_EORW		0x4a000000
#define OP_MULW		0x1b007c00	/* madd with wzr */
#define OP_SDIVW	0x1ac00c00
#define OP_UDIVW	0x1ac00800
#define OP_LSLVW	0x1ac02000
#define OP_LSRVW	0x1ac02400
#define OP_ASRVW	0x1ac02800

#define OP_ADDW		0x0b000000
#define OP_SUBW		0x4b000000
#define OP_ANDW		0x0a000000
#define OP_ORRW		0x2a000000
#define OP_EORW		0x4a000000
#define OP_MULW		0x1b007c00	/* madd with wzr */
#define OP_SDIVW	0x1ac00c00
#define OP_UDIVW	0x1ac00800
#define OP_LSLVW	0x1ac02000
#define OP_LSRVW	0x1ac02400
#define OP_ASRVW	0x1ac02800
#define OP_CMPW		0x6b000000	/* subs, to wzr */

static void VM_JitMov( vmjitState_t *st, int rd, int rm ) {
	if ( rd != rm )
		VM_JitRrr( st, OP_ORRW, rd, R_ZR, rm );
}

/* wd = wn + imm */
static void VM_JitAddImm( vmjitState_t *st, int rd, int rn, int imm ) {
	unsigned u = (unsigned)imm, op = 0x11000000;		/* add; sub is with bit 30 */

	if ( u > 0x80000000u ) {
		u = 0u - u;
		op |= 0x40000000;
	}
	if ( u < 4096 ) {
		if ( u || rd != rn )
			VM_JitWord( st, op | ( u << 10 ) | ( (unsigned)rn << 5 ) | (unsigned)rd );
	} else if ( u < 4096 * 4096 && !( u & 4095 ) ) {
		VM_JitWord( st, op | 0x400000 | ( ( u >> 12 ) << 10 ) | ( (unsigned)rn << 5 ) | (unsigned)rd );
	} else {
		VM_JitMovW( st, R_IP0, imm );
		VM_JitRrr( st, OP_ADDW, rd, rn, R_IP0 );
	}
}

/* cmp wn, imm */
static void VM_JitCmpImm( vmjitState_t *st, int rn, int imm ) {
	unsigned u = (unsigned)imm;

	if ( u < 4096 ) {
		VM_JitWord( st, 0x71000000 | ( u << 10 ) | ( (unsigned)rn << 5 ) | R_ZR );
	} else if ( 0u - u < 4096 ) {
		VM_JitWord( st, 0x31000000 | ( ( 0u - u ) << 10 ) | ( (unsigned)rn << 5 ) | R_ZR );	/* cmn */
	} else if ( u < 4096 * 4096 && !( u & 4095 ) ) {
		VM_JitWord( st, 0x71400000 | ( ( u >> 12 ) << 10 ) | ( (unsigned)rn << 5 ) | R_ZR );
	} else {
		VM_JitMovW( st, R_IP0, imm );
		VM_JitRrr( st, OP_CMPW, R_ZR, rn, R_IP0 );
	}
}

/* and, orr, eor or ands (the opcode with registers) of wn and imm. What fits an
 * instruction is a run of ones, rotated, in 2, 4, 8, 16 or 32 bits that repeat. */
static void VM_JitLogicalImm( vmjitState_t *st, unsigned op, int rd, int rn, int imm ) {
	unsigned u = (unsigned)imm;
	int size, rot, ones;

	for ( size = 2; size <= 32 && u && ~u; size *= 2 ) {
		unsigned all = size == 32 ? ~0u : ( 1u << size ) - 1, part = u & all;

		if ( size < 32 && u != part * ( ~0u / all ) )
			continue;		/* does not repeat */
		for ( ones = 0, rot = 0; rot < size; rot++ )
			ones += (int)( part >> rot & 1 );
		for ( rot = 0; rot < size; rot++ ) {
			unsigned run = ( 1u << ones ) - 1;

			/* rotated to the right by rot */
			if ( rot )
				run = ( run >> rot | run << ( size - rot ) ) & all;
			if ( run == part ) {
				VM_JitWord( st, ( op & 0x60000000 ) | 0x12000000 | ( (unsigned)rot << 16 )
					| ( ( ( 0x3eu * (unsigned)( size == 32 ? 0 : size ) & 0x3f )
						| (unsigned)( ones - 1 ) ) << 10 )
					| ( (unsigned)rn << 5 ) | (unsigned)rd );
				return;
			}
		}
		break;
	}
	VM_JitMovW( st, R_IP0, imm );
	VM_JitRrr( st, op, rd, rn, R_IP0 );
}

/* a place in memory */
enum { VMJIT_AT_SLOT, VMJIT_AT_CONST, VMJIT_AT_LOCAL, VMJIT_AT_REG };

typedef struct {
	int		kind;
	int		v;		/* slot; address; offset from the program stack; register */
} vmjitPlace_t;

/* loads and stores: [xn, wm, uxtw] */
#define OP_LDRW		0xb8604800
#define OP_LDRH		0x78604800
#define OP_LDRB		0x38604800
#define OP_LDRSH	0x78e04800
#define OP_LDRSB	0x38e04800
#define OP_STRW		0xb8204800
#define OP_STRH		0x78204800
#define OP_STRB		0x38204800
#define OP_LDRS		0xbc604800
#define OP_STRS		0xbc204800

static void VM_JitMem( vmjitState_t *st, unsigned op, int rt, const vmjitPlace_t *at ) {
	const int shift = (int)( op >> 30 );
	int base = R_IMAGE, index = at->v, n = at->v;

	if ( at->kind == VMJIT_AT_SLOT ) {
		base = R_SLOT;
		n *= 4;
	} else if ( at->kind == VMJIT_AT_LOCAL ) {
		base = R_FRAME;
	}
	if ( at->kind != VMJIT_AT_REG ) {
		if ( !( n & ( ( 1 << shift ) - 1 ) ) && n >> shift < 4096 ) {
			VM_JitWord( st, ( op & 0xffc00000 ) | 0x01000000 | ( (unsigned)( n >> shift ) << 10 )
				| ( (unsigned)base << 5 ) | (unsigned)rt );
			return;
		}
		if ( n < 256 ) {
			VM_JitWord( st, ( op & 0xffc00000 ) | ( (unsigned)n << 12 )
				| ( (unsigned)base << 5 ) | (unsigned)rt );
			return;
		}
		index = R_IP1;
		VM_JitMovW( st, index, n );
	}
	VM_JitRrr( st, op, rt, base, index );
}

typedef void ( *vmjitHelper_t )( void );

static void VM_JitCallHelper( vmjitState_t *st, vmjitHelper_t fn ) {
	const void *p;

	memcpy( &p, &fn, sizeof( p ) );
	VM_JitMovX( st, R_IP0, p );
	VM_JitWord( st, 0xd63f0000 | ( R_IP0 << 5 ) );		/* blr x16 */
}

/*
=================
Values
=================
*/

static void VM_JitSlotPlace( vmjitPlace_t *at, int k ) {
	at->kind = VMJIT_AT_SLOT;
	at->v = k;
}

/* wd = a value */
static void VM_JitCopyValue( vmjitValues_t *v, int k, int reg ) {
	vmjitState_t *st = (vmjitState_t *)v;
	const vmjitValue_t *val = &st->v.value[k];
	vmjitPlace_t at;

	switch ( val->kind ) {
	case VMJIT_IS_CONST:
		VM_JitMovW( st, reg, val->v );
		break;
	case VMJIT_IS_LOCAL:
		VM_JitAddImm( st, reg, R_PS, val->v );
		break;
	case VMJIT_IN_REG:
		VM_JitMov( st, reg, val->v );
		break;
	case VMJIT_IN_FLOAT:
		VM_JitWord( st, 0x1e260000 | ( (unsigned)val->v << 5 ) | (unsigned)reg );	/* fmov wd, sn */
		break;
	default:
		VM_JitSlotPlace( &at, k );
		VM_JitMem( st, OP_LDRW, reg, &at );
		break;
	}
}

/* writes a value to its slot; it stays where it is as well */
static void VM_JitWriteValue( vmjitValues_t *v, int k ) {
	vmjitState_t *st = (vmjitState_t *)v;
	const vmjitValue_t *val = &st->v.value[k];
	vmjitPlace_t at;

	VM_JitSlotPlace( &at, k );
	if ( val->kind == VMJIT_IN_FLOAT ) {
		VM_JitMem( st, OP_STRS, val->v, &at );
	} else if ( val->kind == VMJIT_IN_REG ) {
		VM_JitMem( st, OP_STRW, val->v, &at );
	} else if ( val->kind == VMJIT_IS_CONST && !val->v ) {
		VM_JitMem( st, OP_STRW, R_ZR, &at );
	} else if ( val->kind != VMJIT_IN_SLOT ) {
		VM_JitCopyValue( v, k, R_IP1 );
		VM_JitMem( st, OP_STRW, R_IP1, &at );
	}
}

/* a value in a register for an instruction that only reads it: a constant 0 has
 * one of its own */
static int VM_JitRegOrZero( vmjitState_t *st, int k ) {
	if ( st->v.value[k].kind == VMJIT_IS_CONST && !st->v.value[k].v )
		return R_ZR;
	return VM_JitReg( &st->v, k );
}

/* a value in a float register, which it returns, locked */
static int VM_JitFloat( vmjitState_t *st, int k ) {
	vmjitValue_t *val = &st->v.value[k];
	vmjitPlace_t at;
	int reg;

	if ( val->kind == VMJIT_IN_FLOAT ) {
		st->v.floatLock |= 1u << val->v;
		return val->v;
	}
	reg = VM_JitTakeFloat( &st->v );
	if ( val->kind == VMJIT_IN_SLOT ) {
		VM_JitSlotPlace( &at, k );
		VM_JitMem( st, OP_LDRS, reg, &at );
	} else {
		unsigned u = (unsigned)val->v, e = u >> 25 & 0x3f;

		if ( val->kind == VMJIT_IS_CONST && !( u & 0x7ffff ) && ( e == 0x20 || e == 0x1f ) ) {
			/* 1, 0.5, 10 and so on are in the instruction */
			VM_JitWord( st, 0x1e201000 | ( ( ( u >> 24 & 0x80 ) | ( u >> 19 & 0x7f ) ) << 13 )
				| (unsigned)reg );				/* fmov sd, c */
		} else {
			int from = val->v;

			if ( val->kind != VMJIT_IN_REG ) {
				from = val->kind == VMJIT_IS_CONST && !u ? R_ZR : R_IP1;
				if ( from == R_IP1 )
					VM_JitCopyValue( &st->v, k, from );
			}
			VM_JitWord( st, 0x1e270000 | ( (unsigned)from << 5 ) | (unsigned)reg );	/* fmov sd, wn */
		}
	}
	VM_JitRelease( &st->v, k );
	VM_JitInFloat( &st->v, k, reg );
	st->v.floatLock |= 1u << reg;
	return reg;
}

/* an offset in the frame of the function, with the arguments that vmMain has as
 * well: bytes bytes from there are in the data */
static qboolean VM_JitInFrame( const vmjitState_t *st, int n, int bytes ) {
	return n >= 0 && n <= st->frame + 8 + 4 * MAX_VMMAIN_ARGS - bytes ? qtrue : qfalse;
}

/* The place an address is, of bytes bytes there. Those that are not in the frame
 * have the mask, which is done in the register the address is in. */
static void VM_JitPlace( vmjitState_t *st, int k, int bytes, vmjitPlace_t *at ) {
	const vmjitValue_t *val = &st->v.value[k];

	at->v = val->v;
	if ( val->kind == VMJIT_IS_CONST ) {
		at->kind = VMJIT_AT_CONST;
		at->v &= st->mask;
	} else if ( val->kind == VMJIT_IS_LOCAL && VM_JitInFrame( st, val->v, bytes ) ) {
		at->kind = VMJIT_AT_LOCAL;
	} else {
		at->kind = VMJIT_AT_REG;
		at->v = VM_JitReg( &st->v, k );
		VM_JitLogicalImm( st, OP_ANDW, at->v, at->v, st->mask );
	}
}

/*
=================
Code generation
=================
*/

/* n more loops; an error if they are too many. Changes the flags. */
static void VM_JitCountLoop( vmjitState_t *st, int n ) {
	VM_JitWord( st, 0x71000000 | ( (unsigned)n << 10 ) | ( R_LOOPS << 5 ) | R_LOOPS );	/* subs w28, w28, n */
	VM_JitBCond( st, C_MI, VMJIT_TO_ERROR );
}

/* what an ENTER starts with, and no other instruction that is jumped to: a
 * computed call looks for it */
#define VMJIT_ENTER_CODE	0xf81f0ffe		/* str x30, [sp, -16]! */

/* the callers have n more values on the operand stack, or less */
static void VM_JitMoveSlots( vmjitState_t *st, int n ) {
	VM_JitAddImm( st, R_OPI, R_OPI, n );
	VM_JitWord( st, 0x12001c00 | ( R_OPI << 5 ) | R_OPI );				/* and w22, w22, 255 */
	VM_JitWord( st, 0x8b204800 | ( R_OPI << 16 ) | ( R_OPS << 5 ) | R_SLOT );	/* add x27, x21, w22, uxtw 2 */
}

/* CALL. Its address is on top, or known: to is the function, or a system call
 * if it is below 0. */
static void VM_JitCall( vmjitState_t *st, qboolean known, int to, int retIntPc ) {
	int below = st->v.depth - 1, past = 0;

	if ( !known )
		VM_JitRegIs( &st->v, st->v.depth, 0 );
	VM_JitDrop( &st->v );
	VM_JitSpillAll( &st->v, below );
	VM_JitMovW( st, R_IP0, retIntPc );		/* the interpreter's return position */
	VM_JitWord( st, 0xb9000000 | ( R_FRAME << 5 ) | R_IP0 );	/* str w16, [x24] */

	if ( !known ) {
		int function = VM_JitSkip( st, 0x36f80000 );		/* tbz w0, 31, function */

		VM_JitMov( st, 2, 0 );
		VM_JitBl( st, VMJIT_TO_SYSCALL );
		past = VM_JitSkip( st, 0x14000000 );			/* b past */
		VM_JitHere( st, function );
		VM_JitCmpImm( st, 0, st->count );
		VM_JitBCond( st, C_HS, VMJIT_TO_ERROR );
		VM_JitWord( st, 0xf8605800 | ( R_TABLE << 5 ) | R_IP1 );	/* ldr x17, [x23, w0, uxtw 3] */
		VM_JitWord( st, 0xb9400000 | ( R_IP1 << 5 ) | 1 );	/* ldr w1, [x17] */
		VM_JitMovW( st, R_IP0, (int)VMJIT_ENTER_CODE );
		VM_JitRrr( st, OP_CMPW, R_ZR, 1, R_IP0 );
		VM_JitBCond( st, C_NE, VMJIT_TO_ERROR );
	} else if ( to < 0 ) {
		VM_JitMovW( st, 2, to );
		VM_JitBl( st, VMJIT_TO_SYSCALL );
	}
	if ( !known || to >= 0 ) {
		if ( below )
			VM_JitMoveSlots( st, below );
		if ( known )
			VM_JitBl( st, to );
		else
			VM_JitWord( st, 0xd63f0000 | ( R_IP1 << 5 ) );	/* blr x17 */
		if ( below )
			VM_JitMoveSlots( st, -below );
	}
	if ( !known )
		VM_JitHere( st, past );
	VM_JitInReg( &st->v, VM_JitNew( &st->v ), 0 );
}

/* the value on top is the address of what replaces it */
static void VM_JitLoad( vmjitState_t *st, unsigned op ) {
	int k = st->v.depth, reg;
	vmjitPlace_t at;

	VM_JitPlace( st, k, 1 << ( op >> 30 ), &at );
	if ( op == OP_LDRS ) {
		reg = VM_JitTakeFloat( &st->v );
		VM_JitMem( st, op, reg, &at );
		VM_JitRelease( &st->v, k );
		VM_JitInFloat( &st->v, k, reg );
		return;
	}
	reg = at.kind == VMJIT_AT_REG ? at.v : VM_JitTakeReg( &st->v );
	VM_JitMem( st, op, reg, &at );
	VM_JitRelease( &st->v, k );
	VM_JitInReg( &st->v, k, reg );
}

/* the value on top to a place */
static void VM_JitStore( vmjitState_t *st, unsigned op, const vmjitPlace_t *at ) {
	const vmjitValue_t *val = &st->v.value[st->v.depth];

	if ( val->kind == VMJIT_IN_FLOAT && op == OP_STRW )
		VM_JitMem( st, OP_STRS, val->v, at );
	else
		VM_JitMem( st, op, VM_JitRegOrZero( st, st->v.depth ), at );
}

/* how far a power of two is shifted; -1 for what is none */
static int VM_JitPowerOf2( int c ) {
	int n = 0;

	if ( !c || ( c & (int)( (unsigned)c - 1 ) ) )
		return -1;
	while ( (unsigned)c >> n != 1 )
		n++;
	return n;
}

/* wd = wn shifted by n, 0 to 31 */
static void VM_JitShiftImm( vmjitState_t *st, int op, int reg, int n ) {
	if ( !n )
		return;
	if ( op == OP_LSH )
		VM_JitWord( st, 0x53000000 | ( (unsigned)( 32 - n ) << 16 ) | ( (unsigned)( 31 - n ) << 10 )
			| ( (unsigned)reg << 5 ) | (unsigned)reg );		/* lsl */
	else
		VM_JitWord( st, ( op == OP_RSHI ? 0x13007c00 : 0x53007c00 ) | ( (unsigned)n << 16 )
			| ( (unsigned)reg << 5 ) | (unsigned)reg );		/* asr, lsr */
}

/* the two values on top, which one replaces */
static void VM_JitIntBinary( vmjitState_t *st, int op ) {
	const int b = st->v.depth, a = b - 1;
	vmjitValue_t *va = &st->v.value[a], *vb = &st->v.value[b];
	qboolean notZero = vb->kind == VMJIT_IS_CONST && vb->v ? qtrue : qfalse;
	unsigned code;
	int reg, other, c, n;

	if ( VM_JitFold( &st->v, op ) )
		return;
	if ( va->kind == VMJIT_IS_CONST && ( op == OP_ADD || op == OP_BAND || op == OP_BOR || op == OP_BXOR
			|| op == OP_MULI || op == OP_MULU ) ) {
		/* the other way round it is the same */
		c = va->v;
		reg = VM_JitReg( &st->v, b );
		VM_JitRelease( &st->v, b );
		VM_JitInReg( &st->v, a, reg );
		vb->kind = VMJIT_IS_CONST;
		vb->v = c;
	}
	if ( vb->kind == VMJIT_IS_CONST ) {
		c = vb->v;
		n = VM_JitPowerOf2( c );
		reg = VM_JitReg( &st->v, a );
		switch ( op ) {
		case OP_ADD:  VM_JitAddImm( st, reg, reg, c ); goto done;
		case OP_SUB:  VM_JitAddImm( st, reg, reg, (int)( 0u - (unsigned)c ) ); goto done;
		case OP_BAND: VM_JitLogicalImm( st, OP_ANDW, reg, reg, c ); goto done;
		case OP_BOR:  VM_JitLogicalImm( st, OP_ORRW, reg, reg, c ); goto done;
		case OP_BXOR: VM_JitLogicalImm( st, OP_EORW, reg, reg, c ); goto done;
		case OP_LSH: case OP_RSHI: case OP_RSHU:
			VM_JitShiftImm( st, op, reg, c & 31 );
			goto done;
		case OP_MULI: case OP_MULU:
			if ( n >= 0 ) {
				VM_JitShiftImm( st, OP_LSH, reg, n );
				goto done;
			}
			break;
		case OP_DIVU:
			if ( n >= 0 ) {
				VM_JitShiftImm( st, OP_RSHU, reg, n );
				goto done;
			}
			break;
		case OP_MODU:
			if ( n >= 0 ) {
				VM_JitLogicalImm( st, OP_ANDW, reg, reg, c - 1 );
				goto done;
			}
			break;
		default:
			break;
		}
	}
	reg = VM_JitReg( &st->v, a );
	other = VM_JitRegOrZero( st, b );
	switch ( op ) {
	case OP_ADD:  code = OP_ADDW; break;
	case OP_SUB:  code = OP_SUBW; break;
	case OP_BAND: code = OP_ANDW; break;
	case OP_BOR:  code = OP_ORRW; break;
	case OP_BXOR: code = OP_EORW; break;
	case OP_LSH:  code = OP_LSLVW; break;
	case OP_RSHI: code = OP_ASRVW; break;
	case OP_RSHU: code = OP_LSRVW; break;
	/* these give 0 for a divisor of 0; INT_MIN / -1 is INT_MIN, as -x */
	case OP_DIVI: case OP_MODI: code = OP_SDIVW; break;
	case OP_DIVU: case OP_MODU: code = OP_UDIVW; break;
	default:      code = OP_MULW; break;
	}
	if ( op == OP_MODI || op == OP_MODU ) {
		VM_JitRrr( st, code, R_IP0, reg, other );
		VM_JitWord( st, 0x1b008000 | ( (unsigned)other << 16 ) | ( (unsigned)reg << 10 )
			| ( R_IP0 << 5 ) | (unsigned)reg );		/* msub reg, w16, other, reg */
		if ( other == R_ZR ) {
			VM_JitMovW( st, reg, 0 );
		} else if ( !notZero ) {
			/* 0 for a divisor of 0, too */
			VM_JitCmpImm( st, other, 0 );
			VM_JitWord( st, 0x1a800000 | ( R_ZR << 16 ) | ( C_NE << 12 )
				| ( (unsigned)reg << 5 ) | (unsigned)reg );	/* csel reg, reg, wzr, ne */
		}
	} else {
		VM_JitRrr( st, code, reg, reg, other );
	}
done:
	VM_JitDrop( &st->v );
}

static void VM_JitFloatBinary( vmjitState_t *st, unsigned op ) {
	int fa = VM_JitFloat( st, st->v.depth - 1 ), fb = VM_JitFloat( st, st->v.depth );

	VM_JitRrr( st, op, fa, fa, fb );
	VM_JitDrop( &st->v );
}

/* a compare of the two values on top, then a branch */
static void VM_JitCompare( vmjitState_t *st, int op, int target ) {
	static const byte conds[16] = { C_EQ, C_NE, C_LT, C_LE, C_GT, C_GE, C_LO, C_LS, C_HI, C_HS,
		/* unordered sets C and V: false except != */
		C_EQ, C_NE, C_MI, C_LS, C_GT, C_GE };
	const int b = st->v.depth, a = b - 1;
	int zero = -1;

	if ( op >= OP_EQF ) {
		int fa = VM_JitFloat( st, a ), fb = 0;
		qboolean isZero = st->v.value[b].kind == VMJIT_IS_CONST && !st->v.value[b].v ? qtrue : qfalse;

		if ( !isZero )
			fb = VM_JitFloat( st, b );
		VM_JitWord( st, 0x1e202000 | ( (unsigned)fb << 16 ) | ( (unsigned)fa << 5 )
			| ( isZero ? 8 : 0 ) );				/* fcmp fa, fb or 0 */
	} else {
		int reg = VM_JitReg( &st->v, a );

		if ( st->v.value[b].kind == VMJIT_IS_CONST ) {
			if ( !st->v.value[b].v && ( op == OP_EQ || op == OP_NE ) )
				zero = reg;
			else
				VM_JitCmpImm( st, reg, st->v.value[b].v );
		} else {
			VM_JitRrr( st, OP_CMPW, R_ZR, reg, VM_JitReg( &st->v, b ) );
		}
	}
	VM_JitDrop( &st->v );
	VM_JitDrop( &st->v );
	VM_JitSpillAll( &st->v, st->v.depth );
	if ( zero >= 0 )						/* cbz, cbnz */
		VM_JitBranchIf( st, ( op == OP_EQ ? 0x34000000 : 0x35000000 ) | (unsigned)zero, 0x01000000, target );
	else
		VM_JitBCond( st, conds[op - OP_EQ], target );
}

/* xd = where a block of n bytes is. That has no mask: as VM_BlockCopy has it, one
 * that is not all in the data is an error. */
static void VM_JitBlockAddress( vmjitState_t *st, int k, int n, int rd ) {
	const vmjitValue_t *val = &st->v.value[k];

	if ( val->kind == VMJIT_IS_LOCAL && VM_JitInFrame( st, val->v, n + 1 ) ) {
		if ( val->v < 4096 ) {
			VM_JitWord( st, 0x91000000 | ( (unsigned)val->v << 10 ) | ( R_FRAME << 5 )
				| (unsigned)rd );				/* add xd, x24, n */
		} else {
			VM_JitMovW( st, rd, val->v );
			VM_JitWord( st, 0x8b204000 | ( (unsigned)rd << 16 ) | ( R_FRAME << 5 ) | (unsigned)rd );
		}
		return;
	}
	if ( val->kind == VMJIT_IS_CONST && (unsigned)val->v < (unsigned)( st->mask + 1 - n ) ) {
		VM_JitMovW( st, rd, val->v );
	} else {
		int reg = VM_JitReg( &st->v, k );

		VM_JitCmpImm( st, reg, st->mask + 1 - n );
		VM_JitBCond( st, C_HS, VMJIT_TO_ERROR );
		VM_JitMov( st, rd, reg );
	}
	VM_JitWord( st, 0x8b204000 | ( (unsigned)rd << 16 ) | ( R_IMAGE << 5 ) | (unsigned)rd );	/* add xd, x19, wd, uxtw */
}

/* the bytes at the address on top to the one under it */
static void VM_JitCopy( vmjitState_t *st, int n ) {
	const int src = st->v.depth, dest = src - 1;
	vmjitPlace_t at;

	if ( n > 0 && n <= VMJIT_NUM_FLOATS * 16 && !( n & 3 ) && n <= st->mask ) {
		/* all of it into registers, then out of them, so that the two may
		 * overlap */
		int pass, reg;

		for ( reg = 0; reg < VMJIT_NUM_FLOATS; reg++ )
			if ( st->v.floatHas[reg] )
				VM_JitSpill( &st->v, st->v.floatHas[reg] );
		VM_JitBlockAddress( st, dest, n, 2 );
		VM_JitBlockAddress( st, src, n, R_IP1 );
		for ( pass = 0; pass < 2; pass++ ) {
			int ofs = 0;

			for ( reg = 0; ofs < n; reg++ ) {
				int size = n - ofs >= 16 ? 4 : n - ofs >= 8 ? 3 : 2;
				unsigned op = size == 4 ? 0x3d800000 : size == 3 ? 0xfd000000 : 0xbd000000;

				VM_JitWord( st, ( op | ( pass ? 0 : 0x00400000 ) )
					| ( (unsigned)( ofs >> size ) << 10 )
					| ( (unsigned)( pass ? 2 : R_IP1 ) << 5 )
					| (unsigned)reg );		/* ldr or str q, d or s, [xn, ofs] */
				ofs += 1 << size;
			}
		}
	} else {
		VM_JitSpillAll( &st->v, src );
		VM_JitSlotPlace( &at, dest );
		VM_JitMem( st, OP_LDRW, 0, &at );
		VM_JitSlotPlace( &at, src );
		VM_JitMem( st, OP_LDRW, 1, &at );
		VM_JitMovW( st, 2, n );
		VM_JitCallHelper( st, (vmjitHelper_t)VM_JitBlockCopy );
	}
	VM_JitDrop( &st->v );
	VM_JitDrop( &st->v );
}

/* Instruction i, with others after it that it takes in. Returns how many. */
static int VM_JitInstruction( vmjitState_t *st, const vmjitIns_t *ins, const vmjitInfo_t *info,
	const byte *target, int i ) {
	const vmjitIns_t *in = &ins[i];
	const int next = i + 1 < st->end && !target[i + 1] ? ins[i + 1].op : -1;
	qboolean result = qfalse;	/* the value on top is what it gives */
	int did = 1, k, reg, to;
	unsigned op;
	vmjitPlace_t at;

	st->v.regLock = st->v.floatLock = 0;
	if ( in->op != OP_JUMP && VM_JitLoops( ins, i ) )
		VM_JitCountLoop( st, 1 );

	switch ( in->op ) {
	case OP_ENTER:
		st->frame = in->operand;
		VM_JitWord( st, VMJIT_ENTER_CODE );
		VM_JitAddImm( st, R_PS, R_PS, -in->operand );
		VM_JitLogicalImm( st, 0x6a000000, R_ZR, R_PS, ~st->mask );	/* tst w20, ~mask */
		VM_JitBCond( st, C_NE, VMJIT_TO_ERROR );
		VM_JitWord( st, 0xeb206000 | ( R_LIMIT << 16 ) | ( R_SP << 5 ) | R_ZR );	/* cmp sp, x26 */
		VM_JitBCond( st, C_LO, VMJIT_TO_ERROR );
		VM_JitWord( st, 0x8b204000 | ( R_PS << 16 ) | ( R_IMAGE << 5 ) | R_FRAME );	/* add x24, x19, w20, uxtw */
		break;
	case OP_LEAVE:
		VM_JitCopyValue( &st->v, 1, 0 );
		VM_JitDrop( &st->v );
		VM_JitAddImm( st, R_PS, R_PS, in->operand );
		VM_JitWord( st, 0x8b204000 | ( R_PS << 16 ) | ( R_IMAGE << 5 ) | R_FRAME );
		VM_JitWord( st, 0xf84107fe );				/* ldr x30, [sp], 16 */
		VM_JitWord( st, 0xd65f03c0 );				/* ret */
		break;

	case OP_CONST:
		k = VM_JitNew( &st->v );
		st->v.value[k].kind = VMJIT_IS_CONST;
		st->v.value[k].v = in->operand;
		if ( next == OP_CALL && in->operand < st->count ) {
			if ( info[i].flags & VMJIT_KEEP )
				VM_JitWriteValue( &st->v, k );
			VM_JitCall( st, qtrue, in->operand, ins[i + 1].intPc + 1 );
			if ( info[i + 1].flags & VMJIT_KEEP )
				VM_JitWriteValue( &st->v, k );
			return 2;
		}
		if ( next == OP_JUMP && in->operand > st->first && in->operand < st->end ) {
			if ( info[i].flags & VMJIT_KEEP )
				VM_JitWriteValue( &st->v, k );
			VM_JitDrop( &st->v );
			VM_JitSpillAll( &st->v, st->v.depth );
			if ( VM_JitLoops( ins, i + 1 ) )
				VM_JitCountLoop( st, 1 );
			if ( in->operand != i + 2 )
				VM_JitB( st, in->operand );
			return 2;
		}
		result = qtrue;
		break;
	case OP_LOCAL:
		k = VM_JitNew( &st->v );
		st->v.value[k].kind = VMJIT_IS_LOCAL;
		st->v.value[k].v = in->operand;
		result = qtrue;
		break;
	case OP_PUSH:
		VM_JitNew( &st->v );				/* whatever the slot held */
		break;
	case OP_POP:
		VM_JitDrop( &st->v );
		break;

	case OP_LOAD1:
	case OP_LOAD2:
		op = in->op == OP_LOAD1 ? OP_LDRB : OP_LDRH;
		if ( next == ( in->op == OP_LOAD1 ? OP_SEX8 : OP_SEX16 ) && !( info[i].flags & VMJIT_KEEP ) ) {
			op = in->op == OP_LOAD1 ? OP_LDRSB : OP_LDRSH;
			i++;
			did = 2;
		}
		VM_JitLoad( st, op );
		result = qtrue;
		break;
	case OP_LOAD4:
		VM_JitLoad( st, ( info[i].flags & VMJIT_FLOAT )
			|| ( next == OP_NEGF && ( info[i + 1].flags & VMJIT_FLOAT ) ) ? OP_LDRS : OP_LDRW );
		result = qtrue;
		break;
	case OP_STORE1:
	case OP_STORE2:
	case OP_STORE4:
		op = in->op == OP_STORE4 ? OP_STRW : in->op == OP_STORE2 ? OP_STRH : OP_STRB;
		VM_JitPlace( st, st->v.depth - 1, 1 << ( op >> 30 ), &at );
		VM_JitStore( st, op, &at );
		VM_JitDrop( &st->v );
		VM_JitDrop( &st->v );
		break;
	case OP_ARG:
		if ( VM_JitInFrame( st, in->operand, 4 ) ) {
			at.kind = VMJIT_AT_LOCAL;
			at.v = in->operand;
		} else {
			at.kind = VMJIT_AT_REG;
			at.v = VM_JitTakeReg( &st->v );
			st->v.regLock |= 1u << at.v;
			VM_JitAddImm( st, at.v, R_PS, in->operand );
			VM_JitLogicalImm( st, OP_ANDW, at.v, at.v, st->mask );
		}
		VM_JitStore( st, OP_STRW, &at );
		VM_JitDrop( &st->v );
		break;
	case OP_BLOCK_COPY:
		VM_JitCopy( st, in->operand );
		break;

	case OP_CALL:
		VM_JitCall( st, qfalse, 0, in->intPc + 1 );
		result = qtrue;
		break;
	case OP_JUMP:
		reg = VM_JitReg( &st->v, st->v.depth );
		VM_JitDrop( &st->v );
		VM_JitSpillAll( &st->v, st->v.depth );
		if ( VM_JitLoops( ins, i ) )
			VM_JitCountLoop( st, 1 );
		/* to where it is an instruction of this function, after its ENTER */
		VM_JitAddImm( st, R_IP1, reg, -( st->first + 1 ) );
		VM_JitCmpImm( st, R_IP1, st->end - ( st->first + 1 ) );
		VM_JitBCond( st, C_HS, VMJIT_TO_ERROR );
		VM_JitWord( st, 0xf8605800 | ( (unsigned)reg << 16 ) | ( R_TABLE << 5 ) | R_IP0 );	/* ldr x16, [x23, wreg, uxtw 3] */
		VM_JitWord( st, 0xd61f0000 | ( R_IP0 << 5 ) );			/* br x16 */
		break;

	case OP_EQ: case OP_NE: case OP_LTI: case OP_LEI: case OP_GTI: case OP_GEI:
	case OP_LTU: case OP_LEU: case OP_GTU: case OP_GEU:
	case OP_EQF: case OP_NEF: case OP_LTF: case OP_LEF: case OP_GTF: case OP_GEF:
		VM_JitCompare( st, in->op, in->operand );
		break;

	case OP_ADD: case OP_SUB: case OP_BAND: case OP_BOR: case OP_BXOR:
	case OP_MULI: case OP_MULU: case OP_DIVI: case OP_DIVU: case OP_MODI: case OP_MODU:
	case OP_LSH: case OP_RSHI: case OP_RSHU:
		VM_JitIntBinary( st, in->op );
		result = qtrue;
		break;
	case OP_NEGI:
		reg = VM_JitReg( &st->v, st->v.depth );
		VM_JitRrr( st, OP_SUBW, reg, R_ZR, reg );
		result = qtrue;
		break;
	case OP_BCOM:
		reg = VM_JitReg( &st->v, st->v.depth );
		VM_JitRrr( st, 0x2a200000, reg, R_ZR, reg );			/* mvn */
		result = qtrue;
		break;
	case OP_SEX8:
	case OP_SEX16:
		reg = VM_JitReg( &st->v, st->v.depth );
		VM_JitWord( st, ( in->op == OP_SEX8 ? 0x13001c00 : 0x13003c00 )
			| ( (unsigned)reg << 5 ) | (unsigned)reg );		/* sxtb, sxth */
		result = qtrue;
		break;

	case OP_ADDF: VM_JitFloatBinary( st, 0x1e202800 ); result = qtrue; break;
	case OP_SUBF: VM_JitFloatBinary( st, 0x1e203800 ); result = qtrue; break;
	case OP_MULF: VM_JitFloatBinary( st, 0x1e200800 ); result = qtrue; break;
	case OP_DIVF: VM_JitFloatBinary( st, 0x1e201800 ); result = qtrue; break;
	case OP_NEGF:
		if ( ( info[i].flags & VMJIT_FLOAT ) || st->v.value[st->v.depth].kind == VMJIT_IN_FLOAT ) {
			reg = VM_JitFloat( st, st->v.depth );
			VM_JitWord( st, 0x1e214000 | ( (unsigned)reg << 5 ) | (unsigned)reg );	/* fneg */
		} else {
			reg = VM_JitReg( &st->v, st->v.depth );
			VM_JitLogicalImm( st, OP_EORW, reg, reg, (int)0x80000000 );
		}
		result = qtrue;
		break;
	case OP_CVIF:
		k = st->v.depth;
		reg = VM_JitReg( &st->v, k );
		to = VM_JitTakeFloat( &st->v );
		VM_JitWord( st, 0x1e220000 | ( (unsigned)reg << 5 ) | (unsigned)to );	/* scvtf */
		VM_JitRelease( &st->v, k );
		VM_JitInFloat( &st->v, k, to );
		result = qtrue;
		break;
	case OP_CVFI:
		k = st->v.depth;
		to = VM_JitFloat( st, k );
		reg = VM_JitTakeReg( &st->v );
		VM_JitWord( st, 0x9e380000 | ( (unsigned)to << 5 ) | (unsigned)reg );	/* fcvtzs, to 64 bits */
		VM_JitRelease( &st->v, k );
		VM_JitInReg( &st->v, k, reg );
		result = qtrue;
		break;

	default:	/* OP_UNDEF, OP_IGNORE, OP_BREAK and bytes that are no opcode */
		break;
	}

	if ( result && ( info[i].flags & VMJIT_KEEP ) )
		VM_JitWriteValue( &st->v, st->v.depth );
	return did;
}

/* the function's own way to the error stub, as a b.cond does not reach that */
static void VM_JitEndFunction( vmjitState_t *st ) {
	int i;

	for ( i = st->firstPatch; i < st->numPatches; i++ ) {
		if ( st->patches[i].target == VMJIT_TO_NEAR_ERROR ) {
			st->patches[i].target = VMJIT_TO_ERROR;
			if ( !st->overflow )
				st->buf[st->patches[i].pos] |= ( (unsigned)( st->len - st->patches[i].pos ) & 0x7ffff ) << 5;
			st->patches[i].pos = -1;	/* done */
		}
	}
	VM_JitB( st, VMJIT_TO_ERROR );
}

/*
=================
Entry
=================
*/

/* vm_t *vm (x0), byte *image (x1), int programStack (w2); returns vmMain's
 * result */
static void VM_JitPrologue( vmjitState_t *st ) {
	VM_JitWord( st, 0xa9ba7bfd );				/* stp x29, x30, [sp, -96]! */
	VM_JitWord( st, 0x910003fd );				/* mov x29, sp */
	VM_JitWord( st, 0xa90153f3 );				/* stp x19, x20, [sp, 16] */
	VM_JitWord( st, 0xa9025bf5 );				/* stp x21, x22, [sp, 32] */
	VM_JitWord( st, 0xa90363f7 );				/* stp x23, x24, [sp, 48] */
	VM_JitWord( st, 0xa9046bf9 );				/* stp x25, x26, [sp, 64] */
	VM_JitWord( st, 0xa90573fb );				/* stp x27, x28, [sp, 80] */
	VM_JitWord( st, 0xd1000000 | ( VMJIT_FRAME << 10 ) | ( R_SP << 5 ) | R_SP );	/* sub sp, sp, FRAME */

	VM_JitWord( st, 0xaa0003f9 );				/* mov x25, x0 */
	VM_JitWord( st, 0xaa0103f3 );				/* mov x19, x1 */
	VM_JitWord( st, 0x2a0203f4 );				/* mov w20, w2 */
	VM_JitWord( st, 0xf9400000 | ( (unsigned)( offsetof( vm_t, instructionPointers ) / 8 ) << 10 )
		| ( 0 << 5 ) | R_TABLE );			/* ldr x23, [x0, instructionPointers] */
	VM_JitWord( st, 0x8b204000 | ( R_PS << 16 ) | ( R_IMAGE << 5 ) | R_FRAME );	/* add x24, x19, w20, uxtw */
	VM_JitWord( st, 0x910003f5 );				/* mov x21, sp */
	VM_JitWord( st, 0xaa1503fb );				/* mov x27, x21 */
	VM_JitWord( st, 0x52800000 | R_OPI );			/* mov w22, 0 */
	VM_JitWord( st, 0xd1400000 | ( ( VMJIT_CALL_DEPTH * 16 >> 12 ) << 10 ) | ( R_SP << 5 ) | R_LIMIT );	/* sub x26, sp, CALLS */
	VM_JitMovW( st, R_LOOPS, VM_LOOP_LIMIT );
	VM_JitBl( st, 0 );

	VM_JitWord( st, 0x91000000 | ( VMJIT_FRAME << 10 ) | ( R_SP << 5 ) | R_SP );	/* add sp, sp, FRAME */
	VM_JitWord( st, 0xa94573fb );				/* ldp x27, x28, [sp, 80] */
	VM_JitWord( st, 0xa9446bf9 );				/* ldp x25, x26, [sp, 64] */
	VM_JitWord( st, 0xa94363f7 );				/* ldp x23, x24, [sp, 48] */
	VM_JitWord( st, 0xa9425bf5 );				/* ldp x21, x22, [sp, 32] */
	VM_JitWord( st, 0xa94153f3 );				/* ldp x19, x20, [sp, 16] */
	VM_JitWord( st, 0xa8c67bfd );				/* ldp x29, x30, [sp], 96 */
	VM_JitWord( st, 0xd65f03c0 );				/* ret */

	/* error: out of range jump or call; Com_Error does not return */
	st->errorOfs = st->len;
	VM_JitWord( st, 0xaa1903e0 );				/* mov x0, x25 */
	VM_JitCallHelper( st, (vmjitHelper_t)VM_JitError );
	VM_JitWord( st, 0xd4200000 );				/* brk 0 */

	/* the system call whose number is in w2, and its result */
	st->syscallOfs = st->len;
	st->isFar = qtrue;
	VM_JitCountLoop( st, VM_LOOP_SYSCALL );
	VM_JitWord( st, 0xf81f0ffe );				/* str x30, [sp, -16]! */
	VM_JitMov( st, 1, R_PS );
	VM_JitWord( st, 0xaa1903e0 );				/* mov x0, x25 */
	VM_JitCallHelper( st, (vmjitHelper_t)VM_JitSyscall );
	VM_JitWord( st, 0xf84107fe );				/* ldr x30, [sp], 16 */
	VM_JitWord( st, 0xd65f03c0 );				/* ret */
}

static void VM_JitDestroy( vm_t *self ) {
	vmjitExec_t mem;

	if ( !self->codeBase )
		return;
	mem = ((vmjitHeader_t *)self->codeBase)->mem;
	VM_JitFreeExec( &mem );
	self->codeBase = NULL;
}

void VM_Compile( vm_t *vm, vmHeader_t *header ) {
	vmjitState_t st;
	vmjitIns_t *ins = NULL;
	byte *target = NULL;
	vmjitInfo_t *info = NULL;
	int count = header->instructionCount;
	int headerSize, i;
	size_t total;
	vmjitExec_t mem;

	vm->compiled = qfalse;
	if ( count <= 0 )
		return;

	memset( &st, 0, sizeof( st ) );
	st.count = count;
	st.cap = count * 3 + 1024;
	st.buf = (unsigned *)malloc( st.cap * sizeof( unsigned ) );
	st.insOfs = (int *)malloc( count * sizeof( int ) );
	ins = (vmjitIns_t *)malloc( count * sizeof( *ins ) );
	target = (byte *)malloc( count + 1 );
	info = (vmjitInfo_t *)malloc( count * sizeof( *info ) );
	if ( !st.buf || !st.insOfs || !ins || !target || !info || !VM_JitDecode( header, ins ) )
		goto fail;
	VM_JitMarkTargets( vm, header, ins, count, target );
	if ( !VM_JitAnalyze( vm, ins, count, target, info ) )
		goto fail;

	st.mask = vm->dataMask;
	st.v.regs = VMJIT_VALUE_REGS;
	st.v.floats = VMJIT_VALUE_FLOATS;
	st.v.write = VM_JitWriteValue;
	st.v.copy = VM_JitCopyValue;
	VM_JitPrologue( &st );
	for ( i = 0; i < count; ) {
		int done;

		if ( ins[i].op == OP_ENTER ) {
			st.first = i;
			for ( st.end = i + 1; st.end < count && ins[st.end].op != OP_ENTER; st.end++ )
				;
			st.firstPatch = st.numPatches;
			/* a b.cond goes as far as 2^18 instructions of ours */
			st.isFar = st.end - st.first > 8192 ? qtrue : qfalse;
		}
		if ( target[i] ) {
			/* code comes here from elsewhere too, and from the one before if
			 * that goes on to it */
			if ( ins[i].op != OP_ENTER )
				VM_JitSpillAll( &st.v, st.v.depth );
			VM_JitStart( &st.v, info[i].depth );
			st.insOfs[i] = st.len;
		} else {
			/* nothing jumps here; a computed jump that does is an error */
			st.insOfs[i] = -1;
			if ( st.v.depth != info[i].depth )
				VM_JitStart( &st.v, info[i].depth );
		}
		for ( done = VM_JitInstruction( &st, ins, info, target, i++ ); done > 1; done-- )
			st.insOfs[i++] = -1;
		if ( i == st.end )
			VM_JitEndFunction( &st );
	}
	if ( st.overflow )
		goto fail;

	for ( i = 0; i < st.numPatches; i++ ) {
		const vmjitPatch_t *p = &st.patches[i];
		int to;

		if ( p->pos < 0 )
			continue;
		to = p->target == VMJIT_TO_ERROR ? st.errorOfs
			: p->target == VMJIT_TO_SYSCALL ? st.syscallOfs
			: st.insOfs[p->target] < 0 ? st.errorOfs : st.insOfs[p->target];
		to -= p->pos;
		if ( ( st.buf[p->pos] & 0x7c000000 ) == 0x14000000 ) {
			st.buf[p->pos] |= (unsigned)to & 0x3ffffff;		/* b, bl */
		} else {
			if ( to < -0x40000 || to >= 0x40000 )
				goto fail;
			st.buf[p->pos] |= ( (unsigned)to & 0x7ffff ) << 5;	/* b.cond, cbz, cbnz */
		}
	}

	headerSize = (int)( ( sizeof( vmjitHeader_t ) + 15 ) & ~15 );
	total = (size_t)headerSize + (size_t)st.len * 4;
	if ( !VM_JitAllocExec( &mem, total ) )
		goto fail;
	memset( mem.write, 0, headerSize );
	memcpy( mem.write + headerSize, st.buf, (size_t)st.len * 4 );
	((vmjitHeader_t *)mem.write)->mem = mem;

	for ( i = 0; i < count; i++ )
		vm->instructionPointers[i] = (intptr_t)( mem.exec + headerSize
			+ (size_t)( st.insOfs[i] < 0 ? st.errorOfs : st.insOfs[i] ) * 4 );

	if ( !VM_JitProtectExec( &mem ) ) {
		VM_JitFreeExec( &mem );
		goto fail;
	}

	vm->codeBase = mem.exec;
	vm->entryOfs = headerSize;
	vm->destroy = VM_JitDestroy;
	vm->compiled = qtrue;
	Com_Printf( "VM %s: compiled %d instructions to %d bytes of ARM64\n", vm->name, count, st.len * 4 );

	free( st.buf );
	free( st.insOfs );
	free( st.patches );
	free( ins );
	free( target );
	free( info );
	return;

fail:
	Com_Printf( "VM %s: cannot compile, using the interpreter\n", vm->name );
	free( st.buf );
	free( st.insOfs );
	free( st.patches );
	free( ins );
	free( target );
	free( info );
	vm->compiled = qfalse;
}

typedef int ( *vmjitEntry_t )( vm_t *vm, byte *image, int programStack );

int VM_CallCompiled( vm_t *vm, int *args ) {
	byte *image = vm->dataBase;
	int stackOnEntry = vm->programStack;
	int programStack = stackOnEntry - ( 8 + 4 * MAX_VMMAIN_ARGS );
	byte *code = vm->codeBase + vm->entryOfs;
	vmjitEntry_t entry;
	int arg, r;

	for ( arg = 0; arg < MAX_VMMAIN_ARGS; arg++ )
		*(int *)&image[programStack + 8 + arg * 4] = args[arg];
	*(int *)&image[programStack + 4] = 0;	/* return stack */
	*(int *)&image[programStack] = -1;	/* will terminate the loop on return */

	/* a function pointer from a data pointer, which C does not convert */
	memcpy( &entry, &code, sizeof( entry ) );
	r = entry( vm, image, programStack );

	vm->programStack = stackOnEntry;
	return r;
}

#endif
