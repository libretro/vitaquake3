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

/* 32-bit x86 compiler for QVM bytecode.
 *
 * As vm_x86_64.c: each QVM instruction becomes a short run of native code that
 * does exactly what vm_interpreted.c does with it - the same 256-entry operand
 * stack, wrapping the same way, every value written to its slot; every load
 * and store masked with dataMask; integers that wrap, division by zero giving
 * 0, shift counts mod 32; float to int as a cast. Floats go through the x87,
 * which every 32-bit x86 has, and are rounded to single by each store: from
 * two singles that gives what SSE gives. CALL writes the same return position
 * into the VM's stack frame.
 *
 * As there, the native stack pointer does not move while VM code runs, and
 * calls between VM functions keep their native return addresses on a return
 * stack of their own in the entry frame.
 *
 * Registers while VM code runs:
 *   ebx  operand stack index, 0-255 (only bl changes)
 *   edi  VM data image
 *   esi  VM program stack
 *   ebp  return stack top
 *   esp  the entry frame, with the operand stack in it
 *
 * Code is generated once, when the VM is loaded, into a heap buffer, then
 * copied into memory that is made read-and-execute only. If any of that
 * fails, VM_Compile clears vm->compiled and the VM is interpreted. */

#include "vm_local.h"
#include "vm_jit.h"

#if !defined( NO_VM_COMPILED ) && ( defined( __i386__ ) || defined( _M_IX86 ) )

#include <stdlib.h>
#include <string.h>
#include <stddef.h>

/* the entry frame, under the saved registers */
#define VMJIT_VM_SLOT		16		/* the vm_t; helpers' arguments are at 0-15 */
#define VMJIT_RSLIMIT_SLOT	20		/* end of the return stack */
#define VMJIT_OPSTACK		32		/* 256 ints */
/* A constant that an instruction pops again is left above the top, which is one
 * past the last slot where damaged code has taken more off than there was. That
 * is not to be the return stack, so there is room between the two. */
#define VMJIT_RSTACK		( VMJIT_OPSTACK + 256 * 4 + 16 )
/* the loops left, in the room above */
#define VMJIT_LOOPS_SLOT	( VMJIT_OPSTACK + 256 * 4 + 8 )
#define VMJIT_RSTACK_DEPTH	1024
#define VMJIT_FRAME_END		( VMJIT_RSTACK + VMJIT_RSTACK_DEPTH * 4 )
/* esp is 16-aligned in VM code: the return address and the saved registers
 * leave it at 12 mod 16, which the frame size makes up */
#define VMJIT_FRAME		( ( VMJIT_FRAME_END + 15 ) / 16 * 16 + 12 )

typedef struct {
	int		pos;		/* of the 4 bytes in the buffer */
	int		target;		/* instruction index, or VMJIT_TO_* */
	qboolean	absolute;	/* the address itself, not a rel32 */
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

/* where an instruction, the error stub or the exit stub is, filled in later */
static void VM_JitPatch( vmjitState_t *st, int target, qboolean absolute ) {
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
	st->patches[st->numPatches].absolute = absolute;
	st->numPatches++;
	VM_JitInt( st, 0 );
}

#define VM_JitRel( st, target )	VM_JitPatch( st, target, qfalse )	/* a rel32 */
#define VM_JitAbs( st, target )	VM_JitPatch( st, target, qtrue )	/* an address */

/* operand stack slots: TOP is [esp+ebx*4+32], SEC the one under it. After the
 * modrm byte, which has the register. */
#define VMJIT_TOP	"\x9c\x20"
#define VMJIT_SEC	"\x9c\x1c"
#define VMJIT_ABOVE	"\x9c\x24"
#define VMJIT_ABOVE2	"\x9c\x28"

static void VM_JitLoadTop( vmjitState_t *st )	{ VMJIT_EMIT( st, "\x8b\x44" VMJIT_TOP ); }	/* mov eax, TOP */
static void VM_JitStoreTop( vmjitState_t *st )	{ VMJIT_EMIT( st, "\x89\x44" VMJIT_TOP ); }	/* mov TOP, eax */
static void VM_JitLoadSecEcx( vmjitState_t *st ){ VMJIT_EMIT( st, "\x8b\x4c" VMJIT_SEC ); }	/* mov ecx, SEC */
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

static void VM_JitCallHelper( vmjitState_t *st, vmjitHelper_t fn ) {
	VMJIT_EMIT( st, "\xb8" );			/* mov eax, fn */
	VM_JitInt( st, (int)(intptr_t)fn );
	VMJIT_EMIT( st, "\xff\xd0" );			/* call eax */
}

/* first argument = the vm_t */
static void VM_JitArgVm( vmjitState_t *st ) {
	VMJIT_EMIT( st, "\x8b\x44\x24\x10" );		/* mov eax, [esp+16] */
	VMJIT_EMIT( st, "\x89\x04\x24" );		/* mov [esp], eax */
}

/*
=================
Code generation
=================
*/

/* int entry( vm_t *vm, byte *image, int programStack ), cdecl */
static void VM_JitPrologue( vmjitState_t *st ) {
	/* save what the VM code keeps in registers */
	VMJIT_EMIT( st, "\x53\x55\x56\x57" );		/* push ebx, ebp, esi, edi */
#ifdef _WIN32
	/* the stack grows a page at a time: touch the one the frame would skip */
	VMJIT_EMIT( st, "\x85\x84\x24" );		/* test [esp-4096], eax */
	VM_JitInt( st, -4096 );
#endif
	VMJIT_EMIT( st, "\x81\xec" );			/* sub esp, FRAME */
	VM_JitInt( st, VMJIT_FRAME );

	VMJIT_EMIT( st, "\x8b\x84\x24" );		/* mov eax, vm */
	VM_JitInt( st, VMJIT_FRAME + 20 );
	VMJIT_EMIT( st, "\x89\x44\x24\x10" );		/* mov [esp+16], eax */
	VMJIT_EMIT( st, "\x8b\xbc\x24" );		/* mov edi, image */
	VM_JitInt( st, VMJIT_FRAME + 24 );
	VMJIT_EMIT( st, "\x8b\xb4\x24" );		/* mov esi, programStack */
	VM_JitInt( st, VMJIT_FRAME + 28 );

	VMJIT_EMIT( st, "\x8d\xac\x24" );		/* lea ebp, [esp+RSTACK] */
	VM_JitInt( st, VMJIT_RSTACK );
	VMJIT_EMIT( st, "\x8d\x84\x24" );		/* lea eax, [esp+RSTACK end] */
	VM_JitInt( st, VMJIT_FRAME_END );
	VMJIT_EMIT( st, "\x89\x44\x24\x14" );		/* mov [esp+20], eax */
	VMJIT_EMIT( st, "\x31\xdb" );			/* xor ebx, ebx */
	VMJIT_EMIT( st, "\xc7\x44\x24\x20" );		/* mov dword [esp+OPSTACK], 0xdeadbeef */
	VM_JitInt( st, (int)0xdeadbeef );
	VMJIT_EMIT( st, "\xc7\x84\x24" );		/* mov dword [esp+LOOPS], limit */
	VM_JitInt( st, VMJIT_LOOPS_SLOT );
	VM_JitInt( st, VM_LOOP_LIMIT );

	/* vmMain returns to the exit stub */
	VMJIT_EMIT( st, "\xc7\x45\x00" );		/* mov dword [ebp], exit */
	VM_JitAbs( st, VMJIT_TO_EXIT );
	VMJIT_EMIT( st, "\x83\xc5\x04" );		/* add ebp, 4 */
	VMJIT_EMIT( st, "\xe9" );			/* jmp instruction 0 */
	VM_JitRel( st, 0 );

	/* exit: vmMain's LEAVE lands here with its result on the stack */
	st->exitOfs = st->len;
	VMJIT_EMIT( st, "\x80\xfb\x01" );		/* cmp bl, 1 */
	VMJIT_EMIT( st, "\x0f\x85" );			/* jne error */
	VM_JitRel( st, VMJIT_TO_ERROR );
	VM_JitLoadTop( st );
	VMJIT_EMIT( st, "\x81\xc4" );			/* add esp, FRAME */
	VM_JitInt( st, VMJIT_FRAME );
	VMJIT_EMIT( st, "\x5f\x5e\x5d\x5b\xc3" );	/* pop edi, esi, ebp, ebx; ret */

	/* error: out of range jump, call or return; Com_Error does not return */
	st->errorOfs = st->len;
	VM_JitArgVm( st );
	VM_JitCallHelper( st, (vmjitHelper_t)VM_JitError );
	VMJIT_EMIT( st, "\xcc" );			/* int3 */
}

/* the interpreter's return position, at image[programStack], which has to be in
 * the data */
static void VM_JitSaveReturnPos( vmjitState_t *st, int mask, int retIntPc ) {
	VMJIT_EMIT( st, "\xf7\xc6" );			/* test esi, ~mask */
	VM_JitInt( st, ~mask );
	VMJIT_EMIT( st, "\x0f\x85" );			/* jnz error */
	VM_JitRel( st, VMJIT_TO_ERROR );
	VMJIT_EMIT( st, "\xc7\x04\x37" );		/* mov dword [edi+esi], retIntPc */
	VM_JitInt( st, retIntPc );
}

/* save the interpreter's return position, push the native one */
static void VM_JitCallSetup( vmjitState_t *st, int mask, int retIntPc, int retIns ) {
	VM_JitSaveReturnPos( st, mask, retIntPc );
	VMJIT_EMIT( st, "\x3b\x6c\x24\x14" );		/* cmp ebp, [esp+20] */
	VMJIT_EMIT( st, "\x0f\x83" );			/* jae error */
	VM_JitRel( st, VMJIT_TO_ERROR );
	VMJIT_EMIT( st, "\xc7\x45\x00" );		/* mov dword [ebp], return */
	VM_JitAbs( st, retIns );
	VMJIT_EMIT( st, "\x83\xc5\x04" );		/* add ebp, 4 */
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

/* n more loops; an error if they are too many. Changes the flags. */
static void VM_JitCountLoop( vmjitState_t *st, int n ) {
	VMJIT_EMIT( st, "\x83\xac\x24" );		/* sub dword [esp+LOOPS], n */
	VM_JitInt( st, VMJIT_LOOPS_SLOT );
	VM_JitByte( st, n );
	VMJIT_EMIT( st, "\x0f\x88" );			/* js error */
	VM_JitRel( st, VMJIT_TO_ERROR );
}

/* the system call whose number is in eax; its result goes on the stack */
static void VM_JitSyscallFromEax( vmjitState_t *st ) {
	VM_JitCountLoop( st, VM_LOOP_SYSCALL );
	VMJIT_EMIT( st, "\x89\x44\x24\x08" );		/* mov [esp+8], eax */
	VMJIT_EMIT( st, "\x89\x74\x24\x04" );		/* mov [esp+4], esi */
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

/* flags as an unsigned compare of two floats, both popped: SEC with TOP, or
 * TOP with SEC if swapped; unordered sets all three */
static void VM_JitFloatCompare( vmjitState_t *st, qboolean swapped ) {
	VM_JitDec2( st );
	VM_JitForget( st );
	/* fld what goes second, then what goes first: SEC is now just above the
	 * top, TOP above that */
	if ( swapped )
		VMJIT_EMIT( st, "\xd9\x44" VMJIT_ABOVE "\xd9\x44" VMJIT_ABOVE2 );
	else
		VMJIT_EMIT( st, "\xd9\x44" VMJIT_ABOVE2 "\xd9\x44" VMJIT_ABOVE );
	VMJIT_EMIT( st, "\xdf\xe9\xdd\xd8" );		/* fucomip st0, st1; fstp st0 */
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

/* SEC op TOP, which replaces both; op is the modrm byte of the x87's */
static void VM_JitFloatBinary( vmjitState_t *st, int op ) {
	VMJIT_EMIT( st, "\xd9\x44" VMJIT_SEC );		/* fld dword SEC */
	VMJIT_EMIT( st, "\xd8" );			/* op dword TOP */
	VM_JitByte( st, op );
	VMJIT_EMIT( st, VMJIT_TOP );
	VMJIT_EMIT( st, "\xd9\x5c" VMJIT_SEC );		/* fstp dword SEC */
	VM_JitDec( st );
	VM_JitForget( st );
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
	VMJIT_EMIT( st, "\xc7\x44" VMJIT_ABOVE );	/* mov ABOVE, c */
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
		VMJIT_EMIT( st, "\x8d\x86" );		/* lea eax, [esi+n] */
		VM_JitInt( st, c );
		VM_JitMaskEax( st, mask );
		if ( next->op == OP_LOAD4 )
			VMJIT_EMIT( st, "\x8b\x04\x07" );	/* mov eax, [edi+eax] */
		else if ( next->op == OP_LOAD2 )
			VMJIT_EMIT( st, "\x0f\xb7\x04\x07" );	/* movzx eax, word [edi+eax] */
		else
			VMJIT_EMIT( st, "\x0f\xb6\x04\x07" );	/* movzx eax, byte [edi+eax] */
		VM_JitPushed( st );
		return 2;
	}

	if ( in->op != OP_CONST )
		return 0;

	if ( next->op == OP_LOAD4 || next->op == OP_LOAD2 || next->op == OP_LOAD1 ) {
		/* a global's value, at an address known now */
		VM_JitPushing( st );
		if ( next->op == OP_LOAD4 )
			VMJIT_EMIT( st, "\x8b\x87" );	/* mov eax, [edi+disp32] */
		else if ( next->op == OP_LOAD2 )
			VMJIT_EMIT( st, "\x0f\xb7\x87" );	/* movzx eax, word [edi+disp32] */
		else
			VMJIT_EMIT( st, "\x0f\xb6\x87" );	/* movzx eax, byte [edi+disp32] */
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
	case OP_JUMP:
		if ( c < 0 || c >= st->count )
			return 0;
		if ( VM_JitLoops( ins, i + 1 ) )
			VM_JitCountLoop( st, 1 );
		VMJIT_EMIT( st, "\xc7\x44" VMJIT_ABOVE );	/* mov ABOVE, c */
		VM_JitInt( st, c );
		VMJIT_EMIT( st, "\xe9" );			/* jmp c */
		VM_JitRel( st, c );
		VM_JitForget( st );
		return 2;
	case OP_EQ: case OP_NE: case OP_LTI: case OP_LEI: case OP_GTI: case OP_GEI:
	case OP_LTU: case OP_LEU: case OP_GTU: case OP_GEU: {
		static const char jcc[10][2] = {
			{ 0x0f, (char)0x84 }, { 0x0f, (char)0x85 }, { 0x0f, (char)0x8c }, { 0x0f, (char)0x8e },
			{ 0x0f, (char)0x8f }, { 0x0f, (char)0x8d }, { 0x0f, (char)0x82 }, { 0x0f, (char)0x86 },
			{ 0x0f, (char)0x87 }, { 0x0f, (char)0x83 } };

		if ( VM_JitLoops( ins, i + 1 ) )
			VM_JitCountLoop( st, 1 );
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

	if ( VM_JitLoops( ins, i ) )
		VM_JitCountLoop( st, 1 );

	switch ( in->op ) {
	case OP_CONST:
		if ( i + 1 < count && ins[i + 1].op == OP_CALL && in->operand < count ) {
			/* a call to a constant address: the constant is left above the
			 * top, as CONST then CALL leave it */
			VMJIT_EMIT( st, "\xc7\x44" VMJIT_ABOVE );	/* mov ABOVE, c */
			VM_JitInt( st, in->operand );
			if ( in->operand >= 0 ) {
				VM_JitCallSetup( st, mask, ins[i + 1].intPc + 1, i + 2 );
				VMJIT_EMIT( st, "\xe9" );		/* jmp function */
				VM_JitRel( st, in->operand );
			} else {
				VM_JitSaveReturnPos( st, mask, ins[i + 1].intPc + 1 );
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
		VMJIT_EMIT( st, "\x8d\x86" );		/* lea eax, [esi+n] */
		VM_JitInt( st, in->operand );
		VM_JitPushed( st );
		break;

	case OP_LOAD4: VM_JitLoad( st, mask, "\x8b\x04\x07", 3 ); break;	/* mov eax, [edi+eax] */
	case OP_LOAD2: VM_JitLoad( st, mask, "\x0f\xb7\x04\x07", 4 ); break;	/* movzx eax, word */
	case OP_LOAD1: VM_JitLoad( st, mask, "\x0f\xb6\x04\x07", 4 ); break;	/* movzx eax, byte */

	case OP_STORE4:
	case OP_STORE2:
	case OP_STORE1:
		VM_JitTop( st );
		VM_JitSec( st );
		VM_JitMaskEcx( st, mask );
		if ( in->op == OP_STORE4 )
			VMJIT_EMIT( st, "\x89\x04\x0f" );	/* mov [edi+ecx], eax */
		else if ( in->op == OP_STORE2 )
			VMJIT_EMIT( st, "\x66\x89\x04\x0f" );/* mov [edi+ecx], ax */
		else
			VMJIT_EMIT( st, "\x88\x04\x0f" );	/* mov [edi+ecx], al */
		VM_JitDec2( st );
		VM_JitForget( st );
		break;

	case OP_ARG:
		VM_JitTop( st );
		VMJIT_EMIT( st, "\x8d\x96" );		/* lea edx, [esi+n] */
		VM_JitInt( st, in->operand );
		VMJIT_EMIT( st, "\x81\xe2" );			/* and edx, mask */
		VM_JitInt( st, mask );
		VMJIT_EMIT( st, "\x89\x04\x17" );		/* mov [edi+edx], eax */
		VM_JitDec( st );
		VM_JitPopped( st );
		break;

	case OP_BLOCK_COPY:
		VMJIT_EMIT( st, "\x8b\x44" VMJIT_SEC );		/* mov eax, SEC (dest) */
		VMJIT_EMIT( st, "\x89\x04\x24" );		/* mov [esp], eax */
		VMJIT_EMIT( st, "\x8b\x44" VMJIT_TOP );		/* mov eax, TOP (src) */
		VMJIT_EMIT( st, "\x89\x44\x24\x04" );		/* mov [esp+4], eax */
		VMJIT_EMIT( st, "\xc7\x44\x24\x08" );		/* mov dword [esp+8], n */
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
		VM_JitCallSetup( st, mask, in->intPc + 1, i + 1 );
		VMJIT_EMIT( st, "\xff\x24\x85" );		/* jmp [eax*4+instructionPointers] */
		VM_JitInt( st, (int)(intptr_t)vm->instructionPointers );
		/* syscall: */
		if ( !st->overflow ) {
			int rel = st->len - ( js + 4 );

			st->buf[js] = (byte)( rel & 0xff );
			st->buf[js + 1] = (byte)( ( rel >> 8 ) & 0xff );
			st->buf[js + 2] = 0;
			st->buf[js + 3] = 0;
		}
		VM_JitSaveReturnPos( st, mask, in->intPc + 1 );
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
		VMJIT_EMIT( st, "\x81\xee" );		/* sub esi, n */
		VM_JitInt( st, in->operand );
		break;
	case OP_LEAVE:
		VMJIT_EMIT( st, "\x81\xc6" );		/* add esi, n */
		VM_JitInt( st, in->operand );
		VMJIT_EMIT( st, "\x83\xed\x04" );		/* sub ebp, 4 */
		VMJIT_EMIT( st, "\xff\x65\x00" );		/* jmp [ebp] */
		VM_JitForget( st );
		break;

	case OP_JUMP:
		VM_JitTop( st );
		VM_JitDec( st );
		VMJIT_EMIT( st, "\x3d" );			/* cmp eax, count */
		VM_JitInt( st, count );
		VMJIT_EMIT( st, "\x0f\x83" );			/* jae error */
		VM_JitRel( st, VMJIT_TO_ERROR );
		VMJIT_EMIT( st, "\xff\x24\x85" );		/* jmp [eax*4+instructionPointers] */
		VM_JitInt( st, (int)(intptr_t)vm->instructionPointers );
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
		VM_JitFloatCompare( st, qfalse );
		VMJIT_EMIT( st, "\x7a\x06" );			/* jp past */
		VM_JitBranch( st, "\x0f\x84", in->operand );	/* je */
		break;
	case OP_NEF:
		VM_JitFloatCompare( st, qfalse );
		VM_JitBranch( st, "\x0f\x8a", in->operand );	/* jp */
		VM_JitBranch( st, "\x0f\x85", in->operand );	/* jne */
		break;
	case OP_LTF:
		VM_JitFloatCompare( st, qtrue );
		VM_JitBranch( st, "\x0f\x87", in->operand );	/* ja */
		break;
	case OP_LEF:
		VM_JitFloatCompare( st, qtrue );
		VM_JitBranch( st, "\x0f\x83", in->operand );	/* jae */
		break;
	case OP_GTF:
		VM_JitFloatCompare( st, qfalse );
		VM_JitBranch( st, "\x0f\x87", in->operand );	/* ja */
		break;
	case OP_GEF:
		VM_JitFloatCompare( st, qfalse );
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
	case OP_ADDF: VM_JitFloatBinary( st, 0x44 ); break;
	case OP_SUBF: VM_JitFloatBinary( st, 0x64 ); break;
	case OP_DIVF: VM_JitFloatBinary( st, 0x74 ); break;
	case OP_MULF: VM_JitFloatBinary( st, 0x4c ); break;

	case OP_CVIF:
		VMJIT_EMIT( st, "\xdb\x44" VMJIT_TOP );		/* fild dword TOP */
		VMJIT_EMIT( st, "\xd9\x5c" VMJIT_TOP );		/* fstp dword TOP */
		st->topCached = qfalse;
		break;
	case OP_CVFI:
		/* a cast: towards zero */
#if defined( __SSE__ ) || ( defined( _M_IX86_FP ) && _M_IX86_FP >= 1 )
		VMJIT_EMIT( st, "\xf3\x0f\x2c\x44" VMJIT_TOP );	/* cvttss2si eax, TOP */
		VM_JitPushed( st );
#else
		/* the x87 rounds the way its control word says; the helpers' argument
		 * slots at the bottom of the frame are free here */
		VMJIT_EMIT( st, "\xd9\x44" VMJIT_TOP );		/* fld dword TOP */
		VMJIT_EMIT( st, "\xd9\x3c\x24" );			/* fnstcw [esp] */
		VMJIT_EMIT( st, "\x0f\xb7\x04\x24" );		/* movzx eax, word [esp] */
		VMJIT_EMIT( st, "\x80\xcc\x0c" );			/* or ah, 0x0c: truncate */
		VMJIT_EMIT( st, "\x89\x44\x24\x04" );		/* mov [esp+4], eax */
		VMJIT_EMIT( st, "\xd9\x6c\x24\x04" );		/* fldcw [esp+4] */
		VMJIT_EMIT( st, "\xdb\x5c" VMJIT_TOP );		/* fistp dword TOP */
		VMJIT_EMIT( st, "\xd9\x2c\x24" );			/* fldcw [esp] */
		st->topCached = qfalse;
#endif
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

static void VM_JitDestroy( vm_t *self ) {
	vmjitHeader_t *hdr = (vmjitHeader_t *)self->codeBase;
	vmjitExec_t mem;

	if ( !hdr )
		return;
	mem = hdr->mem;
	VM_JitFreeExec( &mem );
	self->codeBase = NULL;
}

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
	/* a branch to the end, or a fall off it */
	st.insOfs[count] = st.len;
	VMJIT_EMIT( &st, "\xe9" );
	VM_JitRel( &st, VMJIT_TO_ERROR );
	if ( st.overflow )
		goto fail;

	/* [header][code] */
	headerSize = (int)( ( sizeof( vmjitHeader_t ) + 15 ) & ~15 );
	codeOfs = headerSize;
	total = (size_t)codeOfs + st.len;
	if ( !VM_JitAllocExec( &mem, total ) )
		goto fail;

	for ( i = 0; i < st.numPatches; i++ ) {
		const vmjitPatch_t *p = &st.patches[i];
		int to = p->target == VMJIT_TO_ERROR ? st.errorOfs
			: p->target == VMJIT_TO_EXIT ? st.exitOfs
			: st.insOfs[p->target] < 0 ? st.errorOfs : st.insOfs[p->target];
		unsigned v = p->absolute ? (unsigned)(size_t)( mem.exec + codeOfs + to )
			: (unsigned)( to - ( p->pos + 4 ) );

		st.buf[p->pos] = (byte)( v & 0xff );
		st.buf[p->pos + 1] = (byte)( ( v >> 8 ) & 0xff );
		st.buf[p->pos + 2] = (byte)( ( v >> 16 ) & 0xff );
		st.buf[p->pos + 3] = (byte)( ( v >> 24 ) & 0xff );
	}

	memset( mem.write, 0, headerSize );
	memcpy( mem.write + codeOfs, st.buf, st.len );
	((vmjitHeader_t *)mem.write)->mem = mem;

	for ( i = 0; i < count; i++ )
		vm->instructionPointers[i] = (intptr_t)( mem.exec + codeOfs
			+ ( st.insOfs[i] < 0 ? st.errorOfs : st.insOfs[i] ) );

	if ( !VM_JitProtectExec( &mem ) ) {
		VM_JitFreeExec( &mem );
		goto fail;
	}

	vm->codeBase = mem.exec;
	vm->entryOfs = codeOfs;
	vm->destroy = VM_JitDestroy;
	vm->compiled = qtrue;
	Com_Printf( "VM %s: compiled %d instructions to %d bytes of x86\n", vm->name, count, st.len );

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

#endif
