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
#include "vm_local.h"

//#define	DEBUG_VM
#ifdef DEBUG_VM
static char	*opnames[256] = {
	"OP_UNDEF", 

	"OP_IGNORE", 

	"OP_BREAK",

	"OP_ENTER",
	"OP_LEAVE",
	"OP_CALL",
	"OP_PUSH",
	"OP_POP",

	"OP_CONST",

	"OP_LOCAL",

	"OP_JUMP",

	//-------------------

	"OP_EQ",
	"OP_NE",

	"OP_LTI",
	"OP_LEI",
	"OP_GTI",
	"OP_GEI",

	"OP_LTU",
	"OP_LEU",
	"OP_GTU",
	"OP_GEU",

	"OP_EQF",
	"OP_NEF",

	"OP_LTF",
	"OP_LEF",
	"OP_GTF",
	"OP_GEF",

	//-------------------

	"OP_LOAD1",
	"OP_LOAD2",
	"OP_LOAD4",
	"OP_STORE1",
	"OP_STORE2",
	"OP_STORE4",
	"OP_ARG",

	"OP_BLOCK_COPY",

	//-------------------

	"OP_SEX8",
	"OP_SEX16",

	"OP_NEGI",
	"OP_ADD",
	"OP_SUB",
	"OP_DIVI",
	"OP_DIVU",
	"OP_MODI",
	"OP_MODU",
	"OP_MULI",
	"OP_MULU",

	"OP_BAND",
	"OP_BOR",
	"OP_BXOR",
	"OP_BCOM",

	"OP_LSH",
	"OP_RSHI",
	"OP_RSHU",

	"OP_NEGF",
	"OP_ADDF",
	"OP_SUBF",
	"OP_DIVF",
	"OP_MULF",

	"OP_CVIF",
	"OP_CVFI"
};
#endif

#if idppc

//FIXME: these, um... look the same to me
#if defined(__GNUC__)
static ID_INLINE unsigned int loadWord(void *addr) {
	unsigned int word;

	asm("lwbrx %0,0,%1" : "=r" (word) : "r" (addr));
	return word;
}
#else
static ID_INLINE unsigned int __lwbrx(register void *addr,
		register int offset) {
	register unsigned int word;

	asm("lwbrx %0,%2,%1" : "=r" (word) : "r" (addr), "b" (offset));
	return word;
}
#define loadWord(addr) __lwbrx(addr,0)
#endif

#else
    static ID_INLINE int loadWord(void *addr) {
	int word;
	memcpy(&word, addr, 4);
	return LittleLong(word);
    }
#endif

char *VM_Indent( vm_t *vm ) {
	static char	*string = "                                        ";
	if ( vm->callLevel > 20 ) {
		return string;
	}
	return string + 2 * ( 20 - vm->callLevel );
}

void VM_StackTrace( vm_t *vm, int programCounter, int programStack ) {
	int		count;

	count = 0;
	do {
		Com_Printf( "%s\n", VM_ValueToSymbol( vm, programCounter ) );
		programStack =  *(int *)&vm->dataBase[programStack+4];
		programCounter = *(int *)&vm->dataBase[programStack];
	} while ( programCounter != -1 && ++count < 32 );

}


/* GCC and Clang dispatch each instruction from the end of the one before.
 * Once a VM is loaded, each instruction's opcode slot holds where its
 * handler is, as an offset from vmint_ignore, so a dispatch is one load
 * and a jump. Other compilers use the switch on opcodes, as does a build
 * with VMINT_SWITCH defined, to test it. */
#if defined( __GNUC__ ) && !defined( DEBUG_VM ) && !defined( VMINT_SWITCH )
#define VMINT_THREADED 1
#define VMINT_CASE( op ) vmint_##op
#define VMINT_NEXT2 goto *(void *)( vmint_base + codeImage[ programCounter++ ] )
#define VMINT_NEXT do { r0 = opStack[opStackOfs]; r1 = opStack[(uint8_t) (opStackOfs - 1)]; \
	VMINT_NEXT2; } while ( 0 )
#else
#define VMINT_THREADED 0
#define VMINT_CASE( op ) case op
#define VMINT_NEXT2 goto nextInstruction2
#define VMINT_NEXT goto nextInstruction
#endif

/* a jump: one that is taken too often is taken for a loop without end */
#define VMINT_COUNT_LOOP do { if ( --jumpsLeft < 0 ) goto endless; } while ( 0 )

/* Instructions the interpreter fuses: the first instruction of a common
 * pair or triple takes one of these and does the work of all of them,
 * skipping the rest. Those are left as they were, so a jump to one of them
 * runs it as before. Each leaves the operand stack, above its top too, as
 * the instructions it stands for would. */
enum
{
	VMINT_OP_LOCAL_LOAD4 = 64,	/* LOCAL n, LOAD4 */
	VMINT_OP_CONST_LOAD4,		/* CONST a, LOAD4 */
	VMINT_OP_CONST_ADD,		/* CONST c, ADD */
	VMINT_OP_CONST_ADD_LOAD4,	/* CONST c, ADD, LOAD4 */
	VMINT_OP_CONST_EQ,		/* CONST c, EQ target; and so on */
	VMINT_OP_CONST_NE,
	VMINT_OP_CONST_LTI,
	VMINT_OP_CONST_LEI,
	VMINT_OP_CONST_GTI,
	VMINT_OP_CONST_GEI,
	VMINT_OP_LOCAL_COPY4,		/* LOCAL a, LOCAL b, LOAD4, STORE4 */
	VMINT_OP_LOCAL_LOAD4_ARG,	/* LOCAL n, LOAD4, ARG k */
	VMINT_OP_STORE4_LOCAL,		/* STORE4, LOCAL n */
	VMINT_OP_STORE4_LOCAL_LOAD4,	/* STORE4, LOCAL n, LOAD4 */
	VMINT_OP_LOCAL_SET_ADD,		/* LOCAL a, LOCAL b, LOAD4, CONST c, ADD, STORE4 */
	VMINT_OP_LOCAL_SET_SUB,		/* the same with SUB */
	VMINT_OP_CONST_STORE1,		/* CONST c, STORE1 */
	VMINT_OP_LOAD1_SEX8,		/* LOAD1, SEX8 */
	VMINT_OP_CONST_CALL,		/* CONST a, CALL */
	VMINT_OP_LOCAL_CONST_EQ,	/* LOCAL n, LOAD4, CONST c, EQ target; and so on */
	VMINT_OP_LOCAL_CONST_NE,
	VMINT_OP_LOCAL_CONST_LTI,
	VMINT_OP_LOCAL_CONST_LEI,
	VMINT_OP_LOCAL_CONST_GTI,
	VMINT_OP_LOCAL_CONST_GEI,
	VMINT_OP_LOCAL_CONST_STORE1,	/* LOCAL n, LOAD4, CONST c, STORE1 */
	VMINT_OP_LOCAL_LOCAL_ADD,	/* LOCAL a, LOAD4, LOCAL b, LOAD4, ADD */
	VMINT_OP_END,			/* after the last instruction */
	VMINT_OP_COUNT
};

static void VM_FuseInstructions( vm_t *vm, int count )
{
	int *code = (int *)vm->codeBase;
	const intptr_t *at = vm->instructionPointers;
	int i;

	/* bytes that are no opcode did nothing; they still do nothing */
	for ( i = 0; i < count; i++ )
		if ( (unsigned)code[at[i]] > OP_CVFI )
			code[at[i]] = OP_IGNORE;

	/* each looks only at instructions after it, which are not fused yet */
	for ( i = 0; i + 1 < count; i++ )
	{
		int op = code[at[i]], next = code[at[i + 1]];
		int next2 = i + 2 < count ? code[at[i + 2]] : -1;
		int next3 = i + 3 < count ? code[at[i + 3]] : -1;
		int next4 = i + 4 < count ? code[at[i + 4]] : -1;
		int next5 = i + 5 < count ? code[at[i + 5]] : -1;

		if ( op == OP_LOCAL && next == OP_LOCAL && next2 == OP_LOAD4 && next3 == OP_CONST
			&& ( next4 == OP_ADD || next4 == OP_SUB ) && next5 == OP_STORE4 )
			code[at[i]] = next4 == OP_ADD ? VMINT_OP_LOCAL_SET_ADD : VMINT_OP_LOCAL_SET_SUB;
		else if ( op == OP_LOAD1 && next == OP_SEX8 )
			code[at[i]] = VMINT_OP_LOAD1_SEX8;
		else if ( op == OP_LOCAL && next == OP_LOAD4 && next2 == OP_CONST && next3 >= OP_EQ && next3 <= OP_GEI )
			code[at[i]] = VMINT_OP_LOCAL_CONST_EQ + ( next3 - OP_EQ );
		else if ( op == OP_LOCAL && next == OP_LOAD4 && next2 == OP_CONST && next3 == OP_STORE1 )
			code[at[i]] = VMINT_OP_LOCAL_CONST_STORE1;
		else if ( op == OP_LOCAL && next == OP_LOAD4 && next2 == OP_LOCAL && next3 == OP_LOAD4 && next4 == OP_ADD )
			code[at[i]] = VMINT_OP_LOCAL_LOCAL_ADD;
		else if ( op == OP_LOCAL && next == OP_LOAD4 )
			code[at[i]] = next2 == OP_ARG ? VMINT_OP_LOCAL_LOAD4_ARG : VMINT_OP_LOCAL_LOAD4;
		else if ( op == OP_LOCAL && next == OP_LOCAL && next2 == OP_LOAD4 && next3 == OP_STORE4 )
			code[at[i]] = VMINT_OP_LOCAL_COPY4;
		else if ( op == OP_STORE4 && next == OP_LOCAL )
			code[at[i]] = next2 == OP_LOAD4 ? VMINT_OP_STORE4_LOCAL_LOAD4 : VMINT_OP_STORE4_LOCAL;
		else if ( op != OP_CONST )
			continue;
		else if ( next == OP_LOAD4 )
			code[at[i]] = VMINT_OP_CONST_LOAD4;
		else if ( next == OP_STORE1 )
			code[at[i]] = VMINT_OP_CONST_STORE1;
		else if ( next == OP_CALL )
			code[at[i]] = VMINT_OP_CONST_CALL;
		else if ( next == OP_ADD )
			code[at[i]] = ( i + 2 < count && code[at[i + 2]] == OP_LOAD4 )
				? VMINT_OP_CONST_ADD_LOAD4 : VMINT_OP_CONST_ADD;
		else if ( next == OP_EQ )
			code[at[i]] = VMINT_OP_CONST_EQ;
		else if ( next == OP_NE )
			code[at[i]] = VMINT_OP_CONST_NE;
		else if ( next == OP_LTI )
			code[at[i]] = VMINT_OP_CONST_LTI;
		else if ( next == OP_LEI )
			code[at[i]] = VMINT_OP_CONST_LEI;
		else if ( next == OP_GTI )
			code[at[i]] = VMINT_OP_CONST_GTI;
		else if ( next == OP_GEI )
			code[at[i]] = VMINT_OP_CONST_GEI;
	}
}

/*
====================
VM_PrepareInterpreter
====================
*/
void VM_PrepareInterpreter( vm_t *vm, vmHeader_t *header ) {
	int		op;
	int		byte_pc;
	int		int_pc;
	byte	*code;
	int		instruction;
	int		*codeBase;
	int		codeEnd;

	vm->codeBase = Hunk_Alloc( ( vm->codeLength + 1 ) * 4, h_high );			// we're now int aligned
//	memcpy( vm->codeBase, (byte *)header + header->codeOffset, vm->codeLength );

	// we don't need to translate the instructions, but we still need
	// to find each instructions starting point for jumps
	int_pc = byte_pc = 0;
	instruction = 0;
	code = (byte *)header + header->codeOffset;
	codeBase = (int *)vm->codeBase;

	// Copy and expand instructions to words while building instruction table
	while ( instruction < header->instructionCount ) {
		vm->instructionPointers[ instruction ] = int_pc;
		instruction++;

		// VM_LoadQVM has seen that every instruction is in the code
		op = (int)code[ byte_pc ];
		codeBase[int_pc] = op;

		byte_pc++;
		int_pc++;

		// these are the only opcodes that aren't a single byte
		switch ( op ) {
		case OP_ENTER:
		case OP_CONST:
		case OP_LOCAL:
		case OP_LEAVE:
		case OP_EQ:
		case OP_NE:
		case OP_LTI:
		case OP_LEI:
		case OP_GTI:
		case OP_GEI:
		case OP_LTU:
		case OP_LEU:
		case OP_GTU:
		case OP_GEU:
		case OP_EQF:
		case OP_NEF:
		case OP_LTF:
		case OP_LEF:
		case OP_GTF:
		case OP_GEF:
		case OP_BLOCK_COPY:
			codeBase[int_pc] = loadWord(&code[byte_pc]);
			byte_pc += 4;
			int_pc++;
			break;
		case OP_ARG:
			codeBase[int_pc] = (int)code[byte_pc];
			byte_pc++;
			int_pc++;
			break;
		default:
			break;
		}

	}
	// what falls or branches off the end ends here
	codeEnd = int_pc;
	codeBase[codeEnd] = VMINT_OP_END;

	int_pc = 0;
	instruction = 0;
	
	// Now that the code has been expanded to int-sized opcodes, we'll translate instruction index
	//into an index into codeBase[], which contains opcodes and operands.
	while ( instruction < header->instructionCount ) {
		op = codeBase[ int_pc ];
		instruction++;
		int_pc++;
		
		switch ( op ) {
		// These ops need to translate addresses in jumps from instruction index to int index
		case OP_EQ:
		case OP_NE:
		case OP_LTI:
		case OP_LEI:
		case OP_GTI:
		case OP_GEI:
		case OP_LTU:
		case OP_LEU:
		case OP_GTU:
		case OP_GEU:
		case OP_EQF:
		case OP_NEF:
		case OP_LTF:
		case OP_LEF:
		case OP_GTF:
		case OP_GEF:
			if(codeBase[int_pc] < 0 || codeBase[int_pc] > vm->instructionCount)
				Com_Error(ERR_DROP, "VM_PrepareInterpreter: Jump to invalid instruction number");

			// codeBase[pc] is the instruction index. Convert that into an offset into
			//the int-aligned codeBase[] by the lookup table.
			codeBase[int_pc] = codeBase[int_pc] == vm->instructionCount ? codeEnd
				: (int)vm->instructionPointers[codeBase[int_pc]];
			int_pc++;
			break;

		// These opcodes have an operand that isn't an instruction index
		case OP_ENTER:
		case OP_CONST:
		case OP_LOCAL:
		case OP_LEAVE:
		case OP_BLOCK_COPY:
		case OP_ARG:
			int_pc++;
			break;

		default:
			break;
		}

	}

	VM_FuseInstructions( vm, header->instructionCount );
#if VMINT_THREADED
	/* opcodes to where their handlers are */
	vm->entryOfs = codeEnd;
	VM_CallInterpreted( vm, NULL );
#endif
}

/*
==============
VM_Call


Upon a system call, the stack will look like:

sp+32	parm1
sp+28	parm0
sp+24	return stack
sp+20	return address
sp+16	local1
sp+14	local0
sp+12	arg1
sp+8	arg0
sp+4	return stack
sp		return address

An interpreted function will immediately execute
an OP_ENTER instruction, which will subtract space for
locals from sp
==============
*/

#define	DEBUGSTR va("%s%i", VM_Indent(vm), opStackOfs)

int	VM_CallInterpreted( vm_t *vm, int *args ) {
	byte		stack[OPSTACK_SIZE + 15];
	int		*opStack;
	uint8_t 	opStackOfs;
	int		programCounter;
	int		programStack;
	int		stackOnEntry;
	int		jumpsLeft = VM_LOOP_LIMIT;
	byte	*image;
	int		*codeImage;
	int		v1;
	int		v2;
	int		dataMask;
	int		arg;
#ifdef DEBUG_VM
	vmSymbol_t	*profileSymbol;
#endif
#if VMINT_THREADED
	/* every opcode the code can hold: VM_FuseInstructions made any
	 * other byte OP_IGNORE, which does nothing, as in the switch */
	static void *const dispatch[VMINT_OP_COUNT] = {
		[OP_UNDEF]                   = &&vmint_ignore,
		[OP_IGNORE]                  = &&vmint_ignore,
		[OP_BREAK]                   = &&vmint_OP_BREAK,
		[OP_CONST]                   = &&vmint_OP_CONST,
		[OP_LOCAL]                   = &&vmint_OP_LOCAL,
		[OP_LOAD4]                   = &&vmint_OP_LOAD4,
		[OP_LOAD2]                   = &&vmint_OP_LOAD2,
		[OP_LOAD1]                   = &&vmint_OP_LOAD1,
		[OP_STORE4]                  = &&vmint_OP_STORE4,
		[OP_STORE2]                  = &&vmint_OP_STORE2,
		[OP_STORE1]                  = &&vmint_OP_STORE1,
		[OP_ARG]                     = &&vmint_OP_ARG,
		[OP_BLOCK_COPY]              = &&vmint_OP_BLOCK_COPY,
		[OP_CALL]                    = &&vmint_OP_CALL,
		[OP_PUSH]                    = &&vmint_OP_PUSH,
		[OP_POP]                     = &&vmint_OP_POP,
		[OP_ENTER]                   = &&vmint_OP_ENTER,
		[OP_LEAVE]                   = &&vmint_OP_LEAVE,
		[OP_JUMP]                    = &&vmint_OP_JUMP,
		[OP_EQ]                      = &&vmint_OP_EQ,
		[OP_NE]                      = &&vmint_OP_NE,
		[OP_LTI]                     = &&vmint_OP_LTI,
		[OP_LEI]                     = &&vmint_OP_LEI,
		[OP_GTI]                     = &&vmint_OP_GTI,
		[OP_GEI]                     = &&vmint_OP_GEI,
		[OP_LTU]                     = &&vmint_OP_LTU,
		[OP_LEU]                     = &&vmint_OP_LEU,
		[OP_GTU]                     = &&vmint_OP_GTU,
		[OP_GEU]                     = &&vmint_OP_GEU,
		[OP_EQF]                     = &&vmint_OP_EQF,
		[OP_NEF]                     = &&vmint_OP_NEF,
		[OP_LTF]                     = &&vmint_OP_LTF,
		[OP_LEF]                     = &&vmint_OP_LEF,
		[OP_GTF]                     = &&vmint_OP_GTF,
		[OP_GEF]                     = &&vmint_OP_GEF,
		[OP_NEGI]                    = &&vmint_OP_NEGI,
		[OP_ADD]                     = &&vmint_OP_ADD,
		[OP_SUB]                     = &&vmint_OP_SUB,
		[OP_DIVI]                    = &&vmint_OP_DIVI,
		[OP_DIVU]                    = &&vmint_OP_DIVU,
		[OP_MODI]                    = &&vmint_OP_MODI,
		[OP_MODU]                    = &&vmint_OP_MODU,
		[OP_MULI]                    = &&vmint_OP_MULI,
		[OP_MULU]                    = &&vmint_OP_MULU,
		[OP_BAND]                    = &&vmint_OP_BAND,
		[OP_BOR]                     = &&vmint_OP_BOR,
		[OP_BXOR]                    = &&vmint_OP_BXOR,
		[OP_BCOM]                    = &&vmint_OP_BCOM,
		[OP_LSH]                     = &&vmint_OP_LSH,
		[OP_RSHI]                    = &&vmint_OP_RSHI,
		[OP_RSHU]                    = &&vmint_OP_RSHU,
		[OP_NEGF]                    = &&vmint_OP_NEGF,
		[OP_ADDF]                    = &&vmint_OP_ADDF,
		[OP_SUBF]                    = &&vmint_OP_SUBF,
		[OP_DIVF]                    = &&vmint_OP_DIVF,
		[OP_MULF]                    = &&vmint_OP_MULF,
		[OP_CVIF]                    = &&vmint_OP_CVIF,
		[OP_CVFI]                    = &&vmint_OP_CVFI,
		[OP_SEX8]                    = &&vmint_OP_SEX8,
		[OP_SEX16]                   = &&vmint_OP_SEX16,
		[VMINT_OP_LOCAL_LOAD4]       = &&vmint_VMINT_OP_LOCAL_LOAD4,
		[VMINT_OP_CONST_LOAD4]       = &&vmint_VMINT_OP_CONST_LOAD4,
		[VMINT_OP_CONST_ADD]         = &&vmint_VMINT_OP_CONST_ADD,
		[VMINT_OP_CONST_ADD_LOAD4]   = &&vmint_VMINT_OP_CONST_ADD_LOAD4,
		[VMINT_OP_CONST_EQ]          = &&vmint_VMINT_OP_CONST_EQ,
		[VMINT_OP_CONST_NE]          = &&vmint_VMINT_OP_CONST_NE,
		[VMINT_OP_CONST_LTI]         = &&vmint_VMINT_OP_CONST_LTI,
		[VMINT_OP_CONST_LEI]         = &&vmint_VMINT_OP_CONST_LEI,
		[VMINT_OP_CONST_GTI]         = &&vmint_VMINT_OP_CONST_GTI,
		[VMINT_OP_CONST_GEI]         = &&vmint_VMINT_OP_CONST_GEI,
		[VMINT_OP_LOCAL_COPY4]       = &&vmint_VMINT_OP_LOCAL_COPY4,
		[VMINT_OP_LOCAL_LOAD4_ARG]   = &&vmint_VMINT_OP_LOCAL_LOAD4_ARG,
		[VMINT_OP_STORE4_LOCAL]      = &&vmint_VMINT_OP_STORE4_LOCAL,
		[VMINT_OP_STORE4_LOCAL_LOAD4] = &&vmint_VMINT_OP_STORE4_LOCAL_LOAD4,
		[VMINT_OP_LOCAL_SET_ADD]     = &&vmint_VMINT_OP_LOCAL_SET_ADD,
		[VMINT_OP_LOCAL_SET_SUB]     = &&vmint_VMINT_OP_LOCAL_SET_SUB,
		[VMINT_OP_CONST_STORE1]      = &&vmint_VMINT_OP_CONST_STORE1,
		[VMINT_OP_LOAD1_SEX8]        = &&vmint_VMINT_OP_LOAD1_SEX8,
		[VMINT_OP_CONST_CALL]        = &&vmint_VMINT_OP_CONST_CALL,
		[VMINT_OP_LOCAL_CONST_EQ]    = &&vmint_VMINT_OP_LOCAL_CONST_EQ,
		[VMINT_OP_LOCAL_CONST_NE]    = &&vmint_VMINT_OP_LOCAL_CONST_NE,
		[VMINT_OP_LOCAL_CONST_LTI]   = &&vmint_VMINT_OP_LOCAL_CONST_LTI,
		[VMINT_OP_LOCAL_CONST_LEI]   = &&vmint_VMINT_OP_LOCAL_CONST_LEI,
		[VMINT_OP_LOCAL_CONST_GTI]   = &&vmint_VMINT_OP_LOCAL_CONST_GTI,
		[VMINT_OP_LOCAL_CONST_GEI]   = &&vmint_VMINT_OP_LOCAL_CONST_GEI,
		[VMINT_OP_LOCAL_CONST_STORE1] = &&vmint_VMINT_OP_LOCAL_CONST_STORE1,
		[VMINT_OP_LOCAL_LOCAL_ADD]   = &&vmint_VMINT_OP_LOCAL_LOCAL_ADD,
		[VMINT_OP_END]               = &&vmint_VMINT_OP_END
	};
	const int	callSlot = (int)( (char *)&&vmint_OP_CALL - (char *)&&vmint_ignore );
	char *const	vmint_base = (char *)&&vmint_ignore;

	/* called by VM_PrepareInterpreter with no arguments: turn each opcode
	 * into where its handler is */
	if ( !args ) {
		int *code = (int *)vm->codeBase;
		int i;

		for ( i = 0; i < vm->instructionCount; i++ ) {
			int *slot = &code[ vm->instructionPointers[i] ];
			*slot = (int)( (char *)dispatch[ *slot ] - vmint_base );
		}
		code[ vm->entryOfs ] = (int)( (char *)dispatch[ VMINT_OP_END ] - vmint_base );
		return 0;
	}
#else
	const int	callSlot = OP_CALL;
#endif

	// interpret the code
	vm->currentlyInterpreting = qtrue;

	// we might be called recursively, so this might not be the very top
	programStack = stackOnEntry = vm->programStack;

#ifdef DEBUG_VM
	profileSymbol = VM_ValueToFunctionSymbol( vm, 0 );
	// uncomment this for debugging breakpoints
	vm->breakFunction = 0;
#endif
	// set up the stack frame 

	image = vm->dataBase;
	codeImage = (int *)vm->codeBase;
	dataMask = vm->dataMask;
	
	programCounter = 0;

	programStack -= ( 8 + 4 * MAX_VMMAIN_ARGS );

	for ( arg = 0; arg < MAX_VMMAIN_ARGS; arg++ )
		*(int *)&image[ programStack + 8 + arg * 4 ] = args[ arg ];

	*(int *)&image[ programStack + 4 ] = 0;	// return stack
	*(int *)&image[ programStack ] = -1;	// will terminate the loop on return

	VM_Debug(0);

	// leave a free spot at start of stack so
	// that as long as opStack is valid, opStack-1 will
	// not corrupt anything
	opStack = PADP(stack, 16);
	*opStack = 0xDEADBEEF;
	opStackOfs = 0;

//	vm_debugLevel=2;
	// main interpreter loop, will exit when a LEAVE instruction
	// grabs the -1 program counter

#define r2 codeImage[programCounter]

	{
		int		r0, r1;
#if !VMINT_THREADED
		int		opcode;
#endif

#if !VMINT_THREADED
nextInstruction:
#endif
		r0 = opStack[opStackOfs];
		r1 = opStack[(uint8_t) (opStackOfs - 1)];
#if !VMINT_THREADED
nextInstruction2:
#endif
#ifdef DEBUG_VM
		if ( (unsigned)programCounter >= vm->codeLength ) {
			Com_Error( ERR_DROP, "VM pc out of range" );
			return 0;
		}

		if ( programStack <= vm->stackBottom ) {
			Com_Error( ERR_DROP, "VM stack overflow" );
			return 0;
		}

		if ( programStack & 3 ) {
			Com_Error( ERR_DROP, "VM program stack misaligned" );
			return 0;
		}

		if ( vm_debugLevel > 1 ) {
			Com_Printf( "%s %s\n", DEBUGSTR, opnames[opcode] );
		}
		profileSymbol->profileCount++;
#endif
#if VMINT_THREADED
		VMINT_NEXT2;
vmint_ignore:
		VMINT_NEXT;
#else
		opcode = codeImage[ programCounter++ ];
		switch ( opcode ) {
#endif
#ifdef DEBUG_VM
		default:
			Com_Error( ERR_DROP, "Bad VM instruction" );  // this should be scanned on load!
			return 0;
#endif
		VMINT_CASE(OP_BREAK):
			vm->breakCount++;
			VMINT_NEXT2;
		VMINT_CASE(OP_CONST):
			opStackOfs++;
			r1 = r0;
			r0 = opStack[opStackOfs] = r2;
			
			programCounter += 1;
			VMINT_NEXT2;
		VMINT_CASE(OP_LOCAL):
			opStackOfs++;
			r1 = r0;
			r0 = opStack[opStackOfs] = r2+programStack;

			programCounter += 1;
			VMINT_NEXT2;

		VMINT_CASE(OP_LOAD4):
#ifdef DEBUG_VM
			if(opStack[opStackOfs] & 3)
			{
				Com_Error( ERR_DROP, "OP_LOAD4 misaligned" );
				return 0;
			}
#endif
			r0 = opStack[opStackOfs] = *(int *) &image[ r0 & dataMask ];
			VMINT_NEXT2;
		VMINT_CASE(OP_LOAD2):
			r0 = opStack[opStackOfs] = *(unsigned short *)&image[ r0 & dataMask ];
			VMINT_NEXT2;
		VMINT_CASE(OP_LOAD1):
			r0 = opStack[opStackOfs] = image[ r0 & dataMask ];
			VMINT_NEXT2;

		VMINT_CASE(OP_STORE4):
			*(int *)&image[ r1 & dataMask ] = r0;
			opStackOfs -= 2;
			VMINT_NEXT;
		VMINT_CASE(OP_STORE2):
			*(short *)&image[ r1 & dataMask ] = r0;
			opStackOfs -= 2;
			VMINT_NEXT;
		VMINT_CASE(OP_STORE1):
			image[ r1 & dataMask ] = r0;
			opStackOfs -= 2;
			VMINT_NEXT;

		VMINT_CASE(OP_ARG):
			// single byte offset from programStack
			*(int *)&image[ (codeImage[programCounter] + programStack) & dataMask ] = r0;
			opStackOfs--;
			programCounter += 1;
			VMINT_NEXT;

		VMINT_CASE(OP_BLOCK_COPY):
			VM_BlockCopy(r1, r0, r2);
			programCounter += 1;
			opStackOfs -= 2;
			VMINT_NEXT;

		VMINT_CASE(OP_CALL):
vmint_call:
			if ( !VM_STACK_IN_DATA( programStack, dataMask ) ) {
				Com_Error( ERR_DROP, "VM program stack out of range in OP_CALL" );
				return 0;
			}
			// save current program counter
			*(int *)&image[ programStack ] = programCounter;
			
			// jump to the location on the stack
			programCounter = r0;
			opStackOfs--;
			if ( programCounter < 0 ) {
				// system call
				int		r;
				const int	returnTo = *(int *)&image[ programStack ];
//				int		temp;
#ifdef DEBUG_VM
				int		stomped;

				if ( vm_debugLevel ) {
					Com_Printf( "%s---> systemcall(%i)\n", DEBUGSTR, -1 - programCounter );
				}
#endif
				jumpsLeft -= VM_LOOP_SYSCALL;
				if ( jumpsLeft < 0 )
					goto endless;
				// save the stack to allow recursive VM entry
//				temp = vm->callLevel;
				vm->programStack = programStack - 4;
#ifdef DEBUG_VM
				stomped = *(int *)&image[ programStack + 4 ];
#endif
				*(int *)&image[ programStack + 4 ] = -1 - programCounter;

//VM_LogSyscalls( (int *)&image[ programStack + 4 ] );
				r = VM_CallSystem( vm, (int *)&image[ programStack + 4 ] );

#ifdef DEBUG_VM
				// this is just our stack frame pointer, only needed
				// for debugging
				*(int *)&image[ programStack + 4 ] = stomped;
#endif

				// save return value
				opStackOfs++;
				opStack[opStackOfs] = r;
				programCounter = returnTo;
//				vm->callLevel = temp;
#ifdef DEBUG_VM
				if ( vm_debugLevel ) {
					Com_Printf( "%s<--- %s\n", DEBUGSTR, VM_ValueToSymbol( vm, programCounter ) );
				}
#endif
			} else if ( (unsigned)programCounter >= vm->instructionCount ) {
				Com_Error( ERR_DROP, "VM program counter out of range in OP_CALL" );
				return 0;
			} else {
				/* functions that call others twice over do not end either */
				VMINT_COUNT_LOOP;
				programCounter = vm->instructionPointers[ programCounter ];
			}
			VMINT_NEXT;

		// push and pop are only needed for discarded or bad function return values
		VMINT_CASE(OP_PUSH):
			opStackOfs++;
			VMINT_NEXT;
		VMINT_CASE(OP_POP):
			opStackOfs--;
			VMINT_NEXT;

		VMINT_CASE(OP_ENTER):
#ifdef DEBUG_VM
			profileSymbol = VM_ValueToFunctionSymbol( vm, programCounter );
#endif
			// get size of stack frame
			v1 = r2;

			programCounter += 1;
			programStack -= v1;
#ifdef DEBUG_VM
			// save old stack frame for debugging traces
			*(int *)&image[programStack+4] = programStack + v1;
			if ( vm_debugLevel ) {
				Com_Printf( "%s---> %s\n", DEBUGSTR, VM_ValueToSymbol( vm, programCounter - 5 ) );
				if ( vm->breakFunction && programCounter - 5 == vm->breakFunction ) {
					// this is to allow setting breakpoints here in the debugger
					vm->breakCount++;
//					vm_debugLevel = 2;
//					VM_StackTrace( vm, programCounter, programStack );
				}
//				vm->callLevel++;
			}
#endif
			VMINT_NEXT;
		VMINT_CASE(OP_LEAVE):
			// remove our stack frame
			v1 = r2;

			programStack += v1;

			// grab the saved program counter
			programCounter = *(int *)&image[ programStack & dataMask ];
#ifdef DEBUG_VM
			profileSymbol = VM_ValueToFunctionSymbol( vm, programCounter );
			if ( vm_debugLevel ) {
//				vm->callLevel--;
				Com_Printf( "%s<--- %s\n", DEBUGSTR, VM_ValueToSymbol( vm, programCounter ) );
			}
#endif
			// check for leaving the VM
			if ( programCounter == -1 ) {
				goto done;
			} else if ( (unsigned)( programCounter - 1 ) >= (unsigned)vm->codeLength
				|| codeImage[ programCounter - 1 ] != callSlot ) {
				// it is in the VM's data, where anything may have overwritten it
				Com_Error( ERR_DROP, "VM program counter out of range in OP_LEAVE" );
				return 0;
			}
			VMINT_NEXT;

		/*
		===================================================================
		BRANCHES
		===================================================================
		*/

		VMINT_CASE(OP_JUMP):
			if ( (unsigned)r0 >= vm->instructionCount )
			{
				Com_Error( ERR_DROP, "VM program counter out of range in OP_JUMP" );
				return 0;
			}

			VMINT_COUNT_LOOP;
			programCounter = vm->instructionPointers[ r0 ];

			opStackOfs--;
			VMINT_NEXT;

		VMINT_CASE(OP_EQ):
			opStackOfs -= 2;
			if ( r1 == r0 ) {
				VMINT_COUNT_LOOP;
				programCounter = r2;	//vm->instructionPointers[r2];
				VMINT_NEXT;
			} else {
				programCounter += 1;
				VMINT_NEXT;
			}

		VMINT_CASE(OP_NE):
			opStackOfs -= 2;
			if ( r1 != r0 ) {
				VMINT_COUNT_LOOP;
				programCounter = r2;	//vm->instructionPointers[r2];
				VMINT_NEXT;
			} else {
				programCounter += 1;
				VMINT_NEXT;
			}

		VMINT_CASE(OP_LTI):
			opStackOfs -= 2;
			if ( r1 < r0 ) {
				VMINT_COUNT_LOOP;
				programCounter = r2;	//vm->instructionPointers[r2];
				VMINT_NEXT;
			} else {
				programCounter += 1;
				VMINT_NEXT;
			}

		VMINT_CASE(OP_LEI):
			opStackOfs -= 2;
			if ( r1 <= r0 ) {
				VMINT_COUNT_LOOP;
				programCounter = r2;	//vm->instructionPointers[r2];
				VMINT_NEXT;
			} else {
				programCounter += 1;
				VMINT_NEXT;
			}

		VMINT_CASE(OP_GTI):
			opStackOfs -= 2;
			if ( r1 > r0 ) {
				VMINT_COUNT_LOOP;
				programCounter = r2;	//vm->instructionPointers[r2];
				VMINT_NEXT;
			} else {
				programCounter += 1;
				VMINT_NEXT;
			}

		VMINT_CASE(OP_GEI):
			opStackOfs -= 2;
			if ( r1 >= r0 ) {
				VMINT_COUNT_LOOP;
				programCounter = r2;	//vm->instructionPointers[r2];
				VMINT_NEXT;
			} else {
				programCounter += 1;
				VMINT_NEXT;
			}

		VMINT_CASE(OP_LTU):
			opStackOfs -= 2;
			if ( ((unsigned)r1) < ((unsigned)r0) ) {
				VMINT_COUNT_LOOP;
				programCounter = r2;	//vm->instructionPointers[r2];
				VMINT_NEXT;
			} else {
				programCounter += 1;
				VMINT_NEXT;
			}

		VMINT_CASE(OP_LEU):
			opStackOfs -= 2;
			if ( ((unsigned)r1) <= ((unsigned)r0) ) {
				VMINT_COUNT_LOOP;
				programCounter = r2;	//vm->instructionPointers[r2];
				VMINT_NEXT;
			} else {
				programCounter += 1;
				VMINT_NEXT;
			}

		VMINT_CASE(OP_GTU):
			opStackOfs -= 2;
			if ( ((unsigned)r1) > ((unsigned)r0) ) {
				VMINT_COUNT_LOOP;
				programCounter = r2;	//vm->instructionPointers[r2];
				VMINT_NEXT;
			} else {
				programCounter += 1;
				VMINT_NEXT;
			}

		VMINT_CASE(OP_GEU):
			opStackOfs -= 2;
			if ( ((unsigned)r1) >= ((unsigned)r0) ) {
				VMINT_COUNT_LOOP;
				programCounter = r2;	//vm->instructionPointers[r2];
				VMINT_NEXT;
			} else {
				programCounter += 1;
				VMINT_NEXT;
			}

		VMINT_CASE(OP_EQF):
			opStackOfs -= 2;
			
			if(((float *) opStack)[(uint8_t) (opStackOfs + 1)] == ((float *) opStack)[(uint8_t) (opStackOfs + 2)])
			{
				VMINT_COUNT_LOOP;
				programCounter = r2;	//vm->instructionPointers[r2];
				VMINT_NEXT;
			} else {
				programCounter += 1;
				VMINT_NEXT;
			}

		VMINT_CASE(OP_NEF):
			opStackOfs -= 2;

			if(((float *) opStack)[(uint8_t) (opStackOfs + 1)] != ((float *) opStack)[(uint8_t) (opStackOfs + 2)])
			{
				VMINT_COUNT_LOOP;
				programCounter = r2;	//vm->instructionPointers[r2];
				VMINT_NEXT;
			} else {
				programCounter += 1;
				VMINT_NEXT;
			}

		VMINT_CASE(OP_LTF):
			opStackOfs -= 2;

			if(((float *) opStack)[(uint8_t) (opStackOfs + 1)] < ((float *) opStack)[(uint8_t) (opStackOfs + 2)])
			{
				VMINT_COUNT_LOOP;
				programCounter = r2;	//vm->instructionPointers[r2];
				VMINT_NEXT;
			} else {
				programCounter += 1;
				VMINT_NEXT;
			}

		VMINT_CASE(OP_LEF):
			opStackOfs -= 2;

			if(((float *) opStack)[(uint8_t) ((uint8_t) (opStackOfs + 1))] <= ((float *) opStack)[(uint8_t) ((uint8_t) (opStackOfs + 2))])
			{
				VMINT_COUNT_LOOP;
				programCounter = r2;	//vm->instructionPointers[r2];
				VMINT_NEXT;
			} else {
				programCounter += 1;
				VMINT_NEXT;
			}

		VMINT_CASE(OP_GTF):
			opStackOfs -= 2;

			if(((float *) opStack)[(uint8_t) (opStackOfs + 1)] > ((float *) opStack)[(uint8_t) (opStackOfs + 2)])
			{
				VMINT_COUNT_LOOP;
				programCounter = r2;	//vm->instructionPointers[r2];
				VMINT_NEXT;
			} else {
				programCounter += 1;
				VMINT_NEXT;
			}

		VMINT_CASE(OP_GEF):
			opStackOfs -= 2;

			if(((float *) opStack)[(uint8_t) (opStackOfs + 1)] >= ((float *) opStack)[(uint8_t) (opStackOfs + 2)])
			{
				VMINT_COUNT_LOOP;
				programCounter = r2;	//vm->instructionPointers[r2];
				VMINT_NEXT;
			} else {
				programCounter += 1;
				VMINT_NEXT;
			}


		//===================================================================

		/* fused instructions */
		VMINT_CASE(VMINT_OP_LOCAL_LOAD4):
			opStackOfs++;
			r1 = r0;
			r0 = opStack[opStackOfs] = *(int *) &image[ ( r2 + programStack ) & dataMask ];
			programCounter += 2;
			VMINT_NEXT2;
		VMINT_CASE(VMINT_OP_CONST_LOAD4):
			opStackOfs++;
			r1 = r0;
			r0 = opStack[opStackOfs] = *(int *) &image[ r2 & dataMask ];
			programCounter += 2;
			VMINT_NEXT2;
		VMINT_CASE(VMINT_OP_CONST_ADD):
			opStack[(uint8_t) (opStackOfs + 1)] = r2;
			r0 = opStack[opStackOfs] = (int)((unsigned) r0 + (unsigned) r2);
			programCounter += 2;
			VMINT_NEXT2;
		VMINT_CASE(VMINT_OP_CONST_ADD_LOAD4):
			opStack[(uint8_t) (opStackOfs + 1)] = r2;
			r0 = opStack[opStackOfs] =
				*(int *) &image[ (int)((unsigned) r0 + (unsigned) r2) & dataMask ];
			programCounter += 3;
			VMINT_NEXT2;

#define VMINT_CONST_BRANCH( test ) \
			v1 = r2; \
			opStack[(uint8_t) (opStackOfs + 1)] = v1; \
			opStackOfs--; \
			if ( test ) { \
				VMINT_COUNT_LOOP; \
				programCounter = codeImage[ programCounter + 2 ]; \
			} else \
				programCounter += 3; \
			VMINT_NEXT
		VMINT_CASE(VMINT_OP_CONST_EQ):
			VMINT_CONST_BRANCH( r0 == v1 );
		VMINT_CASE(VMINT_OP_CONST_NE):
			VMINT_CONST_BRANCH( r0 != v1 );
		VMINT_CASE(VMINT_OP_CONST_LTI):
			VMINT_CONST_BRANCH( r0 < v1 );
		VMINT_CASE(VMINT_OP_CONST_LEI):
			VMINT_CONST_BRANCH( r0 <= v1 );
		VMINT_CASE(VMINT_OP_CONST_GTI):
			VMINT_CONST_BRANCH( r0 > v1 );
		VMINT_CASE(VMINT_OP_CONST_GEI):
			VMINT_CONST_BRANCH( r0 >= v1 );
#undef VMINT_CONST_BRANCH

		VMINT_CASE(VMINT_OP_LOCAL_COPY4):
			/* a's address and b's value are left above the top */
			v1 = *(int *) &image[ ( codeImage[ programCounter + 2 ] + programStack ) & dataMask ];
			opStack[(uint8_t) (opStackOfs + 1)] = r2 + programStack;
			opStack[(uint8_t) (opStackOfs + 2)] = v1;
			*(int *) &image[ ( r2 + programStack ) & dataMask ] = v1;
			programCounter += 5;
			VMINT_NEXT2;
		VMINT_CASE(VMINT_OP_LOCAL_LOAD4_ARG):
			v1 = *(int *) &image[ ( r2 + programStack ) & dataMask ];
			opStack[(uint8_t) (opStackOfs + 1)] = v1;
			*(int *) &image[ ( codeImage[ programCounter + 3 ] + programStack ) & dataMask ] = v1;
			programCounter += 4;
			VMINT_NEXT2;
		VMINT_CASE(VMINT_OP_STORE4_LOCAL):
			*(int *) &image[ r1 & dataMask ] = r0;
			opStackOfs--;
			r0 = opStack[opStackOfs] = codeImage[ programCounter + 1 ] + programStack;
			r1 = opStack[(uint8_t) (opStackOfs - 1)];
			programCounter += 2;
			VMINT_NEXT2;
		VMINT_CASE(VMINT_OP_STORE4_LOCAL_LOAD4):
			*(int *) &image[ r1 & dataMask ] = r0;
			opStackOfs--;
			r0 = opStack[opStackOfs] =
				*(int *) &image[ ( codeImage[ programCounter + 1 ] + programStack ) & dataMask ];
			r1 = opStack[(uint8_t) (opStackOfs - 1)];
			programCounter += 3;
			VMINT_NEXT2;

		/* a = b + c or b - c. The stack's top is where it was; a's address,
		 * the result and c are left above it. */
#define VMINT_LOCAL_SET( result ) \
			v1 = codeImage[ programCounter + 5 ]; \
			v2 = *(int *) &image[ ( codeImage[ programCounter + 2 ] + programStack ) & dataMask ]; \
			v2 = (int)( result ); \
			opStack[(uint8_t) (opStackOfs + 1)] = r2 + programStack; \
			opStack[(uint8_t) (opStackOfs + 2)] = v2; \
			opStack[(uint8_t) (opStackOfs + 3)] = v1; \
			*(int *) &image[ ( r2 + programStack ) & dataMask ] = v2; \
			programCounter += 8; \
			VMINT_NEXT2
		VMINT_CASE(VMINT_OP_LOCAL_SET_ADD):
			VMINT_LOCAL_SET( (unsigned) v2 + (unsigned) v1 );
		VMINT_CASE(VMINT_OP_LOCAL_SET_SUB):
			VMINT_LOCAL_SET( (unsigned) v2 - (unsigned) v1 );
#undef VMINT_LOCAL_SET
		/* the local's value and c are left above the top, which is where
		 * it was */
#define VMINT_LOCAL_CONST_BRANCH( test ) \
			v2 = *(int *) &image[ ( r2 + programStack ) & dataMask ]; \
			v1 = codeImage[ programCounter + 3 ]; \
			opStack[(uint8_t) (opStackOfs + 1)] = v2; \
			opStack[(uint8_t) (opStackOfs + 2)] = v1; \
			if ( test ) { \
				VMINT_COUNT_LOOP; \
				programCounter = codeImage[ programCounter + 5 ]; \
			} else \
				programCounter += 6; \
			VMINT_NEXT2
		VMINT_CASE(VMINT_OP_LOCAL_CONST_EQ):
			VMINT_LOCAL_CONST_BRANCH( v2 == v1 );
		VMINT_CASE(VMINT_OP_LOCAL_CONST_NE):
			VMINT_LOCAL_CONST_BRANCH( v2 != v1 );
		VMINT_CASE(VMINT_OP_LOCAL_CONST_LTI):
			VMINT_LOCAL_CONST_BRANCH( v2 < v1 );
		VMINT_CASE(VMINT_OP_LOCAL_CONST_LEI):
			VMINT_LOCAL_CONST_BRANCH( v2 <= v1 );
		VMINT_CASE(VMINT_OP_LOCAL_CONST_GTI):
			VMINT_LOCAL_CONST_BRANCH( v2 > v1 );
		VMINT_CASE(VMINT_OP_LOCAL_CONST_GEI):
			VMINT_LOCAL_CONST_BRANCH( v2 >= v1 );
#undef VMINT_LOCAL_CONST_BRANCH
		VMINT_CASE(VMINT_OP_LOCAL_CONST_STORE1):
			/* the byte at the address the local holds; the address and c
			 * are left above the top, which is where it was */
			v2 = *(int *) &image[ ( r2 + programStack ) & dataMask ];
			v1 = codeImage[ programCounter + 3 ];
			opStack[(uint8_t) (opStackOfs + 1)] = v2;
			opStack[(uint8_t) (opStackOfs + 2)] = v1;
			image[ v2 & dataMask ] = v1;
			programCounter += 5;
			VMINT_NEXT2;
		VMINT_CASE(VMINT_OP_LOCAL_LOCAL_ADD):
			/* pushes a + b; b's value is left above the top */
			v1 = *(int *) &image[ ( codeImage[ programCounter + 3 ] + programStack ) & dataMask ];
			v2 = *(int *) &image[ ( r2 + programStack ) & dataMask ];
			opStackOfs++;
			opStack[(uint8_t) (opStackOfs + 1)] = v1;
			r1 = r0;
			r0 = opStack[opStackOfs] = (int)((unsigned) v2 + (unsigned) v1);
			programCounter += 6;
			VMINT_NEXT2;
		VMINT_CASE(VMINT_OP_CONST_STORE1):
			/* the address under it is popped; c is left above the top */
			opStack[(uint8_t) (opStackOfs + 1)] = r2;
			image[ r0 & dataMask ] = r2;
			opStackOfs--;
			programCounter += 2;
			VMINT_NEXT;
		VMINT_CASE(VMINT_OP_LOAD1_SEX8):
			r0 = opStack[opStackOfs] = (signed char) image[ r0 & dataMask ];
			programCounter += 1;
			VMINT_NEXT2;
		VMINT_CASE(VMINT_OP_END):
			Com_Error( ERR_DROP, "VM ran off the end of its code" );
			return 0;
		VMINT_CASE(VMINT_OP_CONST_CALL):
			/* CALL pops the address CONST pushed and saves the pc after it */
			r0 = opStack[(uint8_t) (opStackOfs + 1)] = r2;
			opStackOfs++;
			programCounter += 2;
			goto vmint_call;

		/* QVM integers wrap: do the arithmetic unsigned, since signed
		 * overflow is undefined in C. Division by zero gives 0 instead of
		 * trapping, and shift counts are taken mod 32 as on x86. */
		VMINT_CASE(OP_NEGI):
			opStack[opStackOfs] = (int)(0u - (unsigned) r0);
			VMINT_NEXT;
		VMINT_CASE(OP_ADD):
			opStackOfs--;
			opStack[opStackOfs] = (int)((unsigned) r1 + (unsigned) r0);
			VMINT_NEXT;
		VMINT_CASE(OP_SUB):
			opStackOfs--;
			opStack[opStackOfs] = (int)((unsigned) r1 - (unsigned) r0);
			VMINT_NEXT;
		VMINT_CASE(OP_DIVI):
			opStackOfs--;
			if ( r0 == 0 )
				opStack[opStackOfs] = 0;
			else if ( r0 == -1 )
				opStack[opStackOfs] = (int)(0u - (unsigned) r1);
			else
				opStack[opStackOfs] = r1 / r0;
			VMINT_NEXT;
		VMINT_CASE(OP_DIVU):
			opStackOfs--;
			opStack[opStackOfs] = r0 ? ((unsigned) r1) / ((unsigned) r0) : 0;
			VMINT_NEXT;
		VMINT_CASE(OP_MODI):
			opStackOfs--;
			opStack[opStackOfs] = ( r0 == 0 || r0 == -1 ) ? 0 : r1 % r0;
			VMINT_NEXT;
		VMINT_CASE(OP_MODU):
			opStackOfs--;
			opStack[opStackOfs] = r0 ? ((unsigned) r1) % ((unsigned) r0) : 0;
			VMINT_NEXT;
		VMINT_CASE(OP_MULI):
			opStackOfs--;
			opStack[opStackOfs] = (int)((unsigned) r1 * (unsigned) r0);
			VMINT_NEXT;
		VMINT_CASE(OP_MULU):
			opStackOfs--;
			opStack[opStackOfs] = ((unsigned) r1) * ((unsigned) r0);
			VMINT_NEXT;

		VMINT_CASE(OP_BAND):
			opStackOfs--;
			opStack[opStackOfs] = ((unsigned) r1) & ((unsigned) r0);
			VMINT_NEXT;
		VMINT_CASE(OP_BOR):
			opStackOfs--;
			opStack[opStackOfs] = ((unsigned) r1) | ((unsigned) r0);
			VMINT_NEXT;
		VMINT_CASE(OP_BXOR):
			opStackOfs--;
			opStack[opStackOfs] = ((unsigned) r1) ^ ((unsigned) r0);
			VMINT_NEXT;
		VMINT_CASE(OP_BCOM):
			opStack[opStackOfs] = ~((unsigned) r0);
			VMINT_NEXT;

		VMINT_CASE(OP_LSH):
			opStackOfs--;
			opStack[opStackOfs] = (int)((unsigned) r1 << (r0 & 31));
			VMINT_NEXT;
		VMINT_CASE(OP_RSHI):
			opStackOfs--;
			opStack[opStackOfs] = r1 >> (r0 & 31);
			VMINT_NEXT;
		VMINT_CASE(OP_RSHU):
			opStackOfs--;
			opStack[opStackOfs] = ((unsigned) r1) >> (r0 & 31);
			VMINT_NEXT;

		VMINT_CASE(OP_NEGF):
			((float *) opStack)[opStackOfs] =  -((float *) opStack)[opStackOfs];
			VMINT_NEXT;
		VMINT_CASE(OP_ADDF):
			opStackOfs--;
			((float *) opStack)[opStackOfs] = ((float *) opStack)[opStackOfs] + ((float *) opStack)[(uint8_t) (opStackOfs + 1)];
			VMINT_NEXT;
		VMINT_CASE(OP_SUBF):
			opStackOfs--;
			((float *) opStack)[opStackOfs] = ((float *) opStack)[opStackOfs] - ((float *) opStack)[(uint8_t) (opStackOfs + 1)];
			VMINT_NEXT;
		VMINT_CASE(OP_DIVF):
			opStackOfs--;
			((float *) opStack)[opStackOfs] = ((float *) opStack)[opStackOfs] / ((float *) opStack)[(uint8_t) (opStackOfs + 1)];
			VMINT_NEXT;
		VMINT_CASE(OP_MULF):
			opStackOfs--;
			((float *) opStack)[opStackOfs] = ((float *) opStack)[opStackOfs] * ((float *) opStack)[(uint8_t) (opStackOfs + 1)];
			VMINT_NEXT;

		VMINT_CASE(OP_CVIF):
			((float *) opStack)[opStackOfs] = (float) opStack[opStackOfs];
			VMINT_NEXT;
		VMINT_CASE(OP_CVFI):
			// a cast in the game's C: towards zero
			opStack[opStackOfs] = (int)(long)((float *) opStack)[opStackOfs];
			VMINT_NEXT;
		VMINT_CASE(OP_SEX8):
			opStack[opStackOfs] = (signed char) opStack[opStackOfs];
			VMINT_NEXT;
		VMINT_CASE(OP_SEX16):
			opStack[opStackOfs] = (short) opStack[opStackOfs];
			VMINT_NEXT;
#if !VMINT_THREADED
		}
		VMINT_NEXT;
#endif
	}

endless:
	Com_Error( ERR_DROP, "VM %s: a loop without end", vm->name );
	return 0;

done:
	vm->currentlyInterpreting = qfalse;

	if (opStackOfs != 1 || *opStack != 0xDEADBEEF)
		Com_Error(ERR_DROP, "Interpreter error: opStack[0] = %X, opStackOfs = %d", opStack[0], opStackOfs);

	vm->programStack = stackOnEntry;

	// return the result
	return opStack[opStackOfs];
}
