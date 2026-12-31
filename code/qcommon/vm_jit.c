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

/* What the QVM compilers (vm_x86.c, vm_aarch64.c, vm_armv7.c)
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
#include <stdlib.h>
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
		int t, stored;

		memcpy( &stored, data + i, 4 );
		t = LittleLong( stored );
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
Analysis

What q3lcc writes keeps to rules that a .qvm need not: a function is all the
instructions from its ENTER to the next, code gets to it through that ENTER only
and leaves it by a LEAVE of the same size, and at each instruction the operand
stack has as many values of the function's however the code got there. A
compiler can keep the values in registers then.
=================
*/

/* how many values an instruction takes off the operand stack, and puts there */
static void VM_JitStackUse( int op, int *pops, int *pushes ) {
	*pops = *pushes = 0;
	switch ( op ) {
	case OP_PUSH: case OP_CONST: case OP_LOCAL:
		*pushes = 1;
		break;
	case OP_LEAVE: case OP_POP: case OP_JUMP: case OP_ARG:
		*pops = 1;
		break;
	case OP_CALL: case OP_LOAD1: case OP_LOAD2: case OP_LOAD4:
	case OP_SEX8: case OP_SEX16: case OP_NEGI: case OP_BCOM: case OP_NEGF:
	case OP_CVIF: case OP_CVFI:
		*pops = *pushes = 1;
		break;
	case OP_STORE1: case OP_STORE2: case OP_STORE4: case OP_BLOCK_COPY:
		*pops = 2;
		break;
	default:
		if ( op >= OP_EQ && op <= OP_GEF ) {
			*pops = 2;
		} else if ( op >= OP_ADD && op <= OP_MULF ) {
			*pops = 2;
			*pushes = 1;
		}
		break;
	}
}

static qboolean VM_JitIsFloatOp( int op ) {
	return ( op >= OP_EQF && op <= OP_GEF ) || ( op >= OP_ADDF && op <= OP_MULF ) || op == OP_CVFI
		? qtrue : qfalse;
}

/* the place in its function that an instruction goes to, if it is known; -1 */
int VM_JitGoesTo( const vmjitIns_t *ins, const byte *target, int i ) {
	if ( ins[i].op >= OP_EQ && ins[i].op <= OP_GEF )
		return ins[i].operand;
	if ( ins[i].op == OP_JUMP && !target[i] && ins[i - 1].op == OP_CONST )
		return ins[i - 1].operand;
	return -1;
}

/* One function, from its ENTER at first to before end: the depth at each
 * instruction, and what uses the values. False if it breaks a rule. */
static qboolean VM_JitAnalyzeFunction( const vmjitIns_t *ins, int first, int end, const byte *target,
	vmjitInfo_t *info ) {
	int from[VMJIT_MAX_DEPTH + 1];		/* what put each value there */
	int depth = 0, i, k;
	int jumped = 0;				/* the depth at a computed jump, so at its cases */
	qboolean reached = qtrue;

	for ( i = first; i < end; i++ ) {
		int op = ins[i].op, pops, pushes, to;

		/* depth 255 is one that is not known yet */
		if ( !reached ) {
			depth = info[i].depth == 255 ? jumped : info[i].depth;
			for ( k = 1; k <= depth; k++ )
				from[k] = -1;
			reached = qtrue;
		} else if ( info[i].depth != 255 ) {
			if ( info[i].depth != depth )
				return qfalse;
			for ( k = 1; k <= depth; k++ )
				from[k] = -1;		/* from here or there */
		}
		info[i].depth = (byte)depth;

		VM_JitStackUse( op, &pops, &pushes );
		if ( depth < pops || depth - pops + pushes > VMJIT_MAX_DEPTH )
			return qfalse;
		if ( VM_JitIsFloatOp( op ) ) {
			for ( k = 0; k < pops; k++ )
				if ( from[depth - k] >= 0 )
					info[from[depth - k]].flags |= VMJIT_FLOAT;
		}
		depth += pushes - pops;
		if ( pushes )
			from[depth] = i;

		switch ( op ) {
		case OP_ENTER:
			if ( i != first )
				return qfalse;
			break;
		case OP_LEAVE:
			if ( ins[i].operand != ins[first].operand || depth )
				return qfalse;
			reached = qfalse;
			break;
		case OP_CALL:
			if ( !target[i] && ins[i - 1].op == OP_CONST && ins[i - 1].operand >= 0 )
				info[i - 1].flags |= VMJIT_TO_FUNC;
			/* one that has system calls only is over soon, and those count */
			if ( target[i] || ins[i - 1].op != OP_CONST || ins[i - 1].operand >= 0 )
				info[first].flags |= VMJIT_CALLS;
			break;
		case OP_JUMP:
			reached = qfalse;
			if ( VM_JitGoesTo( ins, target, i ) == -1 )
				jumped = depth;
			break;
		default:
			break;
		}

		to = VM_JitGoesTo( ins, target, i );
		if ( to != -1 ) {
			if ( to <= first || to >= end )
				return qfalse;
			if ( info[to].depth == 255 )
				info[to].depth = (byte)depth;
			else if ( info[to].depth != depth )
				return qfalse;
		}
	}
	return reached ? qfalse : qtrue;		/* it does not run on into the next */
}

/* A PUSH puts nothing on the stack: its value is what was there last, so the
 * instruction that put it there has to write it. A set of slots, from slot 1
 * up, for each instruction: those that may be read by a PUSH before anything
 * else is put there. Against the order of the code, until nothing changes.
 * True if something did in what the function's callers have to know. */
typedef struct {
	unsigned	lo, hi;
} vmjitSlots_t;

static void VM_JitSlotsAdd( vmjitSlots_t *to, vmjitSlots_t what ) {
	to->lo |= what.lo;
	to->hi |= what.hi;
}

static qboolean VM_JitSlotsHas( vmjitSlots_t s, int slot ) {
	return ( slot < 32 ? s.lo >> slot : s.hi >> ( slot - 32 ) ) & 1 ? qtrue : qfalse;
}

static qboolean VM_JitReadsUnset( const vmjitIns_t *ins, int first, int end, const byte *target,
	vmjitInfo_t *info, vmjitSlots_t *slots ) {
	const vmjitSlots_t entry = slots[first];
	vmjitSlots_t anywhere;		/* a computed jump may go to any target of it */
	qboolean changed = qtrue;
	int i;

	anywhere.lo = anywhere.hi = 0;
	while ( changed ) {
		vmjitSlots_t after;

		changed = qfalse;
		after.lo = after.hi = 0;
		for ( i = end - 1; i >= first; i-- ) {
			int op = ins[i].op, pops, pushes, to = VM_JitGoesTo( ins, target, i ), slot;

			if ( op == OP_LEAVE || op == OP_JUMP )
				after.lo = after.hi = 0;
			if ( to != -1 )
				VM_JitSlotsAdd( &after, slots[to] );
			else if ( op == OP_JUMP )
				VM_JitSlotsAdd( &after, anywhere );

			VM_JitStackUse( op, &pops, &pushes );
			slot = info[i].depth - pops + 1;
			if ( op == OP_PUSH ) {
				if ( slot < 32 )
					after.lo |= 1u << slot;
				else
					after.hi |= 1u << ( slot - 32 );
			} else if ( pushes ) {
				if ( VM_JitSlotsHas( after, slot ) )
					info[i].flags |= VMJIT_KEEP;
				if ( slot < 32 )
					after.lo &= ~( 1u << slot );
				else
					after.hi &= ~( 1u << ( slot - 32 ) );
				/* a function finds its address there, which the call took */
				if ( op == OP_CALL && ( !( info[i - 1].flags & VMJIT_TO_FUNC )
						|| VM_JitSlotsHas( slots[ins[i - 1].operand], 1 ) ) ) {
					if ( slot < 32 )
						after.lo |= 1u << slot;
					else
						after.hi |= 1u << ( slot - 32 );
				}
			}
			if ( after.lo & ~slots[i].lo || after.hi & ~slots[i].hi ) {
				VM_JitSlotsAdd( &slots[i], after );
				changed = qtrue;
			}
			if ( target[i] )
				VM_JitSlotsAdd( &anywhere, after );
		}
	}
	return entry.lo != slots[first].lo || entry.hi != slots[first].hi ? qtrue : qfalse;
}

/* The whole program; false if a compiler cannot go by the rules */
qboolean VM_JitAnalyze( const vm_t *vm, const vmjitIns_t *ins, int count, const byte *target,
	vmjitInfo_t *info ) {
	vmjitSlots_t *slots;
	qboolean changed = qtrue;
	int first, end, i;

	for ( i = 0; i < count; i++ ) {
		info[i].depth = 255;
		info[i].flags = 0;
	}
	if ( count < 1 || ins[0].op != OP_ENTER )
		return qfalse;
	for ( first = 0; first < count; first = end ) {
		for ( end = first + 1; end < count && ins[end].op != OP_ENTER; end++ )
			;
		if ( ins[first].operand < 0 || ins[first].operand > vm->dataMask || ( ins[first].operand & 3 )
				|| !VM_JitAnalyzeFunction( ins, first, end, target, info ) )
			return qfalse;
	}
	for ( i = 0; i < count; i++ ) {
		if ( ( info[i].flags & VMJIT_TO_FUNC )
				&& ( ins[i].operand >= count || ins[ins[i].operand].op != OP_ENTER ) )
			return qfalse;
	}

	slots = (vmjitSlots_t *)calloc( (size_t)count, sizeof( *slots ) );
	if ( !slots )
		return qfalse;
	while ( changed ) {
		changed = qfalse;
		for ( first = 0; first < count; first = end ) {
			for ( end = first + 1; end < count && ins[end].op != OP_ENTER; end++ )
				;
			if ( VM_JitReadsUnset( ins, first, end, target, info, slots ) )
				changed = qtrue;
		}
	}
	free( slots );
	return qtrue;
}

/*
=================
Values
=================
*/

/* All values are in their slots: how each place that is jumped to starts */
void VM_JitStart( vmjitValues_t *v, int depth ) {
	int k;

	for ( k = 1; k <= depth; k++ )
		v->value[k].kind = VMJIT_IN_SLOT;
	memset( v->regHas, 0, sizeof( v->regHas ) );
	memset( v->floatHas, 0, sizeof( v->floatHas ) );
	v->regLock = v->floatLock = 0;
	v->depth = depth;
}

/* one more value, of which the instruction then says where it is */
int VM_JitNew( vmjitValues_t *v ) {
	v->depth++;
	v->value[v->depth].kind = VMJIT_IN_SLOT;
	return v->depth;
}

/* takes a value out of its register, which is free then */
void VM_JitRelease( vmjitValues_t *v, int k ) {
	vmjitValue_t *val = &v->value[k];

	if ( val->kind == VMJIT_IN_REG )
		v->regHas[val->v] = 0;
	else if ( val->kind == VMJIT_IN_FLOAT )
		v->floatHas[val->v] = 0;
	val->kind = VMJIT_IN_SLOT;
}

/* the value on top is no more */
void VM_JitDrop( vmjitValues_t *v ) {
	VM_JitRelease( v, v->depth );
	v->depth--;
}

/* moves a value to its slot */
void VM_JitSpill( vmjitValues_t *v, int k ) {
	v->write( v, k );
	VM_JitRelease( v, k );
}

/* all values up to k; those in registers first, which leaves some for the rest */
void VM_JitSpillAll( vmjitValues_t *v, int k ) {
	int i;

	for ( i = 1; i <= k; i++ )
		if ( v->value[i].kind == VMJIT_IN_REG || v->value[i].kind == VMJIT_IN_FLOAT )
			VM_JitSpill( v, i );
	for ( i = 1; i <= k; i++ )
		if ( v->value[i].kind != VMJIT_IN_SLOT )
			VM_JitSpill( v, i );
}

void VM_JitInReg( vmjitValues_t *v, int k, int reg ) {
	v->value[k].kind = VMJIT_IN_REG;
	v->value[k].v = reg;
	v->regHas[reg] = k;
}

void VM_JitInFloat( vmjitValues_t *v, int k, int reg ) {
	v->value[k].kind = VMJIT_IN_FLOAT;
	v->value[k].v = reg;
	v->floatHas[reg] = k;
}

/* A register that is not in use: if there is none, that of the value that is
 * furthest down, which is the last to be needed. It is not locked and has no
 * value yet. (An instruction locks three at most.) */
static int VM_JitTake( vmjitValues_t *v, unsigned usable, const int *has ) {
	int reg, best = -1;

	for ( reg = 0; reg < 32; reg++ ) {
		if ( !( usable >> reg & 1 ) )
			continue;
		if ( !has[reg] )
			return reg;
		if ( best < 0 || has[reg] < has[best] )
			best = reg;
	}
	VM_JitSpill( v, has[best] );
	return best;
}

int VM_JitTakeReg( vmjitValues_t *v ) {
	return VM_JitTake( v, v->regs & ~v->regLock, v->regHas );
}

int VM_JitTakeFloat( vmjitValues_t *v ) {
	return VM_JitTake( v, v->floats & ~v->floatLock, v->floatHas );
}

/* moves a value to a register that is free */
static void VM_JitToReg( vmjitValues_t *v, int k, int reg ) {
	v->copy( v, k, reg );
	VM_JitRelease( v, k );
	VM_JitInReg( v, k, reg );
}

/* a value in a register, which it returns, locked */
int VM_JitReg( vmjitValues_t *v, int k ) {
	if ( v->value[k].kind != VMJIT_IN_REG )
		VM_JitToReg( v, k, VM_JitTakeReg( v ) );
	v->regLock |= 1u << v->value[k].v;
	return v->value[k].v;
}

/* empties a register for an instruction that has to have it, and locks it */
void VM_JitClaimReg( vmjitValues_t *v, int reg ) {
	int k = v->regHas[reg];

	v->regLock |= 1u << reg;
	if ( k )
		VM_JitToReg( v, k, VM_JitTakeReg( v ) );
}

/* a value in that register, locked */
void VM_JitRegIs( vmjitValues_t *v, int k, int reg ) {
	if ( v->value[k].kind != VMJIT_IN_REG || v->value[k].v != reg ) {
		VM_JitClaimReg( v, reg );
		VM_JitToReg( v, k, reg );
	}
	v->regLock |= 1u << reg;
}

/* how far a power of two is shifted; -1 for what is none */
int VM_JitPowerOf2( int c ) {
	int n = 0;

	if ( !c || ( c & (int)( (unsigned)c - 1 ) ) )
		return -1;
	while ( (unsigned)c >> n != 1 )
		n++;
	return n;
}

/* Makes one of the two values on top if they are constants, or an address in the
 * frame and a constant; false if the instruction is left to the code. */
qboolean VM_JitFold( vmjitValues_t *v, int op ) {
	vmjitValue_t *a = &v->value[v->depth - 1], *b = &v->value[v->depth];
	unsigned x = (unsigned)a->v, y = (unsigned)b->v;

	if ( b->kind == VMJIT_IS_LOCAL && a->kind == VMJIT_IS_CONST && op == OP_ADD )
		a->kind = VMJIT_IS_LOCAL;
	else if ( b->kind != VMJIT_IS_CONST || ( a->kind != VMJIT_IS_CONST
			&& !( a->kind == VMJIT_IS_LOCAL && ( op == OP_ADD || op == OP_SUB ) ) ) )
		return qfalse;
	switch ( op ) {
	case OP_ADD:  x += y; break;
	case OP_SUB:  x -= y; break;
	case OP_BAND: x &= y; break;
	case OP_BOR:  x |= y; break;
	case OP_BXOR: x ^= y; break;
	case OP_MULI: case OP_MULU: x *= y; break;
	case OP_LSH:  x <<= y & 31; break;
	case OP_RSHU: x >>= y & 31; break;
	default:
		return qfalse;
	}
	a->v = (int)x;
	VM_JitDrop( v );
	return qtrue;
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
 *   (what does that is there from macOS 11 on, which all of these Macs have,
 *   whatever older version the core is built for)
 * - the Switch (libnx) maps it twice, once to write and once to run, and only
 *   where the homebrew loader has the system calls for it */
#if defined( __APPLE__ ) && defined( __aarch64__ )
#if defined( __clang__ )
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wunguarded-availability-new"
#endif
static void VM_JitSetExec( int exec ) {
	pthread_jit_write_protect_np( exec );
}
#if defined( __clang__ )
#pragma clang diagnostic pop
#endif
#endif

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
	VM_JitSetExec( 0 );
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
	VM_JitSetExec( 1 );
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
