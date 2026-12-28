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
#include "q_shared.h"
#include "qcommon.h"

/* VMs are compiled to native code on x86-64 Windows, Linux, Android and macOS
 * and on 32-bit x86 Windows, Linux and Android (vm_x86.c), on ARM64 Linux,
 * Android, macOS and the Switch (vm_aarch64.c; VMJIT_LIBNX is the Makefile's for
 * libnx), and on ARMv7 Linux, webOS and Android with an FPU (vm_armv7.c), where a
 * process may make memory executable; if it cannot, or with NO_VM_COMPILED given,
 * they are interpreted, as on every other platform. */
#if defined( __APPLE__ )
#include <TargetConditionals.h>
#endif
#if !defined( NO_VM_COMPILED ) && !( ( defined( __x86_64__ ) || defined( _M_X64 ) ) \
	&& ( defined( _WIN32 ) || defined( __linux__ ) \
		|| ( defined( __APPLE__ ) && !TARGET_OS_IPHONE ) ) ) \
	&& !( defined( __aarch64__ ) && ( defined( __linux__ ) || defined( VMJIT_LIBNX ) \
		|| ( defined( __APPLE__ ) && !TARGET_OS_IPHONE ) ) ) \
	&& !( defined( __arm__ ) && defined( __linux__ ) && defined( __ARMEL__ ) \
		&& defined( __ARM_ARCH ) && __ARM_ARCH >= 7 && defined( __ARM_FP ) ) \
	&& !( ( defined( __i386__ ) || defined( _M_IX86 ) ) \
		&& ( defined( _WIN32 ) || defined( __linux__ ) ) )
#define NO_VM_COMPILED
#endif

// Max number of arguments to pass from engine to vm's vmMain function.
// command number + 12 arguments
#define MAX_VMMAIN_ARGS 13

// Max number of arguments to pass from a vm to engine's syscall handler function for the vm.
// syscall number + 15 arguments
#define MAX_VMSYSCALL_ARGS 16

// don't change, this is hardcoded into x86 VMs, opStack protection relies
// on this
#define	OPSTACK_SIZE	1024
#define	OPSTACK_MASK	(OPSTACK_SIZE-1)

// don't change
// Hardcoded in q3asm a reserved at end of bss
#define	PROGRAM_STACK_SIZE	0x10000
#define	PROGRAM_STACK_MASK	(PROGRAM_STACK_SIZE-1)

/* Past a VM's data, zero: what the engine reads or writes for it at an address
 * in the data, a structure or the end of a string, may run on there. What has a
 * length of its own is checked against the data (VM_CheckRange). */
#define	VM_DATA_GUARD		0x10000

typedef enum {
	OP_UNDEF, 

	OP_IGNORE, 

	OP_BREAK,

	OP_ENTER,
	OP_LEAVE,
	OP_CALL,
	OP_PUSH,
	OP_POP,

	OP_CONST,
	OP_LOCAL,

	OP_JUMP,

	//-------------------

	OP_EQ,
	OP_NE,

	OP_LTI,
	OP_LEI,
	OP_GTI,
	OP_GEI,

	OP_LTU,
	OP_LEU,
	OP_GTU,
	OP_GEU,

	OP_EQF,
	OP_NEF,

	OP_LTF,
	OP_LEF,
	OP_GTF,
	OP_GEF,

	//-------------------

	OP_LOAD1,
	OP_LOAD2,
	OP_LOAD4,
	OP_STORE1,
	OP_STORE2,
	OP_STORE4,				// *(stack[top-1]) = stack[top]
	OP_ARG,

	OP_BLOCK_COPY,

	//-------------------

	OP_SEX8,
	OP_SEX16,

	OP_NEGI,
	OP_ADD,
	OP_SUB,
	OP_DIVI,
	OP_DIVU,
	OP_MODI,
	OP_MODU,
	OP_MULI,
	OP_MULU,

	OP_BAND,
	OP_BOR,
	OP_BXOR,
	OP_BCOM,

	OP_LSH,
	OP_RSHI,
	OP_RSHU,

	OP_NEGF,
	OP_ADDF,
	OP_SUBF,
	OP_DIVF,
	OP_MULF,

	OP_CVIF,
	OP_CVFI
} opcode_t;



typedef int	vmptr_t;

typedef struct vmSymbol_s {
	struct vmSymbol_s	*next;
	int		symValue;
	int		profileCount;
	char	symName[1];		// variable sized
} vmSymbol_t;

#define	VM_OFFSET_PROGRAM_STACK		0
#define	VM_OFFSET_SYSTEM_CALL		4

struct vm_s {
    // DO NOT MOVE OR CHANGE THESE WITHOUT CHANGING THE VM_OFFSET_* DEFINES
    // USED BY THE ASM CODE
    int			programStack;		// the vm may be recursively entered
    intptr_t			(*systemCall)( intptr_t *parms );

	//------------------------------------
   
	char		name[MAX_QPATH];
	void	*searchPath;				// hint for FS_ReadFileDir()

	// for dynamic linked modules
	void		*dllHandle;
	intptr_t			(QDECL *entryPoint)( int callNum, ... );
	void (*destroy)(vm_t* self);

	// for interpreted modules
	qboolean	currentlyInterpreting;

	qboolean	compiled;
	byte		*codeBase;
	int			entryOfs;
	int			codeLength;

	intptr_t	*instructionPointers;
	int			instructionCount;

	byte		*dataBase;
	int			dataMask;
	int			dataAlloc;			// actually allocated
	// (Wolfenstein's VMs allocate in there themselves)
	int			heapLength;			// length of QVMs data
	int			heapAlloc;			// QVM's current allocate point
	int			heapAllocTop;		// QVM's current temporary memory allocate point

	int			stackBottom;		// if programStack < stackBottom, error

	int			numSymbols;
	struct vmSymbol_s	*symbols;

	int			callLevel;		// counts recursive VM_Call
	int			breakFunction;		// increment breakCount on function entry to this
	int			breakCount;

	byte		*jumpTableTargets;
	int			numJumpTableTargets;

	struct vmImage_s	*image;		/* what it shares with the next of its kind (vm.c) */

	qboolean	failed;			/* not to be called again */
};


extern	vm_t	*currentVM;
extern	vm_t	*lastVM;
extern	int		vm_debugLevel;

void VM_Compile( vm_t *vm, vmHeader_t *header );
int	VM_CallCompiled( vm_t *vm, int *args );

void VM_PrepareInterpreter( vm_t *vm, vmHeader_t *header );
int	VM_CallInterpreted( vm_t *vm, int *args );

vmSymbol_t *VM_ValueToFunctionSymbol( vm_t *vm, int value );
int VM_SymbolToValue( vm_t *vm, const char *symbol );
const char *VM_ValueToSymbol( vm_t *vm, int value );
void VM_LogSyscalls( int *args );

/* How many times one call of a VM may jump, back in compiled code, or call a
 * function, in compiled code one that calls others, until it is taken for one
 * that never ends. The steps of a program and not time, so that it
 * is the same on every machine. */
#ifndef VM_LOOP_LIMIT
#define VM_LOOP_LIMIT		0x10000000
#endif
/* a system call counts as this many of them */
#define VM_LOOP_SYSCALL		64

/* The program stack is where every call of compiled and interpreted code writes
 * its return position, and is read from by the engine: each checks that it is in
 * the data before it does. */
#define VM_STACK_IN_DATA( programStack, dataMask )	( !( (programStack) & ~(dataMask) ) )

void VM_BlockCopy(unsigned int dest, unsigned int src, size_t n);

/* The engine's system call with the arguments at args, on the VM's stack: the
 * call's number, then up to MAX_VMSYSCALL_ARGS - 1 more. The engine wants
 * them as wide as a pointer; where an int is, it reads them where they are. */
static ID_INLINE int VM_CallSystem( vm_t *vm, int *args ) {
	if ( sizeof( intptr_t ) == sizeof( int ) )
		return (int)vm->systemCall( (intptr_t *)args );
	else {
		intptr_t wide[MAX_VMSYSCALL_ARGS];
		/* One by one, which the volatile keeps a compiler to: the VM has just
		 * written them so, and a CPU makes a vector load of several such
		 * stores wait until they are in the cache. */
		const volatile int *from = args;
		int i;

		for ( i = 0; i < MAX_VMSYSCALL_ARGS; i++ )
			wide[i] = from[i];
		return (int)vm->systemCall( wide );
	}
}
