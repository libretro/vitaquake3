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
void VM_JitMarkTargets( vm_t *vm, const vmjitIns_t *ins, int count, byte *target );
byte *VM_JitAllocExec( size_t size );
qboolean VM_JitProtectExec( byte *mem, size_t size );
void VM_JitFreeExec( byte *mem, size_t size );

#endif
