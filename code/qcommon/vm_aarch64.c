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
 * As vm_x86_64.c: each QVM instruction becomes native code that does exactly
 * what vm_interpreted.c does with it - the same 256-entry operand stack,
 * wrapping the same way, every value written to its slot; every load and
 * store masked with dataMask; integers that wrap, division by zero giving 0,
 * shift counts mod 32; single-precision floats with no fused multiply-add;
 * float to int as a cast to long and then int (fcvtzs to 64 bits).
 * CALL writes the same return position into the VM's stack frame.
 *
 * As there, CALL pushes the native return address on a return stack in the
 * entry frame, and LEAVE pops it and returns there; the bottom one returns to
 * the entry stub. Calls use bl and returns ret, the return address being the
 * one bl sets, so the CPU predicts returns.
 *
 * Registers while VM code runs:
 *   w0   top of the operand stack, when cached; w1 the slot under it
 *   x19  VM data image
 *   w20  VM program stack
 *   x21  operand stack base; w22 its index, 0-255; x27 the top slot
 *   x23  vm->instructionPointers: native address of each instruction
 *   x24  return stack top; x26 its end
 *   x25  the vm_t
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

/* A constant that an instruction pops again is left above the top, which is one
 * past the last slot where damaged code has taken more off than there was. That
 * is not to be the return stack, so there is room between the two. */
#define VMJIT_OPSTACK_BYTES	( 256 * 4 + 16 )
#define VMJIT_RSTACK_DEPTH	1024
#define VMJIT_FRAME		( VMJIT_OPSTACK_BYTES + VMJIT_RSTACK_DEPTH * 8 )

/* registers */
#define R_TOP	0
#define R_SEC	1
#define R_T2	2
#define R_T3	3
#define R_IP0	16
#define R_IMAGE	19
#define R_PS	20
#define R_OPS	21
#define R_OPI	22
#define R_TABLE	23
#define R_RS	24
#define R_VM	25
#define R_RSEND	26
#define R_SLOT	27
#define R_LOOPS	28
#define R_LR	30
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

typedef struct {
	unsigned	*buf;		/* instruction words */
	int		len;
	int		cap;
	qboolean	overflow;

	int		*insOfs;	/* word offset of each instruction; [count] is the end */
	int		count;

	vmjitPatch_t	*patches;
	int		numPatches;
	int		capPatches;

	qboolean	topCached;	/* w0 holds the top slot's value */
	qboolean	secCached;	/* w1 holds the one under it */

	int		errorOfs;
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

/* b or bl to an instruction or the error stub, filled in later */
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

/* skip the next instruction if cond holds: b.cond +8 */
static void VM_JitSkipIf( vmjitState_t *st, int cond ) {
	VM_JitWord( st, 0x54000000 | ( 2 << 5 ) | (unsigned)cond );
}

/* to the error stub unless cond holds */
static void VM_JitErrorUnless( vmjitState_t *st, int cond ) {
	VM_JitSkipIf( st, cond );		/* when it holds, past the b */
	VM_JitB( st, VMJIT_TO_ERROR );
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

/* wd = wn + imm, any imm */
static void VM_JitAddImm( vmjitState_t *st, int rd, int rn, int imm ) {
	if ( imm >= 0 && imm < 4096 ) {
		VM_JitWord( st, 0x11000000 | ( (unsigned)imm << 10 ) | ( (unsigned)rn << 5 ) | (unsigned)rd );
	} else if ( imm < 0 && imm > -4096 ) {
		VM_JitWord( st, 0x51000000 | ( (unsigned)-imm << 10 ) | ( (unsigned)rn << 5 ) | (unsigned)rd );
	} else {
		VM_JitMovW( st, R_IP0, imm );
		VM_JitRrr( st, OP_ADDW, rd, rn, R_IP0 );
	}
}

/* wd = wn & mask; dataMask is 2^n - 1 */
static void VM_JitMask( vmjitState_t *st, int rd, int rn, int mask ) {
	int n = 0;

	while ( n < 32 && ( (unsigned)mask >> n ) & 1 )
		n++;
	if ( n == 32 || ( (unsigned)mask >> n ) != 0 ) {
		/* not 2^n - 1, or all ones: by register */
		VM_JitMovW( st, R_IP0, mask );
		VM_JitRrr( st, OP_ANDW, rd, rn, R_IP0 );
		return;
	}
	VM_JitWord( st, 0x12000000 | ( (unsigned)( n - 1 ) << 10 ) | ( (unsigned)rn << 5 ) | (unsigned)rd );
}

/* cmp wn, imm, any imm */
static void VM_JitCmpImm( vmjitState_t *st, int rn, int imm ) {
	if ( imm >= 0 && imm < 4096 ) {
		VM_JitWord( st, 0x71000000 | ( (unsigned)imm << 10 ) | ( (unsigned)rn << 5 ) | R_ZR );
	} else {
		VM_JitMovW( st, R_IP0, imm );
		VM_JitRrr( st, 0x6b000000, R_ZR, rn, R_IP0 );	/* subs wzr */
	}
}

/* the operand stack index changes by delta; x27 follows it */
static void VM_JitMoveIndex( vmjitState_t *st, int delta ) {
	if ( delta > 0 )
		VM_JitWord( st, 0x11000000 | ( (unsigned)delta << 10 ) | ( R_OPI << 5 ) | R_OPI );	/* add w22, w22, d */
	else
		VM_JitWord( st, 0x51000000 | ( (unsigned)-delta << 10 ) | ( R_OPI << 5 ) | R_OPI );	/* sub w22, w22, d */
	VM_JitWord( st, 0x12001c00 | ( R_OPI << 5 ) | R_OPI );					/* and w22, w22, 255 */
	VM_JitWord( st, 0x8b204800 | ( R_OPI << 16 ) | ( R_OPS << 5 ) | R_SLOT );		/* add x27, x21, w22, uxtw 2 */
}

#define VM_JitInc( st )		VM_JitMoveIndex( st, 1 )
#define VM_JitDec( st )		VM_JitMoveIndex( st, -1 )
#define VM_JitDec2( st )	VM_JitMoveIndex( st, -2 )

static void VM_JitLoadTop( vmjitState_t *st )	{ VM_JitWord( st, 0xb9400000 | ( R_SLOT << 5 ) | R_TOP ); }	/* ldr w0, [x27] */
static void VM_JitStoreTop( vmjitState_t *st )	{ VM_JitWord( st, 0xb9000000 | ( R_SLOT << 5 ) | R_TOP ); }	/* str w0, [x27] */
static void VM_JitLoadSec( vmjitState_t *st )	{ VM_JitWord( st, 0xb85fc000 | ( R_SLOT << 5 ) | R_SEC ); }	/* ldur w1, [x27, -4] */

/* the slot above the top = wt, as a CONST that an instruction then popped
 * leaves it */
static void VM_JitStoreAbove( vmjitState_t *st, int rt ) {
	VM_JitWord( st, 0xb9000400 | ( R_SLOT << 5 ) | (unsigned)rt );		/* str wt, [x27, 4] */
}

/* the interpreter's return position, at image[programStack], which has to be in
 * the data; dataMask is 2^n - 1 */
static void VM_JitSaveReturnPos( vmjitState_t *st, int mask, int retIntPc ) {
	int k = 0;

	while ( k < 32 && !( ( (unsigned)mask >> ( 31 - k ) ) & 1 ) )
		k++;
	VM_JitWord( st, 0x7200001f | ( (unsigned)k << 16 ) | ( (unsigned)( k - 1 ) << 10 )
		| ( R_PS << 5 ) );				/* tst w20, the k bits above the mask */
	VM_JitErrorUnless( st, C_EQ );
	VM_JitMovW( st, R_IP0, retIntPc );
	VM_JitWord( st, 0xb8204800 | ( R_PS << 16 ) | ( R_IMAGE << 5 ) | R_IP0 );	/* str w16, [x19, w20, uxtw] */
}

/* push the native return address, which is just after the bl or blr that
 * follows this */
static void VM_JitPushReturn( vmjitState_t *st ) {
	VM_JitRrr( st, 0xeb000000, R_ZR, R_RS, R_RSEND );	/* cmp x24, x26 */
	VM_JitErrorUnless( st, C_LO );
	VM_JitWord( st, 0x10000000 | ( 3 << 5 ) | R_IP0 );	/* adr x16, +12 */
	VM_JitWord( st, 0xf8008400 | ( R_RS << 5 ) | R_IP0 );	/* str x16, [x24], 8 */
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
Register cache, as in vm_x86_64.c: every pushed value is written to its
slot; between instructions w0 may also hold the top slot's value and w1 the
one under it. Code that is jumped to starts with nothing cached.
=================
*/

static void VM_JitTop( vmjitState_t *st ) {
	if ( !st->topCached ) {
		VM_JitLoadTop( st );
		st->topCached = qtrue;
	}
}

static void VM_JitSec( vmjitState_t *st ) {
	if ( !st->secCached ) {
		VM_JitLoadSec( st );
		st->secCached = qtrue;
	}
}

static void VM_JitPushing( vmjitState_t *st ) {
	if ( st->topCached )
		VM_JitRrr( st, OP_ORRW, R_SEC, R_ZR, R_TOP );		/* mov w1, w0 */
	st->secCached = st->topCached;
	VM_JitInc( st );
}

static void VM_JitPushed( vmjitState_t *st ) {
	VM_JitStoreTop( st );
	st->topCached = qtrue;
}

static void VM_JitPopped( vmjitState_t *st ) {
	if ( st->secCached )
		VM_JitRrr( st, OP_ORRW, R_TOP, R_ZR, R_SEC );		/* mov w0, w1 */
	st->topCached = st->secCached;
	st->secCached = qfalse;
}

static void VM_JitForget( vmjitState_t *st ) {
	st->topCached = st->secCached = qfalse;
}

/* n more loops; an error if they are too many. Changes the flags. */
static void VM_JitCountLoop( vmjitState_t *st, int n ) {
	VM_JitWord( st, 0x71000000 | ( (unsigned)n << 10 ) | ( R_LOOPS << 5 ) | R_LOOPS );	/* subs w28, w28, n */
	VM_JitErrorUnless( st, C_MI ^ 1 );
}

/* the system call whose number is in w2; its result goes on the stack */
static void VM_JitSyscallFromW2( vmjitState_t *st ) {
	VM_JitCountLoop( st, VM_LOOP_SYSCALL );
	VM_JitRrr( st, OP_ORRW, 1, R_ZR, R_PS );		/* mov w1, w20 */
	VM_JitRrr( st, OP_ORRW, 0, R_ZR, R_VM );		/* mov w0... */
	st->buf[st->len - 1] = 0xaa0003e0 | ( R_VM << 16 );	/* ...as mov x0, x25 */
	VM_JitCallHelper( st, (vmjitHelper_t)VM_JitSyscall );
	VM_JitInc( st );
	VM_JitForget( st );
	VM_JitPushed( st );
}

/* branch to an instruction if cond holds */
static void VM_JitBranchIf( vmjitState_t *st, int cond, int target ) {
	VM_JitSkipIf( st, cond ^ 1 );		/* when it does not, past the b */
	VM_JitB( st, target );
}

static void VM_JitCompareOperands( vmjitState_t *st ) {
	VM_JitTop( st );
	VM_JitSec( st );
	VM_JitDec2( st );
	VM_JitForget( st );
}

static void VM_JitIntBinary( vmjitState_t *st, unsigned op ) {
	VM_JitTop( st );
	VM_JitSec( st );
	VM_JitRrr( st, op, R_TOP, R_SEC, R_TOP );		/* w0 = w1 op w0 */
	VM_JitDec( st );
	st->secCached = qfalse;
	VM_JitPushed( st );
}

/* w0 = w1 % w0 by udiv or sdiv; 0 for a divisor of 0 (or -1, signed) */
static void VM_JitRemainder( vmjitState_t *st, unsigned div ) {
	VM_JitTop( st );
	VM_JitSec( st );
	VM_JitRrr( st, div, R_T2, R_SEC, R_TOP );		/* w2 = w1 / w0 */
	VM_JitWord( st, 0x1b008000 | ( R_TOP << 16 ) | ( R_SEC << 10 ) | ( R_T2 << 5 ) | R_T2 );	/* msub w2, w2, w0, w1 */
	VM_JitCmpImm( st, R_TOP, 0 );
	VM_JitWord( st, 0x1a800000 | ( R_ZR << 16 ) | ( C_NE << 12 ) | ( R_T2 << 5 ) | R_TOP );	/* csel w0, w2, wzr, ne */
	VM_JitDec( st );
	st->secCached = qfalse;
	VM_JitPushed( st );
}

static void VM_JitFloatBinary( vmjitState_t *st, unsigned op ) {
	VM_JitTop( st );
	VM_JitSec( st );
	VM_JitWord( st, 0x1e270000 | ( R_SEC << 5 ) | 0 );	/* fmov s0, w1 */
	VM_JitWord( st, 0x1e270000 | ( R_TOP << 5 ) | 1 );	/* fmov s1, w0 */
	VM_JitWord( st, op | ( 1 << 16 ) | ( 0 << 5 ) | 0 );	/* op s0, s0, s1 */
	VM_JitWord( st, 0x1e260000 | ( 0 << 5 ) | R_TOP );	/* fmov w0, s0 */
	VM_JitDec( st );
	st->secCached = qfalse;
	VM_JitPushed( st );
}

/* w0 = [image + (w0 & mask)], by size */
static void VM_JitLoadFrom( vmjitState_t *st, int op, int addrReg ) {
	unsigned base = op == OP_LOAD4 ? 0xb8604800 : op == OP_LOAD2 ? 0x78604800 : 0x38604800;

	VM_JitWord( st, base | ( (unsigned)addrReg << 16 ) | ( R_IMAGE << 5 ) | R_TOP );	/* ldr w0, [x19, wA, uxtw] */
}

static int VM_JitIsLoad( int op ) {
	return op == OP_LOAD4 || op == OP_LOAD2 || op == OP_LOAD1;
}

/* An instruction and the next as one, where nothing jumps to the next.
 * Returns 2, or 0 for none. Each leaves the operand stack, above its top
 * too, as the two would. */
static int VM_JitPair( vmjitState_t *st, vm_t *vm, const vmjitIns_t *ins, const byte *target, int i ) {
	const vmjitIns_t *in = &ins[i], *next = &ins[i + 1];
	int c = in->operand;

	if ( i + 1 >= st->count || target[i + 1] )
		return 0;

	if ( in->op == OP_LOCAL && VM_JitIsLoad( next->op ) ) {
		VM_JitPushing( st );
		VM_JitAddImm( st, R_TOP, R_PS, c );
		VM_JitMask( st, R_TOP, R_TOP, vm->dataMask );
		VM_JitLoadFrom( st, next->op, R_TOP );
		VM_JitPushed( st );
		return 2;
	}
	if ( in->op != OP_CONST )
		return 0;
	if ( VM_JitIsLoad( next->op ) ) {
		VM_JitPushing( st );
		VM_JitMovW( st, R_T2, c & vm->dataMask );
		VM_JitLoadFrom( st, next->op, R_T2 );
		VM_JitPushed( st );
		return 2;
	}

	switch ( next->op ) {
	case OP_ADD: case OP_SUB: case OP_BAND: case OP_BOR: case OP_BXOR:
	case OP_MULI: case OP_MULU: case OP_LSH: case OP_RSHI: case OP_RSHU: {
		unsigned op;

		switch ( next->op ) {
		case OP_ADD:  op = OP_ADDW; break;
		case OP_SUB:  op = OP_SUBW; break;
		case OP_BAND: op = OP_ANDW; break;
		case OP_BOR:  op = OP_ORRW; break;
		case OP_BXOR: op = OP_EORW; break;
		case OP_LSH:  op = OP_LSLVW; break;
		case OP_RSHI: op = OP_ASRVW; break;
		case OP_RSHU: op = OP_LSRVW; break;
		default:      op = OP_MULW; break;
		}
		VM_JitTop( st );
		VM_JitMovW( st, R_T2, c );
		VM_JitRrr( st, op, R_TOP, R_TOP, R_T2 );	/* w0 = w0 op c */
		VM_JitStoreAbove( st, R_T2 );
		VM_JitPushed( st );
		return 2;
	}
	case OP_JUMP:
		if ( c < 0 || c >= st->count )
			return 0;
		if ( VM_JitLoops( ins, i + 1 ) )
			VM_JitCountLoop( st, 1 );
		VM_JitMovW( st, R_T2, c );
		VM_JitStoreAbove( st, R_T2 );
		VM_JitB( st, c );
		VM_JitForget( st );
		return 2;
	case OP_EQ: case OP_NE: case OP_LTI: case OP_LEI: case OP_GTI: case OP_GEI:
	case OP_LTU: case OP_LEU: case OP_GTU: case OP_GEU: {
		static const int conds[10] = { C_EQ, C_NE, C_LT, C_LE, C_GT, C_GE, C_LO, C_LS, C_HI, C_HS };

		if ( VM_JitLoops( ins, i + 1 ) )
			VM_JitCountLoop( st, 1 );
		VM_JitTop( st );
		VM_JitMovW( st, R_T2, c );
		VM_JitStoreAbove( st, R_T2 );
		VM_JitDec( st );
		VM_JitForget( st );
		VM_JitRrr( st, 0x6b000000, R_ZR, R_TOP, R_T2 );	/* cmp w0, w2 */
		VM_JitBranchIf( st, conds[next->op - OP_EQ], next->operand );
		return 2;
	}
	default:
		return 0;
	}
}

static void VM_JitInstruction( vmjitState_t *st, vm_t *vm, const vmjitIns_t *ins, int i ) {
	const vmjitIns_t *in = &ins[i];
	int mask = vm->dataMask;
	int count = st->count;

	if ( VM_JitLoops( ins, i ) )
		VM_JitCountLoop( st, 1 );

	switch ( in->op ) {
	case OP_CONST:
		if ( i + 1 < count && ins[i + 1].op == OP_CALL && in->operand < count ) {
			/* a call to a constant address; the constant is left above the
			 * top */
			VM_JitMovW( st, R_T2, in->operand );
			VM_JitStoreAbove( st, R_T2 );
			VM_JitSaveReturnPos( st, mask, ins[i + 1].intPc + 1 );
			if ( in->operand >= 0 ) {
				VM_JitPushReturn( st );
				VM_JitBl( st, in->operand );
			} else
				VM_JitSyscallFromW2( st );
			VM_JitB( st, i + 2 );
			VM_JitForget( st );
			break;
		}
		VM_JitPushing( st );
		VM_JitMovW( st, R_TOP, in->operand );
		VM_JitPushed( st );
		break;

	case OP_LOCAL:
		VM_JitPushing( st );
		VM_JitAddImm( st, R_TOP, R_PS, in->operand );
		VM_JitPushed( st );
		break;

	case OP_LOAD4:
	case OP_LOAD2:
	case OP_LOAD1:
		VM_JitTop( st );
		VM_JitMask( st, R_TOP, R_TOP, mask );
		VM_JitLoadFrom( st, in->op, R_TOP );
		VM_JitPushed( st );
		break;

	case OP_STORE4:
	case OP_STORE2:
	case OP_STORE1: {
		unsigned base = in->op == OP_STORE4 ? 0xb8204800 : in->op == OP_STORE2 ? 0x78204800 : 0x38204800;

		VM_JitTop( st );
		VM_JitSec( st );
		VM_JitMask( st, R_SEC, R_SEC, mask );
		VM_JitWord( st, base | ( R_SEC << 16 ) | ( R_IMAGE << 5 ) | R_TOP );	/* str w0, [x19, w1, uxtw] */
		VM_JitDec2( st );
		VM_JitForget( st );
		break;
	}

	case OP_ARG:
		VM_JitTop( st );
		VM_JitAddImm( st, R_T2, R_PS, in->operand );
		VM_JitMask( st, R_T2, R_T2, mask );
		VM_JitWord( st, 0xb8204800 | ( R_T2 << 16 ) | ( R_IMAGE << 5 ) | R_TOP );	/* str w0, [x19, w2, uxtw] */
		VM_JitDec( st );
		VM_JitPopped( st );
		break;

	case OP_BLOCK_COPY:
		VM_JitWord( st, 0xb85fc000 | ( R_SLOT << 5 ) | 0 );	/* ldur w0, [x27, -4]: dest */
		VM_JitWord( st, 0xb9400000 | ( R_SLOT << 5 ) | 1 );	/* ldr w1, [x27]: src */
		VM_JitMovW( st, 2, in->operand );
		VM_JitCallHelper( st, (vmjitHelper_t)VM_JitBlockCopy );
		VM_JitDec2( st );
		VM_JitForget( st );
		break;

	case OP_CALL:
		VM_JitTop( st );
		VM_JitDec( st );
		VM_JitSaveReturnPos( st, mask, in->intPc + 1 );
		VM_JitRrr( st, OP_ORRW, R_T2, R_ZR, R_TOP );		/* mov w2, w0 */
		/* tbnz w0, 31, syscall: past the call below */
		VM_JitWord( st, 0x37f80000 | ( 0 << 5 ) | R_TOP );
		{
			int tb = st->len - 1, n;

			VM_JitCmpImm( st, R_TOP, count );
			VM_JitErrorUnless( st, C_LO );
			VM_JitWord( st, 0xf8605800 | ( R_TOP << 16 ) | ( R_TABLE << 5 ) | R_T3 );	/* ldr x3, [x23, w0, uxtw 3] */
			VM_JitPushReturn( st );
			VM_JitWord( st, 0xd63f0000 | ( R_T3 << 5 ) );					/* blr x3 */
			VM_JitB( st, i + 1 );
			n = st->len - tb;
			if ( !st->overflow )
				st->buf[tb] |= (unsigned)( n & 0x3fff ) << 5;
		}
		VM_JitSyscallFromW2( st );
		VM_JitForget( st );
		break;

	case OP_PUSH:
		VM_JitPushing( st );
		st->topCached = qfalse;
		break;
	case OP_POP:
		VM_JitDec( st );
		VM_JitPopped( st );
		break;

	case OP_ENTER:
		VM_JitAddImm( st, R_PS, R_PS, -in->operand );
		break;
	case OP_LEAVE:
		VM_JitAddImm( st, R_PS, R_PS, in->operand );
		VM_JitWord( st, 0xf85f8c00 | ( R_RS << 5 ) | R_LR );	/* ldr x30, [x24, -8]! */
		VM_JitWord( st, 0xd65f03c0 );				/* ret */
		VM_JitForget( st );
		break;

	case OP_JUMP:
		VM_JitTop( st );
		VM_JitDec( st );
		VM_JitCmpImm( st, R_TOP, count );
		VM_JitErrorUnless( st, C_LO );
		VM_JitWord( st, 0xf8605800 | ( R_TOP << 16 ) | ( R_TABLE << 5 ) | R_IP0 );	/* ldr x16, [x23, w0, uxtw 3] */
		VM_JitWord( st, 0xd61f0000 | ( R_IP0 << 5 ) );		/* br x16 */
		VM_JitForget( st );
		break;

	case OP_EQ:  VM_JitCompareOperands( st ); VM_JitRrr( st, 0x6b000000, R_ZR, R_SEC, R_TOP ); VM_JitBranchIf( st, C_EQ, in->operand ); break;
	case OP_NE:  VM_JitCompareOperands( st ); VM_JitRrr( st, 0x6b000000, R_ZR, R_SEC, R_TOP ); VM_JitBranchIf( st, C_NE, in->operand ); break;
	case OP_LTI: VM_JitCompareOperands( st ); VM_JitRrr( st, 0x6b000000, R_ZR, R_SEC, R_TOP ); VM_JitBranchIf( st, C_LT, in->operand ); break;
	case OP_LEI: VM_JitCompareOperands( st ); VM_JitRrr( st, 0x6b000000, R_ZR, R_SEC, R_TOP ); VM_JitBranchIf( st, C_LE, in->operand ); break;
	case OP_GTI: VM_JitCompareOperands( st ); VM_JitRrr( st, 0x6b000000, R_ZR, R_SEC, R_TOP ); VM_JitBranchIf( st, C_GT, in->operand ); break;
	case OP_GEI: VM_JitCompareOperands( st ); VM_JitRrr( st, 0x6b000000, R_ZR, R_SEC, R_TOP ); VM_JitBranchIf( st, C_GE, in->operand ); break;
	case OP_LTU: VM_JitCompareOperands( st ); VM_JitRrr( st, 0x6b000000, R_ZR, R_SEC, R_TOP ); VM_JitBranchIf( st, C_LO, in->operand ); break;
	case OP_LEU: VM_JitCompareOperands( st ); VM_JitRrr( st, 0x6b000000, R_ZR, R_SEC, R_TOP ); VM_JitBranchIf( st, C_LS, in->operand ); break;
	case OP_GTU: VM_JitCompareOperands( st ); VM_JitRrr( st, 0x6b000000, R_ZR, R_SEC, R_TOP ); VM_JitBranchIf( st, C_HI, in->operand ); break;
	case OP_GEU: VM_JitCompareOperands( st ); VM_JitRrr( st, 0x6b000000, R_ZR, R_SEC, R_TOP ); VM_JitBranchIf( st, C_HS, in->operand ); break;

	/* fcmp s0 (SEC), s1 (TOP); unordered sets C and V: false except != */
	case OP_EQF: case OP_NEF: case OP_LTF: case OP_LEF: case OP_GTF: case OP_GEF: {
		static const int conds[6] = { C_EQ, C_NE, C_MI, C_LS, C_GT, C_GE };

		VM_JitCompareOperands( st );
		VM_JitWord( st, 0x1e270000 | ( R_SEC << 5 ) | 0 );	/* fmov s0, w1 */
		VM_JitWord( st, 0x1e270000 | ( R_TOP << 5 ) | 1 );	/* fmov s1, w0 */
		VM_JitWord( st, 0x1e202000 | ( 1 << 16 ) | ( 0 << 5 ) );	/* fcmp s0, s1 */
		VM_JitBranchIf( st, conds[in->op - OP_EQF], in->operand );
		break;
	}

	case OP_NEGI:
		VM_JitTop( st );
		VM_JitRrr( st, OP_SUBW, R_TOP, R_ZR, R_TOP );		/* neg w0, w0 */
		VM_JitPushed( st );
		break;
	case OP_BCOM:
		VM_JitTop( st );
		VM_JitRrr( st, 0x2a200000, R_TOP, R_ZR, R_TOP );	/* mvn w0, w0 */
		VM_JitPushed( st );
		break;
	case OP_ADD:  VM_JitIntBinary( st, OP_ADDW ); break;
	case OP_SUB:  VM_JitIntBinary( st, OP_SUBW ); break;
	case OP_BAND: VM_JitIntBinary( st, OP_ANDW ); break;
	case OP_BOR:  VM_JitIntBinary( st, OP_ORRW ); break;
	case OP_BXOR: VM_JitIntBinary( st, OP_EORW ); break;
	case OP_MULI:
	case OP_MULU: VM_JitIntBinary( st, OP_MULW ); break;
	/* both give 0 for a divisor of 0; INT_MIN / -1 is INT_MIN, as -x */
	case OP_DIVI: VM_JitIntBinary( st, OP_SDIVW ); break;
	case OP_DIVU: VM_JitIntBinary( st, OP_UDIVW ); break;
	case OP_MODI: VM_JitRemainder( st, OP_SDIVW ); break;
	case OP_MODU: VM_JitRemainder( st, OP_UDIVW ); break;
	case OP_LSH:  VM_JitIntBinary( st, OP_LSLVW ); break;
	case OP_RSHI: VM_JitIntBinary( st, OP_ASRVW ); break;
	case OP_RSHU: VM_JitIntBinary( st, OP_LSRVW ); break;

	case OP_NEGF:
		VM_JitTop( st );
		VM_JitWord( st, 0x52010000 | ( R_TOP << 5 ) | R_TOP );	/* eor w0, w0, 0x80000000 */
		VM_JitPushed( st );
		break;
	case OP_ADDF: VM_JitFloatBinary( st, 0x1e202800 ); break;
	case OP_SUBF: VM_JitFloatBinary( st, 0x1e203800 ); break;
	case OP_MULF: VM_JitFloatBinary( st, 0x1e200800 ); break;
	case OP_DIVF: VM_JitFloatBinary( st, 0x1e201800 ); break;

	case OP_CVIF:
		VM_JitTop( st );
		VM_JitWord( st, 0x1e220000 | ( R_TOP << 5 ) | 0 );	/* scvtf s0, w0 */
		VM_JitWord( st, 0x1e260000 | ( 0 << 5 ) | R_TOP );	/* fmov w0, s0 */
		VM_JitPushed( st );
		break;
	case OP_CVFI:
		VM_JitTop( st );
		VM_JitWord( st, 0x1e270000 | ( R_TOP << 5 ) | 0 );	/* fmov s0, w0 */
		VM_JitWord( st, 0x9e380000 | ( 0 << 5 ) | R_TOP );	/* fcvtzs x0, s0 */
		VM_JitPushed( st );
		break;
	case OP_SEX8:
		VM_JitTop( st );
		VM_JitWord( st, 0x13001c00 | ( R_TOP << 5 ) | R_TOP );	/* sxtb w0, w0 */
		VM_JitPushed( st );
		break;
	case OP_SEX16:
		VM_JitTop( st );
		VM_JitWord( st, 0x13003c00 | ( R_TOP << 5 ) | R_TOP );	/* sxth w0, w0 */
		VM_JitPushed( st );
		break;

	default:	/* OP_UNDEF, OP_IGNORE, OP_BREAK and bytes that are no opcode */
		break;
	}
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
	VM_JitWord( st, 0xd1400000 | ( ( VMJIT_FRAME >> 12 ) << 10 ) | ( R_SP << 5 ) | R_SP );	/* sub sp, sp, FRAME hi */
	VM_JitWord( st, 0xd1000000 | ( ( VMJIT_FRAME & 0xfff ) << 10 ) | ( R_SP << 5 ) | R_SP );	/* sub sp, sp, FRAME lo */

	VM_JitWord( st, 0xaa0003f9 );				/* mov x25, x0 */
	VM_JitWord( st, 0xaa0103f3 );				/* mov x19, x1 */
	VM_JitWord( st, 0x2a0203f4 );				/* mov w20, w2 */
	VM_JitWord( st, 0xf9400000 | ( (unsigned)( offsetof( vm_t, instructionPointers ) / 8 ) << 10 )
		| ( 0 << 5 ) | R_TABLE );			/* ldr x23, [x0, instructionPointers] */
	VM_JitWord( st, 0x910003f5 );				/* mov x21, sp */
	VM_JitWord( st, 0x91000000 | ( VMJIT_OPSTACK_BYTES << 10 ) | ( R_OPS << 5 ) | R_RS );	/* add x24, x21, OPSTACK */
	VM_JitWord( st, 0x91400000 | ( ( VMJIT_RSTACK_DEPTH * 8 >> 12 ) << 10 ) | ( R_RS << 5 ) | R_RSEND );	/* add x26, x24, depth */
	VM_JitWord( st, 0x52800000 | R_OPI );			/* mov w22, 0 */
	VM_JitWord( st, 0xaa1503fb );				/* mov x27, x21 */
	VM_JitMovW( st, R_LOOPS, VM_LOOP_LIMIT );
	VM_JitMovW( st, R_IP0, (int)0xdeadbeef );
	VM_JitWord( st, 0xb9000000 | ( R_OPS << 5 ) | R_IP0 );	/* str w16, [x21] */
	VM_JitPushReturn( st );					/* vmMain returns below */
	VM_JitBl( st, 0 );

	/* vmMain returns here with its result on the stack */
	VM_JitCmpImm( st, R_OPI, 1 );
	VM_JitErrorUnless( st, C_EQ );
	VM_JitLoadTop( st );
	VM_JitWord( st, 0x91400000 | ( ( VMJIT_FRAME >> 12 ) << 10 ) | ( R_SP << 5 ) | R_SP );	/* add sp, sp, FRAME hi */
	VM_JitWord( st, 0x91000000 | ( ( VMJIT_FRAME & 0xfff ) << 10 ) | ( R_SP << 5 ) | R_SP );	/* add sp, sp, FRAME lo */
	VM_JitWord( st, 0xa94573fb );				/* ldp x27, x28, [sp, 80] */
	VM_JitWord( st, 0xa9446bf9 );				/* ldp x25, x26, [sp, 64] */
	VM_JitWord( st, 0xa94363f7 );				/* ldp x23, x24, [sp, 48] */
	VM_JitWord( st, 0xa9425bf5 );				/* ldp x21, x22, [sp, 32] */
	VM_JitWord( st, 0xa94153f3 );				/* ldp x19, x20, [sp, 16] */
	VM_JitWord( st, 0xa8c67bfd );				/* ldp x29, x30, [sp], 96 */
	VM_JitWord( st, 0xd65f03c0 );				/* ret */

	/* error: out of range jump, call or return; Com_Error does not return */
	st->errorOfs = st->len;
	VM_JitWord( st, 0xaa1903e0 );				/* mov x0, x25 */
	VM_JitCallHelper( st, (vmjitHelper_t)VM_JitError );
	VM_JitWord( st, 0xd4200000 );				/* brk 0 */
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
	int count = header->instructionCount;
	int headerSize, i;
	size_t total;
	vmjitExec_t mem;

	vm->compiled = qfalse;
	if ( count <= 0 )
		return;

	memset( &st, 0, sizeof( st ) );
	st.count = count;
	st.cap = count * 8 + 1024;
	st.buf = (unsigned *)malloc( st.cap * sizeof( unsigned ) );
	st.insOfs = (int *)malloc( ( count + 1 ) * sizeof( int ) );
	ins = (vmjitIns_t *)malloc( count * sizeof( *ins ) );
	target = (byte *)malloc( count + 1 );
	if ( !st.buf || !st.insOfs || !ins || !target || !VM_JitDecode( header, ins ) )
		goto fail;
	VM_JitMarkTargets( vm, header, ins, count, target );

	VM_JitPrologue( &st );
	for ( i = 0; i < count; i++ ) {
		int done;

		st.insOfs[i] = st.len;
		if ( target[i] )
			VM_JitForget( &st );
		done = VM_JitPair( &st, vm, ins, target, i );
		if ( !done ) {
			VM_JitInstruction( &st, vm, ins, i );
			continue;
		}
		/* nothing jumps into a pair; a computed jump there is an error */
		while ( --done ) {
			i++;
			st.insOfs[i] = -1;
		}
	}
	st.insOfs[count] = st.len;
	VM_JitB( &st, VMJIT_TO_ERROR );
	if ( st.overflow )
		goto fail;

	for ( i = 0; i < st.numPatches; i++ ) {
		const vmjitPatch_t *p = &st.patches[i];
		int to = p->target == VMJIT_TO_ERROR || st.insOfs[p->target] < 0
			? st.errorOfs : st.insOfs[p->target];

		st.buf[p->pos] |= (unsigned)( to - p->pos ) & 0x3ffffff;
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
	return;

fail:
	Com_Printf( "VM %s: cannot compile, using the interpreter\n", vm->name );
	free( st.buf );
	free( st.insOfs );
	free( st.patches );
	free( ins );
	free( target );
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
