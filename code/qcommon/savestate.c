/*
===========================================================================
Savestates

The engine's game state is full of pointers into the zone and the hunk, so a
state is restored in place instead of relocated, and only means something to
the process that wrote it. It holds:
 - the globals each game translation unit lists in its SS_REGIONS function,
 - the hunk below its marks: everything the server loads for a map, i.e.
   collision map, game VM, botlib and snapshot entities,
 - the data of the VMs loaded above the marks, cgame and ui (SS_Vm),
 - the game's zone blocks (Z_StateWrite).
The renderer, sound, cinematics and file system are not part of it and keep
their own state across a load. A load is refused unless the layout it was
saved against still stands: same process, and no map change or VM or
renderer restart since (Com_SavestateGeneration).
===========================================================================
*/

#include "q_shared.h"
#include "qcommon.h"

#define SS_MAGIC	0x53335156u	/* "VQ3S" */
#define SS_VERSION	1
/* The size reported before a map is loaded; an OpenArena bot match takes
 * 21 MB. */
#define SS_SIZE_BOUND	( 32u << 20 )

typedef struct {
	unsigned	magic;
	unsigned	version;
	unsigned	generation;
	unsigned	nonce[2];
	int			hunkLow, hunkHigh;
	byte		*hunkLowBase, *hunkHighBase;
	void		*zones[2];
	size_t		total;
} ssHeader_t;

SS_REGIONS( SS_Common );
SS_REGIONS( SS_Cvar );
SS_REGIONS( SS_Cmd );
SS_REGIONS( SS_Vm );
SS_REGIONS( SS_NetChan );
SS_REGIONS( SS_CmLoad );
SS_REGIONS( SS_SvMain );
SS_REGIONS( SS_SvWorld );
SS_REGIONS( SS_ClMain );
SS_REGIONS( SS_ClCgame );
SS_REGIONS( SS_ClConsole );
SS_REGIONS( SS_ClInput );
SS_REGIONS( SS_ClKeys );
SS_REGIONS( SS_ClParse );
SS_REGIONS( SS_ClUi );
SS_REGIONS( SS_Libretro );
SS_REGIONS( SS_AasBspq3 );
SS_REGIONS( SS_AasMain );
SS_REGIONS( SS_AasMove );
SS_REGIONS( SS_AasReach );
SS_REGIONS( SS_AasRoute );
SS_REGIONS( SS_AasRoutealt );
SS_REGIONS( SS_AasSample );
SS_REGIONS( SS_AiChar );
SS_REGIONS( SS_AiChat );
SS_REGIONS( SS_AiGoal );
SS_REGIONS( SS_AiMove );
SS_REGIONS( SS_AiWeap );
SS_REGIONS( SS_AiWeight );
SS_REGIONS( SS_Ea );
SS_REGIONS( SS_BotInterface );
SS_REGIONS( SS_LibVar );
SS_REGIONS( SS_BotMemory );
SS_REGIONS( SS_Precomp );

static void ( * const ss_regions[] )( ssVisit_t visit, void *ctx ) = {
	SS_Common, SS_Cvar, SS_Cmd, SS_Vm, SS_NetChan, SS_CmLoad,
	SS_SvMain, SS_SvWorld,
	SS_ClMain, SS_ClCgame, SS_ClConsole, SS_ClInput, SS_ClKeys, SS_ClParse,
	SS_ClUi, SS_Libretro,
	SS_AasBspq3, SS_AasMain, SS_AasMove, SS_AasReach, SS_AasRoute,
	SS_AasRoutealt, SS_AasSample, SS_AiChar, SS_AiChat, SS_AiGoal, SS_AiMove,
	SS_AiWeap, SS_AiWeight, SS_Ea, SS_BotInterface, SS_LibVar, SS_BotMemory,
	SS_Precomp
};

#define SS_NUM_REGIONS	( sizeof( ss_regions ) / sizeof( ss_regions[0] ) )

static unsigned	ss_nonce[2];
static size_t	ss_sizeHigh;

qboolean CL_SavestateBlocked( void );

void SS_Write( ssStream_t *s, const void *src, size_t len ) {
	if ( s->failed || len > s->size - s->pos ) {
		s->failed = qtrue;
		return;
	}
	if ( s->data ) {
		Com_Memcpy( s->data + s->pos, src, len );
	}
	s->pos += len;
}

qboolean SS_Read( ssStream_t *s, void *dst, size_t len ) {
	if ( s->failed || len > s->size - s->pos ) {
		s->failed = qtrue;
		return qfalse;
	}
	Com_Memcpy( dst, s->data + s->pos, len );
	s->pos += len;
	return qtrue;
}

static void SS_VisitWrite( void *ctx, void *ptr, size_t len, size_t cap ) {
	ssStream_t	*s = (ssStream_t *)ctx;
	unsigned	l = (unsigned)len;

	(void)cap;
	SS_Write( s, &l, sizeof( l ) );
	SS_Write( s, ptr, len );
}

static void SS_VisitCheck( void *ctx, void *ptr, size_t len, size_t cap ) {
	ssStream_t	*s = (ssStream_t *)ctx;
	unsigned	l;

	(void)ptr;
	(void)len;
	if ( !SS_Read( s, &l, sizeof( l ) ) || l > cap || l > s->size - s->pos ) {
		s->failed = qtrue;
		return;
	}
	s->pos += l;
}

/* Restores a region; what the live state uses past the saved length is
 * cleared, so a cvar or command text added since leaves nothing behind. */
static void SS_VisitLoad( void *ctx, void *ptr, size_t len, size_t cap ) {
	ssStream_t	*s = (ssStream_t *)ctx;
	unsigned	l;

	(void)cap;
	if ( !SS_Read( s, &l, sizeof( l ) ) || !SS_Read( s, ptr, l ) ) {
		return;
	}
	if ( len > l ) {
		Com_Memset( (byte *)ptr + l, 0, len - l );
	}
}

static void SS_Header( ssHeader_t *h ) {
	if ( !ss_nonce[0] ) {
		Com_RandomBytes( (byte *)ss_nonce, sizeof( ss_nonce ) );
		ss_nonce[0] |= 1;
	}
	Com_Memset( h, 0, sizeof( *h ) );
	h->magic = SS_MAGIC;
	h->version = SS_VERSION;
	h->generation = Com_SavestateGeneration();
	h->nonce[0] = ss_nonce[0];
	h->nonce[1] = ss_nonce[1];
	Hunk_MarkedRegions( &h->hunkLowBase, &h->hunkLow, &h->hunkHighBase, &h->hunkHigh );
	h->zones[0] = Z_StateZone( qfalse );
	h->zones[1] = Z_StateZone( qtrue );
}

static qboolean SS_Ready( void ) {
	return com_fullyInitialized && !com_errorEntered && !CL_SavestateBlocked();
}

/* Writes the whole state, or counts it when s->data is NULL. */
static void SS_Stream( ssStream_t *s ) {
	ssHeader_t	h;
	size_t		i;

	SS_Header( &h );
	SS_Write( s, &h, sizeof( h ) );
	for ( i = 0; i < SS_NUM_REGIONS; i++ ) {
		ss_regions[i]( SS_VisitWrite, s );
	}
	SS_Write( s, h.hunkLowBase, h.hunkLow );
	SS_Write( s, h.hunkHighBase, h.hunkHigh );
	Z_StateWrite( s, qfalse );
	Z_StateWrite( s, qtrue );
	h.total = s->pos;
	if ( s->data && !s->failed ) {
		Com_Memcpy( s->data, &h, sizeof( h ) );
	}
}

/*
Frontends size their buffers once, often before the first frame (run-ahead,
rewind), so the size is a bound that holds for a map in general, and never
goes under a size already reported.
*/
size_t SS_Size( void ) {
	ssStream_t	s;
	size_t		size = SS_SIZE_BOUND;

	if ( SS_Ready() ) {
		Com_Memset( &s, 0, sizeof( s ) );
		s.size = (size_t)-1;
		SS_Stream( &s );
		if ( s.pos + s.pos / 8 > size ) {
			size = s.pos + s.pos / 8;
		}
	}
	if ( size > ss_sizeHigh ) {
		ss_sizeHigh = size;
	}
	return ss_sizeHigh;
}

qboolean SS_Save( void *data, size_t size ) {
	ssStream_t	s;

	if ( !data || !SS_Ready() ) {
		return qfalse;
	}
	s.data = (byte *)data;
	s.size = size;
	s.pos = 0;
	s.failed = qfalse;
	SS_Stream( &s );
	return !s.failed;
}

qboolean SS_Load( const void *data, size_t size ) {
	ssHeader_t	h, live;
	ssStream_t	s;
	size_t		i;

	if ( !data || size < sizeof( h ) || !SS_Ready() ) {
		return qfalse;
	}
	Com_Memcpy( &h, data, sizeof( h ) );
	SS_Header( &live );
	if ( h.magic != live.magic || h.version != live.version
		|| h.nonce[0] != live.nonce[0] || h.nonce[1] != live.nonce[1]
		|| h.generation != live.generation
		|| h.hunkLow != live.hunkLow || h.hunkLowBase != live.hunkLowBase
		|| h.hunkHigh != live.hunkHigh || h.hunkHighBase != live.hunkHighBase
		|| h.zones[0] != live.zones[0]
		|| h.zones[1] != live.zones[1] || h.total > size ) {
		return qfalse;
	}

	/* validate everything before touching anything */
	s.data = (byte *)data;
	s.size = h.total;
	s.pos = sizeof( h );
	s.failed = qfalse;
	for ( i = 0; i < SS_NUM_REGIONS; i++ ) {
		ss_regions[i]( SS_VisitCheck, &s );
	}
	if ( s.failed || (size_t)h.hunkLow + h.hunkHigh > s.size - s.pos ) {
		return qfalse;
	}
	s.pos += (size_t)h.hunkLow + h.hunkHigh;
	if ( !Z_StateCheck( &s, qfalse ) || !Z_StateCheck( &s, qtrue )
		|| s.failed || s.pos != s.size ) {
		return qfalse;
	}

	s.pos = sizeof( h );
	for ( i = 0; i < SS_NUM_REGIONS; i++ ) {
		ss_regions[i]( SS_VisitLoad, &s );
	}
	SS_Read( &s, live.hunkLowBase, h.hunkLow );
	SS_Read( &s, live.hunkHighBase, h.hunkHigh );
	Z_StateRestore( &s, qfalse );
	Z_StateRestore( &s, qtrue );
	return !s.failed;
}
