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
 * As vm_aarch64.c and vm_x86.c, which says more, in ARM (A32) code: a
 * function of the program becomes a function here, with its values in registers.
 * They go to the operand stack in memory where code comes together or parts,
 * before a call, and when the registers run out. A program that does not keep to
 * the rules in vm_jit.c (VM_JitAnalyze) is interpreted.
 *
 * What a program does is what it does in the interpreter: loads and stores have
 * the mask, but for those in the function's frame, which is in the data; integers
 * wrap, division by zero gives 0, shift counts are mod 32; single-precision VFP
 * floats have no multiply-add; float to int is a cast. CALL writes the same
 * return position into the frame.
 *
 * Not every ARMv7 CPU can divide, so divisions call a function, but where the
 * compiler that builds this may count on it (__ARM_FEATURE_IDIV). ldr and str
 * take any address; vldr and vstr have to be aligned, so they are for the frame
 * and the operand stack only.
 *
 * Registers while VM code runs:
 *   r4   VM data image
 *   r5   VM program stack; r6 is where that is in the image
 *   r7   this function's value 0 on the operand stack: the slot after those
 *        that the callers have in use
 *   r8   jumps left until it is taken for a loop without end
 *   r11  the entry frame: the operand stack, and what is not needed often
 *   r0-r3, r9, r10 and s0-s15 hold values; r12 and lr are for what is in between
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

/* the entry frame: 256 ints, and room for a function's values that starts at the
 * last of them; then these */
#define VMJIT_OPSTACK_BYTES	( ( 256 + VMJIT_MAX_DEPTH + 4 ) * 4 )
#define VMJIT_LIMIT_SLOT	( VMJIT_OPSTACK_BYTES )		/* as far as sp may go down */
#define VMJIT_TABLE_SLOT	( VMJIT_OPSTACK_BYTES + 4 )	/* vm->instructionPointers */
#define VMJIT_VM_SLOT		( VMJIT_OPSTACK_BYTES + 8 )	/* the vm_t */
#define VMJIT_FRAME		( VMJIT_OPSTACK_BYTES + 16 )
/* calls inside of one another, of 8 bytes each */
#define VMJIT_CALL_DEPTH	1024

#define VMJIT_VALUE_REGS	0x060f
#define VMJIT_VALUE_FLOATS	0xffff

/* registers */
#define R_IMAGE	4
#define R_PS	5
#define R_FRAME	6
#define R_SLOT	7
#define R_LOOPS	8
#define R_ENTRY	11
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
#define VMJIT_TO_SYSCALL	-2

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

/* a branch over what comes next, to where VM_JitHere is called */
static int VM_JitSkip( vmjitState_t *st, int cond ) {
	VM_JitWord( st, ( (unsigned)cond << 28 ) | 0x0a000000 );
	return st->len - 1;
}

static void VM_JitHere( vmjitState_t *st, int from ) {
	if ( !st->overflow )
		st->buf[from] |= (unsigned)( st->len - from - 2 ) & 0xffffff;
}

/* data processing: op rd, rn, rm */
#define OP_AND		0xe0000000
#define OP_EOR		0xe0200000
#define OP_SUBR		0xe0400000
#define OP_RSB		0xe0600000
#define OP_ADDR		0xe0800000
#define OP_CMP		0xe1500000
#define OP_CMN		0xe1700000
#define OP_ORR		0xe1800000
#define OP_BIC		0xe1c00000
#define OP_MOV		0xe1a00000	/* no rn */
#define OP_MVN		0xe1e00000	/* no rn */
#define OP_IMM		0x02000000	/* with an immediate for rm */

static void VM_JitRrr( vmjitState_t *st, unsigned op, int rd, int rn, int rm ) {
	VM_JitWord( st, op | ( (unsigned)rn << 16 ) | ( (unsigned)rd << 12 ) | (unsigned)rm );
}

#define VM_JitCmp( st, rn, rm )	VM_JitRrr( st, OP_CMP, 0, rn, rm )

static void VM_JitMov( vmjitState_t *st, int rd, int rm ) {
	if ( rd != rm )
		VM_JitRrr( st, OP_MOV, rd, 0, rm );
}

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

/* rd = rn + imm, any imm; may use r12 */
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

/* cmp rn, imm, any imm; may use r12 */
static void VM_JitCmpImm( vmjitState_t *st, int rn, int imm ) {
	unsigned u = (unsigned)imm;

	if ( VM_JitImm( u ) >= 0 ) {
		VM_JitRrr( st, OP_CMP | OP_IMM, 0, rn, VM_JitImm( u ) );
	} else if ( VM_JitImm( 0u - u ) >= 0 ) {
		VM_JitRrr( st, OP_CMN | OP_IMM, 0, rn, VM_JitImm( 0u - u ) );
	} else {
		VM_JitMovW( st, R_IP, imm );
		VM_JitCmp( st, rn, R_IP );
	}
}

/* rd = rn & imm, any imm; may use r12 */
static void VM_JitAnd( vmjitState_t *st, int rd, int rn, int imm ) {
	unsigned u = (unsigned)imm;
	int n = u == ~0u ? -1 : VM_JitPowerOf2( (int)( u + 1 ) );

	if ( VM_JitImm( u ) >= 0 ) {
		VM_JitRrr( st, OP_AND | OP_IMM, rd, rn, VM_JitImm( u ) );
	} else if ( n > 0 ) {
		VM_JitWord( st, 0xe7e00050 | ( (unsigned)( n - 1 ) << 16 ) | ( (unsigned)rd << 12 ) | (unsigned)rn );	/* ubfx rd, rn, 0, n */
	} else if ( VM_JitImm( ~u ) >= 0 ) {
		VM_JitRrr( st, OP_BIC | OP_IMM, rd, rn, VM_JitImm( ~u ) );
	} else {
		VM_JitMovW( st, R_IP, imm );
		VM_JitRrr( st, OP_AND, rd, rn, R_IP );
	}
}

#define SHIFT_LSL	0
#define SHIFT_LSR	1
#define SHIFT_ASR	2

/* rd = rm shifted by n, 0 to 31 */
static void VM_JitShiftImm( vmjitState_t *st, int type, int rd, int rm, int n ) {
	if ( n )		/* a right shift by 0 would be one by 32 */
		VM_JitWord( st, OP_MOV | ( (unsigned)rd << 12 ) | ( (unsigned)n << 7 )
			| ( (unsigned)type << 5 ) | (unsigned)rm );
	else
		VM_JitMov( st, rd, rm );
}

/* memory at rn + ofs, 0 to 4095 */
static void VM_JitLdr( vmjitState_t *st, int rt, int rn, int ofs ) {
	VM_JitRrr( st, 0xe5900000, rt, rn, ofs );
}

static void VM_JitStr( vmjitState_t *st, int rt, int rn, int ofs ) {
	VM_JitRrr( st, 0xe5800000, rt, rn, ofs );
}

/* loads and stores: rt, [rn, rm] */
#define OP_LDRX		0xe7900000
#define OP_LDRHX	0xe19000b0
#define OP_LDRSHX	0xe19000f0
#define OP_LDRBX	0xe7d00000
#define OP_LDRSBX	0xe19000d0
#define OP_STRX		0xe7800000
#define OP_STRHX	0xe18000b0
#define OP_STRBX	0xe7c00000
#define OP_LSL2		( 2 << 7 )	/* rm, lsl 2 */

/* a place in memory */
enum { VMJIT_AT_CONST, VMJIT_AT_LOCAL, VMJIT_AT_REG };

typedef struct {
	int		kind;
	int		v;		/* address; offset from the program stack; register */
} vmjitPlace_t;

/* may use lr */
static void VM_JitMem( vmjitState_t *st, unsigned op, int rt, const vmjitPlace_t *at ) {
	int base = at->kind == VMJIT_AT_LOCAL ? R_FRAME : R_IMAGE, index = at->v;

	if ( at->kind != VMJIT_AT_REG ) {
		if ( ( op & 0x02000000 ) && at->v < 4096 ) {
			VM_JitRrr( st, op & ~0x02000000u, rt, base, at->v );
			return;
		}
		if ( !( op & 0x02000000 ) && at->v < 256 ) {
			VM_JitRrr( st, op | 0x00400000, rt, base, ( ( at->v & 0xf0 ) << 4 ) | ( at->v & 0xf ) );
			return;
		}
		index = R_LR;
		VM_JitMovW( st, index, at->v );
	}
	VM_JitRrr( st, op, rt, base, index );
}

/* VFP: op sd, sn, sm */
static void VM_JitVfp( vmjitState_t *st, unsigned op, int sd, int sn, int sm ) {
	VM_JitWord( st, op | ( (unsigned)( sd & 1 ) << 22 ) | ( (unsigned)( sd >> 1 ) << 12 )
		| ( (unsigned)( sn & 1 ) << 7 ) | ( (unsigned)( sn >> 1 ) << 16 )
		| ( (unsigned)( sm & 1 ) << 5 ) | (unsigned)( sm >> 1 ) );
}

#define OP_VLDR		0xed900a00
#define OP_VSTR		0xed800a00

/* sd at rn + ofs, a multiple of 4 to 1020 */
static void VM_JitFloatMem( vmjitState_t *st, unsigned op, int sd, int rn, int ofs ) {
	VM_JitVfp( st, op | ( (unsigned)rn << 16 ) | (unsigned)( ofs >> 2 ), sd, 0, 0 );
}

#define OP_VMOV_TO_FLOAT	0xee000a10
#define OP_VMOV_TO_REG		0xee100a10

static void VM_JitVmov( vmjitState_t *st, unsigned op, int sn, int rt ) {
	VM_JitVfp( st, op | ( (unsigned)rt << 12 ), 0, sn, 0 );
}

typedef void ( *vmjitHelper_t )( void );

static void VM_JitCallHelper( vmjitState_t *st, vmjitHelper_t fn ) {
	VM_JitMovW( st, R_IP, (int)(intptr_t)fn );
	VM_JitWord( st, 0xe12fff30 | R_IP );			/* blx r12 */
}

#ifndef __ARM_FEATURE_IDIV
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
#endif

/*
=================
Values
=================
*/

/* rd = a value; may use r12 */
static void VM_JitCopyValue( vmjitValues_t *v, int k, int reg ) {
	vmjitState_t *st = (vmjitState_t *)v;
	const vmjitValue_t *val = &st->v.value[k];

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
		VM_JitVmov( st, OP_VMOV_TO_REG, val->v, reg );
		break;
	default:
		VM_JitLdr( st, reg, R_SLOT, k * 4 );
		break;
	}
}

/* writes a value to its slot; it stays where it is as well. May use r12. */
static void VM_JitWriteValue( vmjitValues_t *v, int k ) {
	vmjitState_t *st = (vmjitState_t *)v;
	const vmjitValue_t *val = &st->v.value[k];

	if ( val->kind == VMJIT_IN_FLOAT ) {
		VM_JitFloatMem( st, OP_VSTR, val->v, R_SLOT, k * 4 );
	} else if ( val->kind == VMJIT_IN_REG ) {
		VM_JitStr( st, val->v, R_SLOT, k * 4 );
	} else if ( val->kind != VMJIT_IN_SLOT ) {
		VM_JitCopyValue( v, k, R_IP );
		VM_JitStr( st, R_IP, R_SLOT, k * 4 );
	}
}

/* a value in a float register, which it returns, locked */
static int VM_JitFloat( vmjitState_t *st, int k ) {
	vmjitValue_t *val = &st->v.value[k];
	int reg;

	if ( val->kind == VMJIT_IN_FLOAT ) {
		st->v.floatLock |= 1u << val->v;
		return val->v;
	}
	reg = VM_JitTakeFloat( &st->v );
	if ( val->kind == VMJIT_IN_SLOT ) {
		VM_JitFloatMem( st, OP_VLDR, reg, R_SLOT, k * 4 );
	} else {
		unsigned u = (unsigned)val->v, e = u >> 25 & 0x3f;

		if ( val->kind == VMJIT_IS_CONST && !( u & 0x7ffff ) && ( e == 0x20 || e == 0x1f ) ) {
			/* 1, 0.5, 10 and so on are in the instruction: vmov.f32 sd, c */
			VM_JitVfp( st, 0xeeb00a00 | ( ( ( u >> 28 & 8 ) | ( u >> 23 & 7 ) ) << 16 ) | ( u >> 19 & 15 ),
				reg, 0, 0 );
		} else {
			int from = val->v;

			if ( val->kind != VMJIT_IN_REG ) {
				from = R_IP;
				VM_JitCopyValue( &st->v, k, from );
			}
			VM_JitVmov( st, OP_VMOV_TO_FLOAT, reg, from );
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

/* one that vldr and vstr take */
static qboolean VM_JitFloatInFrame( const vmjitState_t *st, int n ) {
	return VM_JitInFrame( st, n, 4 ) && n <= 1020 && !( n & 3 ) ? qtrue : qfalse;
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
		VM_JitAnd( st, at->v, at->v, st->mask );
	}
}

/*
=================
Code generation
=================
*/

/* n more loops; an error if they are too many. Changes the flags. */
static void VM_JitCountLoop( vmjitState_t *st, int n ) {
	VM_JitRrr( st, 0xe2500000, R_LOOPS, R_LOOPS, n );	/* subs r8, r8, n */
	VM_JitBranchIf( st, C_MI, VMJIT_TO_ERROR );
}

/* what an ENTER starts with, and no other instruction that is jumped to: a
 * computed call looks for it */
#define VMJIT_ENTER_CODE	0xe52de008		/* str lr, [sp, -8]! */

/* the callers have n more values on the operand stack, or less, of 256 */
static void VM_JitMoveSlots( vmjitState_t *st, int n ) {
	VM_JitRrr( st, OP_SUBR, R_IP, R_SLOT, R_ENTRY );
	VM_JitRrr( st, ( n < 0 ? OP_SUBR : OP_ADDR ) | OP_IMM, R_IP, R_IP, n < 0 ? -n * 4 : n * 4 );
	VM_JitRrr( st, OP_AND | OP_IMM, R_IP, R_IP, 0xfff );	/* 0x3fc */
	VM_JitRrr( st, OP_ADDR, R_SLOT, R_ENTRY, R_IP );
}

/* CALL. Its address is on top, or known: to is the function, or a system call
 * if it is below 0. */
static void VM_JitCall( vmjitState_t *st, qboolean known, int to, int retIntPc ) {
	int below = st->v.depth - 1, past = 0;

	if ( !known )
		VM_JitRegIs( &st->v, st->v.depth, 0 );
	VM_JitDrop( &st->v );
	VM_JitSpillAll( &st->v, below );
	VM_JitMovW( st, R_IP, retIntPc );		/* the interpreter's return position */
	VM_JitStr( st, R_IP, R_FRAME, 0 );

	if ( !known ) {
		int function;

		VM_JitCmpImm( st, 0, 0 );
		function = VM_JitSkip( st, C_GE );
		VM_JitMov( st, 2, 0 );
		VM_JitBl( st, VMJIT_TO_SYSCALL );
		past = VM_JitSkip( st, C_AL );
		VM_JitHere( st, function );
		VM_JitCmpImm( st, 0, st->count );
		VM_JitBranchIf( st, C_HS, VMJIT_TO_ERROR );
		VM_JitLdr( st, R_IP, R_ENTRY, VMJIT_TABLE_SLOT );
		VM_JitRrr( st, OP_LDRX | OP_LSL2, 3, R_IP, 0 );
		VM_JitLdr( st, 1, 3, 0 );
		VM_JitCmpImm( st, 1, (int)VMJIT_ENTER_CODE );
		VM_JitBranchIf( st, C_NE, VMJIT_TO_ERROR );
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
			VM_JitWord( st, 0xe12fff30 | 3 );	/* blx r3 */
		if ( below )
			VM_JitMoveSlots( st, -below );
	}
	if ( !known )
		VM_JitHere( st, past );
	VM_JitInReg( &st->v, VM_JitNew( &st->v ), 0 );
}

/* the value on top is the address of what replaces it, of bytes bytes */
static void VM_JitLoad( vmjitState_t *st, unsigned op, int bytes ) {
	int k = st->v.depth, reg;
	vmjitPlace_t at;

	VM_JitPlace( st, k, bytes, &at );
	reg = at.kind == VMJIT_AT_REG ? at.v : VM_JitTakeReg( &st->v );
	VM_JitMem( st, op, reg, &at );
	VM_JitRelease( &st->v, k );
	VM_JitInReg( &st->v, k, reg );
}

/* the value on top to a place */
static void VM_JitStore( vmjitState_t *st, unsigned op, const vmjitPlace_t *at ) {
	const int k = st->v.depth;
	const vmjitValue_t *val = &st->v.value[k];

	if ( val->kind == VMJIT_IN_FLOAT && op == OP_STRX && at->kind == VMJIT_AT_LOCAL
			&& VM_JitFloatInFrame( st, at->v ) ) {
		VM_JitFloatMem( st, OP_VSTR, val->v, R_FRAME, at->v );
	} else if ( val->kind == VMJIT_IN_REG ) {
		VM_JitMem( st, op, val->v, at );
	} else {
		VM_JitCopyValue( &st->v, k, R_IP );
		VM_JitMem( st, op, R_IP, at );
	}
}

#ifndef __ARM_FEATURE_IDIV
/* a call to a function of ours takes r0 to r3 and the floats */
static void VM_JitSpillForCall( vmjitState_t *st ) {
	int k;

	for ( k = 1; k <= st->v.depth; k++ )
		if ( st->v.value[k].kind == VMJIT_IN_FLOAT
				|| ( st->v.value[k].kind == VMJIT_IN_REG && st->v.value[k].v < 4 ) )
			VM_JitSpill( &st->v, k );
}
#endif

static void VM_JitDivide( vmjitState_t *st, int op ) {
	const int b = st->v.depth, a = b - 1;
	const qboolean isSigned = op == OP_DIVI || op == OP_MODI ? qtrue : qfalse;
	const qboolean isRest = op == OP_MODI || op == OP_MODU ? qtrue : qfalse;
	int reg, n;

	if ( st->v.value[b].kind == VMJIT_IS_CONST ) {
		int c = st->v.value[b].v;

		n = VM_JitPowerOf2( c );
		if ( n >= 0 && ( !isSigned || ( c > 1 ) ) ) {
			reg = VM_JitReg( &st->v, a );
			if ( isSigned ) {
				/* c - 1 more for one below 0 */
				VM_JitShiftImm( st, SHIFT_ASR, R_LR, reg, 31 );
				VM_JitShiftImm( st, SHIFT_LSR, R_LR, R_LR, 32 - n );
				VM_JitRrr( st, OP_ADDR, reg, reg, R_LR );
			}
			if ( !isRest ) {
				VM_JitShiftImm( st, isSigned ? SHIFT_ASR : SHIFT_LSR, reg, reg, n );
			} else {
				VM_JitAnd( st, reg, reg, c - 1 );
				if ( isSigned )
					VM_JitRrr( st, OP_SUBR, reg, reg, R_LR );
			}
			VM_JitDrop( &st->v );
			return;
		}
	}
#ifdef __ARM_FEATURE_IDIV
	{
		int divisor = VM_JitReg( &st->v, b );

		reg = VM_JitReg( &st->v, a );
		VM_JitWord( st, ( isSigned ? 0xe710f010 : 0xe730f010 ) | ( R_IP << 16 )
			| ( (unsigned)divisor << 8 ) | (unsigned)reg );		/* sdiv, udiv r12, reg, divisor */
		if ( isRest ) {
			VM_JitWord( st, 0xe0600090 | ( (unsigned)reg << 16 ) | ( (unsigned)reg << 12 )
				| ( (unsigned)divisor << 8 ) | R_IP );		/* mls reg, r12, divisor, reg */
			VM_JitCmpImm( st, divisor, 0 );
			VM_JitWord( st, 0x03a00000 | ( (unsigned)reg << 12 ) );	/* moveq reg, 0 */
		} else {
			VM_JitMov( st, reg, R_IP );
		}
		VM_JitDrop( &st->v );
	}
#else
	VM_JitRegIs( &st->v, b, 0 );
	VM_JitRegIs( &st->v, a, 1 );
	VM_JitDrop( &st->v );
	VM_JitDrop( &st->v );
	VM_JitSpillForCall( st );
	VM_JitCallHelper( st, op == OP_DIVI ? (vmjitHelper_t)VM_JitDivI : op == OP_DIVU ? (vmjitHelper_t)VM_JitDivU
		: op == OP_MODI ? (vmjitHelper_t)VM_JitModI : (vmjitHelper_t)VM_JitModU );
	VM_JitInReg( &st->v, VM_JitNew( &st->v ), 0 );
#endif
}

/* the two values on top, which one replaces */
static void VM_JitIntBinary( vmjitState_t *st, int op ) {
	const int b = st->v.depth, a = b - 1;
	const int shift = op == OP_LSH ? SHIFT_LSL : op == OP_RSHI ? SHIFT_ASR : SHIFT_LSR;
	vmjitValue_t *va = &st->v.value[a], *vb = &st->v.value[b];
	unsigned code;
	int reg, other, c;

	if ( VM_JitFold( &st->v, op ) )
		return;
	if ( op == OP_DIVI || op == OP_DIVU || op == OP_MODI || op == OP_MODU ) {
		VM_JitDivide( st, op );
		return;
	}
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
	switch ( op ) {
	case OP_ADD:  code = OP_ADDR; break;
	case OP_SUB:  code = OP_SUBR; break;
	case OP_BAND: code = OP_AND; break;
	case OP_BOR:  code = OP_ORR; break;
	case OP_BXOR: code = OP_EOR; break;
	default:      code = 0; break;
	}
	if ( vb->kind == VMJIT_IS_CONST ) {
		qboolean did = qtrue;

		c = vb->v;
		reg = VM_JitReg( &st->v, a );
		if ( op == OP_ADD )
			VM_JitAddImm( st, reg, reg, c );
		else if ( op == OP_SUB )
			VM_JitAddImm( st, reg, reg, (int)( 0u - (unsigned)c ) );
		else if ( op == OP_BAND )
			VM_JitAnd( st, reg, reg, c );
		else if ( op == OP_LSH || op == OP_RSHI || op == OP_RSHU )
			VM_JitShiftImm( st, shift, reg, reg, c & 31 );
		else if ( ( op == OP_BOR || op == OP_BXOR ) && VM_JitImm( (unsigned)c ) >= 0 )
			VM_JitRrr( st, code | OP_IMM, reg, reg, VM_JitImm( (unsigned)c ) );
		else if ( ( op == OP_MULI || op == OP_MULU ) && VM_JitPowerOf2( c ) >= 0 )
			VM_JitShiftImm( st, SHIFT_LSL, reg, reg, VM_JitPowerOf2( c ) );
		else
			did = qfalse;
		if ( did ) {
			VM_JitDrop( &st->v );
			return;
		}
	}
	reg = VM_JitReg( &st->v, a );
	other = VM_JitReg( &st->v, b );
	if ( op == OP_MULI || op == OP_MULU ) {
		VM_JitWord( st, 0xe0000090 | ( (unsigned)reg << 16 ) | ( (unsigned)other << 8 ) | (unsigned)reg );	/* mul */
	} else if ( op == OP_LSH || op == OP_RSHI || op == OP_RSHU ) {
		VM_JitRrr( st, OP_AND | OP_IMM, R_IP, other, 31 );
		VM_JitWord( st, OP_MOV | ( (unsigned)reg << 12 ) | ( R_IP << 8 ) | ( (unsigned)shift << 5 )
			| 0x10 | (unsigned)reg );				/* reg = reg shifted by r12 */
	} else {
		VM_JitRrr( st, code, reg, reg, other );
	}
	VM_JitDrop( &st->v );
}

static void VM_JitFloatBinary( vmjitState_t *st, unsigned op ) {
	int fa = VM_JitFloat( st, st->v.depth - 1 ), fb = VM_JitFloat( st, st->v.depth );

	VM_JitVfp( st, op, fa, fa, fb );
	VM_JitDrop( &st->v );
}

/* a compare of the two values on top, then a branch */
static void VM_JitCompare( vmjitState_t *st, int op, int target ) {
	static const byte conds[16] = { C_EQ, C_NE, C_LT, C_LE, C_GT, C_GE, C_LO, C_LS, C_HI, C_HS,
		/* unordered sets C and V: false except != */
		C_EQ, C_NE, C_MI, C_LS, C_GT, C_GE };
	const int b = st->v.depth, a = b - 1;

	if ( op >= OP_EQF ) {
		int fa = VM_JitFloat( st, a );

		if ( st->v.value[b].kind == VMJIT_IS_CONST && !st->v.value[b].v )
			VM_JitVfp( st, 0xeeb50a40, fa, 0, 0 );				/* vcmp.f32 fa, 0 */
		else
			VM_JitVfp( st, 0xeeb40a40, fa, 0, VM_JitFloat( st, b ) );	/* vcmp.f32 fa, fb */
		VM_JitWord( st, 0xeef1fa10 );						/* vmrs APSR_nzcv, fpscr */
	} else {
		int reg = VM_JitReg( &st->v, a );

		if ( st->v.value[b].kind == VMJIT_IS_CONST )
			VM_JitCmpImm( st, reg, st->v.value[b].v );
		else
			VM_JitCmp( st, reg, VM_JitReg( &st->v, b ) );
	}
	VM_JitDrop( &st->v );
	VM_JitDrop( &st->v );
	VM_JitSpillAll( &st->v, st->v.depth );
	VM_JitBranchIf( st, conds[op - OP_EQ], target );
}

/* rd = where a block of n bytes is. That has no mask: as VM_BlockCopy has it, one
 * that is not all in the data is an error. May use r12. */
static void VM_JitBlockAddress( vmjitState_t *st, int k, int n, int rd ) {
	const vmjitValue_t *val = &st->v.value[k];

	if ( val->kind == VMJIT_IS_LOCAL && VM_JitInFrame( st, val->v, n + 1 ) ) {
		VM_JitAddImm( st, rd, R_FRAME, val->v );
	} else if ( val->kind == VMJIT_IS_CONST && (unsigned)val->v < (unsigned)( st->mask + 1 - n ) ) {
		VM_JitMovW( st, rd, val->v );
		VM_JitRrr( st, OP_ADDR, rd, R_IMAGE, rd );
	} else {
		int reg = VM_JitReg( &st->v, k );

		VM_JitCmpImm( st, reg, st->mask + 1 - n );
		VM_JitBranchIf( st, C_HS, VMJIT_TO_ERROR );
		VM_JitRrr( st, OP_ADDR, rd, R_IMAGE, reg );
	}
}

/* the bytes at the address on top to the one under it */
static void VM_JitCopy( vmjitState_t *st, int n ) {
	static const byte regs[6] = { 0, 1, 2, 3, 9, 10 };	/* those that hold values */
	const int src = st->v.depth, dest = src - 1;

	if ( n > 0 && n <= (int)sizeof( regs ) * 4 && !( n & 3 ) && n <= st->mask ) {
		/* all of it into registers, then out of them, so that the two may
		 * overlap */
		int i;

		VM_JitSpillAll( &st->v, dest - 1 );
		VM_JitBlockAddress( st, src, n, R_LR );
		VM_JitBlockAddress( st, dest, n, R_IP );
		for ( i = 0; i < n / 4; i++ )
			VM_JitLdr( st, regs[i], R_LR, i * 4 );
		for ( i = 0; i < n / 4; i++ )
			VM_JitStr( st, regs[i], R_IP, i * 4 );
	} else {
		VM_JitSpillAll( &st->v, src );
		VM_JitLdr( st, 0, R_SLOT, dest * 4 );
		VM_JitLdr( st, 1, R_SLOT, src * 4 );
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
		VM_JitWord( st, 0xe1b00020 | ( R_IP << 12 )
			| ( (unsigned)VM_JitPowerOf2( st->mask + 1 ) << 7 ) | R_PS );	/* lsrs r12, r5, bits of the mask */
		VM_JitBranchIf( st, C_NE, VMJIT_TO_ERROR );
		VM_JitRrr( st, OP_ADDR, R_FRAME, R_IMAGE, R_PS );
		/* how deep calls go, and how many there are: one that calls no
		 * other is at most one deeper */
		if ( info[i].flags & VMJIT_CALLS ) {
			VM_JitLdr( st, R_IP, R_ENTRY, VMJIT_LIMIT_SLOT );
			VM_JitCmp( st, R_SP, R_IP );
			VM_JitBranchIf( st, C_LO, VMJIT_TO_ERROR );
			VM_JitCountLoop( st, 1 );
		}
		break;
	case OP_LEAVE:
		VM_JitCopyValue( &st->v, 1, 0 );
		VM_JitDrop( &st->v );
		VM_JitAddImm( st, R_PS, R_PS, in->operand );
		VM_JitRrr( st, OP_ADDR, R_FRAME, R_IMAGE, R_PS );
		VM_JitWord( st, 0xe49df008 );				/* ldr pc, [sp], 8 */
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
		op = in->op == OP_LOAD1 ? OP_LDRBX : OP_LDRHX;
		if ( next == ( in->op == OP_LOAD1 ? OP_SEX8 : OP_SEX16 ) && !( info[i].flags & VMJIT_KEEP ) ) {
			op = in->op == OP_LOAD1 ? OP_LDRSBX : OP_LDRSHX;
			i++;
			did = 2;
		}
		VM_JitLoad( st, op, in->op == OP_LOAD1 ? 1 : 2 );
		result = qtrue;
		break;
	case OP_LOAD4:
		/* a float, for an instruction that has one, is as well loaded as an
		 * int if it is not in the frame: a vldr has to be aligned */
		if ( ( ( info[i].flags & VMJIT_FLOAT ) || ( next == OP_NEGF && ( info[i + 1].flags & VMJIT_FLOAT ) ) )
				&& st->v.value[st->v.depth].kind == VMJIT_IS_LOCAL
				&& VM_JitFloatInFrame( st, st->v.value[st->v.depth].v ) ) {
			k = st->v.depth;
			reg = VM_JitTakeFloat( &st->v );
			VM_JitFloatMem( st, OP_VLDR, reg, R_FRAME, st->v.value[k].v );
			VM_JitInFloat( &st->v, k, reg );
		} else {
			VM_JitLoad( st, OP_LDRX, 4 );
		}
		result = qtrue;
		break;
	case OP_STORE1:
	case OP_STORE2:
	case OP_STORE4:
		op = in->op == OP_STORE4 ? OP_STRX : in->op == OP_STORE2 ? OP_STRHX : OP_STRBX;
		VM_JitPlace( st, st->v.depth - 1, in->op == OP_STORE4 ? 4 : in->op == OP_STORE2 ? 2 : 1, &at );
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
			VM_JitAnd( st, at.v, at.v, st->mask );
		}
		VM_JitStore( st, OP_STRX, &at );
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
		VM_JitAddImm( st, R_LR, reg, -( st->first + 1 ) );
		VM_JitCmpImm( st, R_LR, st->end - ( st->first + 1 ) );
		VM_JitBranchIf( st, C_HS, VMJIT_TO_ERROR );
		VM_JitLdr( st, R_IP, R_ENTRY, VMJIT_TABLE_SLOT );
		VM_JitRrr( st, OP_LDRX | OP_LSL2, R_PC, R_IP, reg );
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
		VM_JitRrr( st, OP_RSB | OP_IMM, reg, reg, 0 );
		result = qtrue;
		break;
	case OP_BCOM:
		reg = VM_JitReg( &st->v, st->v.depth );
		VM_JitRrr( st, OP_MVN, reg, 0, reg );
		result = qtrue;
		break;
	case OP_SEX8:
	case OP_SEX16:
		reg = VM_JitReg( &st->v, st->v.depth );
		VM_JitRrr( st, in->op == OP_SEX8 ? 0xe6af0070 : 0xe6bf0070, reg, 0, reg );	/* sxtb, sxth */
		result = qtrue;
		break;

	case OP_ADDF: VM_JitFloatBinary( st, 0xee300a00 ); result = qtrue; break;
	case OP_SUBF: VM_JitFloatBinary( st, 0xee300a40 ); result = qtrue; break;
	case OP_MULF: VM_JitFloatBinary( st, 0xee200a00 ); result = qtrue; break;
	case OP_DIVF: VM_JitFloatBinary( st, 0xee800a00 ); result = qtrue; break;
	case OP_NEGF:
		if ( st->v.value[st->v.depth].kind == VMJIT_IN_FLOAT ) {
			reg = VM_JitFloat( st, st->v.depth );
			VM_JitVfp( st, 0xeeb10a40, reg, 0, reg );		/* vneg.f32 */
		} else {
			reg = VM_JitReg( &st->v, st->v.depth );
			VM_JitRrr( st, OP_EOR | OP_IMM, reg, reg, 0x102 );	/* 0x80000000 */
		}
		result = qtrue;
		break;
	case OP_CVIF:
		k = st->v.depth;
		to = VM_JitFloat( st, k );
		VM_JitVfp( st, 0xeeb80ac0, to, 0, to );				/* vcvt.f32.s32 */
		result = qtrue;
		break;
	case OP_CVFI:
		k = st->v.depth;
		to = VM_JitFloat( st, k );
		reg = VM_JitTakeReg( &st->v );
		VM_JitVfp( st, 0xeebd0ac0, to, 0, to );				/* vcvt.s32.f32: towards zero */
		VM_JitVmov( st, OP_VMOV_TO_REG, to, reg );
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
	VM_JitMov( st, R_ENTRY, R_SP );
	VM_JitMov( st, R_SLOT, R_SP );

	VM_JitStr( st, 0, R_ENTRY, VMJIT_VM_SLOT );
	VM_JitMov( st, R_IMAGE, 1 );
	VM_JitMov( st, R_PS, 2 );
	VM_JitRrr( st, OP_ADDR, R_FRAME, R_IMAGE, R_PS );
	VM_JitLdr( st, R_IP, 0, (int)offsetof( vm_t, instructionPointers ) );
	VM_JitStr( st, R_IP, R_ENTRY, VMJIT_TABLE_SLOT );
	VM_JitAddImm( st, R_IP, R_SP, -8 * VMJIT_CALL_DEPTH );
	VM_JitStr( st, R_IP, R_ENTRY, VMJIT_LIMIT_SLOT );
	VM_JitMovW( st, R_LOOPS, VM_LOOP_LIMIT );
	VM_JitBl( st, 0 );

	VM_JitAddImm( st, R_SP, R_SP, VMJIT_FRAME );
	VM_JitWord( st, 0xe8bd9ff0 );				/* pop {r4-r12, pc} */

	/* error: out of range jump or call; Com_Error does not return */
	st->errorOfs = st->len;
	VM_JitLdr( st, 0, R_ENTRY, VMJIT_VM_SLOT );
	VM_JitCallHelper( st, (vmjitHelper_t)VM_JitError );
	VM_JitWord( st, 0xe7f000f0 );				/* udf 0 */

	/* the system call whose number is in r2, and its result */
	st->syscallOfs = st->len;
	VM_JitCountLoop( st, VM_LOOP_SYSCALL );
	VM_JitWord( st, VMJIT_ENTER_CODE );
	VM_JitMov( st, 1, R_PS );
	VM_JitLdr( st, 0, R_ENTRY, VMJIT_VM_SLOT );
	VM_JitCallHelper( st, (vmjitHelper_t)VM_JitSyscall );
	VM_JitWord( st, 0xe49df008 );				/* ldr pc, [sp], 8 */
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
	}
	if ( st.overflow )
		goto fail;

	for ( i = 0; i < st.numPatches; i++ ) {
		const vmjitPatch_t *p = &st.patches[i];
		int to = p->target == VMJIT_TO_ERROR ? st.errorOfs
			: p->target == VMJIT_TO_SYSCALL ? st.syscallOfs
			: st.insOfs[p->target] < 0 ? st.errorOfs : st.insOfs[p->target];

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
