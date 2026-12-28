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

/* The QVM compiler for x86, 64-bit and 32-bit: Linux, Windows, macOS and the rest.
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
 * Registers while 64-bit VM code runs:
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
 * Registers while 32-bit VM code runs:
 *   ebp  this function's value 0 on the operand stack: the slot after those that
 *        the callers have in use
 *   edi  VM data image
 *   esi  VM program stack
 *   eax, ecx, edx, ebx and xmm0-xmm5 hold values
 *
 * What there is no register for is in a vmjitRun_t, whose address is in the code.
 * esp is a multiple of 16 in a function, which has 12 bytes besides its return
 * address: the arguments of a helper go there. A CPU without SSE2 has its floats
 * on the operand stack in memory, for the x87. That rounds to single when it
 * stores: from two singles that gives what SSE gives.
 *
 * Code is generated once, when the VM is loaded, into a heap buffer, then
 * copied into memory that is made read-and-execute only. If any of that
 * fails, VM_Compile clears vm->compiled and the VM is interpreted. */

#include "vm_local.h"
#include "vm_jit.h"

#if !defined( NO_VM_COMPILED ) && ( defined( __x86_64__ ) || defined( _M_X64 ) \
	|| defined( __i386__ ) || defined( _M_IX86 ) )

#include <stdlib.h>
#include <string.h>
#include <stddef.h>

#ifdef _WIN32
#include <windows.h>
#endif

#if defined( __x86_64__ ) || defined( _M_X64 )
#define VMJIT_X64 1
#else
#define VMJIT_X64 0
/* SSE2, unless it is known to be there (or, for a test, not to be) */
#if !defined( VMJIT_SSE2 ) && ( defined( __SSE2__ ) || ( defined( _M_IX86_FP ) && _M_IX86_FP >= 2 ) )
#define VMJIT_SSE2 1
#elif !defined( VMJIT_SSE2 ) && defined( _MSC_VER )
#include <intrin.h>
#elif !defined( VMJIT_SSE2 )
#include <cpuid.h>
#endif
#endif

#if VMJIT_X64
/* the entry frame, above the saved registers, from rbp */
#define VMJIT_VM_SLOT		32		/* the vm_t */
#define VMJIT_RSLIMIT_SLOT	40		/* as far as rsp may go down */
/* 256 ints, and room for a function's values that starts at the last of them */
#define VMJIT_OPSTACK		48
#define VMJIT_FRAME_END		( VMJIT_OPSTACK + ( 256 + VMJIT_MAX_DEPTH + 4 ) * 4 )
/* the return address and the saved registers leave rsp at 8 mod 16, which the
 * frame size makes up */
#define VMJIT_FRAME		( ( VMJIT_FRAME_END + 15 ) / 16 * 16 + 8 )
#else
/* the entry frame, under the saved registers, from esp: 256 ints, and room for a
 * function's values that starts at the last of them, then what an entry before
 * this one has in the vmjitRun_t */
#define VMJIT_SAVED_RUN		( ( 256 + VMJIT_MAX_DEPTH + 4 ) * 4 )
/* the return address and the saved registers leave esp at 12 mod 16, which the
 * frame size makes up */
#define VMJIT_FRAME		( ( VMJIT_SAVED_RUN + 12 + 15 ) / 16 * 16 + 12 )

typedef struct {
	int		loops;		/* jumps left until it is taken for a loop without end */
	byte		*limit;		/* as far as esp may go down */
	byte		*opStack;
	vm_t		*vm;
} vmjitRun_t;
#endif
/* calls inside of one another, of 16 bytes each */
#define VMJIT_CALL_DEPTH	1024

#if defined( _WIN32 ) && VMJIT_X64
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

/* registers that hold values */
#if VMJIT_X64
#define VMJIT_VALUE_REGS	( ( 1 << 0 ) | ( 1 << 1 ) | ( 1 << 2 ) | ( 1 << 6 ) | ( 1 << 7 ) \
				| ( 1 << 8 ) | ( 1 << 9 ) | ( 1 << 10 ) | ( 1 << 11 ) )
#else
#define VMJIT_VALUE_REGS	0x0f
#endif
#define VMJIT_NUM_XMMS		6
#define VMJIT_VALUE_XMMS	( ( 1 << VMJIT_NUM_XMMS ) - 1 )

#define VMJIT_EAX	0
#define VMJIT_ECX	1
#define VMJIT_EDX	2

typedef struct {
	vmjitValues_t	v;		/* the operand stack; first, as what writes a value gets this */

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
#if !VMJIT_X64
	vmjitRun_t	*run;
	const intptr_t	*table;		/* vm->instructionPointers */
#endif
	qboolean	x87;		/* no float is in a register */

	/* the function that is being compiled */
	int		mask;		/* vm->dataMask */
	int		first, end;	/* its instructions */
	int		frame;		/* what its ENTER takes */
} vmjitState_t;

/* what VM_JitDestroy needs: at the start of the executable buffer */
typedef struct {
	vmjitExec_t	mem;
#if VMJIT_WIN64
	RUNTIME_FUNCTION	*func;
#endif
#if !VMJIT_X64
	vmjitRun_t	*run;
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
	int disp = at->v, rm = 4, sib = 0, rex = 0, mod;

#if VMJIT_X64
	rex = reg & 8 ? 4 : 0;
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
	if ( byteReg && reg >= 4 )
		rex |= 0x40;
#else
	(void)byteReg;				/* those that hold values have one */
	switch ( at->kind ) {
	case VMJIT_AT_SLOT:			/* [ebp+n] */
		rm = 5;
		disp = at->v * 4;
		break;
	case VMJIT_AT_CONST:			/* [edi+n] */
		rm = 7;
		break;
	case VMJIT_AT_LOCAL:			/* [edi+esi+n] */
		sib = 0x37;
		break;
	default:				/* [edi+reg] */
		sib = 0x07 | ( at->v << 3 );
		disp = 0;
		break;
	}
#endif
	mod = at->kind == VMJIT_AT_REG ? 0x00 : disp >= -128 && disp < 128 ? 0x40 : 0x80;

	if ( prefix )
		VM_JitByte( st, prefix );
	if ( rex )
		VM_JitByte( st, 0x40 | rex );
	if ( opcode > 0xff )
		VM_JitByte( st, opcode >> 8 );
	VM_JitByte( st, opcode & 0xff );
	VM_JitByte( st, mod | ( ( reg & 7 ) << 3 ) | rm );
	if ( rm == 4 )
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
	if ( rex || ( VMJIT_X64 && byteReg && rm >= 4 ) )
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
	const int base = VMJIT_X64 ? 5 : 6;

	if ( VMJIT_X64 )
		VM_JitByte( st, reg & 8 ? 0x45 : 0x41 );
	VM_JitByte( st, 0x8d );					/* lea reg, [r13+n], [esi+n] */
	if ( n >= -128 && n < 128 ) {
		VM_JitByte( st, 0x40 | base | ( ( reg & 7 ) << 3 ) );
		VM_JitByte( st, n & 0xff );
	} else {
		VM_JitByte( st, 0x80 | base | ( ( reg & 7 ) << 3 ) );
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

/* call a native helper through rax or eax */
static void VM_JitCallHelper( vmjitState_t *st, vmjitHelper_t fn ) {
	unsigned char bytes[sizeof( fn )];
	int i;

	memcpy( bytes, &fn, sizeof( fn ) );
	if ( VMJIT_X64 )
		VM_JitByte( st, 0x48 );
	VMJIT_EMIT( st, "\xb8" );			/* mov rax, fn */
	for ( i = 0; i < (int)sizeof( fn ); i++ )
		VM_JitByte( st, bytes[i] );
	VMJIT_EMIT( st, "\xff\xd0" );			/* call rax */
}

#if !VMJIT_X64
/* an instruction of the bytes, and then an address of ours that it is for */
static void VM_JitAbs( vmjitState_t *st, const char *bytes, int n, const void *p ) {
	VM_JitBytes( st, bytes, n );
	VM_JitInt( st, (int)(size_t)p );
}

#define VMJIT_ABS( st, s, p ) VM_JitAbs( st, s, (int)sizeof( s ) - 1, p )
#endif

/*
=================
Values
=================
*/

static void VM_JitSlotPlace( vmjitPlace_t *at, int k ) {
	at->kind = VMJIT_AT_SLOT;
	at->v = k;
}

/* writes a value to its slot; it stays where it is as well */
static void VM_JitWriteValue( vmjitValues_t *v, int k ) {
	vmjitState_t *st = (vmjitState_t *)v;
	const vmjitValue_t *val = &st->v.value[k];
	vmjitPlace_t at;

	VM_JitSlotPlace( &at, k );
	switch ( val->kind ) {
	case VMJIT_IS_CONST:
		VM_JitOpMem( st, 0, 0xc7, 0, &at, 0 );		/* mov slot, c */
		VM_JitInt( st, val->v );
		break;
	case VMJIT_IS_LOCAL: {
		int reg = VM_JitTakeReg( &st->v );

		VM_JitLocal( st, reg, val->v );
		VM_JitOpMem( st, 0, 0x89, reg, &at, 0 );
		break;
	}
	case VMJIT_IN_REG:
		VM_JitOpMem( st, 0, 0x89, val->v, &at, 0 );	/* mov slot, reg */
		break;
	case VMJIT_IN_FLOAT:
		VM_JitOpMem( st, 0xf3, 0x0f11, val->v, &at, 0 );	/* movss slot, xmm */
		break;
	default:
		break;
	}
}

/* reg = a value; changes the flags */
static void VM_JitCopyValue( vmjitValues_t *v, int k, int reg ) {
	vmjitState_t *st = (vmjitState_t *)v;
	const vmjitValue_t *val = &st->v.value[k];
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
	case VMJIT_IN_FLOAT:
		VM_JitOpReg( st, 0x66, 0x0f7e, val->v, reg, 0 );	/* movd reg, xmm */
		break;
	default:
		VM_JitSlotPlace( &at, k );
		VM_JitOpMem( st, 0, 0x8b, reg, &at, 0 );		/* mov reg, slot */
		break;
	}
}

/* a value in a float register, which it returns, locked */
static int VM_JitXmm( vmjitState_t *st, int k ) {
	vmjitValue_t *val = &st->v.value[k];
	vmjitPlace_t at;
	int xmm;

	if ( val->kind == VMJIT_IN_FLOAT ) {
		st->v.floatLock |= 1 << val->v;
		return val->v;
	}
	xmm = VM_JitTakeFloat( &st->v );
	if ( val->kind == VMJIT_IN_SLOT ) {
		VM_JitSlotPlace( &at, k );
		VM_JitOpMem( st, 0xf3, 0x0f10, xmm, &at, 0 );		/* movss xmm, slot */
	} else if ( val->kind == VMJIT_IS_CONST && !val->v ) {
		VM_JitOpReg( st, 0, 0x0f57, xmm, xmm, 0 );		/* xorps xmm, xmm */
	} else {
		int reg = VM_JitReg( &st->v, k );

		VM_JitOpReg( st, 0x66, 0x0f6e, xmm, reg, 0 );		/* movd xmm, reg */
		st->v.regLock &= ~( 1 << reg );
	}
	VM_JitRelease( &st->v, k );
	VM_JitInFloat( &st->v, k, xmm );
	st->v.floatLock |= 1 << xmm;
	return xmm;
}

/* The place an address is, of bytes bytes there. In the frame of the function,
 * with the arguments that vmMain has as well, it is in the data; others have the
 * mask, which is done in the register the address is in. */
static void VM_JitPlace( vmjitState_t *st, int k, int bytes, vmjitPlace_t *at ) {
	const vmjitValue_t *val = &st->v.value[k];

	if ( val->kind == VMJIT_IS_CONST ) {
		at->kind = VMJIT_AT_CONST;
		at->v = val->v & st->mask;
	} else if ( val->kind == VMJIT_IS_LOCAL && val->v >= 0
			&& val->v <= st->frame + 8 + 4 * MAX_VMMAIN_ARGS - bytes ) {
		at->kind = VMJIT_AT_LOCAL;
		at->v = val->v;
	} else {
		at->kind = VMJIT_AT_REG;
		at->v = VM_JitReg( &st->v, k );
		VM_JitOpImm( st, VMJIT_AND, at->v, st->mask );
	}
}

/* The same for a block of n bytes, which has no mask: as VM_BlockCopy has it,
 * one that is not all in the data is an error. */
static void VM_JitBlockPlace( vmjitState_t *st, int k, int n, vmjitPlace_t *at ) {
	const vmjitValue_t *val = &st->v.value[k];

	if ( val->kind == VMJIT_IS_CONST && (unsigned)val->v < (unsigned)( st->mask + 1 - n ) ) {
		at->kind = VMJIT_AT_CONST;
		at->v = val->v;
	} else if ( val->kind == VMJIT_IS_LOCAL && val->v >= 0
			&& val->v < st->frame + 8 + 4 * MAX_VMMAIN_ARGS - n ) {
		at->kind = VMJIT_AT_LOCAL;
		at->v = val->v;
	} else {
		at->kind = VMJIT_AT_REG;
		at->v = VM_JitReg( &st->v, k );
		VM_JitOpImm( st, VMJIT_CMP, at->v, st->mask + 1 - n );
		VM_JitJump( st, VMJIT_JAE, VMJIT_TO_ERROR );
	}
}

/*
=================
Code generation
=================
*/

#if VMJIT_X64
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

/* ENTER starts with this, and no other instruction that is jumped to: a computed
 * call looks for it */
#define VMJIT_ENTER_CODE	"\x48\x83\xec\x08"	/* sub rsp, 8 */

/* How deep calls go, and how many there are, is for a function that calls others
 * to see to: one that does not is at most one deeper. */
static void VM_JitEnter( vmjitState_t *st, int n, qboolean calls ) {
	VMJIT_EMIT( st, VMJIT_ENTER_CODE );
	VMJIT_EMIT( st, "\x41\x81\xed" );		/* sub r13d, n */
	VM_JitInt( st, n );
	VMJIT_EMIT( st, "\x41\xf7\xc5" );		/* test r13d, ~mask */
	VM_JitInt( st, ~st->mask );
	VM_JitJump( st, VMJIT_JNE, VMJIT_TO_ERROR );
	if ( calls ) {
		VMJIT_EMIT( st, "\x48\x3b\x65\x28" );	/* cmp rsp, [rbp+40] */
		VM_JitJump( st, VMJIT_JB, VMJIT_TO_ERROR );
		VM_JitCountLoop( st );
	}
}

static void VM_JitLeave( vmjitState_t *st, int n ) {
	VMJIT_EMIT( st, "\x41\x81\xc5" );		/* add r13d, n */
	VM_JitInt( st, n );
	VMJIT_EMIT( st, "\x48\x83\xc4\x08\xc3" );	/* add rsp, 8; ret */
}

/* the interpreter's return position, at image[programStack] */
static void VM_JitSaveReturnPos( vmjitState_t *st, int retIntPc ) {
	VMJIT_EMIT( st, "\x43\xc7\x04\x2c" );		/* mov dword [r12+r13], retIntPc */
	VM_JitInt( st, retIntPc );
}

/* the callers have n more values on the operand stack, or less, of 256 */
static void VM_JitMoveSlots( vmjitState_t *st, int n ) {
	VMJIT_EMIT( st, "\x80\xc3" );			/* add bl, n */
	VM_JitByte( st, n & 0xff );
}

/* rcx = where instruction eax is */
static void VM_JitLookUp( vmjitState_t *st ) {
	VMJIT_EMIT( st, "\x49\x8b\x0c\xc7" );		/* mov rcx, [r15+rax*8] */
}

#else

/* int entry( vm_t *vm, byte *image, int programStack ), cdecl */
static void VM_JitPrologue( vmjitState_t *st ) {
	static const char load[3] = { (char)0x0d, (char)0x15, (char)0x1d };	/* ecx, edx, ebx */
	static const char slot[3] = { (char)0x8c, (char)0x94, (char)0x9c };
	void *run[3];
	int i;

	run[0] = &st->run->loops;
	run[1] = &st->run->limit;
	run[2] = &st->run->opStack;

	/* save what the VM code keeps in registers */
	VMJIT_EMIT( st, "\x53\x55\x56\x57" );		/* push ebx, ebp, esi, edi */
	VMJIT_EMIT( st, "\x81\xec" );			/* sub esp, FRAME */
	VM_JitInt( st, VMJIT_FRAME );
	/* a system call can lead here again: that has a frame of its own */
	for ( i = 0; i < 3; i++ ) {
		VM_JitByte( st, 0x8b );			/* mov reg, [run] */
		VM_JitAbs( st, &load[i], 1, run[i] );
		VM_JitByte( st, 0x89 );			/* mov [esp+n], reg */
		VM_JitByte( st, slot[i] );
		VM_JitByte( st, 0x24 );
		VM_JitInt( st, VMJIT_SAVED_RUN + i * 4 );
	}

	VMJIT_EMIT( st, "\x8b\x84\x24" );		/* mov eax, vm */
	VM_JitInt( st, VMJIT_FRAME + 20 );
	VMJIT_ABS( st, "\xa3", &st->run->vm );		/* mov [run->vm], eax */
	VMJIT_EMIT( st, "\x8b\xbc\x24" );		/* mov edi, image */
	VM_JitInt( st, VMJIT_FRAME + 24 );
	VMJIT_EMIT( st, "\x8b\xb4\x24" );		/* mov esi, programStack */
	VM_JitInt( st, VMJIT_FRAME + 28 );
	VMJIT_EMIT( st, "\x89\xe5" );			/* mov ebp, esp */
	VMJIT_ABS( st, "\x89\x2d", run[2] );		/* mov [run->opStack], ebp */
	VMJIT_EMIT( st, "\x8d\x84\x24" );		/* lea eax, [esp-CALLS] */
	VM_JitInt( st, -16 * VMJIT_CALL_DEPTH );
	VMJIT_ABS( st, "\xa3", run[1] );		/* mov [run->limit], eax */
	VMJIT_ABS( st, "\xc7\x05", run[0] );		/* mov dword [run->loops], limit */
	VM_JitInt( st, VM_LOOP_LIMIT );

	VMJIT_EMIT( st, "\xe8" );			/* call instruction 0 */
	VM_JitRel( st, 0 );

	for ( i = 0; i < 3; i++ ) {
		VM_JitByte( st, 0x8b );			/* mov reg, [esp+n] */
		VM_JitByte( st, slot[i] );
		VM_JitByte( st, 0x24 );
		VM_JitInt( st, VMJIT_SAVED_RUN + i * 4 );
		VM_JitByte( st, 0x89 );			/* mov [run], reg */
		VM_JitAbs( st, &load[i], 1, run[i] );
	}
	VMJIT_EMIT( st, "\x81\xc4" );			/* add esp, FRAME */
	VM_JitInt( st, VMJIT_FRAME );
	VMJIT_EMIT( st, "\x5f\x5e\x5d\x5b\xc3" );	/* pop edi, esi, ebp, ebx; ret */

	/* the system call whose number is in eax, and its result */
	st->syscallOfs = st->len;
	VMJIT_ABS( st, "\x83\x2d", run[0] );		/* sub dword [run->loops], SYSCALL */
	VM_JitByte( st, VM_LOOP_SYSCALL );
	VM_JitJump( st, VMJIT_JS, VMJIT_TO_ERROR );
	VMJIT_EMIT( st, "\x83\xec\x1c" );		/* sub esp, 28 */
	VMJIT_EMIT( st, "\x89\x44\x24\x08" );		/* mov [esp+8], eax */
	VMJIT_EMIT( st, "\x89\x74\x24\x04" );		/* mov [esp+4], esi */
	VMJIT_ABS( st, "\xa1", &st->run->vm );		/* mov eax, [run->vm] */
	VMJIT_EMIT( st, "\x89\x04\x24" );		/* mov [esp], eax */
	VM_JitCallHelper( st, (vmjitHelper_t)VM_JitSyscall );
	VMJIT_EMIT( st, "\x83\xc4\x1c\xc3" );		/* add esp, 28; ret */

	/* error: out of range jump or call; Com_Error does not return */
	st->errorOfs = st->len;
	VMJIT_EMIT( st, "\x83\xe4\xf0" );		/* and esp, -16 */
	VMJIT_EMIT( st, "\x83\xec\x10" );		/* sub esp, 16 */
	VMJIT_ABS( st, "\xa1", &st->run->vm );		/* mov eax, [run->vm] */
	VMJIT_EMIT( st, "\x89\x04\x24" );		/* mov [esp], eax */
	VM_JitCallHelper( st, (vmjitHelper_t)VM_JitError );
	VMJIT_EMIT( st, "\xcc" );			/* int3 */
}

static void VM_JitCountLoop( vmjitState_t *st ) {
	VMJIT_ABS( st, "\x83\x2d", &st->run->loops );	/* sub dword [run->loops], 1 */
	VM_JitByte( st, 1 );
	VM_JitJump( st, VMJIT_JS, VMJIT_TO_ERROR );
}

#define VMJIT_ENTER_CODE	"\x83\xec\x0c\x81"	/* sub esp, 12, and what a sub starts with */

static void VM_JitEnter( vmjitState_t *st, int n, qboolean calls ) {
	VMJIT_EMIT( st, VMJIT_ENTER_CODE "\xee" );	/* sub esp, 12; sub esi, n */
	VM_JitInt( st, n );
	VMJIT_EMIT( st, "\xf7\xc6" );			/* test esi, ~mask */
	VM_JitInt( st, ~st->mask );
	VM_JitJump( st, VMJIT_JNE, VMJIT_TO_ERROR );
	if ( calls ) {
		VMJIT_ABS( st, "\x3b\x25", &st->run->limit );	/* cmp esp, [run->limit] */
		VM_JitJump( st, VMJIT_JB, VMJIT_TO_ERROR );
		VM_JitCountLoop( st );
	}
}

static void VM_JitLeave( vmjitState_t *st, int n ) {
	VMJIT_EMIT( st, "\x81\xc6" );			/* add esi, n */
	VM_JitInt( st, n );
	VMJIT_EMIT( st, "\x83\xc4\x0c\xc3" );		/* add esp, 12; ret */
}

static void VM_JitSaveReturnPos( vmjitState_t *st, int retIntPc ) {
	VMJIT_EMIT( st, "\xc7\x04\x37" );		/* mov dword [edi+esi], retIntPc */
	VM_JitInt( st, retIntPc );
}

static void VM_JitMoveSlots( vmjitState_t *st, int n ) {
	VMJIT_EMIT( st, "\x8d\x95" );			/* lea edx, [ebp+n*4] */
	VM_JitInt( st, n * 4 );
	VMJIT_ABS( st, "\x2b\x15", &st->run->opStack );	/* sub edx, [run->opStack] */
	VMJIT_EMIT( st, "\x81\xe2\xfc\x03\x00\x00" );	/* and edx, 0x3fc */
	VMJIT_ABS( st, "\x03\x15", &st->run->opStack );	/* add edx, [run->opStack] */
	VMJIT_EMIT( st, "\x89\xd5" );			/* mov ebp, edx */
}

static void VM_JitLookUp( vmjitState_t *st ) {
	VMJIT_ABS( st, "\x8b\x0c\x85", st->table );	/* mov ecx, [eax*4+table] */
}
#endif

/* CALL. Its address is on top, or known: to is the function, or a system call
 * if it is below 0. */
static void VM_JitCall( vmjitState_t *st, qboolean known, int to, int retIntPc ) {
	int below = st->v.depth - 1, past = 0;

	if ( !known )
		VM_JitRegIs( &st->v, st->v.depth, VMJIT_EAX );
	VM_JitRelease( &st->v, st->v.depth );
	st->v.depth = below;
	VM_JitSpillAll( &st->v, below );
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
		VM_JitLookUp( st );
		VMJIT_EMIT( st, "\x81\x39" VMJIT_ENTER_CODE );	/* cmp dword [rcx], ENTER_CODE */
		VM_JitJump( st, VMJIT_JNE, VMJIT_TO_ERROR );
	} else if ( to < 0 ) {
		VM_JitSetReg( st, VMJIT_EAX, to );
		VMJIT_EMIT( st, "\xe8" );		/* call syscall */
		VM_JitRel( st, VMJIT_TO_SYSCALL );
	}
	if ( !known || to >= 0 ) {
		if ( below )
			VM_JitMoveSlots( st, below );
		if ( known ) {
			VMJIT_EMIT( st, "\xe8" );	/* call function */
			VM_JitRel( st, to );
		} else {
			VMJIT_EMIT( st, "\xff\xd1" );	/* call rcx */
		}
		if ( below )
			VM_JitMoveSlots( st, -below );
	}
	if ( !known )
		VM_JitHere( st, past );
	VM_JitInReg( &st->v, VM_JitNew( &st->v ), VMJIT_EAX );
}

/* the value on top is the address of what replaces it; fromByte: it is a byte
 * with a sign */
static void VM_JitLoad( vmjitState_t *st, int op, qboolean isFloat, qboolean fromByte ) {
	int k = st->v.depth, reg;
	vmjitPlace_t at;

	VM_JitPlace( st, k, op == OP_LOAD4 ? 4 : op == OP_LOAD2 ? 2 : 1, &at );
	if ( op == OP_LOAD4 && isFloat && !st->x87 ) {
		reg = VM_JitTakeFloat( &st->v );
		VM_JitOpMem( st, 0xf3, 0x0f10, reg, &at, 0 );	/* movss xmm, there */
		VM_JitRelease( &st->v, k );
		VM_JitInFloat( &st->v, k, reg );
		return;
	}
	reg = at.kind == VMJIT_AT_REG ? at.v : VM_JitTakeReg( &st->v );
	VM_JitOpMem( st, 0, op == OP_LOAD4 ? 0x8b : op == OP_LOAD2 ? 0x0fb7 : fromByte ? 0x0fbe : 0x0fb6,
		reg, &at, 0 );					/* mov, movzx or movsx reg, there */
	VM_JitRelease( &st->v, k );
	VM_JitInReg( &st->v, k, reg );
}

/* the value on top to a place */
static void VM_JitStore( vmjitState_t *st, int op, const vmjitPlace_t *at ) {
	const vmjitValue_t *val = &st->v.value[st->v.depth];

	if ( val->kind == VMJIT_IS_CONST ) {
		VM_JitOpMem( st, op == OP_STORE2 ? 0x66 : 0, op == OP_STORE1 ? 0xc6 : 0xc7, 0, at, 0 );
		if ( op == OP_STORE4 ) {
			VM_JitInt( st, val->v );
		} else {
			VM_JitByte( st, val->v & 0xff );
			if ( op == OP_STORE2 )
				VM_JitByte( st, ( val->v >> 8 ) & 0xff );
		}
	} else if ( val->kind == VMJIT_IN_FLOAT && op == OP_STORE4 ) {
		VM_JitOpMem( st, 0xf3, 0x0f11, val->v, at, 0 );
	} else {
		int reg = VM_JitReg( &st->v, st->v.depth );

		VM_JitOpMem( st, op == OP_STORE2 ? 0x66 : 0, op == OP_STORE1 ? 0x88 : 0x89, reg, at,
			op == OP_STORE1 );
	}
}

/* a register op the value k: opcode is for reg, reg/mem */
static void VM_JitOpValue( vmjitState_t *st, int opcode, int reg, int k ) {
	if ( st->v.value[k].kind == VMJIT_IN_SLOT ) {
		vmjitPlace_t at;

		VM_JitSlotPlace( &at, k );
		VM_JitOpMem( st, 0, opcode, reg, &at, 0 );
	} else {
		VM_JitOpReg( st, 0, opcode, reg, VM_JitReg( &st->v, k ), 0 );
	}
}

/* the two values on top, which one replaces: add, sub, and, or, xor, multiply */
static void VM_JitIntBinary( vmjitState_t *st, int op ) {
	int b = st->v.depth, a = b - 1, reg, c;
	vmjitValue_t *va = &st->v.value[a], *vb = &st->v.value[b];

	if ( VM_JitFold( &st->v, op ) )
		return;
	if ( va->kind == VMJIT_IS_CONST && op != OP_SUB ) {
		/* the other way round it is the same */
		c = va->v;
		reg = VM_JitReg( &st->v, b );
		VM_JitRelease( &st->v, b );
		VM_JitInReg( &st->v, a, reg );
		vb->kind = VMJIT_IS_CONST;
		vb->v = c;
	}
	reg = VM_JitReg( &st->v, a );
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
	VM_JitDrop( &st->v );
}

static void VM_JitShift( vmjitState_t *st, int op ) {
	int b = st->v.depth, a = b - 1, reg;
	int which = op == OP_LSH ? 4 : op == OP_RSHI ? 7 : 5;		/* shl, sar, shr */

	if ( VM_JitFold( &st->v, op ) )
		return;
	if ( st->v.value[b].kind == VMJIT_IS_CONST ) {
		int n = st->v.value[b].v & 31;

		reg = VM_JitReg( &st->v, a );
		if ( n ) {
			VM_JitOpReg( st, 0, 0xc1, which, reg, 0 );
			VM_JitByte( st, n );
		}
	} else {
		VM_JitRegIs( &st->v, b, VMJIT_ECX );
		reg = VM_JitReg( &st->v, a );
		VM_JitOpReg( st, 0, 0xd3, which, reg, 0 );		/* by cl */
	}
	VM_JitDrop( &st->v );
}

static void VM_JitDivide( vmjitState_t *st, int op ) {
	int b = st->v.depth, a = b - 1, c = 0;
	qboolean isSigned = op == OP_DIVI || op == OP_MODI ? qtrue : qfalse;
	qboolean rest = op == OP_MODI || op == OP_MODU ? qtrue : qfalse, plain = qfalse;

	if ( st->v.value[b].kind == VMJIT_IS_CONST ) {
		c = st->v.value[b].v;
		/* what has a case of its own below it is not */
		plain = c && ( !isSigned || c != -1 ) ? qtrue : qfalse;
		if ( !isSigned && c > 0 && !( c & ( c - 1 ) ) ) {
			int reg = VM_JitReg( &st->v, a ), n = 0;

			while ( c >> n != 1 )
				n++;
			if ( rest ) {
				VM_JitOpImm( st, VMJIT_AND, reg, c - 1 );
			} else if ( n ) {
				VM_JitOpReg( st, 0, 0xc1, 5, reg, 0 );	/* shr reg, n */
				VM_JitByte( st, n );
			}
			VM_JitDrop( &st->v );
			return;
		}
	}
	VM_JitRegIs( &st->v, b, VMJIT_ECX );
	VM_JitRegIs( &st->v, a, VMJIT_EAX );
	VM_JitClaimReg( &st->v, VMJIT_EDX );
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
	VM_JitDrop( &st->v );
}

/* the x87 with a value, which is in its slot then; op: 0xd9, 0 is fld and so on */
static void VM_JitX87( vmjitState_t *st, int opcode, int op, int k ) {
	vmjitPlace_t at;

	VM_JitSpill( &st->v, k );
	VM_JitSlotPlace( &at, k );
	VM_JitOpMem( st, 0, opcode, op, &at, 0 );
}

static void VM_JitFloatBinary( vmjitState_t *st, int opcode ) {
	int b = st->v.depth, a = b - 1, xa;

	if ( st->x87 ) {
		VM_JitX87( st, 0xd9, 0, a );			/* fld a */
		VM_JitX87( st, 0xd8, opcode == 0x0f58 ? 0 : opcode == 0x0f59 ? 1 : opcode == 0x0f5c ? 4 : 6, b );
		VM_JitX87( st, 0xd9, 3, a );			/* fstp a */
		VM_JitDrop( &st->v );
		return;
	}
	xa = VM_JitXmm( st, a );
	if ( st->v.value[b].kind == VMJIT_IN_SLOT ) {
		vmjitPlace_t at;

		VM_JitSlotPlace( &at, b );
		VM_JitOpMem( st, 0xf3, opcode, xa, &at, 0 );
	} else {
		VM_JitOpReg( st, 0xf3, opcode, xa, VM_JitXmm( st, b ), 0 );
	}
	VM_JitDrop( &st->v );
}

/* a compare of the two values on top, then a branch */
static void VM_JitCompare( vmjitState_t *st, int op, int target ) {
	static const byte jcc[10] = { VMJIT_JE, VMJIT_JNE, VMJIT_JL, VMJIT_JLE, VMJIT_JG, VMJIT_JGE,
		VMJIT_JB, VMJIT_JBE, VMJIT_JA, VMJIT_JAE };
	int b = st->v.depth, a = b - 1;

	if ( op >= OP_EQF ) {
		const qboolean swapped = op == OP_LTF || op == OP_LEF ? qtrue : qfalse;
		int cond = 0, past = 0;

		/* as C compares floats: false when either is NaN, except !=. Flags as
		 * of an unsigned compare of a and b, or if swapped b and a. */
		if ( st->x87 ) {
			VM_JitX87( st, 0xd9, 0, swapped ? a : b );
			VM_JitX87( st, 0xd9, 0, swapped ? b : a );
			VMJIT_EMIT( st, "\xdf\xe9\xdd\xd8" );		/* fucomip st0, st1; fstp st0 */
		} else {
			int xa = VM_JitXmm( st, a ), xb = VM_JitXmm( st, b );

			VM_JitOpReg( st, 0, 0x0f2e, swapped ? xb : xa, swapped ? xa : xb, 0 );	/* ucomiss */
		}
		VM_JitDrop( &st->v );
		VM_JitDrop( &st->v );
		VM_JitSpillAll( &st->v, st->v.depth );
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
		int reg = VM_JitReg( &st->v, a );

		if ( st->v.value[b].kind == VMJIT_IS_CONST ) {
			if ( st->v.value[b].v )
				VM_JitOpImm( st, VMJIT_CMP, reg, st->v.value[b].v );
			else
				VM_JitOpReg( st, 0, 0x85, reg, reg, 0 );	/* test reg, reg */
		} else {
			VM_JitOpValue( st, 0x3b, reg, b );
		}
	}
	VM_JitDrop( &st->v );
	VM_JitDrop( &st->v );
	VM_JitSpillAll( &st->v, st->v.depth );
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
	if ( VMJIT_X64 )
		VM_JitByte( st, 0x41 | ( at->v & 8 ? 2 : 0 ) );
	VM_JitByte( st, opcode >> 8 );
	VM_JitByte( st, opcode & 0xff );
	VM_JitByte( st, 0x44 | ( xmm << 3 ) );				/* [r12+reg+ofs], [edi+reg+ofs] */
	VM_JitByte( st, ( VMJIT_X64 ? 4 : 7 ) | ( ( at->v & 7 ) << 3 ) );
	VM_JitByte( st, ofs );
}

/* the bytes at the address on top to the one under it */
static void VM_JitCopy( vmjitState_t *st, int n ) {
	int src = st->v.depth, dest = src - 1;
	vmjitPlace_t from, to;

	if ( n > 0 && n <= VMJIT_NUM_XMMS * 16 && !( n & 3 ) && n <= st->mask && !st->x87 ) {
		/* all of it into registers, then out of them, so that the two may
		 * overlap */
		int pass, xmm;

		VM_JitSpillAll( &st->v, dest - 1 );
		for ( xmm = 0; xmm < VMJIT_NUM_XMMS; xmm++ )
			if ( st->v.floatHas[xmm] )
				VM_JitSpill( &st->v, st->v.floatHas[xmm] );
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
		VM_JitSpillAll( &st->v, src );
		VM_JitSlotPlace( &to, dest );
		VM_JitSlotPlace( &from, src );
#if VMJIT_WIN64
		VM_JitOpMem( st, 0, 0x8b, 1, &to, 0 );		/* mov ecx, dest */
		VM_JitOpMem( st, 0, 0x8b, 2, &from, 0 );	/* mov edx, src */
		VM_JitSetReg( st, 8, n );
		VMJIT_EMIT( st, "\x48\x83\xec\x20" );		/* sub rsp, 32 */
#elif !VMJIT_X64
		VM_JitOpMem( st, 0, 0x8b, 0, &to, 0 );		/* mov eax, dest */
		VMJIT_EMIT( st, "\x89\x04\x24" );		/* mov [esp], eax */
		VM_JitOpMem( st, 0, 0x8b, 0, &from, 0 );	/* mov eax, src */
		VMJIT_EMIT( st, "\x89\x44\x24\x04" );		/* mov [esp+4], eax */
		VMJIT_EMIT( st, "\xc7\x44\x24\x08" );		/* mov dword [esp+8], n */
		VM_JitInt( st, n );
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
	vmjitPlace_t at;

	st->v.regLock = st->v.floatLock = 0;
	if ( in->op != OP_JUMP && VM_JitLoops( ins, i ) )
		VM_JitCountLoop( st );

	switch ( in->op ) {
	case OP_ENTER:
		st->frame = in->operand;
		VM_JitEnter( st, in->operand, info[i].flags & VMJIT_CALLS ? qtrue : qfalse );
		break;
	case OP_LEAVE:
		if ( st->v.value[1].kind == VMJIT_IN_REG && st->v.value[1].v == VMJIT_EAX )
			;
		else
			VM_JitCopyValue( &st->v, 1, VMJIT_EAX );
		VM_JitDrop( &st->v );
		VM_JitLeave( st, in->operand );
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
				VM_JitCountLoop( st );
			if ( in->operand != i + 2 )
				VM_JitJump( st, 0, in->operand );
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
		VM_JitPlace( st, st->v.depth - 1, in->op == OP_STORE4 ? 4 : in->op == OP_STORE2 ? 2 : 1, &at );
		VM_JitStore( st, in->op, &at );
		VM_JitDrop( &st->v );
		VM_JitDrop( &st->v );
		break;
	case OP_ARG:
		/* the address as a value on top, to have it like any other */
		if ( in->operand <= st->frame + 4 + 4 * MAX_VMMAIN_ARGS ) {
			at.kind = VMJIT_AT_LOCAL;
			at.v = in->operand;
		} else {
			reg = VM_JitTakeReg( &st->v );
			st->v.regLock |= 1 << reg;
			VM_JitLocal( st, reg, in->operand );
			VM_JitOpImm( st, VMJIT_AND, reg, st->mask );
			at.kind = VMJIT_AT_REG;
			at.v = reg;
		}
		VM_JitStore( st, OP_STORE4, &at );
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
		VM_JitRegIs( &st->v, st->v.depth, VMJIT_EAX );
		VM_JitClaimReg( &st->v, VMJIT_ECX );
		VM_JitDrop( &st->v );
		VM_JitSpillAll( &st->v, st->v.depth );
		if ( VM_JitLoops( ins, i ) )
			VM_JitCountLoop( st );
		/* to where it is an instruction of this function, after its ENTER */
		VMJIT_EMIT( st, "\x8d\x88" );			/* lea ecx, [rax-first] */
		VM_JitInt( st, -( st->first + 1 ) );
		VMJIT_EMIT( st, "\x81\xf9" );			/* cmp ecx, their number */
		VM_JitInt( st, st->end - ( st->first + 1 ) );
		VM_JitJump( st, VMJIT_JAE, VMJIT_TO_ERROR );
		VM_JitLookUp( st );
		VMJIT_EMIT( st, "\xff\xe1" );			/* jmp rcx */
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
		VM_JitOpReg( st, 0, 0xf7, 3, VM_JitReg( &st->v, st->v.depth ), 0 );	/* neg reg */
		result = qtrue;
		break;
	case OP_BCOM:
		VM_JitOpReg( st, 0, 0xf7, 2, VM_JitReg( &st->v, st->v.depth ), 0 );	/* not reg */
		result = qtrue;
		break;
	case OP_SEX8:
		reg = VM_JitReg( &st->v, st->v.depth );
		VM_JitOpReg( st, 0, 0x0fbe, reg, reg, 1 );			/* movsx reg, its byte */
		result = qtrue;
		break;
	case OP_SEX16:
		reg = VM_JitReg( &st->v, st->v.depth );
		VM_JitOpReg( st, 0, 0x0fbf, reg, reg, 0 );			/* movsx reg, its word */
		result = qtrue;
		break;

	case OP_ADDF: VM_JitFloatBinary( st, 0x0f58 ); result = qtrue; break;
	case OP_SUBF: VM_JitFloatBinary( st, 0x0f5c ); result = qtrue; break;
	case OP_MULF: VM_JitFloatBinary( st, 0x0f59 ); result = qtrue; break;
	case OP_DIVF: VM_JitFloatBinary( st, 0x0f5e ); result = qtrue; break;
	case OP_NEGF:
		VM_JitOpImm( st, VMJIT_XOR, VM_JitReg( &st->v, st->v.depth ), (int)0x80000000 );
		result = qtrue;
		break;
	case OP_CVIF:
		k = st->v.depth;
		if ( st->x87 ) {
			VM_JitX87( st, 0xdb, 0, k );			/* fild */
			VM_JitX87( st, 0xd9, 3, k );			/* fstp */
			result = qtrue;
			break;
		}
		reg = VM_JitReg( &st->v, k );
		to = VM_JitTakeFloat( &st->v );
		VM_JitOpReg( st, 0, 0x0f57, to, to, 0 );			/* xorps xmm, xmm */
		VM_JitOpReg( st, 0xf3, 0x0f2a, to, reg, 0 );			/* cvtsi2ss xmm, reg */
		VM_JitRelease( &st->v, k );
		VM_JitInFloat( &st->v, k, to );
		result = qtrue;
		break;
	case OP_CVFI:
		/* a cast: towards zero, keep the low 32 bits of a long */
		k = st->v.depth;
		if ( st->x87 ) {
			/* it rounds the way its control word says */
			VM_JitX87( st, 0xd9, 0, k );			/* fld */
			VM_JitClaimReg( &st->v, VMJIT_EAX );
			VMJIT_EMIT( st, "\xd9\x3c\x24" );		/* fnstcw [esp] */
			VMJIT_EMIT( st, "\x0f\xb7\x04\x24" );	/* movzx eax, word [esp] */
			VMJIT_EMIT( st, "\x80\xcc\x0c" );		/* or ah, 0x0c: truncate */
			VMJIT_EMIT( st, "\x89\x44\x24\x04" );	/* mov [esp+4], eax */
			VMJIT_EMIT( st, "\xd9\x6c\x24\x04" );	/* fldcw [esp+4] */
			VM_JitX87( st, 0xdb, 3, k );			/* fistp */
			VMJIT_EMIT( st, "\xd9\x2c\x24" );		/* fldcw [esp] */
			result = qtrue;
			break;
		}
		to = VM_JitXmm( st, k );
		reg = VM_JitTakeReg( &st->v );
#if VMJIT_WIN64 || !VMJIT_X64
		VM_JitOpReg( st, 0xf3, 0x0f2c, reg, to, 0 );			/* cvttss2si reg, xmm */
#else
		VM_JitByte( st, 0xf3 );
		VM_JitByte( st, reg & 8 ? 0x4c : 0x48 );
		VM_JitByte( st, 0x0f );
		VM_JitByte( st, 0x2c );
		VM_JitByte( st, 0xc0 | ( ( reg & 7 ) << 3 ) | to );
#endif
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

static void VM_JitDestroy( vm_t *self ) {
	vmjitHeader_t *hdr = (vmjitHeader_t *)self->codeBase;
	vmjitExec_t mem;

	if ( !hdr )
		return;
#if VMJIT_WIN64
	if ( hdr->func )
		RtlDeleteFunctionTable( hdr->func );
#endif
#if !VMJIT_X64
	free( hdr->run );
#endif
	mem = hdr->mem;
	VM_JitFreeExec( &mem );
	self->codeBase = NULL;
}

#if !VMJIT_X64
static qboolean VM_JitHasSSE2( void ) {
#if defined( VMJIT_SSE2 )
	return VMJIT_SSE2 ? qtrue : qfalse;
#elif defined( _MSC_VER )
	int regs[4];

	__cpuid( regs, 0 );
	if ( regs[0] < 1 )
		return qfalse;
	__cpuid( regs, 1 );
	return regs[3] & ( 1 << 26 ) ? qtrue : qfalse;
#else
	unsigned a, b, c, d;

	return __get_cpuid( 1, &a, &b, &c, &d ) && ( d & ( 1u << 26 ) ) ? qtrue : qfalse;
#endif
}
#endif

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

#if !VMJIT_X64
	st.run = (vmjitRun_t *)malloc( sizeof( *st.run ) );
	if ( !st.run )
		goto fail;
	memset( st.run, 0, sizeof( *st.run ) );
	st.table = vm->instructionPointers;
	st.x87 = VM_JitHasSSE2() ? qfalse : qtrue;
#endif
	st.mask = vm->dataMask;
	st.v.regs = VMJIT_VALUE_REGS;
	st.v.floats = VMJIT_VALUE_XMMS;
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
#if !VMJIT_X64
	((vmjitHeader_t *)mem.write)->run = st.run;
#endif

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
	Com_Printf( "VM %s: compiled %d instructions to %d bytes of %s\n", vm->name, count, st.len,
		VMJIT_X64 ? "x86-64" : st.x87 ? "x86, x87 floats" : "x86" );

	free( st.buf );
	free( st.insOfs );
	free( st.patches );
	free( ins );
	free( target );
	free( info );
	return;

fail:
	Com_Printf( "VM %s: cannot compile, using the interpreter\n", vm->name );
#if !VMJIT_X64
	free( st.run );
#endif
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
