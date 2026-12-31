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
// vm.c -- virtual machine

/*


intermix code and data
symbol table

a dll has one imported function: VM_SystemCall
and one exported function: Perform


*/

#include "vm_local.h"
#include <setjmp.h>
#include <encodings/crc32.h>
#include <encodings/deflate.h>
#include "../wolf/embedded_wolf_qvm.h"
#include "embedded_ui_qvm.h"
#include "embedded_ui_oa_qvm.h"
#define VM_FILE	( com_wolf ? "vm/%s.sp.qvm" : "vm/%s.qvm" )
static cvar_t	*vm_minQvmHunkMegs;	/* Wolfenstein's */


int		vm_debugLevel;

/* When non-NULL, VM_LoadQVM has the VM from this instead of the filesystem: one
 * of the ui.qvms baked into the core (VM_UseEmbeddedUI), zlib-compressed. */
static const unsigned char *vm_embeddedImage    = NULL;
static int                  vm_embeddedImageLen = 0;
static int                  vm_embeddedLen      = 0;	/* inflated */

/* The game directory whose own menus have failed as they ran; it has the core's */
static char                 vm_failedUIDir[MAX_QPATH];

/* The game directory of OpenArena; the other embedded menus are baseq3's */
static qboolean VM_IsOpenArena( void )
{
	return !Q_stricmp( FS_GetCurrentGameDir(), "baseoa" ) ? qtrue : qfalse;
}

/*
==============
VM_ArmEmbeddedUI / VM_DisarmEmbeddedUI

Point the loader at the game's embedded ui.qvm, and away from it again after the
VM has been loaded. Returns qtrue on success.
==============
*/
static qboolean VM_ArmEmbeddedUI( const char *module )
{
	const unsigned char *z;
	unsigned int   zlen, len;

	if ( com_wolf ) {
		if ( !Q_stricmp( module, "ui" ) ) {
			z    = embedded_wolf_ui_z;
			zlen = sizeof( embedded_wolf_ui_z );
			len  = embedded_wolf_ui_len;
		} else if ( !Q_stricmp( module, "cgame" ) ) {
			z    = embedded_wolf_cgame_z;
			zlen = sizeof( embedded_wolf_cgame_z );
			len  = embedded_wolf_cgame_len;
		} else {
			z    = embedded_wolf_qagame_z;
			zlen = sizeof( embedded_wolf_qagame_z );
			len  = embedded_wolf_qagame_len;
		}
	} else if ( VM_IsOpenArena() ) {
		z    = embedded_ui_oa_qvm_z;
		zlen = embedded_ui_oa_qvm_z_len;
		len  = embedded_ui_oa_qvm_len;
	} else {
		z    = embedded_ui_qvm_z;
		zlen = embedded_ui_qvm_z_len;
		len  = embedded_ui_qvm_len;
	}

	vm_embeddedImage    = z;
	vm_embeddedImageLen = (int)zlen;
	vm_embeddedLen      = (int)len;
	return qtrue;
}

static void VM_DisarmEmbeddedUI( void )
{
	vm_embeddedImage = NULL;
}

/* Into memory for FS_FreeFile, NULL if it fails */
static void VM_InflateEmbedded( void **buffer )
{
	void          *inflater = rinflate_new( 15 ); /* zlib-wrapped */
	size_t         wrote    = 0;
	int            ret      = 0;

	*buffer = FS_AllocateFile( vm_embeddedLen );
	if ( inflater )
	{
		rinflate_set_in( inflater, vm_embeddedImage, vm_embeddedImageLen );
		rinflate_set_out( inflater, (unsigned char *)*buffer, vm_embeddedLen );
		ret = rinflate_process( inflater, NULL, &wrote );
		rinflate_free( inflater );
	}
	if ( ret != RDEFLATE_PROCESS_END || wrote != (size_t)vm_embeddedLen )
	{
		FS_FreeFile( *buffer );
		*buffer = NULL;
	}
}

// used by Com_Error to get rid of running vm's before longjmp
static int forced_unload;

#define	MAX_VM		3
vm_t	vmTable[MAX_VM];


void VM_VmInfo_f( void );
void VM_VmProfile_f( void );



#if 0 // 64bit!
// converts a VM pointer to a C pointer and
// checks to make sure that the range is acceptable
void	*VM_VM2C( vmptr_t p, int length ) {
	return (void *)p;
}
#endif

void VM_Debug( int level ) {
	vm_debugLevel = level;
}

/*
==============
VM_Init
==============
*/
void VM_Init( void ) {
	Cvar_Get( "vm_cgame", "1", CVAR_ARCHIVE );	// !@# SHIP WITH SET TO 2
	Cvar_Get( "vm_game", "1", CVAR_ARCHIVE );	// !@# SHIP WITH SET TO 2
	Cvar_Get( "vm_ui", "1", CVAR_ARCHIVE );		// !@# SHIP WITH SET TO 2
	if ( com_wolf ) {
		vm_minQvmHunkMegs = Cvar_Get( "vm_minQvmHunkMegs", "0", CVAR_ARCHIVE );
		Cvar_CheckRange( vm_minQvmHunkMegs, 0, 1024, qtrue );
	}

	Cmd_AddCommand ("vmprofile", VM_VmProfile_f );
	Cmd_AddCommand ("vminfo", VM_VmInfo_f );

	Com_Memset( vmTable, 0, sizeof( vmTable ) );
}


/*
===============
VM_ValueToSymbol

Assumes a program counter value
===============
*/
const char *VM_ValueToSymbol( vm_t *vm, int value ) {
	vmSymbol_t	*sym;
	static char		text[MAX_TOKEN_CHARS];

	sym = vm->symbols;
	if ( !sym ) {
		return "NO SYMBOLS";
	}

	// find the symbol
	while ( sym->next && sym->next->symValue <= value ) {
		sym = sym->next;
	}

	if ( value == sym->symValue ) {
		return sym->symName;
	}

	Com_sprintf( text, sizeof( text ), "%s+%i", sym->symName, value - sym->symValue );

	return text;
}

/*
===============
VM_ValueToFunctionSymbol

For profiling, find the symbol behind this value
===============
*/
vmSymbol_t *VM_ValueToFunctionSymbol( vm_t *vm, int value ) {
	vmSymbol_t	*sym;
	static vmSymbol_t	nullSym;

	sym = vm->symbols;
	if ( !sym ) {
		return &nullSym;
	}

	while ( sym->next && sym->next->symValue <= value ) {
		sym = sym->next;
	}

	return sym;
}


/*
===============
VM_SymbolToValue
===============
*/
int VM_SymbolToValue( vm_t *vm, const char *symbol ) {
	vmSymbol_t	*sym;

	for ( sym = vm->symbols ; sym ; sym = sym->next ) {
		if ( !strcmp( symbol, sym->symName ) ) {
			return sym->symValue;
		}
	}
	return 0;
}


/*
=====================
VM_SymbolForCompiledPointer
=====================
*/
#if 0 // 64bit!
const char *VM_SymbolForCompiledPointer( vm_t *vm, void *code ) {
	int			i;

	if ( code < (void *)vm->codeBase ) {
		return "Before code block";
	}
	if ( code >= (void *)(vm->codeBase + vm->codeLength) ) {
		return "After code block";
	}

	// find which original instruction it is after
	for ( i = 0 ; i < vm->codeLength ; i++ ) {
		if ( (void *)vm->instructionPointers[i] > code ) {
			break;
		}
	}
	i--;

	// now look up the bytecode instruction pointer
	return VM_ValueToSymbol( vm, i );
}
#endif



/*
===============
ParseHex
===============
*/
int	ParseHex( const char *text ) {
	int		value;
	int		c;

	value = 0;
	while ( ( c = *text++ ) != 0 ) {
		if ( c >= '0' && c <= '9' ) {
			value = value * 16 + c - '0';
			continue;
		}
		if ( c >= 'a' && c <= 'f' ) {
			value = value * 16 + 10 + c - 'a';
			continue;
		}
		if ( c >= 'A' && c <= 'F' ) {
			value = value * 16 + 10 + c - 'A';
			continue;
		}
	}

	return value;
}

/*
===============
VM_LoadSymbols
===============
*/
void VM_LoadSymbols( vm_t *vm ) {
	union {
		char	*c;
		void	*v;
	} mapfile;
	char *text_p, *token;
	char	name[MAX_QPATH];
	char	symbols[MAX_QPATH];
	vmSymbol_t	**prev, *sym;
	int		count;
	int		value;
	int		chars;
	int		segment;
	int		numInstructions;

	// don't load symbols if not developer
	if ( !com_developer->integer ) {
		return;
	}

	COM_StripExtension(vm->name, name, sizeof(name));
	Com_sprintf( symbols, sizeof( symbols ), "vm/%s.map", name );
	FS_ReadFile( symbols, &mapfile.v );
	if ( !mapfile.c ) {
		Com_Printf( "Couldn't load symbol file: %s\n", symbols );
		return;
	}

	numInstructions = vm->instructionCount;

	// parse the symbols
	text_p = mapfile.c;
	prev = &vm->symbols;
	count = 0;

	while ( 1 ) {
		token = COM_Parse( &text_p );
		if ( !token[0] ) {
			break;
		}
		segment = ParseHex( token );
		if ( segment ) {
			COM_Parse( &text_p );
			COM_Parse( &text_p );
			continue;		// only load code segment values
		}

		token = COM_Parse( &text_p );
		if ( !token[0] ) {
			Com_Printf( "WARNING: incomplete line at end of file\n" );
			break;
		}
		value = ParseHex( token );

		token = COM_Parse( &text_p );
		if ( !token[0] ) {
			Com_Printf( "WARNING: incomplete line at end of file\n" );
			break;
		}
		chars = strlen( token );
		sym = Hunk_Alloc( sizeof( *sym ) + chars, h_high );
		*prev = sym;
		prev = &sym->next;
		sym->next = NULL;

		// convert value from an instruction number to a code offset
		if ( value >= 0 && value < numInstructions ) {
			value = vm->instructionPointers[value];
		}

		sym->symValue = value;
		Q_strncpyz( sym->symName, token, chars + 1 );

		count++;
	}

	vm->numSymbols = count;
	Com_Printf( "%i symbols parsed from %s\n", count, symbols );
	FS_FreeFile( mapfile.v );
}

/*
============
VM_DllSyscall

Dlls will call this directly

 rcg010206 The horror; the horror.

  The syscall mechanism relies on stack manipulation to get its args.
   This is likely due to C's inability to pass "..." parameters to
   a function in one clean chunk. On PowerPC Linux, these parameters
   are not necessarily passed on the stack, so while (&arg[0] == arg)
   is true, (&arg[1] == 2nd function parameter) is not necessarily
   accurate, as arg's value might have been stored to the stack or
   other piece of scratch memory to give it a valid address, but the
   next parameter might still be sitting in a register.

  Quake's syscall system also assumes that the stack grows downward,
   and that any needed types can be squeezed, safely, into a signed int.

  This hack below copies all needed values for an argument to a
   array in memory, so that Quake can get the correct values. This can
   also be used on systems where the stack grows upwards, as the
   presumably standard and safe stdargs.h macros are used.

  As for having enough space in a signed int for your datatypes, well,
   it might be better to wait for DOOM 3 before you start porting.  :)

  The original code, while probably still inherently dangerous, seems
   to work well enough for the platforms it already works on. Rather
   than add the performance hit for those platforms, the original code
   is still in use there.

  For speed, we just grab 15 arguments, and don't worry about exactly
   how many the syscall actually needs; the extra is thrown away.
 
============
*/
intptr_t QDECL VM_DllSyscall( intptr_t arg, ... ) {
#if !id386 || defined __clang__
  // rcg010206 - see commentary above
  intptr_t args[MAX_VMSYSCALL_ARGS];
  int i;
  va_list ap;
  
  args[0] = arg;
  
  va_start(ap, arg);
  for (i = 1; i < ARRAY_LEN (args); i++)
    args[i] = va_arg(ap, intptr_t);
  va_end(ap);
  
  return currentVM->systemCall( args );
#else // original id code
	return currentVM->systemCall( &arg );
#endif
}


#ifndef NO_VM_COMPILED
/*
 * A VM's program and what it was compiled to stay when it goes, at the end of a
 * level, for the next one of the same file. They are malloc's, not the hunk's
 * or the zone's, which are cleared and cut up between levels.
 */
typedef struct vmImage_s {
	qboolean	known;				/* below: what it is of */
	unsigned	identity[3];		/* FS_FileIdentity's, */
	const unsigned char	*embedded;	/* or the one of the core's own */
	int			hunkMegs;			/* vm_minQvmHunkMegs, which its dataMask goes by */
	char		name[MAX_QPATH];
	vm_t		*user;

	vmHeader_t	*header;			/* all of the file but its code */
	intptr_t	*instructionPointers;
	byte		*codeBase;
	int			entryOfs;
	void		(*destroy)( vm_t *self );
} vmImage_t;

static vmImage_t	vmImages[MAX_VM];

/* Which program a VM is to have; not known if it is from a file of its own,
 * which can change */
static void VM_IdentifyImage( const vm_t *vm, const char *filename, qboolean unpure, vmImage_t *what ) {
	Com_Memset( what, 0, sizeof( *what ) );
	Q_strncpyz( what->name, vm->name, sizeof( what->name ) );
	what->hunkMegs = com_wolf ? vm_minQvmHunkMegs->integer : 0;
	what->embedded = vm_embeddedImage;
	what->known = vm_embeddedImage || FS_FileIdentityDir( filename, vm->searchPath, unpure, what->identity ) > 0;
}

/* The one there is of it for vm, if any */
static vmImage_t *VM_FindImage( const vm_t *vm, const vmImage_t *what ) {
	int		i;

	for ( i = 0 ; what->known && i < MAX_VM ; i++ ) {
		vmImage_t	*image = &vmImages[i];

		if ( image->header && ( !image->user || image->user == vm ) && image->embedded == what->embedded
				&& image->hunkMegs == what->hunkMegs
				&& !memcmp( image->identity, what->identity, sizeof( what->identity ) ) ) {
			return image;
		}
	}
	return NULL;
}

static void VM_EmptyImage( vmImage_t *image ) {
	vm_t	vm;

	if ( image->codeBase ) {
		Com_Memset( &vm, 0, sizeof( vm ) );
		vm.codeBase = image->codeBase;
		image->destroy( &vm );
	}
	free( image->instructionPointers );
	free( image->header );
	Com_Memset( image, 0, sizeof( *image ) );
}

/* A new one, to be compiled to, with a copy of what a VM is started from. NULL
 * if there is to be none. */
static vmImage_t *VM_NewImage( const vmHeader_t *header, const vmImage_t *what ) {
	const int	start = ( sizeof( vmHeader_t ) + 15 ) & ~15;
	int			size = header->dataLength + header->litLength;
	vmImage_t	*image = NULL;
	int			i, score, best = 0;

	if ( !what->known ) {
		return NULL;
	}
	/* in place of the one before it, or where there is none, or of any other
	 * that has no VM */
	for ( i = 0 ; i < MAX_VM ; i++ ) {
		if ( vmImages[i].user ) {
			continue;
		}
		score = !Q_stricmp( vmImages[i].name, what->name ) ? 3 : !vmImages[i].header ? 2 : 1;
		if ( score > best ) {
			best = score;
			image = &vmImages[i];
		}
	}
	if ( !image ) {
		return NULL;
	}
	VM_EmptyImage( image );
	if ( header->vmMagic == VM_MAGIC_VER2 ) {
		size += header->jtrgLength;
	}
	*image = *what;
	image->header = (vmHeader_t *)malloc( start + size );
	image->instructionPointers = (intptr_t *)calloc( header->instructionCount + 1, sizeof( intptr_t ) );
	if ( !image->header || !image->instructionPointers ) {
		VM_EmptyImage( image );
		return NULL;
	}
	*image->header = *header;
	image->header->dataOffset = start;
	Com_Memcpy( (byte *)image->header + start, (const byte *)header + header->dataOffset, size );
	return image;
}

static void VM_LeaveImage( vm_t *vm ) {
	vm->image->user = NULL;
}

static void VM_UseImage( vm_t *vm, vmImage_t *image ) {
	image->user = vm;
	vm->image = image;
	vm->instructionPointers = image->instructionPointers;
	vm->codeBase = image->codeBase;
	vm->entryOfs = image->entryOfs;
	vm->destroy = VM_LeaveImage;
	vm->compiled = qtrue;
}
#else
typedef struct vmImage_s vmImage_t;		/* none are kept */
#endif

/* The kept program that header is of, if it is */
static vmImage_t *VM_ImageOfHeader( const vmHeader_t *header ) {
#ifndef NO_VM_COMPILED
	int		i;

	for ( i = 0 ; i < MAX_VM ; i++ ) {
		if ( vmImages[i].header == header ) {
			return &vmImages[i];
		}
	}
#endif
	return NULL;
}

/* Gives back what VM_LoadQVM returned */
static void VM_FreeHeader( vmHeader_t *header ) {
	if ( !VM_ImageOfHeader( header ) ) {
		FS_FreeFile( header );
	}
}

/* The programs that are kept, and the VMs that have them */
void VM_FreeImages( void ) {
#ifndef NO_VM_COMPILED
	int		i;
#endif

	VM_Clear();
	vm_failedUIDir[0] = 0;
#ifndef NO_VM_COMPILED
	for ( i = 0 ; i < MAX_VM ; i++ ) {
		VM_EmptyImage( &vmImages[i] );
	}
#endif
}

/* Whether the segments of a program are in its file, of length bytes, and are
 * together no more than a VM can have */
static qboolean VM_CheckSegments( const vmHeader_t *header, long length ) {
	const unsigned	limit = 1u << 30;
	const unsigned	size = (unsigned)length;
	const unsigned	bss = header->bssLength;
	unsigned		data = header->dataLength;

	/* one at a time, so that no sum of two goes past 32 bits */
	if ( length < 0 || size > limit || header->codeLength <= 0 || header->bssLength < 0
			|| header->dataLength < 0 || header->litLength < 0 || header->codeOffset < 0
			|| header->dataOffset < 0 || (unsigned)header->codeOffset > size
			|| (unsigned)header->codeLength > size - header->codeOffset
			|| (unsigned)header->dataOffset > size
			|| data > size - header->dataOffset
			|| (unsigned)header->litLength > size - header->dataOffset - data ) {
		return qfalse;
	}
	data += header->litLength;
	if ( header->vmMagic == VM_MAGIC_VER2 && ( header->jtrgLength < 0
			|| (unsigned)header->jtrgLength > size - header->dataOffset - data ) ) {
		return qfalse;
	}
	return bss <= limit && data <= limit - bss;
}

/* Whether each instruction is in the code, whole, and each branch goes to one
 * of them, or to the end */
static qboolean VM_CheckInstructions( const vmHeader_t *header ) {
	const byte	*code = (const byte *)header + header->codeOffset;
	const int	count = header->instructionCount;
	int			pc = 0, i;

	if ( count <= 0 || count > header->codeLength ) {
		return qfalse;
	}
	for ( i = 0 ; i < count ; i++ ) {
		int		op, target;

		if ( pc >= header->codeLength ) {
			return qfalse;
		}
		op = code[pc++];
		if ( op == OP_ARG ) {
			pc++;
		} else if ( op == OP_ENTER || op == OP_LEAVE || op == OP_CONST || op == OP_LOCAL
				|| op == OP_BLOCK_COPY || ( op >= OP_EQ && op <= OP_GEF ) ) {
			if ( header->codeLength - pc < 4 ) {
				return qfalse;
			}
			if ( op >= OP_EQ && op <= OP_GEF ) {
				int		stored;

				Com_Memcpy( &stored, code + pc, 4 );
				target = LittleLong( stored );
				if ( target < 0 || target > count ) {
					return qfalse;
				}
			}
			pc += 4;
		}
		if ( pc > header->codeLength ) {
			return qfalse;
		}
	}
	return qtrue;
}

/*
=================
VM_LoadQVM

Load a .qvm file
=================
*/
/* With what, a VM that is to be compiled: the program is noted there, and is the
 * one that was kept if there is one */
static vmHeader_t *VM_LoadQVM( vm_t *vm, qboolean alloc, qboolean unpure, vmImage_t *what )
{
#ifndef NO_VM_COMPILED
	vmImage_t			*image;
#endif
	int					dataLength;
	int					i;
	long				length = 0;		/* of a file; the core's own and those kept are whole */
	char				filename[MAX_QPATH];
	union {
		vmHeader_t	*h;
		void				*v;
	} header;

	// load the image
	Com_sprintf( filename, sizeof(filename), VM_FILE, vm->name );

#ifndef NO_VM_COMPILED
	image = NULL;
	if ( what ) {
		VM_IdentifyImage( vm, filename, unpure, what );
		image = VM_FindImage( vm, what );
	}

	if ( image ) {
		Com_Printf( "Loading vm file %s (kept)...\n", filename );
		header.h = image->header;
	} else
#endif
	if ( vm_embeddedImage ) {
		Com_Printf( "Loading vm file %s (embedded)...\n", filename );
		VM_InflateEmbedded( &header.v );
	} else {
		Com_Printf( "Loading vm file %s...\n", filename );
		length = FS_ReadFileDir(filename, vm->searchPath, unpure, &header.v);
		if ( header.h && length < (long)sizeof( vmHeader_t ) ) {
			FS_FreeFile( header.v );
			header.v = NULL;
		}
	}

	if ( !header.h ) {
		Com_Printf( "Failed.\n" );
		VM_Free( vm );

		Com_Printf(S_COLOR_YELLOW "Warning: Couldn't open VM file %s\n", filename);

		return NULL;
	}

	// show where the qvm was loaded from
	if ( !vm_embeddedImage )
		FS_Which(filename, vm->searchPath);

	if( LittleLong( header.h->vmMagic ) == VM_MAGIC_VER2 ) {
		Com_Printf( "...which has vmMagic VM_MAGIC_VER2\n" );

		// byte swap the header
		for ( i = 0 ; i < sizeof( vmHeader_t ) / 4 ; i++ ) {
			((int *)header.h)[i] = LittleLong( ((int *)header.h)[i] );
		}

		// validate
		if ( header.h->jtrgLength < 0
			|| header.h->bssLength < 0
			|| header.h->dataLength < 0
			|| header.h->litLength < 0
			|| header.h->codeLength <= 0 )
		{
			VM_Free(vm);
			VM_FreeHeader(header.h);
			
			Com_Printf(S_COLOR_YELLOW "Warning: %s has bad header\n", filename);
			return NULL;
		}
	} else if( LittleLong( header.h->vmMagic ) == VM_MAGIC ) {
		// byte swap the header
		// sizeof( vmHeader_t ) - sizeof( int ) is the 1.32b vm header size
		for ( i = 0 ; i < ( sizeof( vmHeader_t ) - sizeof( int ) ) / 4 ; i++ ) {
			((int *)header.h)[i] = LittleLong( ((int *)header.h)[i] );
		}

		// validate
		if ( header.h->bssLength < 0
			|| header.h->dataLength < 0
			|| header.h->litLength < 0
			|| header.h->codeLength <= 0 )
		{
			VM_Free(vm);
			VM_FreeHeader(header.h);

			Com_Printf(S_COLOR_YELLOW "Warning: %s has bad header\n", filename);
			return NULL;
		}
	} else {
		VM_Free( vm );
		VM_FreeHeader(header.h);

		Com_Printf(S_COLOR_YELLOW "Warning: %s does not have a recognisable "
				"magic number in its header\n", filename);
		return NULL;
	}

	if ( length && ( !VM_CheckSegments( header.h, length ) || !VM_CheckInstructions( header.h ) ) ) {
		VM_Free( vm );
		VM_FreeHeader( header.h );

		Com_Printf( S_COLOR_YELLOW "Warning: %s is damaged\n", filename );
		return NULL;
	}

	// round up to next power of 2 so all data operations can
	// be mask protected
	dataLength = header.h->dataLength + header.h->litLength +
		header.h->bssLength;
	if ( com_wolf ) {
		vm->heapAlloc = vm->heapLength = dataLength - PROGRAM_STACK_SIZE;

		dataLength += vm_minQvmHunkMegs->integer * 1024 * 1024;
	}
	// the program stack is in it
	for ( i = 17 ; i < 30 && dataLength > ( 1 << i ) ; i++ ) {
	}
	dataLength = 1 << i;

	if(alloc)
	{
		// allocate zero filled space for initialized and uninitialized data
		// leave some space beyond data mask so we can secure all mask operations
		vm->dataAlloc = dataLength + VM_DATA_GUARD;
		vm->dataBase = Hunk_Alloc(vm->dataAlloc, h_high);
		vm->dataMask = dataLength - 1;
	}
	else
	{
		// clear the data, but make sure we're not clearing more than allocated
		if(vm->dataAlloc != dataLength + VM_DATA_GUARD)
		{
			VM_Free(vm);
			VM_FreeHeader(header.h);

			Com_Printf(S_COLOR_YELLOW "Warning: Data region size of %s not matching after "
					"VM_Restart()\n", filename);
			return NULL;
		}
		
		Com_Memset(vm->dataBase, 0, vm->dataAlloc);
	}

	// copy the intialized data
	Com_Memcpy( vm->dataBase, (byte *)header.h + header.h->dataOffset,
		header.h->dataLength + header.h->litLength );

	// byte swap the longs
	for ( i = 0 ; i < header.h->dataLength ; i += 4 ) {
		*(int *)(vm->dataBase + i) = LittleLong( *(int *)(vm->dataBase + i ) );
	}

	if(header.h->vmMagic == VM_MAGIC_VER2)
	{
		int previousNumJumpTableTargets = vm->numJumpTableTargets;

		header.h->jtrgLength &= ~0x03;

		vm->numJumpTableTargets = header.h->jtrgLength >> 2;
		Com_Printf("Loading %d jump table targets\n", vm->numJumpTableTargets);

		if(alloc)
		{
			vm->jumpTableTargets = Hunk_Alloc(header.h->jtrgLength, h_high);
		}
		else
		{
			if(vm->numJumpTableTargets != previousNumJumpTableTargets)
			{
				VM_Free(vm);
				VM_FreeHeader(header.h);

				Com_Printf(S_COLOR_YELLOW "Warning: Jump table size of %s not matching after "
						"VM_Restart()\n", filename);
				return NULL;
			}

			Com_Memset(vm->jumpTableTargets, 0, header.h->jtrgLength);
		}

		Com_Memcpy(vm->jumpTableTargets, (byte *) header.h + header.h->dataOffset +
				header.h->dataLength + header.h->litLength, header.h->jtrgLength);

		// byte swap the longs
		for ( i = 0 ; i < header.h->jtrgLength ; i += 4 ) {
			*(int *)(vm->jumpTableTargets + i) = LittleLong( *(int *)(vm->jumpTableTargets + i ) );
		}
	}

	return header.h;
}

/*
=================
VM_IsOpenArena088UI

Whether the game's own menus are those of OpenArena 0.8.8, which the embedded
ones are made from: other versions, and what a mod or a newer build puts in
their place, have a cgame and a server that go with other menus. Told by the
text in them, which is the same whatever compiler they came out of.
=================
*/
#define OA088_UI_DATA	14768
#define OA088_UI_LIT	31732
#define OA088_UI_BSS	601088
#define OA088_UI_CRC	0x8880bca9u		/* of the lit segment */

static qboolean VM_IsOpenArena088UI( void )
{
	void		*buffer = NULL;
	long		length = FS_ReadFile( "vm/ui.qvm", &buffer );
	vmHeader_t	header;
	qboolean	is = qfalse;

	if ( !buffer )
		return qfalse;
	/* up to the jump tables, which the older of the two formats has not */
	if ( length > 8 * 4 )
	{
		Com_Memset( &header, 0, sizeof( header ) );
		Com_Memcpy( &header, buffer, 8 * 4 );
		if ( LittleLong( header.dataLength ) == OA088_UI_DATA
			&& LittleLong( header.litLength ) == OA088_UI_LIT
			&& LittleLong( header.bssLength ) == OA088_UI_BSS )
		{
			const int offset = LittleLong( header.dataOffset );

			if ( offset > 0 && offset <= length - OA088_UI_DATA - OA088_UI_LIT )
				is = encoding_crc32( 0, (const uint8_t *)buffer + offset + OA088_UI_DATA,
					OA088_UI_LIT ) == OA088_UI_CRC ? qtrue : qfalse;
		}
	}
	FS_FreeFile( buffer );
	return is;
}

/*
=================
VM_UseEmbeddedUI

The embedded menus are baseq3's and OpenArena 0.8.8's: use them only for these
and only when no loose vm/ui.qvm overrides them. Not on a pure server of
somebody else's either: it expects the menus of a pak that it has as well, and
drops a player without. (One on the link bus is another copy of this core.)
=================
*/
static qboolean VM_UseEmbeddedUI( const char *module )
{
	if ( vm_failedUIDir[0] && !Q_stricmp( module, "ui" )
			&& !Q_stricmp( vm_failedUIDir, FS_GetCurrentGameDir() ) )
		return qtrue;
	/* All of Wolfenstein's code is the core's own. The game itself came with
	 * none that is not for one system; what is in the folder goes first. */
	if ( com_wolf )
		return FS_ReadFile( va( VM_FILE, module ), NULL ) <= 0;
	if ( Q_stricmp( module, "ui" ) || FS_LooseFileExists( "vm/ui.qvm" ) )
		return qfalse;
	if ( FS_ServerIsPure() && !com_sv_running->integer && !NETLINK_OnLink() )
		return qfalse;
	if ( VM_IsOpenArena() )
		return VM_IsOpenArena088UI();
	return !Q_stricmp( FS_GetCurrentGameDir(), "baseq3" ) ? qtrue : qfalse;
}

/* Whether the core has something in place of a module that is damaged or not
 * there. Elite Force's and World of Padman's menus are not Quake III's. */
static qboolean VM_HasEmbedded( const char *module )
{
	return com_wolf || ( !com_stef && !com_wop && !com_sg && !Q_stricmp( module, "ui" ) ) ? qtrue : qfalse;
}

/* The core's own one of a module; NULL if there is none */
static vmHeader_t *VM_LoadEmbedded( vm_t *vm, const char *module, vmImage_t *what )
{
	vmHeader_t	*header;

	if ( !VM_ArmEmbeddedUI( module ) )
		return NULL;
	vm->searchPath = NULL;
	header = VM_LoadQVM( vm, qtrue, qfalse, what );
	VM_DisarmEmbeddedUI();
	return header;
}

/*
=================
VM_FallBackUI

The game's own menus do not work: the core's are to take their place, for as
long as it is the same game. False if they are the core's already, or it has
none for this game.
=================
*/
qboolean VM_FallBackUI( vm_t *vm )
{
	if ( Q_stricmp( vm->name, "ui" ) || !VM_HasEmbedded( "ui" )
			|| ( !vm->dllHandle && !vm->searchPath ) )
		return qfalse;
	Q_strncpyz( vm_failedUIDir, FS_GetCurrentGameDir(), sizeof( vm_failedUIDir ) );
	vm->failed = qtrue;
	Com_Printf( S_COLOR_YELLOW "Warning: the menus of %s do not work, using the core's own\n",
		vm_failedUIDir );
	return qtrue;
}

/* Whether it can go on after one error after the other: they are of menus that
 * run now, and that the core has others for */
qboolean VM_RecoverUI( void )
{
	return currentVM && currentVM->callLevel && VM_FallBackUI( currentVM ) ? qtrue : qfalse;
}

/*
=================
VM_Restart

Reload the data, but leave everything else in place
This allows a server to do a map_restart without changing memory allocation

We need to make sure that servers can access unpure QVMs (not contained in any pak)
even if the client is pure, so take "unpure" as argument.
=================
*/
vm_t *VM_Restart(vm_t *vm, qboolean unpure)
{
	vmHeader_t	*header;
	vmImage_t	*kept = NULL;
#ifndef NO_VM_COMPILED
	vmImage_t	what;

	if ( vm->image )
		kept = &what;
#endif

	// DLL's can't be restarted in place
	if ( vm->dllHandle ) {
		char	name[MAX_QPATH];
		intptr_t	(*systemCall)( intptr_t *parms );
		
		systemCall = vm->systemCall;	
		Q_strncpyz( name, vm->name, sizeof( name ) );

		VM_Free( vm );

		vm = VM_Create( name, systemCall, VMI_NATIVE );
		return vm;
	}

	// load the image
	Com_Printf("VM_Restart()\n");

	/* A NULL searchPath means the VM came from the embedded image, so reload
	 * that same image; never fall through to an unscoped filesystem search. */
	if ( vm->searchPath == NULL )
	{
		if ( !VM_ArmEmbeddedUI( vm->name ) )
		{
			Com_Error(ERR_DROP, "VM_Restart failed");
			return NULL;
		}

		header = VM_LoadQVM(vm, qfalse, unpure, kept);

		VM_DisarmEmbeddedUI();

		if(!header)
		{
			Com_Error(ERR_DROP, "VM_Restart failed");
			return NULL;
		}
	}
	else if(!(header = VM_LoadQVM(vm, qfalse, unpure, kept)))
	{
		Com_Error(ERR_DROP, "VM_Restart failed");
		return NULL;
	}

	// free the original file
	VM_FreeHeader(header);

	return vm;
}

/*
================
VM_Create

If image ends in .qvm it will be interpreted, otherwise
it will attempt to load as a system dll
================
*/
vm_t *VM_Create( const char *module, intptr_t (*systemCalls)(intptr_t *), 
				vmInterpret_t interpret ) {
	vm_t		*vm;
	vmHeader_t	*header;
	int			i, remaining, retval;
	char filename[MAX_OSPATH];
	void *startSearch = NULL;
	vmImage_t	*kept = NULL;
#ifndef NO_VM_COMPILED
	vmImage_t	what, *image;
#endif

	if ( !module || !module[0] || !systemCalls ) {
		Com_Error( ERR_FATAL, "VM_Create: bad parms" );
	}

	Com_SavestateInvalidate();

#ifndef NO_VM_COMPILED
	what.known = qfalse;
	if ( interpret != VMI_BYTECODE )
		kept = &what;
#endif

	remaining = Hunk_MemoryRemaining();

	// see if we already have the VM
	for ( i = 0 ; i < MAX_VM ; i++ ) {
		if (!Q_stricmp(vmTable[i].name, module)) {
			vm = &vmTable[i];
			return vm;
		}
	}

	// find a free vm
	for ( i = 0 ; i < MAX_VM ; i++ ) {
		if ( !vmTable[i].name[0] ) {
			break;
		}
	}

	if ( i == MAX_VM ) {
		Com_Error( ERR_FATAL, "VM_Create: no free vm_t" );
	}

	vm = &vmTable[i];

	Q_strncpyz(vm->name, module, sizeof(vm->name));

	/* The core has menus of its own for baseq3 and OpenArena
	 * (embedded_ui_qvm.README.md), which VM_UseEmbeddedUI picks when they fit.
	 * Bytecode interpreter only (the embedded image is plain vq3 bytecode); a
	 * native dll request still goes through the normal search. */
	if ( interpret != VMI_NATIVE
			&& VM_UseEmbeddedUI( module ) )
	{
		if ( ( header = VM_LoadEmbedded( vm, module, kept ) ) != NULL )
		{
			retval = VMI_COMPILED;
			goto vm_loaded;
		}

		/* Embedded load failed unexpectedly; fall back to the normal search
		 * (which may still find a pak'd ui.qvm). VM_Free cleared the name. */
		Q_strncpyz(vm->name, module, sizeof(vm->name));
	}

	do
	{
		retval = FS_FindVM(&startSearch, filename, sizeof(filename), module, (interpret == VMI_NATIVE));
		
		if(retval == VMI_NATIVE)
		{
			if ( com_wolf )
				Com_DPrintf("Try loading dll file %s\n", filename);
			else
				Com_Printf("Try loading dll file %s\n", filename);

			vm->dllHandle = Sys_LoadGameDll(filename, &vm->entryPoint, VM_DllSyscall);
			
			if(vm->dllHandle)
			{
				vm->systemCall = systemCalls;
				return vm;
			}
			
			if ( com_wolf )
				Com_DPrintf("Failed loading dll, trying next\n");
			else
				Com_Printf("Failed loading dll, trying next\n");
		}
		else if(retval == VMI_COMPILED)
		{
			vm->searchPath = startSearch;
			if((header = VM_LoadQVM(vm, qtrue, qfalse, kept)))
				break;

			// VM_Free overwrites the name on failed load
			Q_strncpyz(vm->name, module, sizeof(vm->name));
		}
	} while(retval >= 0);
	
	if(retval < 0)
	{
		/* none that is whole: the core's own, if it has one */
		if ( !VM_HasEmbedded( module )
				|| ( header = VM_LoadEmbedded( vm, module, kept ) ) == NULL )
		{
			Com_Memset( vm, 0, sizeof( *vm ) );
			return NULL;
		}
		Com_Printf( S_COLOR_YELLOW "Warning: no %s that works, using the core's own\n", module );
	}

vm_loaded:
	vm->systemCall = systemCalls;

	// allocate space for the jump targets, which will be filled in by the compile/prep functions
	vm->instructionCount = header->instructionCount;
	// copy or compile the instructions
	vm->codeLength = header->codeLength;

	vm->compiled = qfalse;

#ifdef NO_VM_COMPILED
	if(interpret >= VMI_COMPILED) {
		Com_Printf("Architecture doesn't have a bytecode compiler, using interpreter\n");
		interpret = VMI_BYTECODE;
	}
#else
	image = VM_ImageOfHeader( header );
	if ( image )
	{
		VM_UseImage( vm, image );
	}
	else if(interpret != VMI_BYTECODE)
	{
		image = VM_NewImage( header, &what );
		vm->instructionPointers = image ? image->instructionPointers
			: Hunk_Alloc(vm->instructionCount * sizeof(*vm->instructionPointers), h_high);
		vm->compiled = qtrue;
		VM_Compile( vm, header );
		if ( image && vm->compiled )
		{
			image->codeBase = vm->codeBase;
			image->entryOfs = vm->entryOfs;
			image->destroy = vm->destroy;
			VM_UseImage( vm, image );
		}
		else if ( image )
		{
			VM_EmptyImage( image );
			vm->instructionPointers = NULL;
		}
	}
#endif
	// VM_Compile may have reset vm->compiled if compilation failed
	if (!vm->compiled)
	{
		if ( !vm->instructionPointers )
			vm->instructionPointers = Hunk_Alloc(vm->instructionCount * sizeof(*vm->instructionPointers), h_high);
		VM_PrepareInterpreter( vm, header );
	}

	// free the original file
	VM_FreeHeader( header );

	// load the map file
	VM_LoadSymbols( vm );

	// the stack is implicitly at the end of the image
	vm->programStack = vm->dataMask + 1;
	vm->stackBottom = vm->programStack - PROGRAM_STACK_SIZE;
	vm->heapAllocTop = vm->stackBottom;

	Com_Printf("%s loaded in %d bytes on the hunk\n", module, remaining - Hunk_MemoryRemaining());

	return vm;
}

/*
==============
VM_Free
==============
*/
void VM_Free( vm_t *vm ) {

	if(!vm) {
		return;
	}

	Com_SavestateInvalidate();

	if(vm->callLevel) {
		if(!forced_unload) {
			Com_Error( ERR_FATAL, "VM_Free(%s) on running vm", vm->name );
			return;
		} else {
			Com_Printf( "forcefully unloading %s vm\n", vm->name );
		}
	}

	if(vm->destroy)
		vm->destroy(vm);

	if ( vm->dllHandle ) {
		Sys_UnloadDll( vm->dllHandle );
		Com_Memset( vm, 0, sizeof( *vm ) );
	}
#if 0	// now automatically freed by hunk
	if ( vm->codeBase ) {
		Z_Free( vm->codeBase );
	}
	if ( vm->dataBase ) {
		Z_Free( vm->dataBase );
	}
	if ( vm->instructionPointers ) {
		Z_Free( vm->instructionPointers );
	}
#endif
	Com_Memset( vm, 0, sizeof( *vm ) );

	currentVM = NULL;
	lastVM = NULL;
}

/* The call that VM_TryCall is in, for which an error is not the engine's */
typedef struct vmTry_s {
	jmp_buf			frame;
	vm_t			*vm;
	struct vmTry_s	*outer;
} vmTry_t;

static vmTry_t	*vm_try;

/*
==============
VM_TryCall

A call that may fail: false if it ended in an error, after which the module is
only to be freed. For when there is no engine to go back to, as it starts or
ends, or something else to do.
==============
*/
qboolean VM_TryCall( vm_t *vm, intptr_t *result, int callnum, int arg ) {
	vmTry_t		attempt;
	vm_t		*const oldVM = currentVM;
	const int	oldLevel = vm->callLevel;
	intptr_t	r;

	attempt.vm = vm;
	attempt.outer = vm_try;
	if ( setjmp( attempt.frame ) ) {
		vm->callLevel = oldLevel;
		vm->failed = qtrue;
		currentVM = oldVM;
		return qfalse;
	}
	vm_try = &attempt;
	r = VM_Call( vm, 1, callnum, arg );
	vm_try = attempt.outer;
	if ( result )
		*result = r;
	return qtrue;
}

/*
==============
VM_CatchError

From Com_Error: does not return if the error is of a VM_TryCall
==============
*/
void VM_CatchError( int code, const char *message ) {
	vmTry_t		*attempt = vm_try;

	if ( !attempt )
		return;
	if ( code != ERR_DROP && code != ERR_FATAL ) {
		/* it leaves the call for the engine */
		vm_try = NULL;
		return;
	}
	vm_try = attempt->outer;
	Com_Printf( S_COLOR_YELLOW "Warning: %s: %s\n", attempt->vm->name, message );
	longjmp( attempt->frame, 1 );
}

/*
==============
VM_Shutdown

Calls a module for the last time and frees it
==============
*/
void VM_Shutdown( vm_t **module, int callnum ) {
	vm_t			*vm = *module;
	const qboolean	failed = vm->failed;

	/* It is there until it is done: Wolfenstein's game drops its clients, which
	 * calls it. Should that leave for another error, it is not called again. */
	vm->failed = qtrue;
	if ( !failed )
		VM_TryCall( vm, NULL, callnum, qfalse );
	*module = NULL;
	VM_Free( vm );
}

void VM_Clear(void) {
	int i;
	for (i=0;i<MAX_VM; i++) {
		VM_Free(&vmTable[i]);
	}
}

void VM_Forced_Unload_Start(void) {
	forced_unload = 1;
}

void VM_Forced_Unload_Done(void) {
	forced_unload = 0;
}

void *VM_ArgPtr( intptr_t intValue ) {
	if ( !intValue ) {
		return NULL;
	}
	// currentVM is missing on reconnect
	if ( currentVM==NULL )
	  return NULL;

	if ( currentVM->entryPoint ) {
		return (void *)(currentVM->dataBase + intValue);
	}
	else {
		return (void *)(currentVM->dataBase + (intValue & currentVM->dataMask));
	}
}

void *VM_RequiredArgPtr( intptr_t intValue ) {
	if ( !intValue && currentVM && !currentVM->entryPoint ) {
		return currentVM->dataBase;
	}
	return VM_ArgPtr( intValue );
}

void *VM_ExplicitArgPtr( vm_t *vm, intptr_t intValue ) {
	if ( !intValue ) {
		return NULL;
	}

	// currentVM is missing on reconnect here as well?
	if ( currentVM==NULL )
	  return NULL;

	//
	if ( vm->entryPoint ) {
		return (void *)(vm->dataBase + intValue);
	}
	else {
		return (void *)(vm->dataBase + (intValue & vm->dataMask));
	}
}


/* The length bytes at an address the VM gave: it goes on no further if they are
 * not all in its data. A native one's address is taken as it is. */
void VM_CheckRange( intptr_t address, intptr_t length ) {
	const vm_t	*vm = currentVM;

	if ( !vm || vm->entryPoint ) {
		return;
	}
	if ( length < 0 || length > vm->dataMask + 1 - ( address & vm->dataMask ) ) {
		Com_Error( ERR_DROP, "VM %s: %ld bytes at 0x%x are not all in its data", vm->name,
			(long)length, (unsigned)( address & vm->dataMask ) );
	}
}

/* a buffer for a string; what gets one of no size may still end it */
void VM_CheckBuffer( intptr_t address, intptr_t size ) {
	VM_CheckRange( address, size < 1 ? 1 : size );
}

/* count things of a size, the same way */
void VM_CheckArray( intptr_t address, intptr_t count, intptr_t size ) {
	if ( count < 0 || size < 0 || ( size && count > 0x7fffffff / size ) ) {
		count = -1;
		size = 1;
	}
	VM_CheckRange( address, count * size );
}

/*
==============
VM_Call


Upon a system call, the stack will look like:

sp+32	parm1
sp+28	parm0
sp+24	return value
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

qboolean VM_IsNative( vm_t *vm ) {
	return ( vm && vm->dllHandle );
}

intptr_t QDECL VM_Call( vm_t *vm, int nargs, int callnum, ... )
{
	vm_t	*oldVM;
	intptr_t r;
	int i;
	struct {
		int callnum;
		int args[MAX_VMMAIN_ARGS-1];
	} a;
	va_list ap;

	if(!vm || !vm->name[0])
		Com_Error(ERR_FATAL, "VM_Call with NULL vm");
	if ( nargs < 0 || nargs > (int)ARRAY_LEN( a.args ) )
		Com_Error( ERR_FATAL, "VM_Call: %d arguments", nargs );

	/* Only the arguments passed are read: the rest are zero, not whatever
	 * the host left on its stack, which would land in VM memory and make
	 * a game depend on it. */
	a.callnum = callnum;
	va_start(ap, callnum);
	for (i = 0; i < nargs; i++) {
		a.args[i] = va_arg(ap, int);
	}
	va_end(ap);
	for (; i < (int)ARRAY_LEN(a.args); i++) {
		a.args[i] = 0;
	}

	/* room for the arguments: a VM that has called itself through the engine is
	 * further down its stack */
	if ( !vm->entryPoint && vm->programStack < 256 )
		Com_Error( ERR_DROP, "VM %s: stack overflow", vm->name );

	oldVM = currentVM;
	currentVM = vm;
	lastVM = vm;

	if ( vm_debugLevel ) {
	  Com_Printf( "VM_Call( %d )\n", callnum );
	}

	++vm->callLevel;
	// if we have a dll loaded, call it directly
	if ( vm->entryPoint ) {
		//rcg010207 -  see dissertation at top of VM_DllSyscall() in this file.
		r = vm->entryPoint( callnum,  a.args[0],  a.args[1],  a.args[2], a.args[3],
                            a.args[4],  a.args[5],  a.args[6], a.args[7],
                            a.args[8],  a.args[9], a.args[10], a.args[11]);
	} else {
#ifndef NO_VM_COMPILED
		if ( vm->compiled )
			r = VM_CallCompiled( vm, &a.callnum );
		else
#endif
			r = VM_CallInterpreted( vm, &a.callnum );
	}
	--vm->callLevel;

	if ( oldVM != NULL )
	  currentVM = oldVM;
	return r;
}

//=================================================================

static int QDECL VM_ProfileSort( const void *a, const void *b ) {
	vmSymbol_t	*sa, *sb;

	sa = *(vmSymbol_t **)a;
	sb = *(vmSymbol_t **)b;

	if ( sa->profileCount < sb->profileCount ) {
		return -1;
	}
	if ( sa->profileCount > sb->profileCount ) {
		return 1;
	}
	return 0;
}

/*
==============
VM_VmProfile_f

==============
*/
void VM_VmProfile_f( void ) {
	vm_t		*vm;
	vmSymbol_t	**sorted, *sym;
	int			i;
	double		total;

	if ( !lastVM ) {
		return;
	}

	vm = lastVM;

	if ( !vm->numSymbols ) {
		return;
	}

	sorted = Z_Malloc( vm->numSymbols * sizeof( *sorted ) );
	sorted[0] = vm->symbols;
	total = sorted[0]->profileCount;
	for ( i = 1 ; i < vm->numSymbols ; i++ ) {
		sorted[i] = sorted[i-1]->next;
		total += sorted[i]->profileCount;
	}

	qsort( sorted, vm->numSymbols, sizeof( *sorted ), VM_ProfileSort );

	for ( i = 0 ; i < vm->numSymbols ; i++ ) {
		int		perc;

		sym = sorted[i];

		perc = 100 * (float) sym->profileCount / total;
		Com_Printf( "%2i%% %9i %s\n", perc, sym->profileCount, sym->symName );
		sym->profileCount = 0;
	}

	Com_Printf("    %9.0f total\n", total );

	Z_Free( sorted );
}

/*
==============
VM_VmInfo_f

==============
*/
void VM_VmInfo_f( void ) {
	vm_t	*vm;
	int		i;

	Com_Printf( "Registered virtual machines:\n" );
	for ( i = 0 ; i < MAX_VM ; i++ ) {
		vm = &vmTable[i];
		if ( !vm->name[0] ) {
			break;
		}
		Com_Printf( "%s : ", vm->name );
		if ( vm->dllHandle ) {
			Com_Printf( "native\n" );
			continue;
		}
		if ( vm->compiled ) {
			Com_Printf( "compiled on load\n" );
		} else {
			Com_Printf( "interpreted\n" );
		}
		Com_Printf( "    code length : %7i\n", vm->codeLength );
		Com_Printf( "    table length: %7i\n", vm->instructionCount*4 );
		Com_Printf( "    data length : %7i\n", vm->dataMask + 1 );
		if ( com_wolf ) {
			Com_Printf( "    total memory: %7i\n", vm->stackBottom - vm->heapLength );
			Com_Printf( "    free memory : %7i\n", vm->heapAllocTop - vm->heapAlloc );
			Com_Printf( "    used permanent memory: %7i\n", vm->heapAlloc - vm->heapLength );
			Com_Printf( "    used temporary memory: %7i\n", vm->stackBottom - vm->heapAllocTop );
		}
	}
}

/*
===============
VM_LogSyscalls

Insert calls to this while debugging the vm compiler
===============
*/
void VM_LogSyscalls( int *args ) {
	static	int		callnum;
	static	FILE	*f;

	if ( !f ) {
		f = fopen("syscalls.log", "w" );
	}
	callnum++;
	fprintf(f, "%i: %p (%i) = %i %i %i %i\n", callnum, (void*)(args - (int *)currentVM->dataBase),
		args[0], args[1], args[2], args[3], args[4] );
}

SS_REGIONS( SS_Vm ) {
	int	i;

	/* VMs loaded after the marks; the game VM comes with the hunk */
	for ( i = 0; i < MAX_VM; i++ ) {
		vm_t	*vm = &vmTable[i];

		if ( vm->dataBase && !Hunk_BelowMarks( vm->dataBase ) ) {
			visit( ctx, vm->dataBase, vm->dataAlloc, vm->dataAlloc );
		}
	}
	SS_VAR( vmTable );
	SS_VAR( currentVM );
	SS_VAR( lastVM );
}

/* A loaded VM's code is never written again; savestates skip it. A
 * compiled VM's code is not in the hunk, nor is its instruction table if it
 * is kept (vmImages). */
void VM_StaticRegions( ssVisit_t visit, void *ctx ) {
	int	i;

	for ( i = 0; i < MAX_VM; i++ ) {
		vm_t	*vm = &vmTable[i];

		if ( !vm->dataBase || vm->dllHandle ) {
			continue;
		}
		if ( !vm->compiled )
			visit( ctx, vm->codeBase, (size_t)vm->codeLength * 4, 0 );
		if ( !vm->image )
			visit( ctx, vm->instructionPointers,
				vm->instructionCount * sizeof( *vm->instructionPointers ), 0 );
		visit( ctx, vm->jumpTableTargets, (size_t)vm->numJumpTableTargets * 4, 0 );
	}
}
unsigned VM_GetTempMemory( vm_t *vm, int size, const void *initData ) {
	int allocSize;

	if ( vm->dllHandle ) {
		return 0;
	}

	// align addresses
	allocSize = ( size + 31 ) & ~31;

	if ( vm->heapAllocTop - allocSize <= vm->heapAlloc ) {
		return 0;
	}

	vm->heapAllocTop -= allocSize;

	if ( initData ) {
		Com_Memcpy( vm->dataBase + vm->heapAllocTop, initData, size );
	} else {
		Com_Memset( vm->dataBase + vm->heapAllocTop, 0, size );
	}

	return vm->heapAllocTop;
}

/*
=================
VM_FreeTempMemory

Must free temporary memory in reverse order of allocating.
=================
*/
void VM_FreeTempMemory( vm_t *vm, unsigned qvmPointer, int size, void *outData ) {
	int allocSize;

	if ( vm->dllHandle ) {
		return;
	}

	// align addresses
	allocSize = ( size + 31 ) & ~31;

	if ( vm->heapAllocTop + allocSize > vm->stackBottom ) {
		Com_Error( ERR_DROP, "Tried to free too much QVM temporary memory!");
	}

	if ( outData ) {
		Com_Memcpy( outData, vm->dataBase + vm->heapAllocTop, size );
	}

	Com_Memset( vm->dataBase + vm->heapAllocTop, 0, size );

	vm->heapAllocTop += allocSize;
}

/*
=================
QVM_Alloc
=================
*/
unsigned int QVM_Alloc( vm_t *vm, int size ) {
	unsigned int pointer;
	int allocSize;

	// align addresses
	allocSize = ( size + 31 ) & ~31;

	if ( vm->heapAlloc + allocSize > vm->heapAllocTop ) {
		Com_Error( ERR_DROP, "QVM_Alloc: %s failed on allocation of %i bytes", vm->name, size );
		return 0;
	}

	pointer = vm->heapAlloc;
	vm->heapAlloc += allocSize;

	Com_Memset( vm->dataBase + pointer, 0, size );

	return pointer;
}

/*
=================
VM_ExplicitAlloc
=================
*/
intptr_t VM_ExplicitAlloc( vm_t *vm, int size ) {
	intptr_t	ptr;

	if (size < 1)
		Com_Error( ERR_DROP, "VM %s tried to allocate %d bytes of memory", vm->name, size );

	if ( vm->dllHandle ) {
		ptr = (intptr_t)Hunk_Alloc( size, h_high );
	} else {
		ptr = QVM_Alloc( vm, size );
	}

	return ptr;
}

/*
=================
VM_Alloc
=================
*/
intptr_t VM_Alloc( int size ) {
	return VM_ExplicitAlloc( currentVM, size );
}

