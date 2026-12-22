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

/* x86-64 compiler for QVM bytecode.
 *
 * Each QVM instruction becomes a short run of native code that does exactly
 * what vm_interpreted.c does with it: the same 256-entry operand stack,
 * wrapping the same way; every load and store masked with dataMask; integer
 * arithmetic that wraps, division by zero giving 0, shift counts mod 32;
 * single-precision SSE floats, with no fused multiply-add; float to int as
 * lrintf. CALL writes the same return position into the VM's stack frame as
 * the interpreter does, so the VM's memory stays the same as the
 * interpreter's, call for call.
 *
 * The native stack pointer does not move while VM code runs. Calls between
 * VM functions keep their native return addresses on a small return stack of
 * their own in the entry frame, and helpers are called with the frame's
 * shadow space. So one unwind descriptor covers all the generated code, which
 * Windows needs to unwind through it when the engine drops out with
 * Com_Error from a system call.
 *
 * Registers while VM code runs:
 *   rbx  operand stack index, 0-255 (only bl changes)
 *   r14  operand stack base
 *   r12  VM data image
 *   r13d VM program stack
 *   rbp  return stack top
 *   r15  vm->instructionPointers: native address of each instruction
 *
 * Code is generated once, when the VM is loaded, into a heap buffer, then
 * copied into memory that is made read-and-execute only. If any of that
 * fails, VM_Compile clears vm->compiled and the VM is interpreted. */

#include "vm_local.h"

#ifndef NO_VM_COMPILED

#include <stdlib.h>
#include <string.h>
#include <stddef.h>

#ifdef _WIN32
#include <windows.h>
#else
#include <sys/mman.h>
#endif

/* the entry frame, above the saved registers */
#define VMJIT_SHADOW		32		/* helpers' home space on Windows */
#define VMJIT_VM_SLOT		32		/* the vm_t */
#define VMJIT_RSLIMIT_SLOT	40		/* end of the return stack */
#define VMJIT_OPSTACK		48		/* 256 ints */
#define VMJIT_RSTACK		( VMJIT_OPSTACK + 256 * 4 )
#define VMJIT_RSTACK_DEPTH	1024
#define VMJIT_FRAME_END		( VMJIT_RSTACK + VMJIT_RSTACK_DEPTH * 8 )
/* rsp is 16-aligned in VM code: the return address and the saved registers
 * leave it at 8 mod 16, which the frame size makes up */
#define VMJIT_FRAME		( ( VMJIT_FRAME_END + 15 ) / 16 * 16 + 8 )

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
#define VMJIT_TO_EXIT		-2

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

	qboolean	topCached;	/* eax holds the top slot's value */
	qboolean	secCached;	/* ecx holds the one under it */

	int		errorOfs;
	int		exitOfs;
	int		prologEnd[9];	/* Windows unwind: where each prologue step ends */
} vmjitState_t;

typedef struct {
	int		op;
	int		operand;
	int		intPc;		/* the interpreter's code position of it */
} vmjitIns_t;

/* what VM_JitDestroy needs: at the start of the executable buffer */
typedef struct {
	size_t		size;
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

/* operand stack slots: TOP is [r14+rbx*4], SEC the one under it */
#define VMJIT_TOP	"\x04\x9e"
#define VMJIT_SEC	"\x44\x9e\xfc"

static void VM_JitLoadTop( vmjitState_t *st )	{ VMJIT_EMIT( st, "\x41\x8b" VMJIT_TOP ); }	/* mov eax, TOP */
static void VM_JitStoreTop( vmjitState_t *st )	{ VMJIT_EMIT( st, "\x41\x89" VMJIT_TOP ); }	/* mov TOP, eax */
static void VM_JitLoadSecEcx( vmjitState_t *st ){ VMJIT_EMIT( st, "\x41\x8b\x4c\x9e\xfc" ); }	/* mov ecx, SEC */
static void VM_JitInc( vmjitState_t *st )	{ VMJIT_EMIT( st, "\xfe\xc3" ); }		/* inc bl */
static void VM_JitDec( vmjitState_t *st )	{ VMJIT_EMIT( st, "\xfe\xcb" ); }		/* dec bl */
static void VM_JitDec2( vmjitState_t *st )	{ VMJIT_EMIT( st, "\x80\xeb\x02" ); }		/* sub bl, 2 */

static void VM_JitMaskEax( vmjitState_t *st, int mask ) {
	VMJIT_EMIT( st, "\x25" );			/* and eax, mask */
	VM_JitInt( st, mask );
}

static void VM_JitMaskEcx( vmjitState_t *st, int mask ) {
	VMJIT_EMIT( st, "\x81\xe1" );			/* and ecx, mask */
	VM_JitInt( st, mask );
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

/* first argument register = the vm_t */
static void VM_JitArgVm( vmjitState_t *st ) {
#if VMJIT_WIN64
	VMJIT_EMIT( st, "\x48\x8b\x4c\x24\x20" );	/* mov rcx, [rsp+32] */
#else
	VMJIT_EMIT( st, "\x48\x8b\x7c\x24\x20" );	/* mov rdi, [rsp+32] */
#endif
}

/*
=================
Helpers called from generated code
=================
*/

/* A system call, as OP_CALL to a negative address in the interpreter does it
 * once it has saved the return position at image[programStack]. */
static int VM_JitSyscall( vm_t *vm, int programStack, int target ) {
	byte *image = vm->dataBase;
	intptr_t args[MAX_VMSYSCALL_ARGS];
	int *imagePtr;
	int i;

	vm->programStack = programStack - 4;
	*(int *)&image[programStack + 4] = -1 - target;

	imagePtr = (int *)&image[programStack];
	for ( i = 0; i < MAX_VMSYSCALL_ARGS; i++ )
		args[i] = *( ++imagePtr );
	return (int)vm->systemCall( args );
}

static void VM_JitBlockCopy( int dest, int src, int n ) {
	VM_BlockCopy( (unsigned)dest, (unsigned)src, (size_t)(unsigned)n );
}

static void VM_JitError( vm_t *vm ) {
	Com_Error( ERR_DROP, "VM %s: jump, call or return out of range", vm->name );
}

/*
=================
Decoding
=================
*/

static qboolean VM_JitDecode( vmHeader_t *header, vmjitIns_t *ins ) {
	const byte *code = (const byte *)header + header->codeOffset;
	int count = header->instructionCount;
	int bytePc = 0, intPc = 0, i;

	for ( i = 0; i < count; i++ ) {
		int op;

		if ( bytePc >= header->codeLength )
			return qfalse;
		op = code[bytePc++];
		ins[i].op = op;
		ins[i].operand = 0;
		ins[i].intPc = intPc++;

		switch ( op ) {
		case OP_ENTER: case OP_CONST: case OP_LOCAL: case OP_LEAVE:
		case OP_EQ: case OP_NE: case OP_LTI: case OP_LEI: case OP_GTI: case OP_GEI:
		case OP_LTU: case OP_LEU: case OP_GTU: case OP_GEU:
		case OP_EQF: case OP_NEF: case OP_LTF: case OP_LEF: case OP_GTF: case OP_GEF:
		case OP_BLOCK_COPY:
			if ( bytePc + 4 > header->codeLength )
				return qfalse;
			ins[i].operand = (int)( (unsigned)code[bytePc] | ( (unsigned)code[bytePc + 1] << 8 )
				| ( (unsigned)code[bytePc + 2] << 16 ) | ( (unsigned)code[bytePc + 3] << 24 ) );
			bytePc += 4;
			intPc++;
			break;
		case OP_ARG:
			if ( bytePc >= header->codeLength )
				return qfalse;
			ins[i].operand = code[bytePc++];
			intPc++;
			break;
		default:
			break;
		}

		/* as VM_PrepareInterpreter: a branch goes to an instruction, or to
		 * the end */
		if ( op >= OP_EQ && op <= OP_GEF && ( ins[i].operand < 0 || ins[i].operand > count ) )
			return qfalse;
	}
	return qtrue;
}

/*
=================
Code generation
=================
*/

static void VM_JitPrologue( vmjitState_t *st, vm_t *vm ) {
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

	/* arguments: the vm_t, the data image, the program stack */
#if VMJIT_WIN64
	VMJIT_EMIT( st, "\x48\x89\x4c\x24\x20" );	/* mov [rsp+32], rcx */
	VMJIT_EMIT( st, "\x49\x89\xd4" );		/* mov r12, rdx */
	VMJIT_EMIT( st, "\x45\x89\xc5" );		/* mov r13d, r8d */
	VMJIT_EMIT( st, "\x4c\x8b\xb9" );		/* mov r15, [rcx+instructionPointers] */
#else
	VMJIT_EMIT( st, "\x48\x89\x7c\x24\x20" );	/* mov [rsp+32], rdi */
	VMJIT_EMIT( st, "\x49\x89\xf4" );		/* mov r12, rsi */
	VMJIT_EMIT( st, "\x41\x89\xd5" );		/* mov r13d, edx */
	VMJIT_EMIT( st, "\x4c\x8b\xbf" );		/* mov r15, [rdi+instructionPointers] */
#endif
	VM_JitInt( st, (int)offsetof( vm_t, instructionPointers ) );

	VMJIT_EMIT( st, "\x4c\x8d\x74\x24" );		/* lea r14, [rsp+OPSTACK] */
	VM_JitByte( st, VMJIT_OPSTACK );
	VMJIT_EMIT( st, "\x48\x8d\xac\x24" );		/* lea rbp, [rsp+RSTACK] */
	VM_JitInt( st, VMJIT_RSTACK );
	VMJIT_EMIT( st, "\x48\x8d\x84\x24" );		/* lea rax, [rsp+RSTACK end - 8] */
	VM_JitInt( st, VMJIT_FRAME_END - 8 );
	VMJIT_EMIT( st, "\x48\x89\x44\x24\x28" );	/* mov [rsp+40], rax */
	VMJIT_EMIT( st, "\x31\xdb" );			/* xor ebx, ebx */
	VMJIT_EMIT( st, "\x41\xc7\x06" );		/* mov dword [r14], 0xdeadbeef */
	VM_JitInt( st, (int)0xdeadbeef );

	/* vmMain returns to the exit stub */
	VMJIT_EMIT( st, "\x48\x8d\x05" );		/* lea rax, [rip+exit] */
	VM_JitRel( st, VMJIT_TO_EXIT );
	VMJIT_EMIT( st, "\x48\x89\x45\x00" );		/* mov [rbp], rax */
	VMJIT_EMIT( st, "\x48\x83\xc5\x08" );		/* add rbp, 8 */
	VMJIT_EMIT( st, "\xe9" );			/* jmp instruction 0 */
	VM_JitRel( st, 0 );

	/* exit: vmMain's LEAVE lands here with its result on the stack */
	st->exitOfs = st->len;
	VMJIT_EMIT( st, "\x80\xfb\x01" );		/* cmp bl, 1 */
	VMJIT_EMIT( st, "\x0f\x85" );			/* jne error */
	VM_JitRel( st, VMJIT_TO_ERROR );
	VM_JitLoadTop( st );
	VMJIT_EMIT( st, "\x48\x81\xc4" );		/* add rsp, FRAME */
	VM_JitInt( st, VMJIT_FRAME );
	VMJIT_EMIT( st, "\x41\x5f\x41\x5e\x41\x5d\x41\x5c" );	/* pop r15, r14, r13, r12 */
#if VMJIT_WIN64
	VMJIT_EMIT( st, "\x5f\x5e" );			/* pop rdi, rsi */
#endif
	VMJIT_EMIT( st, "\x5d\x5b\xc3" );		/* pop rbp, rbx; ret */

	/* error: out of range jump, call or return; Com_Error does not return */
	st->errorOfs = st->len;
	VM_JitArgVm( st );
	VM_JitCallHelper( st, (vmjitHelper_t)VM_JitError );
	VMJIT_EMIT( st, "\xcc" );			/* int3 */
	(void)vm;
}

/* save the interpreter's return position, push the native one */
static void VM_JitCallSetup( vmjitState_t *st, int retIntPc, int retIns ) {
	VMJIT_EMIT( st, "\x43\xc7\x04\x2c" );		/* mov dword [r12+r13], retIntPc */
	VM_JitInt( st, retIntPc );
	VMJIT_EMIT( st, "\x48\x3b\x6c\x24\x28" );	/* cmp rbp, [rsp+40] */
	VMJIT_EMIT( st, "\x0f\x83" );			/* jae error */
	VM_JitRel( st, VMJIT_TO_ERROR );
	VMJIT_EMIT( st, "\x48\x8d\x0d" );		/* lea rcx, [rip+return] */
	VM_JitRel( st, retIns );
	VMJIT_EMIT( st, "\x48\x89\x4d\x00" );		/* mov [rbp], rcx */
	VMJIT_EMIT( st, "\x48\x83\xc5\x08" );		/* add rbp, 8 */
}

/*
Register cache. Every value the code pushes is written to its operand stack
slot, as the interpreter writes it, so the slots always hold what they would
there. Between instructions, eax may also hold the top slot's value and ecx
the one under it; the next instruction then reads the registers instead of
waiting for the memory it was just written to. Code that is jumped to starts
with nothing cached.
*/

/* eax = TOP */
static void VM_JitTop( vmjitState_t *st ) {
	if ( !st->topCached ) {
		VM_JitLoadTop( st );
		st->topCached = qtrue;
	}
}

/* ecx = SEC */
static void VM_JitSec( vmjitState_t *st ) {
	if ( !st->secCached ) {
		VM_JitLoadSecEcx( st );
		st->secCached = qtrue;
	}
}

/* before a push: what is on top now goes under it */
static void VM_JitPushing( vmjitState_t *st ) {
	if ( st->topCached )
		VMJIT_EMIT( st, "\x89\xc1" );		/* mov ecx, eax */
	st->secCached = st->topCached;
	VM_JitInc( st );
}

/* eax is the new top: write it to its slot */
static void VM_JitPushed( vmjitState_t *st ) {
	VM_JitStoreTop( st );
	st->topCached = qtrue;
}

/* after one slot is popped: the one under it is on top */
static void VM_JitPopped( vmjitState_t *st ) {
	if ( st->secCached )
		VMJIT_EMIT( st, "\x89\xc8" );		/* mov eax, ecx */
	st->topCached = st->secCached;
	st->secCached = qfalse;
}

static void VM_JitForget( vmjitState_t *st ) {
	st->topCached = st->secCached = qfalse;
}

/* the system call whose number is in eax; its result goes on the stack */
static void VM_JitSyscallFromEax( vmjitState_t *st ) {
#if VMJIT_WIN64
	VMJIT_EMIT( st, "\x41\x89\xc0" );		/* mov r8d, eax */
	VMJIT_EMIT( st, "\x44\x89\xea" );		/* mov edx, r13d */
#else
	VMJIT_EMIT( st, "\x89\xc2" );			/* mov edx, eax */
	VMJIT_EMIT( st, "\x44\x89\xee" );		/* mov esi, r13d */
#endif
	VM_JitArgVm( st );
	VM_JitCallHelper( st, (vmjitHelper_t)VM_JitSyscall );
	VM_JitInc( st );
	VM_JitForget( st );
	VM_JitPushed( st );
}

static void VM_JitBranch( vmjitState_t *st, const char *jcc, int target ) {
	VM_JitBytes( st, jcc, 2 );
	VM_JitRel( st, target );
}

/* ecx = SEC, eax = TOP, both popped */
static void VM_JitCompareOperands( vmjitState_t *st ) {
	VM_JitTop( st );
	VM_JitSec( st );
	VM_JitDec2( st );
	VM_JitForget( st );
}

static void VM_JitIntCompare( vmjitState_t *st, const char *jcc, int target ) {
	VM_JitCompareOperands( st );
	VMJIT_EMIT( st, "\x39\xc1" );			/* cmp ecx, eax */
	VM_JitBranch( st, jcc, target );
}

/* xmm0 = SEC, xmm1 = TOP, both popped */
static void VM_JitFloatOperands( vmjitState_t *st ) {
	VM_JitCompareOperands( st );
	VMJIT_EMIT( st, "\x66\x0f\x6e\xc1" );		/* movd xmm0, ecx */
	VMJIT_EMIT( st, "\x66\x0f\x6e\xc8" );		/* movd xmm1, eax */
}

/* eax = SEC op TOP, which replaces both */
static void VM_JitIntBinary( vmjitState_t *st, const char *op, int oplen ) {
	VM_JitTop( st );
	VM_JitSec( st );
	VM_JitBytes( st, op, oplen );
	VM_JitDec( st );
	st->secCached = qfalse;
	VM_JitPushed( st );
}

static void VM_JitFloatBinary( vmjitState_t *st, int op ) {
	VM_JitTop( st );
	VM_JitSec( st );
	VMJIT_EMIT( st, "\x66\x0f\x6e\xc1" );		/* movd xmm0, ecx */
	VMJIT_EMIT( st, "\x66\x0f\x6e\xc8" );		/* movd xmm1, eax */
	VMJIT_EMIT( st, "\xf3\x0f" );			/* op xmm0, xmm1 */
	VM_JitByte( st, op );
	VM_JitByte( st, 0xc1 );
	VMJIT_EMIT( st, "\x66\x0f\x7e\xc0" );		/* movd eax, xmm0 */
	VM_JitDec( st );
	st->secCached = qfalse;
	VM_JitPushed( st );
}

/* eax = dividend (SEC), ecx = divisor (TOP) */
static void VM_JitDivOperands( vmjitState_t *st ) {
	VM_JitTop( st );
	VM_JitSec( st );
	VMJIT_EMIT( st, "\x91" );			/* xchg eax, ecx */
	VM_JitDec( st );
	st->secCached = qfalse;
}

/* eax = the address it held, masked; then the value there */
static void VM_JitLoad( vmjitState_t *st, int mask, const char *load, int loadlen ) {
	VM_JitTop( st );
	VM_JitMaskEax( st, mask );
	VM_JitBytes( st, load, loadlen );
	VM_JitPushed( st );
}

/* the value c above the top, as a CONST that an instruction then popped
 * leaves it */
static void VM_JitLeaveAbove( vmjitState_t *st, int c ) {
	VMJIT_EMIT( st, "\x41\xc7\x44\x9e\x04" );	/* mov [r14+rbx*4+4], c */
	VM_JitInt( st, c );
}

/* An instruction and the next as one, where nothing jumps to the next.
 * Returns how many instructions it did: 2, or 0 for none. Each leaves the
 * operand stack, above its top too, as the two would. */
static int VM_JitPair( vmjitState_t *st, vm_t *vm, const vmjitIns_t *ins, const byte *target, int i ) {
	const vmjitIns_t *in = &ins[i], *next = &ins[i + 1];
	int mask = vm->dataMask;
	int c = in->operand;

	if ( i + 1 >= st->count || target[i + 1] )
		return 0;

	if ( in->op == OP_LOCAL && ( next->op == OP_LOAD4 || next->op == OP_LOAD2 || next->op == OP_LOAD1 ) ) {
		/* a local's value: the address is overwritten by it */
		VM_JitPushing( st );
		VMJIT_EMIT( st, "\x41\x8d\x85" );		/* lea eax, [r13+n] */
		VM_JitInt( st, c );
		VM_JitMaskEax( st, mask );
		if ( next->op == OP_LOAD4 )
			VMJIT_EMIT( st, "\x41\x8b\x04\x04" );	/* mov eax, [r12+rax] */
		else if ( next->op == OP_LOAD2 )
			VMJIT_EMIT( st, "\x41\x0f\xb7\x04\x04" );	/* movzx eax, word [r12+rax] */
		else
			VMJIT_EMIT( st, "\x41\x0f\xb6\x04\x04" );	/* movzx eax, byte [r12+rax] */
		VM_JitPushed( st );
		return 2;
	}

	if ( in->op != OP_CONST )
		return 0;

	if ( next->op == OP_LOAD4 || next->op == OP_LOAD2 || next->op == OP_LOAD1 ) {
		/* a global's value, at an address known now */
		VM_JitPushing( st );
		if ( next->op == OP_LOAD4 )
			VMJIT_EMIT( st, "\x41\x8b\x84\x24" );	/* mov eax, [r12+disp32] */
		else if ( next->op == OP_LOAD2 )
			VMJIT_EMIT( st, "\x41\x0f\xb7\x84\x24" );	/* movzx eax, word [r12+disp32] */
		else
			VMJIT_EMIT( st, "\x41\x0f\xb6\x84\x24" );	/* movzx eax, byte [r12+disp32] */
		VM_JitInt( st, c & mask );
		VM_JitPushed( st );
		return 2;
	}

	/* TOP op c: what is under TOP stays as it was */
	switch ( next->op ) {
	case OP_ADD: case OP_SUB: case OP_BAND: case OP_BOR: case OP_BXOR:
	case OP_MULI: case OP_MULU:
		VM_JitTop( st );
		switch ( next->op ) {
		case OP_ADD:  VMJIT_EMIT( st, "\x05" ); break;		/* add eax, c */
		case OP_SUB:  VMJIT_EMIT( st, "\x2d" ); break;		/* sub eax, c */
		case OP_BAND: VMJIT_EMIT( st, "\x25" ); break;		/* and eax, c */
		case OP_BOR:  VMJIT_EMIT( st, "\x0d" ); break;		/* or eax, c */
		case OP_BXOR: VMJIT_EMIT( st, "\x35" ); break;		/* xor eax, c */
		default:      VMJIT_EMIT( st, "\x69\xc0" ); break;	/* imul eax, eax, c */
		}
		VM_JitInt( st, c );
		VM_JitLeaveAbove( st, c );
		VM_JitPushed( st );
		return 2;
	case OP_LSH: case OP_RSHI: case OP_RSHU:
		VM_JitTop( st );
		VMJIT_EMIT( st, "\xc1" );
		VM_JitByte( st, next->op == OP_LSH ? 0xe0 : next->op == OP_RSHI ? 0xf8 : 0xe8 );	/* shl/sar/shr eax, c */
		VM_JitByte( st, c & 31 );
		VM_JitLeaveAbove( st, c );
		VM_JitPushed( st );
		return 2;
	case OP_EQ: case OP_NE: case OP_LTI: case OP_LEI: case OP_GTI: case OP_GEI:
	case OP_LTU: case OP_LEU: case OP_GTU: case OP_GEU: {
		static const char jcc[10][2] = {
			{ 0x0f, (char)0x84 }, { 0x0f, (char)0x85 }, { 0x0f, (char)0x8c }, { 0x0f, (char)0x8e },
			{ 0x0f, (char)0x8f }, { 0x0f, (char)0x8d }, { 0x0f, (char)0x82 }, { 0x0f, (char)0x86 },
			{ 0x0f, (char)0x87 }, { 0x0f, (char)0x83 } };

		VM_JitTop( st );
		VM_JitLeaveAbove( st, c );
		VM_JitDec( st );
		VM_JitForget( st );
		VMJIT_EMIT( st, "\x3d" );			/* cmp eax, c */
		VM_JitInt( st, c );
		VM_JitBranch( st, jcc[next->op - OP_EQ], next->operand );
		return 2;
	}
	default:
		return 0;
	}
}

/* the operand stack and the register cache, by what an instruction does */
static void VM_JitInstruction( vmjitState_t *st, vm_t *vm, const vmjitIns_t *ins, int i ) {
	const vmjitIns_t *in = &ins[i];
	int mask = vm->dataMask;
	int count = st->count;

	switch ( in->op ) {
	case OP_CONST:
		if ( i + 1 < count && ins[i + 1].op == OP_CALL && in->operand < count ) {
			/* a call to a constant address: the constant is left above the
			 * top, as CONST then CALL leave it */
			VMJIT_EMIT( st, "\x41\xc7\x44\x9e\x04" );	/* mov [r14+rbx*4+4], c */
			VM_JitInt( st, in->operand );
			if ( in->operand >= 0 ) {
				VM_JitCallSetup( st, ins[i + 1].intPc + 1, i + 2 );
				VMJIT_EMIT( st, "\xe9" );		/* jmp function */
				VM_JitRel( st, in->operand );
			} else {
				VMJIT_EMIT( st, "\x43\xc7\x04\x2c" );	/* mov dword [r12+r13], retIntPc */
				VM_JitInt( st, ins[i + 1].intPc + 1 );
				VMJIT_EMIT( st, "\xb8" );		/* mov eax, c */
				VM_JitInt( st, in->operand );
				VM_JitSyscallFromEax( st );
				VMJIT_EMIT( st, "\xe9" );		/* jmp past the CALL */
				VM_JitRel( st, i + 2 );
			}
			VM_JitForget( st );
			break;
		}
		VM_JitPushing( st );
		if ( in->operand )
			VMJIT_EMIT( st, "\xb8" );		/* mov eax, c */
		else
			VMJIT_EMIT( st, "\x31\xc0" );		/* xor eax, eax */
		if ( in->operand )
			VM_JitInt( st, in->operand );
		VM_JitPushed( st );
		break;

	case OP_LOCAL:
		VM_JitPushing( st );
		VMJIT_EMIT( st, "\x41\x8d\x85" );		/* lea eax, [r13+n] */
		VM_JitInt( st, in->operand );
		VM_JitPushed( st );
		break;

	case OP_LOAD4: VM_JitLoad( st, mask, "\x41\x8b\x04\x04", 4 ); break;	/* mov eax, [r12+rax] */
	case OP_LOAD2: VM_JitLoad( st, mask, "\x41\x0f\xb7\x04\x04", 5 ); break;	/* movzx eax, word */
	case OP_LOAD1: VM_JitLoad( st, mask, "\x41\x0f\xb6\x04\x04", 5 ); break;	/* movzx eax, byte */

	case OP_STORE4:
	case OP_STORE2:
	case OP_STORE1:
		VM_JitTop( st );
		VM_JitSec( st );
		VM_JitMaskEcx( st, mask );
		if ( in->op == OP_STORE4 )
			VMJIT_EMIT( st, "\x41\x89\x04\x0c" );	/* mov [r12+rcx], eax */
		else if ( in->op == OP_STORE2 )
			VMJIT_EMIT( st, "\x66\x41\x89\x04\x0c" );/* mov [r12+rcx], ax */
		else
			VMJIT_EMIT( st, "\x41\x88\x04\x0c" );	/* mov [r12+rcx], al */
		VM_JitDec2( st );
		VM_JitForget( st );
		break;

	case OP_ARG:
		VM_JitTop( st );
		VMJIT_EMIT( st, "\x41\x8d\x95" );		/* lea edx, [r13+n] */
		VM_JitInt( st, in->operand );
		VMJIT_EMIT( st, "\x81\xe2" );			/* and edx, mask */
		VM_JitInt( st, mask );
		VMJIT_EMIT( st, "\x41\x89\x04\x14" );		/* mov [r12+rdx], eax */
		VM_JitDec( st );
		VM_JitPopped( st );
		break;

	case OP_BLOCK_COPY:
#if VMJIT_WIN64
		VMJIT_EMIT( st, "\x41\x8b\x4c\x9e\xfc" );	/* mov ecx, SEC (dest) */
		VMJIT_EMIT( st, "\x41\x8b\x14\x9e" );		/* mov edx, TOP (src) */
		VMJIT_EMIT( st, "\x41\xb8" );			/* mov r8d, n */
#else
		VMJIT_EMIT( st, "\x41\x8b\x7c\x9e\xfc" );	/* mov edi, SEC (dest) */
		VMJIT_EMIT( st, "\x41\x8b\x34\x9e" );		/* mov esi, TOP (src) */
		VMJIT_EMIT( st, "\xba" );			/* mov edx, n */
#endif
		VM_JitInt( st, in->operand );
		VM_JitCallHelper( st, (vmjitHelper_t)VM_JitBlockCopy );
		VM_JitDec2( st );
		VM_JitForget( st );
		break;

	case OP_CALL: {
		int js;

		VM_JitTop( st );
		VM_JitDec( st );
		VMJIT_EMIT( st, "\x85\xc0" );			/* test eax, eax */
		VMJIT_EMIT( st, "\x0f\x88" );			/* js syscall */
		js = st->len;
		VM_JitInt( st, 0 );
		VMJIT_EMIT( st, "\x3d" );			/* cmp eax, count */
		VM_JitInt( st, count );
		VMJIT_EMIT( st, "\x0f\x83" );			/* jae error */
		VM_JitRel( st, VMJIT_TO_ERROR );
		VM_JitCallSetup( st, in->intPc + 1, i + 1 );
		VMJIT_EMIT( st, "\x41\xff\x24\xc7" );		/* jmp [r15+rax*8] */
		/* syscall: */
		if ( !st->overflow ) {
			int rel = st->len - ( js + 4 );

			st->buf[js] = (byte)( rel & 0xff );
			st->buf[js + 1] = (byte)( ( rel >> 8 ) & 0xff );
			st->buf[js + 2] = 0;
			st->buf[js + 3] = 0;
		}
		VMJIT_EMIT( st, "\x43\xc7\x04\x2c" );		/* mov dword [r12+r13], retIntPc */
		VM_JitInt( st, in->intPc + 1 );
		VM_JitSyscallFromEax( st );
		/* a VM function returns here with its result in memory */
		VM_JitForget( st );
		break;
	}

	case OP_PUSH:
		VM_JitPushing( st );
		st->topCached = qfalse;			/* whatever the slot held */
		break;
	case OP_POP:
		VM_JitDec( st );
		VM_JitPopped( st );
		break;

	case OP_ENTER:
		VMJIT_EMIT( st, "\x41\x81\xed" );		/* sub r13d, n */
		VM_JitInt( st, in->operand );
		break;
	case OP_LEAVE:
		VMJIT_EMIT( st, "\x41\x81\xc5" );		/* add r13d, n */
		VM_JitInt( st, in->operand );
		VMJIT_EMIT( st, "\x48\x83\xed\x08" );		/* sub rbp, 8 */
		VMJIT_EMIT( st, "\xff\x65\x00" );		/* jmp [rbp] */
		VM_JitForget( st );
		break;

	case OP_JUMP:
		VM_JitTop( st );
		VM_JitDec( st );
		VMJIT_EMIT( st, "\x3d" );			/* cmp eax, count */
		VM_JitInt( st, count );
		VMJIT_EMIT( st, "\x0f\x83" );			/* jae error */
		VM_JitRel( st, VMJIT_TO_ERROR );
		VMJIT_EMIT( st, "\x41\xff\x24\xc7" );		/* jmp [r15+rax*8] */
		VM_JitForget( st );
		break;

	case OP_EQ:  VM_JitIntCompare( st, "\x0f\x84", in->operand ); break;
	case OP_NE:  VM_JitIntCompare( st, "\x0f\x85", in->operand ); break;
	case OP_LTI: VM_JitIntCompare( st, "\x0f\x8c", in->operand ); break;
	case OP_LEI: VM_JitIntCompare( st, "\x0f\x8e", in->operand ); break;
	case OP_GTI: VM_JitIntCompare( st, "\x0f\x8f", in->operand ); break;
	case OP_GEI: VM_JitIntCompare( st, "\x0f\x8d", in->operand ); break;
	case OP_LTU: VM_JitIntCompare( st, "\x0f\x82", in->operand ); break;
	case OP_LEU: VM_JitIntCompare( st, "\x0f\x86", in->operand ); break;
	case OP_GTU: VM_JitIntCompare( st, "\x0f\x87", in->operand ); break;
	case OP_GEU: VM_JitIntCompare( st, "\x0f\x83", in->operand ); break;

	/* as C compares floats: false when either is NaN, except != */
	case OP_EQF:
		VM_JitFloatOperands( st );
		VMJIT_EMIT( st, "\x0f\x2e\xc1" );		/* ucomiss xmm0, xmm1 */
		VMJIT_EMIT( st, "\x7a\x06" );			/* jp past */
		VM_JitBranch( st, "\x0f\x84", in->operand );	/* je */
		break;
	case OP_NEF:
		VM_JitFloatOperands( st );
		VMJIT_EMIT( st, "\x0f\x2e\xc1" );		/* ucomiss xmm0, xmm1 */
		VM_JitBranch( st, "\x0f\x8a", in->operand );	/* jp */
		VM_JitBranch( st, "\x0f\x85", in->operand );	/* jne */
		break;
	case OP_LTF:
		VM_JitFloatOperands( st );
		VMJIT_EMIT( st, "\x0f\x2e\xc8" );		/* ucomiss xmm1, xmm0 */
		VM_JitBranch( st, "\x0f\x87", in->operand );	/* ja */
		break;
	case OP_LEF:
		VM_JitFloatOperands( st );
		VMJIT_EMIT( st, "\x0f\x2e\xc8" );		/* ucomiss xmm1, xmm0 */
		VM_JitBranch( st, "\x0f\x83", in->operand );	/* jae */
		break;
	case OP_GTF:
		VM_JitFloatOperands( st );
		VMJIT_EMIT( st, "\x0f\x2e\xc1" );		/* ucomiss xmm0, xmm1 */
		VM_JitBranch( st, "\x0f\x87", in->operand );	/* ja */
		break;
	case OP_GEF:
		VM_JitFloatOperands( st );
		VMJIT_EMIT( st, "\x0f\x2e\xc1" );		/* ucomiss xmm0, xmm1 */
		VM_JitBranch( st, "\x0f\x83", in->operand );	/* jae */
		break;

	case OP_NEGI:
		VM_JitTop( st );
		VMJIT_EMIT( st, "\xf7\xd8" );			/* neg eax */
		VM_JitPushed( st );
		break;
	case OP_BCOM:
		VM_JitTop( st );
		VMJIT_EMIT( st, "\xf7\xd0" );			/* not eax */
		VM_JitPushed( st );
		break;
	case OP_ADD:  VM_JitIntBinary( st, "\x01\xc8", 2 ); break;		/* add eax, ecx */
	case OP_SUB:  VM_JitIntBinary( st, "\x29\xc1\x89\xc8", 4 ); break;	/* sub ecx, eax; mov eax, ecx */
	case OP_BAND: VM_JitIntBinary( st, "\x21\xc8", 2 ); break;		/* and eax, ecx */
	case OP_BOR:  VM_JitIntBinary( st, "\x09\xc8", 2 ); break;		/* or eax, ecx */
	case OP_BXOR: VM_JitIntBinary( st, "\x31\xc8", 2 ); break;		/* xor eax, ecx */
	case OP_MULI:
	case OP_MULU: VM_JitIntBinary( st, "\x0f\xaf\xc1", 3 ); break;	/* imul eax, ecx */

	case OP_DIVI:
		VM_JitDivOperands( st );
		/* 0 for 0; -x for -1, where INT_MIN / -1 would trap */
		VMJIT_EMIT( st, "\x85\xc9\x74\x0e\x83\xf9\xff\x74\x05\x99\xf7\xf9\xeb\x06\xf7\xd8\xeb\x02\x31\xc0" );
		VM_JitPushed( st );
		break;
	case OP_MODI:
		VM_JitDivOperands( st );
		/* 0 for 0 and -1 */
		VMJIT_EMIT( st, "\x85\xc9\x74\x0c\x83\xf9\xff\x74\x07\x99\xf7\xf9\x89\xd0\xeb\x02\x31\xc0" );
		VM_JitPushed( st );
		break;
	case OP_DIVU:
		VM_JitDivOperands( st );
		VMJIT_EMIT( st, "\x85\xc9\x74\x06\x31\xd2\xf7\xf1\xeb\x02\x31\xc0" );
		VM_JitPushed( st );
		break;
	case OP_MODU:
		VM_JitDivOperands( st );
		VMJIT_EMIT( st, "\x85\xc9\x74\x08\x31\xd2\xf7\xf1\x89\xd0\xeb\x02\x31\xc0" );
		VM_JitPushed( st );
		break;

	case OP_LSH:  VM_JitDivOperands( st ); VMJIT_EMIT( st, "\xd3\xe0" ); VM_JitPushed( st ); break;	/* shl eax, cl */
	case OP_RSHI: VM_JitDivOperands( st ); VMJIT_EMIT( st, "\xd3\xf8" ); VM_JitPushed( st ); break;	/* sar eax, cl */
	case OP_RSHU: VM_JitDivOperands( st ); VMJIT_EMIT( st, "\xd3\xe8" ); VM_JitPushed( st ); break;	/* shr eax, cl */

	case OP_NEGF:
		VM_JitTop( st );
		VMJIT_EMIT( st, "\x35" );			/* xor eax, sign */
		VM_JitInt( st, (int)0x80000000 );
		VM_JitPushed( st );
		break;
	case OP_ADDF: VM_JitFloatBinary( st, 0x58 ); break;
	case OP_SUBF: VM_JitFloatBinary( st, 0x5c ); break;
	case OP_DIVF: VM_JitFloatBinary( st, 0x5e ); break;
	case OP_MULF: VM_JitFloatBinary( st, 0x59 ); break;

	case OP_CVIF:
		VM_JitTop( st );
		VMJIT_EMIT( st, "\xf3\x0f\x2a\xc0" );		/* cvtsi2ss xmm0, eax */
		VMJIT_EMIT( st, "\x66\x0f\x7e\xc0" );		/* movd eax, xmm0 */
		VM_JitPushed( st );
		break;
	case OP_CVFI:
		/* lrintf: round to nearest even, keep the low 32 bits of a long */
		VM_JitTop( st );
		VMJIT_EMIT( st, "\x66\x0f\x6e\xc0" );		/* movd xmm0, eax */
#if VMJIT_WIN64
		VMJIT_EMIT( st, "\xf3\x0f\x2d\xc0" );		/* cvtss2si eax, xmm0 */
#else
		VMJIT_EMIT( st, "\xf3\x48\x0f\x2d\xc0" );	/* cvtss2si rax, xmm0 */
#endif
		VM_JitPushed( st );
		break;
	case OP_SEX8:
		VM_JitTop( st );
		VMJIT_EMIT( st, "\x0f\xbe\xc0" );		/* movsx eax, al */
		VM_JitPushed( st );
		break;
	case OP_SEX16:
		VM_JitTop( st );
		VMJIT_EMIT( st, "\x0f\xbf\xc0" );		/* movsx eax, ax */
		VM_JitPushed( st );
		break;

	default:	/* OP_UNDEF, OP_IGNORE, OP_BREAK and bytes that are no opcode */
		break;
	}
}

/* Instructions code can arrive at other than from the one before: branch
 * and jump table targets, functions, and the returns from calls. Without a
 * jump table and with a computed jump, any of them. */
static void VM_JitMarkTargets( vm_t *vm, const vmjitIns_t *ins, int count, byte *target ) {
	int i;

	memset( target, 0, count + 1 );
	target[0] = 1;
	for ( i = 0; i < count; i++ ) {
		switch ( ins[i].op ) {
		case OP_EQ: case OP_NE: case OP_LTI: case OP_LEI: case OP_GTI: case OP_GEI:
		case OP_LTU: case OP_LEU: case OP_GTU: case OP_GEU:
		case OP_EQF: case OP_NEF: case OP_LTF: case OP_LEF: case OP_GTF: case OP_GEF:
			target[ins[i].operand] = 1;
			break;
		case OP_ENTER:
			target[i] = 1;
			break;
		case OP_CALL:
			target[i + 1] = 1;
			break;
		case OP_CONST:
			if ( i + 1 < count && ins[i + 1].op == OP_CALL && ins[i].operand >= 0
				&& ins[i].operand < count )
				target[ins[i].operand] = 1;
			break;
		case OP_JUMP:
			if ( !vm->jumpTableTargets )
				memset( target, 1, count + 1 );
			break;
		default:
			break;
		}
	}
	for ( i = 0; i < vm->numJumpTableTargets; i++ ) {
		int t = ((int *)vm->jumpTableTargets)[i];

		if ( t >= 0 && t < count )
			target[t] = 1;
	}
}

/*
=================
Executable memory
=================
*/

static byte *VM_JitAllocExec( size_t size ) {
#ifdef _WIN32
	return (byte *)VirtualAlloc( NULL, size, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE );
#else
	void *p = mmap( NULL, size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0 );

	return p == MAP_FAILED ? NULL : (byte *)p;
#endif
}

static qboolean VM_JitProtectExec( byte *mem, size_t size ) {
#ifdef _WIN32
	DWORD old;

	if ( !VirtualProtect( mem, size, PAGE_EXECUTE_READ, &old ) )
		return qfalse;
	FlushInstructionCache( GetCurrentProcess(), mem, size );
	return qtrue;
#else
	return mprotect( mem, size, PROT_READ | PROT_EXEC ) == 0;
#endif
}

static void VM_JitFreeExec( byte *mem, size_t size ) {
#ifdef _WIN32
	(void)size;
	VirtualFree( mem, 0, MEM_RELEASE );
#else
	munmap( mem, size );
#endif
}

static void VM_JitDestroy( vm_t *self ) {
	vmjitHeader_t *hdr = (vmjitHeader_t *)self->codeBase;

	if ( !hdr )
		return;
#if VMJIT_WIN64
	if ( hdr->func )
		RtlDeleteFunctionTable( hdr->func );
#endif
	VM_JitFreeExec( self->codeBase, hdr->size );
	self->codeBase = NULL;
}

#if VMJIT_WIN64
/* the entry stub's prologue, which every byte of the code runs under */
static int VM_JitUnwindInfo( const vmjitState_t *st, byte *out ) {
	static const int regs[8] = { 3, 5, 6, 7, 12, 13, 14, 15 };	/* rbx rbp rsi rdi r12-r15 */
	int n = 0, i;

	out[0] = 1;				/* version 1, no flags */
	out[1] = (byte)st->prologEnd[8];	/* size of prologue */
	out[2] = 10;				/* unwind code slots */
	out[3] = 0;				/* no frame register */
	/* latest first */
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
	int count = header->instructionCount;
	int headerSize, codeOfs, i;
#if VMJIT_WIN64
	int unwindOfs;
#endif
	size_t total;
	byte *mem;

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
	if ( !st.buf || !st.insOfs || !ins || !target || !VM_JitDecode( header, ins ) )
		goto fail;
	VM_JitMarkTargets( vm, ins, count, target );

	VM_JitPrologue( &st, vm );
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
	/* a branch to the end, or a fall off it */
	st.insOfs[count] = st.len;
	VMJIT_EMIT( &st, "\xe9" );
	VM_JitRel( &st, VMJIT_TO_ERROR );
	if ( st.overflow )
		goto fail;

	for ( i = 0; i < st.numPatches; i++ ) {
		const vmjitPatch_t *p = &st.patches[i];
		int to = p->target == VMJIT_TO_ERROR ? st.errorOfs
			: p->target == VMJIT_TO_EXIT ? st.exitOfs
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
	mem = VM_JitAllocExec( total );
	if ( !mem )
		goto fail;
	memset( mem, 0, headerSize );
	memcpy( mem + codeOfs, st.buf, st.len );
	((vmjitHeader_t *)mem)->size = total;

	for ( i = 0; i < count; i++ )
		vm->instructionPointers[i] = (intptr_t)( mem + codeOfs
			+ ( st.insOfs[i] < 0 ? st.errorOfs : st.insOfs[i] ) );

#if VMJIT_WIN64
	{
		RUNTIME_FUNCTION *func = (RUNTIME_FUNCTION *)( mem + unwindOfs + 64 );
		int size = VM_JitUnwindInfo( &st, mem + unwindOfs );

		(void)size;
		func->BeginAddress = (DWORD)codeOfs;
		func->EndAddress = (DWORD)( codeOfs + st.len );
		func->UnwindData = (DWORD)unwindOfs;
		((vmjitHeader_t *)mem)->func = func;
	}
#endif

	if ( !VM_JitProtectExec( mem, total ) ) {
		VM_JitFreeExec( mem, total );
		goto fail;
	}
#if VMJIT_WIN64
	if ( !RtlAddFunctionTable( ((vmjitHeader_t *)mem)->func, 1, (DWORD64)(size_t)mem ) ) {
		VM_JitFreeExec( mem, total );
		goto fail;
	}
#endif

	vm->codeBase = mem;
	vm->entryOfs = codeOfs;
	vm->destroy = VM_JitDestroy;
	vm->compiled = qtrue;
	Com_Printf( "VM %s: compiled %d instructions to %d bytes of x86-64\n", vm->name, count, st.len );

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

#endif /* !NO_VM_COMPILED */
