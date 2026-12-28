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

/* What the QVM compilers share: vm_jit.c */

#ifndef VM_JIT_H
#define VM_JIT_H

typedef struct {
	int		op;
	int		operand;
	int		intPc;		/* the interpreter's code position of it */
} vmjitIns_t;

qboolean VM_JitDecode( vmHeader_t *header, vmjitIns_t *ins );
void VM_JitMarkTargets( vm_t *vm, const vmHeader_t *header, const vmjitIns_t *ins, int count, byte *target );

qboolean VM_JitLoops( const vmjitIns_t *ins, int i );

/* What VM_JitAnalyze finds out about an instruction */
#define VMJIT_MAX_DEPTH		60	/* values a function may have on the operand stack */

typedef struct {
	byte		depth;		/* values of its function on the operand stack before it */
	byte		flags;
} vmjitInfo_t;

#define VMJIT_KEEP		1	/* its result has to be in its operand stack slot */
#define VMJIT_FLOAT		2	/* its result is for a float instruction */
#define VMJIT_TO_FUNC		4	/* CONST: the function that the CALL after it is to */

int VM_JitGoesTo( const vmjitIns_t *ins, const byte *target, int i );
qboolean VM_JitAnalyze( const vm_t *vm, const vmjitIns_t *ins, int count, const byte *target,
	vmjitInfo_t *info );

/* called from compiled code */
int VM_JitSyscall( vm_t *vm, int programStack, int target );
void VM_JitBlockCopy( int dest, int src, int n );
void VM_JitError( vm_t *vm );

/* Memory for compiled code: written at write, then, after VM_JitProtectExec,
 * run at exec. Those are the same address everywhere but on the Switch. */
typedef struct {
	byte		*write;
	byte		*exec;
	size_t		size;
	void		*os;		/* the Switch's Jit */
} vmjitExec_t;

qboolean VM_JitAllocExec( vmjitExec_t *mem, size_t size );
qboolean VM_JitProtectExec( vmjitExec_t *mem );
void VM_JitFreeExec( vmjitExec_t *mem );

#endif
