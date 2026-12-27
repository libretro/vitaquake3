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


/* ARMv7 compiler for QVM bytecode, for ARM Android, webOS and Linux.
 *
 * As vm_aarch64.c, in ARM (A32) code: each QVM instruction becomes native
 * code that does exactly what vm_interpreted.c does with it - the same
 * 256-entry operand stack, wrapping the same way, every value written to its
 * slot; every load and store masked with dataMask; integers that wrap,
 * division by zero giving 0, shift counts mod 32; single-precision VFP floats
 * with no multiply-add; float to int rounded to nearest (vcvtr).
 * CALL writes the same return position into the VM's stack frame.
 *
 * As there, CALL pushes the native return address on a return stack in the
 * entry frame, and LEAVE pops it and returns there, with bl and bx lr, which
 * the CPU predicts.
 *
 * Not every ARMv7 CPU can divide, so divisions call a function.
 *
 * Registers while VM code runs:
 *   r0   top of the operand stack, when cached; r1 the slot under it
 *   r4   VM data image
 *   r5   VM program stack
 *   r6   operand stack base; r7 its index, 0-255; r11 the top slot
 *   r8   vm->instructionPointers: native address of each instruction
 *   r9   return stack top, which starts where the operand stack ends
 *   r10  the vm_t
 *   r2, r3, r12, lr  temporary
 *
 * Code is generated once, when the VM is loaded, into a heap buffer, then
 * copied into executable memory (vm_jit.c), with the instruction cache
 * flushed for it. If any of that fails, the VM is interpreted. */

#include "vm_local.h"
#include "vm_jit.h"

#if !defined( NO_VM_COMPILED ) && defined( __arm__ )

#include <stdlib.h>
#include <string.h>
#include <stddef.h>

/* A constant that an instruction pops again is left above the top, which is one
 * past the last slot where damaged code has taken more off than there was. That
 * is not to be the return stack, so there is room between the two. */
/* (As much as leaves the sizes ones that an instruction can hold.) */
#define VMJIT_OPSTACK_BYTES	( 256 * 4 + 64 )
/* the loops left, in the room above */
#define VMJIT_LOOPS_SLOT	( 256 * 4 + 8 )
#define VMJIT_RSTACK_DEPTH	1024
#define VMJIT_FRAME		( VMJIT_OPSTACK_BYTES + VMJIT_RSTACK_DEPTH * 4 )

/* registers */
#define R_TOP	0
#define R_SEC	1
#define R_T2	2
#define R_T3	3
#define R_IMAGE	4
#define R_PS	5
#define R_OPS	6
#define R_OPI	7
#define R_TABLE	8
#define R_RS	9
#define R_VM	10
#define R_SLOT	11
#define R_IP	12
#define R_SP	13
#define R_LR	14
#define R_PC	15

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
#define C_AL	14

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

	qboolean	topCached;	/* r0 holds the top slot's value */
	qboolean	secCached;	/* r1 holds the one under it */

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

/* a branch to an instruction or the error stub, filled in later */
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

#define VM_JitB( st, target )	VM_JitBranchTo( st, 0xea000000, target )
#define VM_JitBl( st, target )	VM_JitBranchTo( st, 0xeb000000, target )

/* branch to an instruction if cond holds */
static void VM_JitBranchIf( vmjitState_t *st, int cond, int target ) {
	VM_JitBranchTo( st, ( (unsigned)cond << 28 ) | 0x0a000000, target );
}

/* to the error stub unless cond holds */
static void VM_JitErrorUnless( vmjitState_t *st, int cond ) {
	VM_JitBranchIf( st, cond ^ 1, VMJIT_TO_ERROR );
}

/* data processing: op rd, rn, rm */
#define OP_AND		0xe0000000
#define OP_EOR		0xe0200000
#define OP_SUBR		0xe0400000
#define OP_RSB		0xe0600000
#define OP_ADDR		0xe0800000
#define OP_CMP		0xe1500000
#define OP_ORR		0xe1800000
#define OP_MOV		0xe1a00000	/* no rn */
#define OP_MVN		0xe1e00000	/* no rn */
#define OP_IMM		0x02000000	/* with an immediate for rm */

static void VM_JitRrr( vmjitState_t *st, unsigned op, int rd, int rn, int rm ) {
	VM_JitWord( st, op | ( (unsigned)rn << 16 ) | ( (unsigned)rd << 12 ) | (unsigned)rm );
}

#define VM_JitMov( st, rd, rm )	VM_JitRrr( st, OP_MOV, rd, 0, rm )
#define VM_JitCmp( st, rn, rm )	VM_JitRrr( st, OP_CMP, 0, rn, rm )

/* v as an immediate, 8 bits rotated right by an even count; -1 if it is none */
static int VM_JitImm( unsigned v ) {
	int rot;

	for ( rot = 0; rot < 16; rot++ ) {
		unsigned r = rot ? ( v << ( rot * 2 ) ) | ( v >> ( 32 - rot * 2 ) ) : v;

		if ( r < 256 )
			return ( rot << 8 ) | (int)r;
	}
	return -1;
}

/* rd = v */
static void VM_JitMovW( vmjitState_t *st, int rd, int v ) {
	unsigned u = (unsigned)v;

	if ( VM_JitImm( u ) >= 0 ) {
		VM_JitRrr( st, OP_MOV | OP_IMM, rd, 0, VM_JitImm( u ) );
	} else if ( VM_JitImm( ~u ) >= 0 ) {
		VM_JitRrr( st, OP_MVN | OP_IMM, rd, 0, VM_JitImm( ~u ) );
	} else {
		VM_JitWord( st, 0xe3000000 | ( ( u & 0xf000 ) << 4 ) | ( (unsigned)rd << 12 ) | ( u & 0xfff ) );	/* movw */
		u >>= 16;
		if ( u )
			VM_JitWord( st, 0xe3400000 | ( ( u & 0xf000 ) << 4 ) | ( (unsigned)rd << 12 ) | ( u & 0xfff ) );	/* movt */
	}
}

/* rd = rn + imm, any imm */
static void VM_JitAddImm( vmjitState_t *st, int rd, int rn, int imm ) {
	unsigned u = (unsigned)imm;

	if ( VM_JitImm( u ) >= 0 ) {
		VM_JitRrr( st, OP_ADDR | OP_IMM, rd, rn, VM_JitImm( u ) );
	} else if ( VM_JitImm( 0u - u ) >= 0 ) {
		VM_JitRrr( st, OP_SUBR | OP_IMM, rd, rn, VM_JitImm( 0u - u ) );
	} else {
		VM_JitMovW( st, R_IP, imm );
		VM_JitRrr( st, OP_ADDR, rd, rn, R_IP );
	}
}

/* rd = rn & mask; dataMask is 2^n - 1 */
static void VM_JitMask( vmjitState_t *st, int rd, int rn, int mask ) {
	int n = 0;

	while ( n < 32 && ( (unsigned)mask >> n ) & 1 )
		n++;
	if ( n == 0 || n == 32 || ( (unsigned)mask >> n ) != 0 ) {
		/* not 2^n - 1, or all ones: by register */
		VM_JitMovW( st, R_IP, mask );
		VM_JitRrr( st, OP_AND, rd, rn, R_IP );
		return;
	}
	VM_JitWord( st, 0xe7e00050 | ( (unsigned)( n - 1 ) << 16 ) | ( (unsigned)rd << 12 ) | (unsigned)rn );	/* ubfx rd, rn, 0, n */
}

/* cmp rn, imm, any imm */
static void VM_JitCmpImm( vmjitState_t *st, int rn, int imm ) {
	if ( VM_JitImm( (unsigned)imm ) >= 0 ) {
		VM_JitRrr( st, OP_CMP | OP_IMM, 0, rn, VM_JitImm( (unsigned)imm ) );
	} else {
		VM_JitMovW( st, R_IP, imm );
		VM_JitCmp( st, rn, R_IP );
	}
}

/* memory at rn + ofs, -4095 to 4095 */
static void VM_JitLdr( vmjitState_t *st, int rt, int rn, int ofs ) {
	VM_JitRrr( st, ofs < 0 ? 0xe5100000 : 0xe5900000, rt, rn, ofs < 0 ? -ofs : ofs );
}

static void VM_JitStr( vmjitState_t *st, int rt, int rn, int ofs ) {
	VM_JitRrr( st, ofs < 0 ? 0xe5000000 : 0xe5800000, rt, rn, ofs < 0 ? -ofs : ofs );
}

#define OP_LDRX		0xe7900000	/* ldr rt, [rn, rm]; the others alike */
#define OP_LDRHX	0xe19000b0
#define OP_LDRBX	0xe7d00000
#define OP_STRX		0xe7800000
#define OP_STRHX	0xe18000b0
#define OP_STRBX	0xe7c00000
#define OP_LSL2		( 2 << 7 )	/* rm, lsl 2 */

/* the operand stack index changes by delta; r11 follows it */
static void VM_JitMoveIndex( vmjitState_t *st, int delta ) {
	VM_JitAddImm( st, R_OPI, R_OPI, delta );
	VM_JitRrr( st, OP_AND | OP_IMM, R_OPI, R_OPI, 255 );
	VM_JitRrr( st, OP_ADDR | OP_LSL2, R_SLOT, R_OPS, R_OPI );
}

#define VM_JitInc( st )		VM_JitMoveIndex( st, 1 )
#define VM_JitDec( st )		VM_JitMoveIndex( st, -1 )
#define VM_JitDec2( st )	VM_JitMoveIndex( st, -2 )

#define VM_JitLoadTop( st )	VM_JitLdr( st, R_TOP, R_SLOT, 0 )
#define VM_JitStoreTop( st )	VM_JitStr( st, R_TOP, R_SLOT, 0 )
#define VM_JitLoadSec( st )	VM_JitLdr( st, R_SEC, R_SLOT, -4 )

/* the slot above the top = rt, as a CONST that an instruction then popped
 * leaves it */
#define VM_JitStoreAbove( st, rt )	VM_JitStr( st, rt, R_SLOT, 4 )

/* the interpreter's return position, at image[programStack], which has to be in
 * the data; dataMask is 2^n - 1 */
static void VM_JitSaveReturnPos( vmjitState_t *st, int mask, int retIntPc ) {
	int n = 0;

	while ( n < 32 && ( (unsigned)mask >> n ) & 1 )
		n++;
	VM_JitWord( st, 0xe1b00020 | ( R_IP << 12 ) | ( (unsigned)n << 7 ) | R_PS );	/* lsrs r12, r5, n */
	VM_JitErrorUnless( st, C_EQ );
	VM_JitMovW( st, R_IP, retIntPc );
	VM_JitRrr( st, OP_STRX, R_IP, R_IMAGE, R_PS );
}

/* push the native return address, which is just after the bl or blx that
 * follows this */
static void VM_JitPushReturn( vmjitState_t *st ) {
	VM_JitRrr( st, OP_SUBR, R_IP, R_RS, R_OPS );
	VM_JitCmpImm( st, R_IP, VMJIT_FRAME );			/* where the return stack ends */
	VM_JitErrorUnless( st, C_LO );
	VM_JitRrr( st, OP_ADDR | OP_IMM, R_IP, R_PC, 4 );	/* pc is 8 on: +12 */
	VM_JitRrr( st, 0xe4800000, R_IP, R_RS, 4 );		/* str r12, [r9], 4 */
}

typedef void ( *vmjitHelper_t )( void );

static void VM_JitCallHelper( vmjitState_t *st, vmjitHelper_t fn ) {
	VM_JitMovW( st, R_IP, (int)(intptr_t)fn );
	VM_JitWord( st, 0xe12fff30 | R_IP );			/* blx r12 */
}

/*
=================
Helpers called from generated code, besides those in vm_jit.c
=================
*/

/* The divisor, at the top of the stack, comes first. All give 0 for one of 0;
 * INT_MIN / -1 is INT_MIN. */
static int VM_JitDivI( int b, int a ) {
	if ( b == 0 )
		return 0;
	return b == -1 ? (int)( 0u - (unsigned)a ) : a / b;
}

static int VM_JitDivU( int b, int a ) {
	return b ? (int)( (unsigned)a / (unsigned)b ) : 0;
}

static int VM_JitModI( int b, int a ) {
	return b == 0 || b == -1 ? 0 : a % b;
}

static int VM_JitModU( int b, int a ) {
	return b ? (int)( (unsigned)a % (unsigned)b ) : 0;
}

/*
=================
Register cache, as in vm_x86_64.c: every pushed value is written to its
slot; between instructions r0 may also hold the top slot's value and r1 the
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
		VM_JitMov( st, R_SEC, R_TOP );
	st->secCached = st->topCached;
	VM_JitInc( st );
}

static void VM_JitPushed( vmjitState_t *st ) {
	VM_JitStoreTop( st );
	st->topCached = qtrue;
}

static void VM_JitPopped( vmjitState_t *st ) {
	if ( st->secCached )
		VM_JitMov( st, R_TOP, R_SEC );
	st->topCached = st->secCached;
	st->secCached = qfalse;
}

static void VM_JitForget( vmjitState_t *st ) {
	st->topCached = st->secCached = qfalse;
}

/* n more loops; an error if they are too many. Changes the flags. */
static void VM_JitCountLoop( vmjitState_t *st, int n ) {
	VM_JitLdr( st, R_IP, R_OPS, VMJIT_LOOPS_SLOT );
	VM_JitWord( st, 0xe2500000 | (unsigned)n | ( R_IP << 16 ) | ( R_IP << 12 ) );	/* subs r12, r12, n */
	VM_JitStr( st, R_IP, R_OPS, VMJIT_LOOPS_SLOT );
	VM_JitErrorUnless( st, C_MI ^ 1 );
}

/* the system call whose number is in r2; its result goes on the stack */
static void VM_JitSyscallFromR2( vmjitState_t *st ) {
	VM_JitCountLoop( st, VM_LOOP_SYSCALL );
	VM_JitMov( st, 1, R_PS );
	VM_JitMov( st, 0, R_VM );
	VM_JitCallHelper( st, (vmjitHelper_t)VM_JitSyscall );
	VM_JitInc( st );
	VM_JitForget( st );
	VM_JitPushed( st );
}

static void VM_JitCompareOperands( vmjitState_t *st ) {
	VM_JitTop( st );
	VM_JitSec( st );
	VM_JitDec2( st );
	VM_JitForget( st );
}

static void VM_JitIntCompare( vmjitState_t *st, int cond, int target ) {
	VM_JitCompareOperands( st );
	VM_JitCmp( st, R_SEC, R_TOP );
	VM_JitBranchIf( st, cond, target );
}

/* the operands are in r0 and r1; what follows leaves its result in r0 */
static void VM_JitBinaryBegin( vmjitState_t *st ) {
	VM_JitTop( st );
	VM_JitSec( st );
}

static void VM_JitBinaryEnd( vmjitState_t *st ) {
	VM_JitDec( st );
	st->secCached = qfalse;
	VM_JitPushed( st );
}

static void VM_JitIntBinary( vmjitState_t *st, unsigned op ) {
	VM_JitBinaryBegin( st );
	VM_JitRrr( st, op, R_TOP, R_SEC, R_TOP );		/* r0 = r1 op r0 */
	VM_JitBinaryEnd( st );
}

#define SHIFT_LSL	0
#define SHIFT_LSR	1
#define SHIFT_ASR	2

static void VM_JitShift( vmjitState_t *st, int type ) {
	VM_JitBinaryBegin( st );
	VM_JitRrr( st, OP_AND | OP_IMM, R_T2, R_TOP, 31 );
	VM_JitWord( st, OP_MOV | ( R_TOP << 12 ) | ( R_T2 << 8 ) | ( (unsigned)type << 5 ) | 0x10 | R_SEC );	/* r0 = r1 shifted by r2 */
	VM_JitBinaryEnd( st );
}

static void VM_JitDivide( vmjitState_t *st, vmjitHelper_t fn ) {
	VM_JitBinaryBegin( st );
	VM_JitCallHelper( st, fn );
	VM_JitBinaryEnd( st );
}

/* s0 = r1, s1 = r0 */
static void VM_JitFloatOperands( vmjitState_t *st ) {
	VM_JitWord( st, 0xee000a10 | ( R_SEC << 12 ) );		/* vmov s0, r1 */
	VM_JitWord( st, 0xee000a90 | ( R_TOP << 12 ) );		/* vmov s1, r0 */
}

#define VM_JitS0FromTop( st )	VM_JitWord( st, 0xee000a10 | ( R_TOP << 12 ) )	/* vmov s0, r0 */
#define VM_JitTopFromS0( st )	VM_JitWord( st, 0xee100a10 | ( R_TOP << 12 ) )	/* vmov r0, s0 */

static void VM_JitFloatBinary( vmjitState_t *st, unsigned op ) {
	VM_JitBinaryBegin( st );
	VM_JitFloatOperands( st );
	VM_JitWord( st, op );					/* op s0, s0, s1 */
	VM_JitTopFromS0( st );
	VM_JitBinaryEnd( st );
}

/* r0 = [image + rA], by size */
static void VM_JitLoadFrom( vmjitState_t *st, int op, int addrReg ) {
	VM_JitRrr( st, op == OP_LOAD4 ? OP_LDRX : op == OP_LOAD2 ? OP_LDRHX : OP_LDRBX, R_TOP, R_IMAGE, addrReg );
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
		int n = c & 31;

		VM_JitTop( st );
		VM_JitMovW( st, R_T2, c );
		switch ( next->op ) {				/* r0 = r0 op c */
		case OP_ADD:  VM_JitRrr( st, OP_ADDR, R_TOP, R_TOP, R_T2 ); break;
		case OP_SUB:  VM_JitRrr( st, OP_SUBR, R_TOP, R_TOP, R_T2 ); break;
		case OP_BAND: VM_JitRrr( st, OP_AND, R_TOP, R_TOP, R_T2 ); break;
		case OP_BOR:  VM_JitRrr( st, OP_ORR, R_TOP, R_TOP, R_T2 ); break;
		case OP_BXOR: VM_JitRrr( st, OP_EOR, R_TOP, R_TOP, R_T2 ); break;
		case OP_LSH: case OP_RSHI: case OP_RSHU:
			/* a right shift by 0 would be one by 32 */
			if ( n )
				VM_JitWord( st, OP_MOV | ( R_TOP << 12 ) | ( (unsigned)n << 7 )
					| ( ( next->op == OP_LSH ? SHIFT_LSL : next->op == OP_RSHI ? SHIFT_ASR : SHIFT_LSR ) << 5 )
					| R_TOP );
			break;
		default:
			VM_JitWord( st, 0xe0000090 | ( R_TOP << 16 ) | ( R_T2 << 8 ) | R_TOP );	/* mul r0, r0, r2 */
			break;
		}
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
		VM_JitCmp( st, R_TOP, R_T2 );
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
				VM_JitSyscallFromR2( st );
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
	case OP_STORE1:
		VM_JitTop( st );
		VM_JitSec( st );
		VM_JitMask( st, R_SEC, R_SEC, mask );
		VM_JitRrr( st, in->op == OP_STORE4 ? OP_STRX : in->op == OP_STORE2 ? OP_STRHX : OP_STRBX,
			R_TOP, R_IMAGE, R_SEC );
		VM_JitDec2( st );
		VM_JitForget( st );
		break;

	case OP_ARG:
		VM_JitTop( st );
		VM_JitAddImm( st, R_T2, R_PS, in->operand );
		VM_JitMask( st, R_T2, R_T2, mask );
		VM_JitRrr( st, OP_STRX, R_TOP, R_IMAGE, R_T2 );
		VM_JitDec( st );
		VM_JitPopped( st );
		break;

	case OP_BLOCK_COPY:
		VM_JitLdr( st, 0, R_SLOT, -4 );		/* dest */
		VM_JitLdr( st, 1, R_SLOT, 0 );		/* src */
		VM_JitMovW( st, 2, in->operand );
		VM_JitCallHelper( st, (vmjitHelper_t)VM_JitBlockCopy );
		VM_JitDec2( st );
		VM_JitForget( st );
		break;

	case OP_CALL: {
		int b;

		VM_JitTop( st );
		VM_JitDec( st );
		VM_JitSaveReturnPos( st, mask, in->intPc + 1 );
		VM_JitMov( st, R_T2, R_TOP );
		VM_JitCmpImm( st, R_TOP, 0 );
		b = st->len;
		VM_JitWord( st, ( (unsigned)C_LT << 28 ) | 0x0a000000 );	/* blt syscall: past the call below */
		VM_JitCmpImm( st, R_TOP, count );
		VM_JitErrorUnless( st, C_LO );
		VM_JitRrr( st, OP_LDRX | OP_LSL2, R_T3, R_TABLE, R_TOP );
		VM_JitPushReturn( st );
		VM_JitWord( st, 0xe12fff30 | R_T3 );				/* blx r3 */
		VM_JitB( st, i + 1 );
		if ( !st->overflow )
			st->buf[b] |= (unsigned)( st->len - b - 2 ) & 0xffffff;
		VM_JitSyscallFromR2( st );
		VM_JitForget( st );
		break;
	}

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
		VM_JitRrr( st, 0xe5300000, R_LR, R_RS, 4 );		/* ldr lr, [r9, -4]! */
		VM_JitWord( st, 0xe12fff10 | R_LR );			/* bx lr */
		VM_JitForget( st );
		break;

	case OP_JUMP:
		VM_JitTop( st );
		VM_JitDec( st );
		VM_JitCmpImm( st, R_TOP, count );
		VM_JitErrorUnless( st, C_LO );
		VM_JitRrr( st, OP_LDRX | OP_LSL2, R_IP, R_TABLE, R_TOP );
		VM_JitWord( st, 0xe12fff10 | R_IP );			/* bx r12 */
		VM_JitForget( st );
		break;

	case OP_EQ:  VM_JitIntCompare( st, C_EQ, in->operand ); break;
	case OP_NE:  VM_JitIntCompare( st, C_NE, in->operand ); break;
	case OP_LTI: VM_JitIntCompare( st, C_LT, in->operand ); break;
	case OP_LEI: VM_JitIntCompare( st, C_LE, in->operand ); break;
	case OP_GTI: VM_JitIntCompare( st, C_GT, in->operand ); break;
	case OP_GEI: VM_JitIntCompare( st, C_GE, in->operand ); break;
	case OP_LTU: VM_JitIntCompare( st, C_LO, in->operand ); break;
	case OP_LEU: VM_JitIntCompare( st, C_LS, in->operand ); break;
	case OP_GTU: VM_JitIntCompare( st, C_HI, in->operand ); break;
	case OP_GEU: VM_JitIntCompare( st, C_HS, in->operand ); break;

	/* s0 (SEC) with s1 (TOP); unordered sets C and V: false except != */
	case OP_EQF: case OP_NEF: case OP_LTF: case OP_LEF: case OP_GTF: case OP_GEF: {
		static const int conds[6] = { C_EQ, C_NE, C_MI, C_LS, C_GT, C_GE };

		VM_JitCompareOperands( st );
		VM_JitFloatOperands( st );
		VM_JitWord( st, 0xeeb40a60 );				/* vcmp.f32 s0, s1 */
		VM_JitWord( st, 0xeef1fa10 );				/* vmrs APSR_nzcv, fpscr */
		VM_JitBranchIf( st, conds[in->op - OP_EQF], in->operand );
		break;
	}

	case OP_NEGI:
		VM_JitTop( st );
		VM_JitRrr( st, OP_RSB | OP_IMM, R_TOP, R_TOP, 0 );
		VM_JitPushed( st );
		break;
	case OP_BCOM:
		VM_JitTop( st );
		VM_JitRrr( st, OP_MVN, R_TOP, 0, R_TOP );
		VM_JitPushed( st );
		break;
	case OP_ADD:  VM_JitIntBinary( st, OP_ADDR ); break;
	case OP_SUB:  VM_JitIntBinary( st, OP_SUBR ); break;
	case OP_BAND: VM_JitIntBinary( st, OP_AND ); break;
	case OP_BOR:  VM_JitIntBinary( st, OP_ORR ); break;
	case OP_BXOR: VM_JitIntBinary( st, OP_EOR ); break;
	case OP_MULI:
	case OP_MULU:
		VM_JitBinaryBegin( st );
		VM_JitWord( st, 0xe0000090 | ( R_TOP << 16 ) | ( R_TOP << 8 ) | R_SEC );	/* mul r0, r1, r0 */
		VM_JitBinaryEnd( st );
		break;
	case OP_DIVI: VM_JitDivide( st, (vmjitHelper_t)VM_JitDivI ); break;
	case OP_DIVU: VM_JitDivide( st, (vmjitHelper_t)VM_JitDivU ); break;
	case OP_MODI: VM_JitDivide( st, (vmjitHelper_t)VM_JitModI ); break;
	case OP_MODU: VM_JitDivide( st, (vmjitHelper_t)VM_JitModU ); break;
	case OP_LSH:  VM_JitShift( st, SHIFT_LSL ); break;
	case OP_RSHI: VM_JitShift( st, SHIFT_ASR ); break;
	case OP_RSHU: VM_JitShift( st, SHIFT_LSR ); break;

	case OP_NEGF:
		VM_JitTop( st );
		VM_JitRrr( st, OP_EOR | OP_IMM, R_TOP, R_TOP, 0x102 );	/* 0x80000000 */
		VM_JitPushed( st );
		break;
	case OP_ADDF: VM_JitFloatBinary( st, 0xee300a20 ); break;
	case OP_SUBF: VM_JitFloatBinary( st, 0xee300a60 ); break;
	case OP_MULF: VM_JitFloatBinary( st, 0xee200a20 ); break;
	case OP_DIVF: VM_JitFloatBinary( st, 0xee800a20 ); break;

	case OP_CVIF:
		VM_JitTop( st );
		VM_JitS0FromTop( st );
		VM_JitWord( st, 0xeeb80ac0 );				/* vcvt.f32.s32 s0, s0 */
		VM_JitTopFromS0( st );
		VM_JitPushed( st );
		break;
	case OP_CVFI:
		VM_JitTop( st );
		VM_JitS0FromTop( st );
		VM_JitWord( st, 0xeebd0ac0 );				/* vcvt.s32.f32 s0, s0: towards zero */
		VM_JitTopFromS0( st );
		VM_JitPushed( st );
		break;
	case OP_SEX8:
		VM_JitTop( st );
		VM_JitWord( st, 0xe6af0070 | ( R_TOP << 12 ) | R_TOP );	/* sxtb r0, r0 */
		VM_JitPushed( st );
		break;
	case OP_SEX16:
		VM_JitTop( st );
		VM_JitWord( st, 0xe6bf0070 | ( R_TOP << 12 ) | R_TOP );	/* sxth r0, r0 */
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

/* vm_t *vm (r0), byte *image (r1), int programStack (r2); returns vmMain's
 * result */
static void VM_JitPrologue( vmjitState_t *st ) {
	VM_JitWord( st, 0xe92d5ff0 );				/* push {r4-r12, lr}: r12 for alignment */
	VM_JitAddImm( st, R_SP, R_SP, -VMJIT_FRAME );

	VM_JitMov( st, R_VM, 0 );
	VM_JitMov( st, R_IMAGE, 1 );
	VM_JitMov( st, R_PS, 2 );
	VM_JitLdr( st, R_TABLE, R_VM, (int)offsetof( vm_t, instructionPointers ) );
	VM_JitMov( st, R_OPS, R_SP );
	VM_JitAddImm( st, R_RS, R_OPS, VMJIT_OPSTACK_BYTES );
	VM_JitMovW( st, R_OPI, 0 );
	VM_JitMov( st, R_SLOT, R_OPS );
	VM_JitMovW( st, R_IP, (int)0xdeadbeef );
	VM_JitStr( st, R_IP, R_OPS, 0 );
	VM_JitMovW( st, R_IP, VM_LOOP_LIMIT );
	VM_JitStr( st, R_IP, R_OPS, VMJIT_LOOPS_SLOT );
	VM_JitPushReturn( st );					/* vmMain returns below */
	VM_JitBl( st, 0 );

	/* vmMain returns here with its result on the stack */
	VM_JitCmpImm( st, R_OPI, 1 );
	VM_JitErrorUnless( st, C_EQ );
	VM_JitLoadTop( st );
	VM_JitAddImm( st, R_SP, R_SP, VMJIT_FRAME );
	VM_JitWord( st, 0xe8bd9ff0 );				/* pop {r4-r12, pc} */

	/* error: out of range jump, call or return; Com_Error does not return */
	st->errorOfs = st->len;
	VM_JitMov( st, 0, R_VM );
	VM_JitCallHelper( st, (vmjitHelper_t)VM_JitError );
	VM_JitWord( st, 0xe7f000f0 );				/* udf 0 */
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

		st.buf[p->pos] |= (unsigned)( to - p->pos - 2 ) & 0xffffff;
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
	Com_Printf( "VM %s: compiled %d instructions to %d bytes of ARMv7\n", vm->name, count, st.len * 4 );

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
