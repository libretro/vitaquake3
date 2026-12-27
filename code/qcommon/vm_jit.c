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

/* What the QVM compilers (vm_x86_64.c, vm_aarch64.c, vm_armv7.c, vm_x86.c)
 * share: decoding the bytecode, finding the instructions code can jump to,
 * what compiled code calls, and executable memory. */

#include "vm_local.h"
#include "vm_jit.h"

#ifndef NO_VM_COMPILED

#if defined( _WIN32 )
#include <windows.h>
#elif defined( VMJIT_LIBNX )
#include <stdlib.h>
#include <switch/result.h>
#include <switch/kernel/jit.h>
#else
#include <sys/mman.h>
#endif
#if defined( __APPLE__ ) && defined( __aarch64__ )
#include <pthread.h>
#endif
#include <string.h>

/*
=================
Decoding
=================
*/

qboolean VM_JitDecode( vmHeader_t *header, vmjitIns_t *ins ) {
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

/* Whether a jump is one through the table of a switch, as q3lcc writes them:
 * its last instructions add the table's address, a constant, and load. */
static qboolean VM_JitIsSwitch( const vmjitIns_t *ins, int i ) {
	return i >= 3 && ins[i - 1].op == OP_LOAD4 && ins[i - 2].op == OP_ADD
		&& ins[i - 3].op == OP_CONST ? qtrue : qfalse;
}

/* Instructions code can arrive at other than from the one before: branch
 * and jump table targets, functions, and the returns from calls.
 *
 * The first format of a .qvm, which is that of Quake III's own, has no list of
 * the jump table targets. The tables are in its data, though, among the words
 * there: q3asm puts every address into that segment. Those that could be an
 * instruction's are taken for one. If a computed jump is not a switch's, any
 * instruction is a target. */
void VM_JitMarkTargets( vm_t *vm, const vmHeader_t *header, const vmjitIns_t *ins, int count, byte *target ) {
	const byte *data = (const byte *)header + header->dataOffset;
	qboolean switches = qfalse;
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
			else if ( i + 1 < count && ins[i + 1].op == OP_JUMP && ins[i].operand >= 0
				&& ins[i].operand < count )
				target[ins[i].operand] = 1;
			break;
		case OP_JUMP:
			/* (none is the first instruction of a program that runs) */
			if ( i == 0 )
				break;
			if ( vm->jumpTableTargets || ins[i - 1].op == OP_CONST )
				break;
			if ( !VM_JitIsSwitch( ins, i ) ) {
				memset( target, 1, count + 1 );
				return;
			}
			switches = qtrue;
			break;
		default:
			break;
		}
	}
	for ( i = 0; switches && i + 4 <= header->dataLength; i += 4 ) {
		int t;

		memcpy( &t, data + i, 4 );
		t = LittleLong( t );
		if ( t >= 0 && t < count )
			target[t] = 1;
	}
	for ( i = 0; i < vm->numJumpTableTargets; i++ ) {
		int t = ((int *)vm->jumpTableTargets)[i];

		if ( t >= 0 && t < count )
			target[t] = 1;
	}
}

/* Whether an instruction may be the end of a loop: a branch back, or a jump to
 * where is not known to be further on. Those are counted. */
qboolean VM_JitLoops( const vmjitIns_t *ins, int i ) {
	if ( ins[i].op >= OP_EQ && ins[i].op <= OP_GEF )
		return ins[i].operand <= i ? qtrue : qfalse;
	return ins[i].op == OP_JUMP && !( i > 0 && ins[i - 1].op == OP_CONST && ins[i - 1].operand > i )
		? qtrue : qfalse;
}

/*
=================
Called from compiled code
=================
*/

/* A system call, as OP_CALL to a negative address in the interpreter does it
 * once it has saved the return position at image[programStack]. */
int VM_JitSyscall( vm_t *vm, int programStack, int target ) {
	int *stack = (int *)&vm->dataBase[programStack];

	vm->programStack = programStack - 4;
	stack[1] = -1 - target;
	return VM_CallSystem( vm, stack + 1 );
}

void VM_JitBlockCopy( int dest, int src, int n ) {
	VM_BlockCopy( (unsigned)dest, (unsigned)src, (size_t)(unsigned)n );
}

void VM_JitError( vm_t *vm ) {
	Com_Error( ERR_DROP, "VM %s: jump, call or return out of range, or a loop without end", vm->name );
}

/*
=================
Executable memory
=================
*/

/* Three ways to it:
 * - elsewhere, pages that are writable first and executable instead after
 * - ARM64 macOS lets a signed app like RetroArch have such memory only with
 *   MAP_JIT; it is writable or executable by thread, and each thread starts
 *   with executable
 * - the Switch (libnx) maps it twice, once to write and once to run, and only
 *   where the homebrew loader has the system calls for it */
qboolean VM_JitAllocExec( vmjitExec_t *mem, size_t size ) {
#if defined( VMJIT_LIBNX )
	Jit *jit = (Jit *)calloc( 1, sizeof( *jit ) );

	memset( mem, 0, sizeof( *mem ) );
	if ( !jit )
		return qfalse;
	if ( R_FAILED( jitCreate( jit, size ) ) ) {
		free( jit );
		return qfalse;
	}
	mem->os = jit;
	mem->size = size;
	if ( R_FAILED( jitTransitionToWritable( jit ) ) ) {
		VM_JitFreeExec( mem );
		return qfalse;
	}
	mem->write = (byte *)jitGetRwAddr( jit );
	mem->exec = (byte *)jitGetRxAddr( jit );
	return qtrue;
#else
	void *p;

	memset( mem, 0, sizeof( *mem ) );
#if defined( _WIN32 )
	p = VirtualAlloc( NULL, size, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE );
	if ( !p )
		return qfalse;
#elif defined( __APPLE__ ) && defined( __aarch64__ )
	p = mmap( NULL, size, PROT_READ | PROT_WRITE | PROT_EXEC,
		MAP_PRIVATE | MAP_ANONYMOUS | MAP_JIT, -1, 0 );
	if ( p == MAP_FAILED )
		return qfalse;
	pthread_jit_write_protect_np( 0 );
#else
	p = mmap( NULL, size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0 );
	if ( p == MAP_FAILED )
		return qfalse;
#endif
	mem->write = mem->exec = (byte *)p;
	mem->size = size;
	return qtrue;
#endif
}

/* After this nothing is written to it. */
qboolean VM_JitProtectExec( vmjitExec_t *mem ) {
#if defined( _WIN32 )
	DWORD old;

	if ( !VirtualProtect( mem->exec, mem->size, PAGE_EXECUTE_READ, &old ) )
		return qfalse;
	FlushInstructionCache( GetCurrentProcess(), mem->exec, mem->size );
	return qtrue;
#elif defined( VMJIT_LIBNX )
	/* flushes the caches as well */
	return R_SUCCEEDED( jitTransitionToExecutable( (Jit *)mem->os ) ) ? qtrue : qfalse;
#else
#if defined( __APPLE__ ) && defined( __aarch64__ )
	pthread_jit_write_protect_np( 1 );
#else
	if ( mprotect( mem->exec, mem->size, PROT_READ | PROT_EXEC ) != 0 )
		return qfalse;
#endif
	__builtin___clear_cache( (char *)mem->exec, (char *)mem->exec + mem->size );
	return qtrue;
#endif
}

void VM_JitFreeExec( vmjitExec_t *mem ) {
#if defined( _WIN32 )
	VirtualFree( mem->exec, 0, MEM_RELEASE );
#elif defined( VMJIT_LIBNX )
	jitClose( (Jit *)mem->os );
	free( mem->os );
#else
	munmap( mem->exec, mem->size );
#endif
}

#endif
