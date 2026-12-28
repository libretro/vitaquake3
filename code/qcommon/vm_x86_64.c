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

/* The QVM compiler for x86-64: Linux, Windows, macOS and the rest.
 *
 * A function of the program becomes a function here, and its values stay in
 * registers. The operand stack is followed as the code is made: each of its
 * values is a constant, an address in the function's frame, in a register, or
 * in its slot of the operand stack in memory. They go to their slots where code
 * comes together or parts, before a call, and when the registers run out. That
 * needs a program that keeps to the rules in vm_jit.c (VM_JitAnalyze), as all
 * that q3lcc has compiled do; one that does not is interpreted.
 *
 * What a program does is what it does in the interpreter: the VM's memory is
 * the same, call for call, with the return position that CALL writes there.
 *
 * Damaged code stays in the VM's memory. A function is entered at its ENTER
 * only, which is where the program stack is seen to be in the data; it is what
 * it was after a LEAVE, and a computed jump stays in its function. So what is in
 * the frame is in the data, without a mask. All other addresses have the mask.
 *
 * Registers while VM code runs:
 *   rbp  the entry frame: the operand stack, and what helpers need
 *   ebx  how much of the operand stack the callers have in use (only bl changes)
 *   r12  VM data image
 *   r13d VM program stack
 *   r14d jumps left until it is taken for a loop without end
 *   r15  vm->instructionPointers: native address of each instruction
 *   eax, ecx, edx, esi, edi, r8d-r11d and xmm0-xmm5 hold values
 *
 * rsp is a multiple of 16 in a function, which has 8 bytes besides its return
 * address. rbp does not change, and is the frame register in the one unwind
 * descriptor that covers all the code: Windows needs that to unwind through it
 * when the engine drops out with Com_Error from a system call.
 *
 * Code is generated once, when the VM is loaded, into a heap buffer, then
 * copied into memory that is made read-and-execute only. If any of that
 * fails, VM_Compile clears vm->compiled and the VM is interpreted. */

#include "vm_local.h"
#include "vm_jit.h"

#if !defined( NO_VM_COMPILED ) && ( defined( __x86_64__ ) || defined( _M_X64 ) )

#include <stdlib.h>
#include <string.h>
#include <stddef.h>

#ifdef _WIN32
#include <windows.h>
#endif

/* the entry frame, above the saved registers, from rbp */
#define VMJIT_VM_SLOT		32		/* the vm_t */
#define VMJIT_RSLIMIT_SLOT	40		/* as far as rsp may go down */
/* 256 ints, and room for a function's values that starts at the last of them */
#define VMJIT_OPSTACK		48
#define VMJIT_FRAME_END		( VMJIT_OPSTACK + ( 256 + VMJIT_MAX_DEPTH + 4 ) * 4 )
/* the return address and the saved registers leave rsp at 8 mod 16, which the
 * frame size makes up */
#define VMJIT_FRAME		( ( VMJIT_FRAME_END + 15 ) / 16 * 16 + 8 )
/* calls inside of one another, of 16 bytes each */
#define VMJIT_CALL_DEPTH	1024

#ifdef _WIN32
#define VMJIT_WIN64 1
#else
#define VMJIT_WIN64 0
#endif

typedef struct {
	int		pos;		/* of the rel32 in the buffer */
	int		target;		/* instruction index, or VMJIT_TO_* */
} vmjitPatch_t;

#define VMJIT_TO_ERROR		-1
#define VMJIT_TO_SYSCALL	-2

/* where a value of the operand stack is */
enum { VMJIT_IN_SLOT, VMJIT_IS_CONST, VMJIT_IS_LOCAL, VMJIT_IN_REG, VMJIT_IN_XMM };

typedef struct {
	int		kind;
	int		v;		/* the constant; the offset from the program stack; the register */
} vmjitValue_t;

#define VMJIT_NUM_REGS		12	/* eax to r11d; those that hold values: */
#define VMJIT_VALUE_REGS	( ( 1 << 0 ) | ( 1 << 1 ) | ( 1 << 2 ) | ( 1 << 6 ) | ( 1 << 7 ) \
				| ( 1 << 8 ) | ( 1 << 9 ) | ( 1 << 10 ) | ( 1 << 11 ) )
#define VMJIT_NUM_XMMS		6
#define VMJIT_VALUE_XMMS	( ( 1 << VMJIT_NUM_XMMS ) - 1 )

#define VMJIT_EAX	0
#define VMJIT_ECX	1
#define VMJIT_EDX	2

typedef struct {
	byte		*buf;
	int		len;
	int		cap;
	qboolean	overflow;

	int		*insOfs;	/* native offset of each instruction; [count] is the error stub */
	int		count;

	vmjitPatch_t	*patches;
	int		numPatches;
	int		capPatches;

	int		errorOfs;
	int		syscallOfs;
	int		prologEnd[10];	/* Windows unwind: where each prologue step ends */

	/* the function that is being compiled */
	int		mask;		/* vm->dataMask */
	int		first, end;	/* its instructions */
	int		frame;		/* what its ENTER takes */
	int		depth;		/* its values on the operand stack: value[1] to value[depth] */
	vmjitValue_t	value[VMJIT_MAX_DEPTH + 2];
	int		regHas[VMJIT_NUM_REGS];		/* the value in a register; 0 */
	int		xmmHas[VMJIT_NUM_XMMS];
	int		regLock, xmmLock;		/* registers an instruction is using */
} vmjitState_t;

/* what VM_JitDestroy needs: at the start of the executable buffer */
typedef struct {
	vmjitExec_t	mem;
#if VMJIT_WIN64
	RUNTIME_FUNCTION	*func;
#endif
} vmjitHeader_t;

/*
=================
Emission
=================
*/

static void VM_JitByte( vmjitState_t *st, int b ) {
	if ( st->len >= st->cap ) {
		int cap = st->cap * 2;
		byte *buf = (byte *)realloc( st->buf, cap );

		if ( !buf ) {
			st->overflow = qtrue;
			st->len = 0;
			return;
		}
		st->buf = buf;
		st->cap = cap;
	}
	st->buf[st->len++] = (byte)b;
}

static void VM_JitBytes( vmjitState_t *st, const char *bytes, int n ) {
	int i;

	for ( i = 0; i < n; i++ )
		VM_JitByte( st, (byte)bytes[i] );
}

#define VMJIT_EMIT( st, s ) VM_JitBytes( st, s, (int)sizeof( s ) - 1 )

static void VM_JitInt( vmjitState_t *st, int v ) {
	unsigned u = (unsigned)v;

	VM_JitByte( st, u & 0xff );
	VM_JitByte( st, ( u >> 8 ) & 0xff );
	VM_JitByte( st, ( u >> 16 ) & 0xff );
	VM_JitByte( st, ( u >> 24 ) & 0xff );
}

/* a rel32 to an instruction, the error stub or the exit stub */
static void VM_JitRel( vmjitState_t *st, int target ) {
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
	VM_JitInt( st, 0 );
}

/* a place in memory */
enum { VMJIT_AT_SLOT, VMJIT_AT_CONST, VMJIT_AT_LOCAL, VMJIT_AT_REG };

typedef struct {
	int		kind;
	int		v;		/* slot; address; offset from the program stack; register */
} vmjitPlace_t;

/* [prefix] [rex] opcode modrm for a register and memory. An opcode of more than
 * a byte is written as 0x0fxx. byteReg: the register is a byte's. */
static void VM_JitOpMem( vmjitState_t *st, int prefix, int opcode, int reg, const vmjitPlace_t *at,
	int byteReg ) {
	int rex = reg & 8 ? 4 : 0, disp = at->v, sib, mod;

	switch ( at->kind ) {
	case VMJIT_AT_SLOT:			/* [rbp+rbx*4+n] */
		sib = 0x9d;
		disp = VMJIT_OPSTACK + at->v * 4;
		break;
	case VMJIT_AT_CONST:			/* [r12+n] */
		rex |= 1;
		sib = 0x24;
		break;
	case VMJIT_AT_LOCAL:			/* [r12+r13+n] */
		rex |= 3;
		sib = 0x2c;
		break;
	default:				/* [r12+reg] */
		rex |= at->v & 8 ? 3 : 1;
		sib = 0x04 | ( ( at->v & 7 ) << 3 );
		disp = 0;
		break;
	}
	mod = at->kind == VMJIT_AT_REG ? 0x00 : disp >= -128 && disp < 128 ? 0x40 : 0x80;

	if ( prefix )
		VM_JitByte( st, prefix );
	if ( rex || ( byteReg && reg >= 4 ) )
		VM_JitByte( st, 0x40 | rex );
	if ( opcode > 0xff )
		VM_JitByte( st, opcode >> 8 );
	VM_JitByte( st, opcode & 0xff );
	VM_JitByte( st, mod | ( ( reg & 7 ) << 3 ) | 4 );
	VM_JitByte( st, sib );
	if ( mod == 0x40 )
		VM_JitByte( st, disp & 0xff );
	else if ( mod == 0x80 )
		VM_JitInt( st, disp );
}

/* the same for two registers: reg is the first operand of most, rm the other */
static void VM_JitOpReg( vmjitState_t *st, int prefix, int opcode, int reg, int rm, int byteReg ) {
	int rex = ( reg & 8 ? 4 : 0 ) | ( rm & 8 ? 1 : 0 );

	if ( prefix )
		VM_JitByte( st, prefix );
	if ( rex || ( byteReg && rm >= 4 ) )
		VM_JitByte( st, 0x40 | rex );
	if ( opcode > 0xff )
		VM_JitByte( st, opcode >> 8 );
	VM_JitByte( st, opcode & 0xff );
	VM_JitByte( st, 0xc0 | ( ( reg & 7 ) << 3 ) | ( rm & 7 ) );
}

#define VMJIT_ADD	0
#define VMJIT_OR	1
#define VMJIT_AND	4
#define VMJIT_SUB	5
#define VMJIT_XOR	6
#define VMJIT_CMP	7

/* add, or, and, sub, xor or cmp of a register and a constant */
static void VM_JitOpImm( vmjitState_t *st, int op, int reg, int c ) {
	if ( c >= -128 && c < 128 ) {
		VM_JitOpReg( st, 0, 0x83, op, reg, 0 );
		VM_JitByte( st, c & 0xff );
	} else {
		VM_JitOpReg( st, 0, 0x81, op, reg, 0 );
		VM_JitInt( st, c );
	}
}

/* reg = c; changes the flags */
static void VM_JitSetReg( vmjitState_t *st, int reg, int c ) {
	if ( !c ) {
		VM_JitOpReg( st, 0, 0x31, reg, reg, 0 );	/* xor reg, reg */
		return;
	}
	if ( reg & 8 )
		VM_JitByte( st, 0x41 );
	VM_JitByte( st, 0xb8 | ( reg & 7 ) );			/* mov reg, c */
	VM_JitInt( st, c );
}

static void VM_JitMov( vmjitState_t *st, int to, int from ) {
	if ( to != from )
		VM_JitOpReg( st, 0, 0x8b, to, from, 0 );
}

/* reg = the program stack + n */
static void VM_JitLocal( vmjitState_t *st, int reg, int n ) {
	VM_JitByte( st, reg & 8 ? 0x45 : 0x41 );		/* lea reg, [r13+n] */
	VM_JitByte( st, 0x8d );
	if ( n >= -128 && n < 128 ) {
		VM_JitByte( st, 0x45 | ( ( reg & 7 ) << 3 ) );
		VM_JitByte( st, n & 0xff );
	} else {
		VM_JitByte( st, 0x85 | ( ( reg & 7 ) << 3 ) );
		VM_JitInt( st, n );
	}
}

/* a jump on a condition: 0x84 je and so on, or 0 for always */
static void VM_JitJump( vmjitState_t *st, int cond, int target ) {
	if ( cond ) {
		VM_JitByte( st, 0x0f );
		VM_JitByte( st, cond );
	} else {
		VM_JitByte( st, 0xe9 );
	}
	VM_JitRel( st, target );
}

#define VMJIT_JB	0x82
#define VMJIT_JAE	0x83
#define VMJIT_JE	0x84
#define VMJIT_JNE	0x85
#define VMJIT_JBE	0x86
#define VMJIT_JA	0x87
#define VMJIT_JS	0x88
#define VMJIT_JP	0x8a
#define VMJIT_JL	0x8c
#define VMJIT_JGE	0x8d
#define VMJIT_JLE	0x8e
#define VMJIT_JG	0x8f

/* a jump of a byte to further on, which VM_JitHere then sets */
static int VM_JitSkip( vmjitState_t *st, int opcode ) {
	VM_JitByte( st, opcode );
	VM_JitByte( st, 0 );
	return st->len;
}

static void VM_JitHere( vmjitState_t *st, int from ) {
	if ( !st->overflow )
		st->buf[from - 1] = (byte)( st->len - from );
}

/* any native helper, as one function pointer type */
typedef void ( *vmjitHelper_t )( void );

/* call a native helper through rax */
static void VM_JitCallHelper( vmjitState_t *st, vmjitHelper_t fn ) {
	unsigned char bytes[sizeof( fn )];
	int i;

	memcpy( bytes, &fn, sizeof( fn ) );
	VMJIT_EMIT( st, "\x48\xb8" );			/* mov rax, fn */
	for ( i = 0; i < (int)sizeof( fn ); i++ )
		VM_JitByte( st, bytes[i] );
	VMJIT_EMIT( st, "\xff\xd0" );			/* call rax */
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

/* takes a value out of its register, which is free then */
static void VM_JitRelease( vmjitState_t *st, int k ) {
	vmjitValue_t *val = &st->value[k];

	if ( val->kind == VMJIT_IN_REG )
		st->regHas[val->v] = 0;
	else if ( val->kind == VMJIT_IN_XMM )
		st->xmmHas[val->v] = 0;
	val->kind = VMJIT_IN_SLOT;
}

static int VM_JitTakeReg( vmjitState_t *st );

/* writes a value to its slot; it stays where it is as well */
static void VM_JitWrite( vmjitState_t *st, int k ) {
	const vmjitValue_t *val = &st->value[k];
	vmjitPlace_t at;

	VM_JitSlotPlace( &at, k );
	switch ( val->kind ) {
	case VMJIT_IS_CONST:
		VM_JitOpMem( st, 0, 0xc7, 0, &at, 0 );		/* mov slot, c */
		VM_JitInt( st, val->v );
		break;
	case VMJIT_IS_LOCAL: {
		int reg = VM_JitTakeReg( st );

		VM_JitLocal( st, reg, val->v );
		VM_JitOpMem( st, 0, 0x89, reg, &at, 0 );
		break;
	}
	case VMJIT_IN_REG:
		VM_JitOpMem( st, 0, 0x89, val->v, &at, 0 );	/* mov slot, reg */
		break;
	case VMJIT_IN_XMM:
		VM_JitOpMem( st, 0xf3, 0x0f11, val->v, &at, 0 );	/* movss slot, xmm */
		break;
	default:
		break;
	}
}

/* moves a value to its slot */
static void VM_JitSpill( vmjitState_t *st, int k ) {
	VM_JitWrite( st, k );
	VM_JitRelease( st, k );
}

/* all values up to k; those in registers first, which leaves some for the rest.
 * Does not change the flags. */
static void VM_JitSpillAll( vmjitState_t *st, int k ) {
	int i;

	for ( i = 1; i <= k; i++ )
		if ( st->value[i].kind == VMJIT_IN_REG || st->value[i].kind == VMJIT_IN_XMM )
			VM_JitSpill( st, i );
	for ( i = 1; i <= k; i++ )
		if ( st->value[i].kind != VMJIT_IN_SLOT )
			VM_JitSpill( st, i );
}

/* A register that is not in use: if there is none, that of the value that is
 * furthest down, which is the last to be needed. It is not locked and has no
 * value yet. (An instruction locks three at most.) */
static int VM_JitTakeReg( vmjitState_t *st ) {
	int reg, best = -1;

	for ( reg = 0; reg < VMJIT_NUM_REGS; reg++ ) {
		if ( !( ( VMJIT_VALUE_REGS & ~st->regLock ) >> reg & 1 ) )
			continue;
		if ( !st->regHas[reg] )
			return reg;
		if ( best < 0 || st->regHas[reg] < st->regHas[best] )
			best = reg;
	}
	VM_JitSpill( st, st->regHas[best] );
	return best;
}

static int VM_JitTakeXmm( vmjitState_t *st ) {
	int xmm, best = -1;

	for ( xmm = 0; xmm < VMJIT_NUM_XMMS; xmm++ ) {
		if ( st->xmmLock >> xmm & 1 )
			continue;
		if ( !st->xmmHas[xmm] )
			return xmm;
		if ( best < 0 || st->xmmHas[xmm] < st->xmmHas[best] )
			best = xmm;
	}
	VM_JitSpill( st, st->xmmHas[best] );
	return best;
}

static void VM_JitInReg( vmjitState_t *st, int k, int reg ) {
	st->value[k].kind = VMJIT_IN_REG;
	st->value[k].v = reg;
	st->regHas[reg] = k;
}

static void VM_JitInXmm( vmjitState_t *st, int k, int xmm ) {
	st->value[k].kind = VMJIT_IN_XMM;
	st->value[k].v = xmm;
	st->xmmHas[xmm] = k;
}

/* a register with what a value is, in reg; changes the flags */
static void VM_JitCopyTo( vmjitState_t *st, int k, int reg ) {
	const vmjitValue_t *val = &st->value[k];
	vmjitPlace_t at;

	switch ( val->kind ) {
	case VMJIT_IS_CONST:
		VM_JitSetReg( st, reg, val->v );
		break;
	case VMJIT_IS_LOCAL:
		VM_JitLocal( st, reg, val->v );
		break;
	case VMJIT_IN_REG:
		VM_JitMov( st, reg, val->v );
		break;
	case VMJIT_IN_XMM:
		VM_JitOpReg( st, 0x66, 0x0f7e, val->v, reg, 0 );	/* movd reg, xmm */
		break;
	default:
		VM_JitSlotPlace( &at, k );
		VM_JitOpMem( st, 0, 0x8b, reg, &at, 0 );		/* mov reg, slot */
		break;
	}
}

/* a value in a register, which it returns, locked */
static int VM_JitReg( vmjitState_t *st, int k ) {
	int reg;

	if ( st->value[k].kind == VMJIT_IN_REG ) {
		reg = st->value[k].v;
	} else {
		reg = VM_JitTakeReg( st );
		VM_JitCopyTo( st, k, reg );
		VM_JitRelease( st, k );
		VM_JitInReg( st, k, reg );
	}
	st->regLock |= 1 << reg;
	return reg;
}

/* empties a register for an instruction that has to have it, and locks it */
static void VM_JitClaimReg( vmjitState_t *st, int reg ) {
	int k = st->regHas[reg];

	st->regLock |= 1 << reg;
	if ( k ) {
		int to = VM_JitTakeReg( st );

		VM_JitMov( st, to, reg );
		st->regHas[reg] = 0;
		VM_JitInReg( st, k, to );
	}
}

/* a value in that register, locked */
static void VM_JitRegIs( vmjitState_t *st, int k, int reg ) {
	if ( st->value[k].kind == VMJIT_IN_REG && st->value[k].v == reg ) {
		st->regLock |= 1 << reg;
		return;
	}
	VM_JitClaimReg( st, reg );
	VM_JitCopyTo( st, k, reg );
	VM_JitRelease( st, k );
	VM_JitInReg( st, k, reg );
}

/* a value in a float register, which it returns, locked */
static int VM_JitXmm( vmjitState_t *st, int k ) {
	vmjitValue_t *val = &st->value[k];
	vmjitPlace_t at;
	int xmm;

	if ( val->kind == VMJIT_IN_XMM ) {
		st->xmmLock |= 1 << val->v;
		return val->v;
	}
	xmm = VM_JitTakeXmm( st );
	if ( val->kind == VMJIT_IN_SLOT ) {
		VM_JitSlotPlace( &at, k );
		VM_JitOpMem( st, 0xf3, 0x0f10, xmm, &at, 0 );		/* movss xmm, slot */
	} else if ( val->kind == VMJIT_IS_CONST && !val->v ) {
		VM_JitOpReg( st, 0, 0x0f57, xmm, xmm, 0 );		/* xorps xmm, xmm */
	} else {
		int reg = VM_JitReg( st, k );

		VM_JitOpReg( st, 0x66, 0x0f6e, xmm, reg, 0 );		/* movd xmm, reg */
		st->regLock &= ~( 1 << reg );
	}
	VM_JitRelease( st, k );
	VM_JitInXmm( st, k, xmm );
	st->xmmLock |= 1 << xmm;
	return xmm;
}

/* the value on top is no more */
static void VM_JitDrop( vmjitState_t *st ) {
	VM_JitRelease( st, st->depth );
	st->depth--;
}

/* one more, of which the instruction then says where it is */
static int VM_JitNew( vmjitState_t *st ) {
	st->depth++;
	st->value[st->depth].kind = VMJIT_IN_SLOT;
	return st->depth;
}

/* The place an address is, of bytes bytes there. In the frame of the function,
 * with the arguments that vmMain has as well, it is in the data; others have the
 * mask, which is done in the register the address is in. */
static void VM_JitPlace( vmjitState_t *st, int k, int bytes, vmjitPlace_t *at ) {
	const vmjitValue_t *val = &st->value[k];

	if ( val->kind == VMJIT_IS_CONST ) {
		at->kind = VMJIT_AT_CONST;
		at->v = val->v & st->mask;
	} else if ( val->kind == VMJIT_IS_LOCAL && val->v >= 0
			&& val->v <= st->frame + 8 + 4 * MAX_VMMAIN_ARGS - bytes ) {
		at->kind = VMJIT_AT_LOCAL;
		at->v = val->v;
	} else {
		at->kind = VMJIT_AT_REG;
		at->v = VM_JitReg( st, k );
		VM_JitOpImm( st, VMJIT_AND, at->v, st->mask );
	}
}

/* The same for a block of n bytes, which has no mask: as VM_BlockCopy has it,
 * one that is not all in the data is an error. */
static void VM_JitBlockPlace( vmjitState_t *st, int k, int n, vmjitPlace_t *at ) {
	const vmjitValue_t *val = &st->value[k];

	if ( val->kind == VMJIT_IS_CONST && (unsigned)val->v < (unsigned)( st->mask + 1 - n ) ) {
		at->kind = VMJIT_AT_CONST;
		at->v = val->v;
	} else if ( val->kind == VMJIT_IS_LOCAL && val->v >= 0
			&& val->v < st->frame + 8 + 4 * MAX_VMMAIN_ARGS - n ) {
		at->kind = VMJIT_AT_LOCAL;
		at->v = val->v;
	} else {
		at->kind = VMJIT_AT_REG;
		at->v = VM_JitReg( st, k );
		VM_JitOpImm( st, VMJIT_CMP, at->v, st->mask + 1 - n );
		VM_JitJump( st, VMJIT_JAE, VMJIT_TO_ERROR );
	}
}

/*
=================
Code generation
=================
*/

static void VM_JitPrologue( vmjitState_t *st ) {
	/* save what the VM code keeps in registers */
	VMJIT_EMIT( st, "\x53" );			st->prologEnd[0] = st->len;	/* push rbx */
	VMJIT_EMIT( st, "\x55" );			st->prologEnd[1] = st->len;	/* push rbp */
#if VMJIT_WIN64
	VMJIT_EMIT( st, "\x56" );			st->prologEnd[2] = st->len;	/* push rsi */
	VMJIT_EMIT( st, "\x57" );			st->prologEnd[3] = st->len;	/* push rdi */
#endif
	VMJIT_EMIT( st, "\x41\x54" );			st->prologEnd[4] = st->len;	/* push r12 */
	VMJIT_EMIT( st, "\x41\x55" );			st->prologEnd[5] = st->len;	/* push r13 */
	VMJIT_EMIT( st, "\x41\x56" );			st->prologEnd[6] = st->len;	/* push r14 */
	VMJIT_EMIT( st, "\x41\x57" );			st->prologEnd[7] = st->len;	/* push r15 */
	VMJIT_EMIT( st, "\x48\x81\xec" );		/* sub rsp, FRAME */
	VM_JitInt( st, VMJIT_FRAME );
	st->prologEnd[8] = st->len;
	VMJIT_EMIT( st, "\x48\x89\xe5" );		/* mov rbp, rsp */
	st->prologEnd[9] = st->len;

	/* arguments: the vm_t, the data image, the program stack */
#if VMJIT_WIN64
	VMJIT_EMIT( st, "\x48\x89\x4d\x20" );		/* mov [rbp+32], rcx */
	VMJIT_EMIT( st, "\x49\x89\xd4" );		/* mov r12, rdx */
	VMJIT_EMIT( st, "\x45\x89\xc5" );		/* mov r13d, r8d */
	VMJIT_EMIT( st, "\x4c\x8b\xb9" );		/* mov r15, [rcx+instructionPointers] */
#else
	VMJIT_EMIT( st, "\x48\x89\x7d\x20" );		/* mov [rbp+32], rdi */
	VMJIT_EMIT( st, "\x49\x89\xf4" );		/* mov r12, rsi */
	VMJIT_EMIT( st, "\x41\x89\xd5" );		/* mov r13d, edx */
	VMJIT_EMIT( st, "\x4c\x8b\xbf" );		/* mov r15, [rdi+instructionPointers] */
#endif
	VM_JitInt( st, (int)offsetof( vm_t, instructionPointers ) );
	VMJIT_EMIT( st, "\x48\x8d\x84\x24" );		/* lea rax, [rsp-CALLS] */
	VM_JitInt( st, -16 * VMJIT_CALL_DEPTH );
	VMJIT_EMIT( st, "\x48\x89\x45\x28" );		/* mov [rbp+40], rax */
	VMJIT_EMIT( st, "\x31\xdb" );			/* xor ebx, ebx */
	VMJIT_EMIT( st, "\x41\xbe" );			/* mov r14d, limit */
	VM_JitInt( st, VM_LOOP_LIMIT );

	VMJIT_EMIT( st, "\xe8" );			/* call instruction 0 */
	VM_JitRel( st, 0 );

	VMJIT_EMIT( st, "\x48\x81\xc4" );		/* add rsp, FRAME */
	VM_JitInt( st, VMJIT_FRAME );
	VMJIT_EMIT( st, "\x41\x5f\x41\x5e\x41\x5d\x41\x5c" );	/* pop r15, r14, r13, r12 */
#if VMJIT_WIN64
	VMJIT_EMIT( st, "\x5f\x5e" );			/* pop rdi, rsi */
#endif
	VMJIT_EMIT( st, "\x5d\x5b\xc3" );		/* pop rbp, rbx; ret */

	/* the system call whose number is in eax, and its result */
	st->syscallOfs = st->len;
	VMJIT_EMIT( st, "\x41\x83\xee" );		/* sub r14d, SYSCALL */
	VM_JitByte( st, VM_LOOP_SYSCALL );
	VM_JitJump( st, VMJIT_JS, VMJIT_TO_ERROR );
	VMJIT_EMIT( st, "\x48\x83\xec\x28" );		/* sub rsp, 40 */
#if VMJIT_WIN64
	VMJIT_EMIT( st, "\x41\x89\xc0" );		/* mov r8d, eax */
	VMJIT_EMIT( st, "\x44\x89\xea" );		/* mov edx, r13d */
	VMJIT_EMIT( st, "\x48\x8b\x4d\x20" );		/* mov rcx, [rbp+32] */
#else
	VMJIT_EMIT( st, "\x89\xc2" );			/* mov edx, eax */
	VMJIT_EMIT( st, "\x44\x89\xee" );		/* mov esi, r13d */
	VMJIT_EMIT( st, "\x48\x8b\x7d\x20" );		/* mov rdi, [rbp+32] */
#endif
	VM_JitCallHelper( st, (vmjitHelper_t)VM_JitSyscall );
	VMJIT_EMIT( st, "\x48\x83\xc4\x28\xc3" );	/* add rsp, 40; ret */

	/* error: out of range jump or call; Com_Error does not return */
	st->errorOfs = st->len;
	VMJIT_EMIT( st, "\x48\x83\xe4\xf0" );		/* and rsp, -16 */
	VMJIT_EMIT( st, "\x48\x83\xec\x20" );		/* sub rsp, 32 */
#if VMJIT_WIN64
	VMJIT_EMIT( st, "\x48\x8b\x4d\x20" );		/* mov rcx, [rbp+32] */
#else
	VMJIT_EMIT( st, "\x48\x8b\x7d\x20" );		/* mov rdi, [rbp+32] */
#endif
	VM_JitCallHelper( st, (vmjitHelper_t)VM_JitError );
	VMJIT_EMIT( st, "\xcc" );			/* int3 */
}

/* one more jump back; an error if they are too many. Changes the flags. */
static void VM_JitCountLoop( vmjitState_t *st ) {
	VMJIT_EMIT( st, "\x41\x83\xee\x01" );		/* sub r14d, 1 */
	VM_JitJump( st, VMJIT_JS, VMJIT_TO_ERROR );
}

/* what an ENTER starts with, and no other instruction that is jumped to: a
 * computed call looks for it */
#define VMJIT_ENTER_CODE	"\x48\x83\xec\x08"	/* sub rsp, 8 */

/* the interpreter's return position, at image[programStack] */
static void VM_JitSaveReturnPos( vmjitState_t *st, int retIntPc ) {
	VMJIT_EMIT( st, "\x43\xc7\x04\x2c" );		/* mov dword [r12+r13], retIntPc */
	VM_JitInt( st, retIntPc );
}

/* CALL. Its address is on top, or known: to is the function, or a system call
 * if it is below 0. */
static void VM_JitCall( vmjitState_t *st, qboolean known, int to, int retIntPc ) {
	int below = st->depth - 1, past = 0;

	if ( !known )
		VM_JitRegIs( st, st->depth, VMJIT_EAX );
	VM_JitRelease( st, st->depth );
	st->depth = below;
	VM_JitSpillAll( st, below );
	VM_JitSaveReturnPos( st, retIntPc );

	if ( !known ) {
		int function;

		VMJIT_EMIT( st, "\x85\xc0" );		/* test eax, eax */
		function = VM_JitSkip( st, 0x79 );	/* jns function */
		VMJIT_EMIT( st, "\xe8" );		/* call syscall */
		VM_JitRel( st, VMJIT_TO_SYSCALL );
		past = VM_JitSkip( st, 0xeb );		/* jmp past */
		VM_JitHere( st, function );
		VMJIT_EMIT( st, "\x3d" );		/* cmp eax, count */
		VM_JitInt( st, st->count );
		VM_JitJump( st, VMJIT_JAE, VMJIT_TO_ERROR );
		VMJIT_EMIT( st, "\x49\x8b\x0c\xc7" );	/* mov rcx, [r15+rax*8] */
		VMJIT_EMIT( st, "\x81\x39" VMJIT_ENTER_CODE );	/* cmp dword [rcx], ENTER_CODE */
		VM_JitJump( st, VMJIT_JNE, VMJIT_TO_ERROR );
	} else if ( to < 0 ) {
		VM_JitSetReg( st, VMJIT_EAX, to );
		VMJIT_EMIT( st, "\xe8" );		/* call syscall */
		VM_JitRel( st, VMJIT_TO_SYSCALL );
	}
	if ( !known || to >= 0 ) {
		if ( below ) {
			VMJIT_EMIT( st, "\x80\xc3" );	/* add bl, below */
			VM_JitByte( st, below );
		}
		if ( known ) {
			VMJIT_EMIT( st, "\xe8" );	/* call function */
			VM_JitRel( st, to );
		} else {
			VMJIT_EMIT( st, "\xff\xd1" );	/* call rcx */
		}
		if ( below ) {
			VMJIT_EMIT( st, "\x80\xeb" );	/* sub bl, below */
			VM_JitByte( st, below );
		}
	}
	if ( !known )
		VM_JitHere( st, past );
	VM_JitInReg( st, VM_JitNew( st ), VMJIT_EAX );
}

/* the value on top is the address of what replaces it; fromByte: it is a byte
 * with a sign */
static void VM_JitLoad( vmjitState_t *st, int op, qboolean isFloat, qboolean fromByte ) {
	int k = st->depth, reg;
	vmjitPlace_t at;

	VM_JitPlace( st, k, op == OP_LOAD4 ? 4 : op == OP_LOAD2 ? 2 : 1, &at );
	if ( op == OP_LOAD4 && isFloat ) {
		reg = VM_JitTakeXmm( st );
		VM_JitOpMem( st, 0xf3, 0x0f10, reg, &at, 0 );	/* movss xmm, there */
		VM_JitRelease( st, k );
		VM_JitInXmm( st, k, reg );
		return;
	}
	reg = at.kind == VMJIT_AT_REG ? at.v : VM_JitTakeReg( st );
	VM_JitOpMem( st, 0, op == OP_LOAD4 ? 0x8b : op == OP_LOAD2 ? 0x0fb7 : fromByte ? 0x0fbe : 0x0fb6,
		reg, &at, 0 );					/* mov, movzx or movsx reg, there */
	VM_JitRelease( st, k );
	VM_JitInReg( st, k, reg );
}

/* the value on top to a place */
static void VM_JitStore( vmjitState_t *st, int op, const vmjitPlace_t *at ) {
	const vmjitValue_t *val = &st->value[st->depth];

	if ( val->kind == VMJIT_IS_CONST ) {
		VM_JitOpMem( st, op == OP_STORE2 ? 0x66 : 0, op == OP_STORE1 ? 0xc6 : 0xc7, 0, at, 0 );
		if ( op == OP_STORE4 ) {
			VM_JitInt( st, val->v );
		} else {
			VM_JitByte( st, val->v & 0xff );
			if ( op == OP_STORE2 )
				VM_JitByte( st, ( val->v >> 8 ) & 0xff );
		}
	} else if ( val->kind == VMJIT_IN_XMM && op == OP_STORE4 ) {
		VM_JitOpMem( st, 0xf3, 0x0f11, val->v, at, 0 );
	} else {
		int reg = VM_JitReg( st, st->depth );

		VM_JitOpMem( st, op == OP_STORE2 ? 0x66 : 0, op == OP_STORE1 ? 0x88 : 0x89, reg, at,
			op == OP_STORE1 );
	}
}

/* a register op the value k: opcode is for reg, reg/mem */
static void VM_JitOpValue( vmjitState_t *st, int opcode, int reg, int k ) {
	if ( st->value[k].kind == VMJIT_IN_SLOT ) {
		vmjitPlace_t at;

		VM_JitSlotPlace( &at, k );
		VM_JitOpMem( st, 0, opcode, reg, &at, 0 );
	} else {
		VM_JitOpReg( st, 0, opcode, reg, VM_JitReg( st, k ), 0 );
	}
}

/* what an instruction gives for two constants; false if it is left to the code */
static qboolean VM_JitFold( int op, int a, int b, int *r ) {
	unsigned x = (unsigned)a, y = (unsigned)b;

	switch ( op ) {
	case OP_ADD:  x += y; break;
	case OP_SUB:  x -= y; break;
	case OP_BAND: x &= y; break;
	case OP_BOR:  x |= y; break;
	case OP_BXOR: x ^= y; break;
	case OP_MULI: case OP_MULU: x *= y; break;
	case OP_LSH:  x <<= y & 31; break;
	default:
		return qfalse;
	}
	*r = (int)x;
	return qtrue;
}

/* the two values on top, which one replaces: add, sub, and, or, xor, multiply */
static void VM_JitIntBinary( vmjitState_t *st, int op ) {
	int b = st->depth, a = b - 1, reg, c;
	vmjitValue_t *va = &st->value[a], *vb = &st->value[b];

	if ( va->kind == VMJIT_IS_CONST && vb->kind == VMJIT_IS_CONST ) {
		if ( VM_JitFold( op, va->v, vb->v, &va->v ) ) {
			VM_JitDrop( st );
			return;
		}
	}
	/* an address in the frame, further on */
	if ( va->kind == VMJIT_IS_LOCAL && vb->kind == VMJIT_IS_CONST && ( op == OP_ADD || op == OP_SUB ) ) {
		VM_JitFold( op, va->v, vb->v, &va->v );
		VM_JitDrop( st );
		return;
	}
	if ( va->kind == VMJIT_IS_CONST && op != OP_SUB ) {
		if ( vb->kind == VMJIT_IS_LOCAL && op == OP_ADD ) {
			VM_JitFold( op, va->v, vb->v, &va->v );
			va->kind = VMJIT_IS_LOCAL;
			VM_JitDrop( st );
			return;
		}
		/* the other way round it is the same */
		c = va->v;
		reg = VM_JitReg( st, b );
		VM_JitRelease( st, b );
		VM_JitInReg( st, a, reg );
		vb->kind = VMJIT_IS_CONST;
		vb->v = c;
	}
	reg = VM_JitReg( st, a );
	if ( vb->kind == VMJIT_IS_CONST ) {
		c = vb->v;
		switch ( op ) {
		case OP_ADD:  VM_JitOpImm( st, VMJIT_ADD, reg, c ); break;
		case OP_SUB:  VM_JitOpImm( st, VMJIT_SUB, reg, c ); break;
		case OP_BAND: VM_JitOpImm( st, VMJIT_AND, reg, c ); break;
		case OP_BOR:  VM_JitOpImm( st, VMJIT_OR, reg, c ); break;
		case OP_BXOR: VM_JitOpImm( st, VMJIT_XOR, reg, c ); break;
		default:
			if ( c > 0 && !( c & ( c - 1 ) ) ) {
				int n = 0;

				while ( c >> n != 1 )
					n++;
				if ( n ) {
					VM_JitOpReg( st, 0, 0xc1, 4, reg, 0 );	/* shl reg, n */
					VM_JitByte( st, n );
				}
			} else if ( c >= -128 && c < 128 ) {
				VM_JitOpReg( st, 0, 0x6b, reg, reg, 0 );	/* imul reg, reg, c */
				VM_JitByte( st, c & 0xff );
			} else {
				VM_JitOpReg( st, 0, 0x69, reg, reg, 0 );
				VM_JitInt( st, c );
			}
			break;
		}
	} else {
		switch ( op ) {
		case OP_ADD:  VM_JitOpValue( st, 0x03, reg, b ); break;
		case OP_SUB:  VM_JitOpValue( st, 0x2b, reg, b ); break;
		case OP_BAND: VM_JitOpValue( st, 0x23, reg, b ); break;
		case OP_BOR:  VM_JitOpValue( st, 0x0b, reg, b ); break;
		case OP_BXOR: VM_JitOpValue( st, 0x33, reg, b ); break;
		default:      VM_JitOpValue( st, 0x0faf, reg, b ); break;
		}
	}
	VM_JitDrop( st );
}

static void VM_JitShift( vmjitState_t *st, int op ) {
	int b = st->depth, a = b - 1, reg;
	int which = op == OP_LSH ? 4 : op == OP_RSHI ? 7 : 5;		/* shl, sar, shr */

	if ( st->value[b].kind == VMJIT_IS_CONST ) {
		int n = st->value[b].v & 31;

		if ( st->value[a].kind == VMJIT_IS_CONST && VM_JitFold( op, st->value[a].v, n, &st->value[a].v ) ) {
			VM_JitDrop( st );
			return;
		}
		reg = VM_JitReg( st, a );
		if ( n ) {
			VM_JitOpReg( st, 0, 0xc1, which, reg, 0 );
			VM_JitByte( st, n );
		}
	} else {
		VM_JitRegIs( st, b, VMJIT_ECX );
		reg = VM_JitReg( st, a );
		VM_JitOpReg( st, 0, 0xd3, which, reg, 0 );		/* by cl */
	}
	VM_JitDrop( st );
}

static void VM_JitDivide( vmjitState_t *st, int op ) {
	int b = st->depth, a = b - 1, c = 0;
	qboolean isSigned = op == OP_DIVI || op == OP_MODI ? qtrue : qfalse;
	qboolean rest = op == OP_MODI || op == OP_MODU ? qtrue : qfalse, plain = qfalse;

	if ( st->value[b].kind == VMJIT_IS_CONST ) {
		c = st->value[b].v;
		/* what has a case of its own below it is not */
		plain = c && ( !isSigned || c != -1 ) ? qtrue : qfalse;
		if ( !isSigned && c > 0 && !( c & ( c - 1 ) ) ) {
			int reg = VM_JitReg( st, a ), n = 0;

			while ( c >> n != 1 )
				n++;
			if ( rest ) {
				VM_JitOpImm( st, VMJIT_AND, reg, c - 1 );
			} else if ( n ) {
				VM_JitOpReg( st, 0, 0xc1, 5, reg, 0 );	/* shr reg, n */
				VM_JitByte( st, n );
			}
			VM_JitDrop( st );
			return;
		}
	}
	VM_JitRegIs( st, b, VMJIT_ECX );
	VM_JitRegIs( st, a, VMJIT_EAX );
	VM_JitClaimReg( st, VMJIT_EDX );
	if ( plain ) {
		if ( isSigned )
			VMJIT_EMIT( st, "\x99\xf7\xf9" );		/* cdq; idiv ecx */
		else
			VMJIT_EMIT( st, "\x31\xd2\xf7\xf1" );		/* xor edx, edx; div ecx */
		if ( rest )
			VMJIT_EMIT( st, "\x89\xd0" );			/* mov eax, edx */
	} else if ( op == OP_DIVI ) {
		/* 0 for 0; -x for -1, where INT_MIN / -1 would trap */
		VMJIT_EMIT( st, "\x85\xc9\x74\x0e\x83\xf9\xff\x74\x05\x99\xf7\xf9\xeb\x06\xf7\xd8\xeb\x02\x31\xc0" );
	} else if ( op == OP_MODI ) {
		/* 0 for 0 and -1 */
		VMJIT_EMIT( st, "\x85\xc9\x74\x0c\x83\xf9\xff\x74\x07\x99\xf7\xf9\x89\xd0\xeb\x02\x31\xc0" );
	} else if ( op == OP_DIVU ) {
		VMJIT_EMIT( st, "\x85\xc9\x74\x06\x31\xd2\xf7\xf1\xeb\x02\x31\xc0" );
	} else {
		VMJIT_EMIT( st, "\x85\xc9\x74\x08\x31\xd2\xf7\xf1\x89\xd0\xeb\x02\x31\xc0" );
	}
	VM_JitDrop( st );
}

static void VM_JitFloatBinary( vmjitState_t *st, int opcode ) {
	int b = st->depth, a = b - 1, xa;

	xa = VM_JitXmm( st, a );
	if ( st->value[b].kind == VMJIT_IN_SLOT ) {
		vmjitPlace_t at;

		VM_JitSlotPlace( &at, b );
		VM_JitOpMem( st, 0xf3, opcode, xa, &at, 0 );
	} else {
		VM_JitOpReg( st, 0xf3, opcode, xa, VM_JitXmm( st, b ), 0 );
	}
	VM_JitDrop( st );
}

/* a compare of the two values on top, then a branch */
static void VM_JitCompare( vmjitState_t *st, int op, int target ) {
	static const byte jcc[10] = { VMJIT_JE, VMJIT_JNE, VMJIT_JL, VMJIT_JLE, VMJIT_JG, VMJIT_JGE,
		VMJIT_JB, VMJIT_JBE, VMJIT_JA, VMJIT_JAE };
	int b = st->depth, a = b - 1;

	if ( op >= OP_EQF ) {
		int xa = VM_JitXmm( st, a ), xb = VM_JitXmm( st, b ), cond = 0, past = 0;

		/* as C compares floats: false when either is NaN, except != */
		if ( op == OP_LTF || op == OP_LEF )
			VM_JitOpReg( st, 0, 0x0f2e, xb, xa, 0 );	/* ucomiss b, a */
		else
			VM_JitOpReg( st, 0, 0x0f2e, xa, xb, 0 );	/* ucomiss a, b */
		VM_JitDrop( st );
		VM_JitDrop( st );
		VM_JitSpillAll( st, st->depth );
		switch ( op ) {
		case OP_EQF:
			past = VM_JitSkip( st, 0x7a );			/* jp past */
			cond = VMJIT_JE;
			break;
		case OP_NEF:
			VM_JitJump( st, VMJIT_JP, target );
			cond = VMJIT_JNE;
			break;
		case OP_LTF: case OP_GTF:
			cond = VMJIT_JA;
			break;
		default:
			cond = VMJIT_JAE;
			break;
		}
		VM_JitJump( st, cond, target );
		if ( past )
			VM_JitHere( st, past );
		return;
	}

	{
		int reg = VM_JitReg( st, a );

		if ( st->value[b].kind == VMJIT_IS_CONST ) {
			if ( st->value[b].v )
				VM_JitOpImm( st, VMJIT_CMP, reg, st->value[b].v );
			else
				VM_JitOpReg( st, 0, 0x85, reg, reg, 0 );	/* test reg, reg */
		} else {
			VM_JitOpValue( st, 0x3b, reg, b );
		}
	}
	VM_JitDrop( st );
	VM_JitDrop( st );
	VM_JitSpillAll( st, st->depth );
	VM_JitJump( st, jcc[op - OP_EQ], target );
}

/* 16, 8 or 4 bytes of a copy between a float register and a place in the data */
static void VM_JitCopyPart( vmjitState_t *st, int toMemory, int size, int xmm, const vmjitPlace_t *at,
	int ofs ) {
	vmjitPlace_t part = *at;
	int prefix = size == 16 ? 0 : size == 8 ? ( toMemory ? 0x66 : 0xf3 ) : 0xf3;
	int opcode = size == 16 ? ( toMemory ? 0x0f11 : 0x0f10 )	/* movups */
		: size == 8 ? ( toMemory ? 0x0fd6 : 0x0f7e )		/* movq */
		: ( toMemory ? 0x0f11 : 0x0f10 );			/* movss */

	if ( at->kind != VMJIT_AT_REG ) {
		part.v += ofs;
		VM_JitOpMem( st, prefix, opcode, xmm, &part, 0 );
		return;
	}
	if ( prefix )
		VM_JitByte( st, prefix );
	VM_JitByte( st, 0x41 | ( at->v & 8 ? 2 : 0 ) );
	VM_JitByte( st, opcode >> 8 );
	VM_JitByte( st, opcode & 0xff );
	VM_JitByte( st, 0x44 | ( xmm << 3 ) );				/* [r12+reg+ofs] */
	VM_JitByte( st, 0x04 | ( ( at->v & 7 ) << 3 ) );
	VM_JitByte( st, ofs );
}

/* the bytes at the address on top to the one under it */
static void VM_JitCopy( vmjitState_t *st, int n ) {
	int src = st->depth, dest = src - 1;
	vmjitPlace_t from, to;

	if ( n > 0 && n <= VMJIT_NUM_XMMS * 16 && !( n & 3 ) && n <= st->mask ) {
		/* all of it into registers, then out of them, so that the two may
		 * overlap */
		int pass, xmm;

		VM_JitSpillAll( st, dest - 1 );
		for ( xmm = 0; xmm < VMJIT_NUM_XMMS; xmm++ )
			if ( st->xmmHas[xmm] )
				VM_JitSpill( st, st->xmmHas[xmm] );
		VM_JitBlockPlace( st, dest, n, &to );
		VM_JitBlockPlace( st, src, n, &from );
		for ( pass = 0; pass < 2; pass++ ) {
			const vmjitPlace_t *at = pass ? &to : &from;
			int ofs = 0;

			for ( xmm = 0; ofs < n; xmm++ ) {
				int size = n - ofs >= 16 ? 16 : n - ofs >= 8 ? 8 : 4;

				VM_JitCopyPart( st, pass, size, xmm, at, ofs );
				ofs += size;
			}
		}
	} else {
		VM_JitSpillAll( st, src );
		VM_JitSlotPlace( &to, dest );
		VM_JitSlotPlace( &from, src );
#if VMJIT_WIN64
		VM_JitOpMem( st, 0, 0x8b, 1, &to, 0 );		/* mov ecx, dest */
		VM_JitOpMem( st, 0, 0x8b, 2, &from, 0 );	/* mov edx, src */
		VM_JitSetReg( st, 8, n );
		VMJIT_EMIT( st, "\x48\x83\xec\x20" );		/* sub rsp, 32 */
#else
		VM_JitOpMem( st, 0, 0x8b, 7, &to, 0 );		/* mov edi, dest */
		VM_JitOpMem( st, 0, 0x8b, 6, &from, 0 );	/* mov esi, src */
		VM_JitSetReg( st, 2, n );
#endif
		VM_JitCallHelper( st, (vmjitHelper_t)VM_JitBlockCopy );
#if VMJIT_WIN64
		VMJIT_EMIT( st, "\x48\x83\xc4\x20" );		/* add rsp, 32 */
#endif
	}
	VM_JitDrop( st );
	VM_JitDrop( st );
}

/* Instruction i, with others after it that it takes in. Returns how many. */
static int VM_JitInstruction( vmjitState_t *st, const vmjitIns_t *ins, const vmjitInfo_t *info,
	const byte *target, int i ) {
	const vmjitIns_t *in = &ins[i];
	const int next = i + 1 < st->end && !target[i + 1] ? ins[i + 1].op : -1;
	qboolean result = qfalse;	/* the value on top is what it gives */
	int did = 1, k, reg, to;
	vmjitPlace_t at;

	st->regLock = st->xmmLock = 0;
	if ( in->op != OP_JUMP && VM_JitLoops( ins, i ) )
		VM_JitCountLoop( st );

	switch ( in->op ) {
	case OP_ENTER:
		st->frame = in->operand;
		VMJIT_EMIT( st, VMJIT_ENTER_CODE );		/* sub rsp, 8 */
		VMJIT_EMIT( st, "\x41\x81\xed" );		/* sub r13d, n */
		VM_JitInt( st, in->operand );
		VMJIT_EMIT( st, "\x41\xf7\xc5" );		/* test r13d, ~mask */
		VM_JitInt( st, ~st->mask );
		VM_JitJump( st, VMJIT_JNE, VMJIT_TO_ERROR );
		VMJIT_EMIT( st, "\x48\x3b\x65\x28" );		/* cmp rsp, [rbp+40] */
		VM_JitJump( st, VMJIT_JB, VMJIT_TO_ERROR );
		break;
	case OP_LEAVE:
		if ( st->value[1].kind == VMJIT_IN_REG && st->value[1].v == VMJIT_EAX )
			;
		else
			VM_JitCopyTo( st, 1, VMJIT_EAX );
		VM_JitDrop( st );
		VMJIT_EMIT( st, "\x41\x81\xc5" );		/* add r13d, n */
		VM_JitInt( st, in->operand );
		VMJIT_EMIT( st, "\x48\x83\xc4\x08\xc3" );	/* add rsp, 8; ret */
		break;

	case OP_CONST:
		k = VM_JitNew( st );
		st->value[k].kind = VMJIT_IS_CONST;
		st->value[k].v = in->operand;
		if ( next == OP_CALL && in->operand < st->count ) {
			if ( info[i].flags & VMJIT_KEEP )
				VM_JitWrite( st, k );
			VM_JitCall( st, qtrue, in->operand, ins[i + 1].intPc + 1 );
			if ( info[i + 1].flags & VMJIT_KEEP )
				VM_JitWrite( st, k );
			return 2;
		}
		if ( next == OP_JUMP && in->operand > st->first && in->operand < st->end ) {
			if ( info[i].flags & VMJIT_KEEP )
				VM_JitWrite( st, k );
			VM_JitDrop( st );
			VM_JitSpillAll( st, st->depth );
			if ( VM_JitLoops( ins, i + 1 ) )
				VM_JitCountLoop( st );
			if ( in->operand != i + 2 )
				VM_JitJump( st, 0, in->operand );
			return 2;
		}
		result = qtrue;
		break;
	case OP_LOCAL:
		k = VM_JitNew( st );
		st->value[k].kind = VMJIT_IS_LOCAL;
		st->value[k].v = in->operand;
		result = qtrue;
		break;
	case OP_PUSH:
		VM_JitNew( st );				/* whatever the slot held */
		break;
	case OP_POP:
		VM_JitDrop( st );
		break;

	case OP_LOAD1:
		if ( next == OP_SEX8 && !( info[i].flags & VMJIT_KEEP ) ) {
			VM_JitLoad( st, in->op, qfalse, qtrue );
			i++;
			did = 2;
		} else {
			VM_JitLoad( st, in->op, qfalse, qfalse );
		}
		result = qtrue;
		break;
	case OP_LOAD2:
	case OP_LOAD4:
		VM_JitLoad( st, in->op, info[i].flags & VMJIT_FLOAT ? qtrue : qfalse, qfalse );
		result = qtrue;
		break;
	case OP_STORE1:
	case OP_STORE2:
	case OP_STORE4:
		VM_JitPlace( st, st->depth - 1, in->op == OP_STORE4 ? 4 : in->op == OP_STORE2 ? 2 : 1, &at );
		VM_JitStore( st, in->op, &at );
		VM_JitDrop( st );
		VM_JitDrop( st );
		break;
	case OP_ARG:
		/* the address as a value on top, to have it like any other */
		if ( in->operand <= st->frame + 4 + 4 * MAX_VMMAIN_ARGS ) {
			at.kind = VMJIT_AT_LOCAL;
			at.v = in->operand;
		} else {
			reg = VM_JitTakeReg( st );
			st->regLock |= 1 << reg;
			VM_JitLocal( st, reg, in->operand );
			VM_JitOpImm( st, VMJIT_AND, reg, st->mask );
			at.kind = VMJIT_AT_REG;
			at.v = reg;
		}
		VM_JitStore( st, OP_STORE4, &at );
		VM_JitDrop( st );
		break;
	case OP_BLOCK_COPY:
		VM_JitCopy( st, in->operand );
		break;

	case OP_CALL:
		VM_JitCall( st, qfalse, 0, in->intPc + 1 );
		result = qtrue;
		break;
	case OP_JUMP:
		VM_JitRegIs( st, st->depth, VMJIT_EAX );
		VM_JitClaimReg( st, VMJIT_ECX );
		VM_JitDrop( st );
		VM_JitSpillAll( st, st->depth );
		if ( VM_JitLoops( ins, i ) )
			VM_JitCountLoop( st );
		/* to where it is an instruction of this function, after its ENTER */
		VMJIT_EMIT( st, "\x8d\x88" );			/* lea ecx, [rax-first] */
		VM_JitInt( st, -( st->first + 1 ) );
		VMJIT_EMIT( st, "\x81\xf9" );			/* cmp ecx, their number */
		VM_JitInt( st, st->end - ( st->first + 1 ) );
		VM_JitJump( st, VMJIT_JAE, VMJIT_TO_ERROR );
		VMJIT_EMIT( st, "\x41\xff\x24\xc7" );		/* jmp [r15+rax*8] */
		break;

	case OP_EQ: case OP_NE: case OP_LTI: case OP_LEI: case OP_GTI: case OP_GEI:
	case OP_LTU: case OP_LEU: case OP_GTU: case OP_GEU:
	case OP_EQF: case OP_NEF: case OP_LTF: case OP_LEF: case OP_GTF: case OP_GEF:
		VM_JitCompare( st, in->op, in->operand );
		break;

	case OP_ADD: case OP_SUB: case OP_BAND: case OP_BOR: case OP_BXOR:
	case OP_MULI: case OP_MULU:
		VM_JitIntBinary( st, in->op );
		result = qtrue;
		break;
	case OP_LSH: case OP_RSHI: case OP_RSHU:
		VM_JitShift( st, in->op );
		result = qtrue;
		break;
	case OP_DIVI: case OP_DIVU: case OP_MODI: case OP_MODU:
		VM_JitDivide( st, in->op );
		result = qtrue;
		break;
	case OP_NEGI:
		VM_JitOpReg( st, 0, 0xf7, 3, VM_JitReg( st, st->depth ), 0 );	/* neg reg */
		result = qtrue;
		break;
	case OP_BCOM:
		VM_JitOpReg( st, 0, 0xf7, 2, VM_JitReg( st, st->depth ), 0 );	/* not reg */
		result = qtrue;
		break;
	case OP_SEX8:
		reg = VM_JitReg( st, st->depth );
		VM_JitOpReg( st, 0, 0x0fbe, reg, reg, 1 );			/* movsx reg, its byte */
		result = qtrue;
		break;
	case OP_SEX16:
		reg = VM_JitReg( st, st->depth );
		VM_JitOpReg( st, 0, 0x0fbf, reg, reg, 0 );			/* movsx reg, its word */
		result = qtrue;
		break;

	case OP_ADDF: VM_JitFloatBinary( st, 0x0f58 ); result = qtrue; break;
	case OP_SUBF: VM_JitFloatBinary( st, 0x0f5c ); result = qtrue; break;
	case OP_MULF: VM_JitFloatBinary( st, 0x0f59 ); result = qtrue; break;
	case OP_DIVF: VM_JitFloatBinary( st, 0x0f5e ); result = qtrue; break;
	case OP_NEGF:
		VM_JitOpImm( st, VMJIT_XOR, VM_JitReg( st, st->depth ), (int)0x80000000 );
		result = qtrue;
		break;
	case OP_CVIF:
		k = st->depth;
		reg = VM_JitReg( st, k );
		to = VM_JitTakeXmm( st );
		VM_JitOpReg( st, 0, 0x0f57, to, to, 0 );			/* xorps xmm, xmm */
		VM_JitOpReg( st, 0xf3, 0x0f2a, to, reg, 0 );			/* cvtsi2ss xmm, reg */
		VM_JitRelease( st, k );
		VM_JitInXmm( st, k, to );
		result = qtrue;
		break;
	case OP_CVFI:
		/* a cast: towards zero, keep the low 32 bits of a long */
		k = st->depth;
		to = VM_JitXmm( st, k );
		reg = VM_JitTakeReg( st );
#if VMJIT_WIN64
		VM_JitOpReg( st, 0xf3, 0x0f2c, reg, to, 0 );			/* cvttss2si reg, xmm */
#else
		VM_JitByte( st, 0xf3 );
		VM_JitByte( st, reg & 8 ? 0x4c : 0x48 );
		VM_JitByte( st, 0x0f );
		VM_JitByte( st, 0x2c );
		VM_JitByte( st, 0xc0 | ( ( reg & 7 ) << 3 ) | to );
#endif
		VM_JitRelease( st, k );
		VM_JitInReg( st, k, reg );
		result = qtrue;
		break;

	default:	/* OP_UNDEF, OP_IGNORE, OP_BREAK and bytes that are no opcode */
		break;
	}

	if ( result && ( info[i].flags & VMJIT_KEEP ) )
		VM_JitWrite( st, st->depth );
	return did;
}

/* All values are in their slots: how each place that is jumped to starts */
static void VM_JitStart( vmjitState_t *st, int depth ) {
	int k;

	for ( k = 1; k <= depth; k++ )
		st->value[k].kind = VMJIT_IN_SLOT;
	memset( st->regHas, 0, sizeof( st->regHas ) );
	memset( st->xmmHas, 0, sizeof( st->xmmHas ) );
	st->regLock = st->xmmLock = 0;
	st->depth = depth;
}

static void VM_JitDestroy( vm_t *self ) {
	vmjitHeader_t *hdr = (vmjitHeader_t *)self->codeBase;
	vmjitExec_t mem;

	if ( !hdr )
		return;
#if VMJIT_WIN64
	if ( hdr->func )
		RtlDeleteFunctionTable( hdr->func );
#endif
	mem = hdr->mem;
	VM_JitFreeExec( &mem );
	self->codeBase = NULL;
}

#if VMJIT_WIN64
/* the entry stub's prologue, which every byte of the code runs under */
static int VM_JitUnwindInfo( const vmjitState_t *st, byte *out ) {
	static const int regs[8] = { 3, 5, 6, 7, 12, 13, 14, 15 };	/* rbx rbp rsi rdi r12-r15 */
	int n = 0, i;

	out[0] = 1;				/* version 1, no flags */
	out[1] = (byte)st->prologEnd[9];	/* size of prologue */
	out[2] = 11;				/* unwind code slots */
	out[3] = 5;				/* the frame register is rbp, at rsp + 0 */
	/* latest first */
	out[4 + n * 2] = (byte)st->prologEnd[9];
	out[5 + n * 2] = 0x03;			/* UWOP_SET_FPREG */
	n++;
	out[4 + n * 2] = (byte)st->prologEnd[8];
	out[5 + n * 2] = 0x01;			/* UWOP_ALLOC_LARGE, size / 8 in the next slot */
	n++;
	out[4 + n * 2] = (byte)( ( VMJIT_FRAME / 8 ) & 0xff );
	out[5 + n * 2] = (byte)( ( VMJIT_FRAME / 8 ) >> 8 );
	n++;
	for ( i = 7; i >= 0; i-- ) {
		out[4 + n * 2] = (byte)st->prologEnd[i];
		out[5 + n * 2] = (byte)( regs[i] << 4 );	/* UWOP_PUSH_NONVOL */
		n++;
	}
	return 4 + n * 2;
}
#endif

/*
=================
VM_Compile
=================
*/

void VM_Compile( vm_t *vm, vmHeader_t *header ) {
	vmjitState_t st;
	vmjitIns_t *ins = NULL;
	byte *target = NULL;
	vmjitInfo_t *info = NULL;
	int count = header->instructionCount;
	int headerSize, codeOfs, i;
#if VMJIT_WIN64
	int unwindOfs;
#endif
	size_t total;
	vmjitExec_t mem;

	vm->compiled = qfalse;
	if ( count <= 0 )
		return;

	memset( &st, 0, sizeof( st ) );
	st.count = count;
	st.cap = count * 24 + 4096;
	st.buf = (byte *)malloc( st.cap );
	st.insOfs = (int *)malloc( ( count + 1 ) * sizeof( int ) );
	ins = (vmjitIns_t *)malloc( count * sizeof( *ins ) );
	target = (byte *)malloc( count + 1 );
	info = (vmjitInfo_t *)malloc( count * sizeof( *info ) );
	if ( !st.buf || !st.insOfs || !ins || !target || !info || !VM_JitDecode( header, ins ) )
		goto fail;
	VM_JitMarkTargets( vm, header, ins, count, target );

	if ( !VM_JitAnalyze( vm, ins, count, target, info ) )
		goto fail;

	st.mask = vm->dataMask;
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
				VM_JitSpillAll( &st, st.depth );
			VM_JitStart( &st, info[i].depth );
			st.insOfs[i] = st.len;
		} else {
			/* nothing jumps here; a computed jump that does is an error */
			st.insOfs[i] = -1;
			if ( st.depth != info[i].depth )
				VM_JitStart( &st, info[i].depth );
		}
		for ( done = VM_JitInstruction( &st, ins, info, target, i++ ); done > 1; done-- )
			st.insOfs[i++] = -1;
	}
	st.insOfs[count] = st.errorOfs;
	if ( st.overflow )
		goto fail;

	for ( i = 0; i < st.numPatches; i++ ) {
		const vmjitPatch_t *p = &st.patches[i];
		int to = p->target == VMJIT_TO_ERROR ? st.errorOfs
			: p->target == VMJIT_TO_SYSCALL ? st.syscallOfs
			: st.insOfs[p->target] < 0 ? st.errorOfs : st.insOfs[p->target];
		int rel = to - ( p->pos + 4 );

		st.buf[p->pos] = (byte)( rel & 0xff );
		st.buf[p->pos + 1] = (byte)( ( rel >> 8 ) & 0xff );
		st.buf[p->pos + 2] = (byte)( ( rel >> 16 ) & 0xff );
		st.buf[p->pos + 3] = (byte)( ( rel >> 24 ) & 0xff );
	}

	/* [header][code][Windows: unwind info, runtime function] */
	headerSize = (int)( ( sizeof( vmjitHeader_t ) + 15 ) & ~15 );
	codeOfs = headerSize;
	total = (size_t)codeOfs + st.len;
#if VMJIT_WIN64
	unwindOfs = (int)( ( total + 7 ) & ~7 );
	total = (size_t)unwindOfs + 64 + sizeof( RUNTIME_FUNCTION );
#endif
	if ( !VM_JitAllocExec( &mem, total ) )
		goto fail;
	memset( mem.write, 0, headerSize );
	memcpy( mem.write + codeOfs, st.buf, st.len );
	((vmjitHeader_t *)mem.write)->mem = mem;

	for ( i = 0; i < count; i++ )
		vm->instructionPointers[i] = (intptr_t)( mem.exec + codeOfs
			+ ( st.insOfs[i] < 0 ? st.errorOfs : st.insOfs[i] ) );

#if VMJIT_WIN64
	{
		RUNTIME_FUNCTION *func = (RUNTIME_FUNCTION *)( mem.write + unwindOfs + 64 );
		int size = VM_JitUnwindInfo( &st, mem.write + unwindOfs );

		(void)size;
		func->BeginAddress = (DWORD)codeOfs;
		func->EndAddress = (DWORD)( codeOfs + st.len );
		func->UnwindData = (DWORD)unwindOfs;
		((vmjitHeader_t *)mem.write)->func = func;
	}
#endif

	if ( !VM_JitProtectExec( &mem ) ) {
		VM_JitFreeExec( &mem );
		goto fail;
	}
#if VMJIT_WIN64
	if ( !RtlAddFunctionTable( ((vmjitHeader_t *)mem.exec)->func, 1, (DWORD64)(size_t)mem.exec ) ) {
		VM_JitFreeExec( &mem );
		goto fail;
	}
#endif

	vm->codeBase = mem.exec;
	vm->entryOfs = codeOfs;
	vm->destroy = VM_JitDestroy;
	vm->compiled = qtrue;
	Com_Printf( "VM %s: compiled %d instructions to %d bytes of x86-64\n", vm->name, count, st.len );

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

/*
=================
VM_CallCompiled

The stack frame vmMain starts with, as VM_CallInterpreted sets it up.
=================
*/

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
