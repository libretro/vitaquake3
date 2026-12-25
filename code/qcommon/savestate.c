/*
===========================================================================
Savestates

The engine's game state is full of pointers into the zone and the hunk, so a
state is restored in place instead of relocated, and only means something to
the process that wrote it. It holds:
 - the globals each game translation unit lists in its SS_REGIONS function,
 - the hunk below its marks: everything the server loads for a map, i.e.
   collision map, game VM, botlib and snapshot entities, less the parts
   that never change once loaded (the *_StaticRegions functions),
 - the data of the VMs loaded above the marks, cgame and ui (SS_Vm),
 - the game's zone blocks (Z_StateWrite).
The renderer, music, cinematics and file system are not part of it and keep
their own state across a load. A load is refused unless the layout it was
saved against still stands: same process, and no map change or VM or
renderer restart since (Com_SavestateGeneration).
===========================================================================
*/

#include "q_shared.h"
#include "qcommon.h"

#define SS_MAGIC	0x53335156u	/* "VQ3S" */
#define SS_VERSION	5
#define SS_MAX_STATIC	256
/* Sanitizer builds also check that the ranges skipped as static really did
 * not change between a save and its load. */
#if defined( __SANITIZE_ADDRESS__ ) && !defined( SS_CHECK_STATIC )
#define SS_CHECK_STATIC
#endif
/* The size reported before a map is loaded; an OpenArena bot match takes
 * 15 MB. */
#ifdef WOLF
#define SS_SIZE_BOUND	( 96u << 20 )	/* twice what the demo's maps take */
#else
#define SS_SIZE_BOUND	( 24u << 20 )
#endif

typedef struct {
	unsigned	magic;
	unsigned	version;
	unsigned	generation;
	unsigned	nonce[2];
	int			hunkLow, hunkHigh;
	byte		*hunkLowBase, *hunkHighBase;
	size_t		staticBytes;
	unsigned	staticHash;
	unsigned	staticSum;		/* SS_CHECK_STATIC only */
	void		*zones[2];
	size_t		total;
} ssHeader_t;

SS_REGIONS( SS_Common );
SS_REGIONS( SS_Cvar );
SS_REGIONS( SS_Cmd );
SS_REGIONS( SS_Vm );
SS_REGIONS( SS_NetChan );
SS_REGIONS( SS_NetLink );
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
SS_REGIONS( SS_ClOsk );
#ifdef WOLF
SS_REGIONS( SS_ClCamera );
#endif
SS_REGIONS( SS_Sound );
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
	SS_Common, SS_Cvar, SS_Cmd, SS_Vm, SS_NetChan, SS_NetLink, SS_CmLoad,
	SS_SvMain, SS_SvWorld,
	SS_ClMain, SS_ClCgame, SS_ClConsole, SS_ClInput, SS_ClKeys, SS_ClParse,
#ifdef WOLF
	SS_ClUi, SS_ClOsk,
	SS_ClCamera,
	SS_Sound, SS_Libretro,
#else
	SS_ClUi, SS_ClOsk, SS_Sound, SS_Libretro,
#endif
	SS_AasBspq3, SS_AasMain, SS_AasMove, SS_AasReach, SS_AasRoute,
	SS_AasRoutealt, SS_AasSample, SS_AiChar, SS_AiChat, SS_AiGoal, SS_AiMove,
	SS_AiWeap, SS_AiWeight, SS_Ea, SS_BotInterface, SS_LibVar, SS_BotMemory,
	SS_Precomp
};

#define SS_NUM_REGIONS	( sizeof( ss_regions ) / sizeof( ss_regions[0] ) )

/* data in the marked hunk that is only written while loading */
void CM_StaticRegions( ssVisit_t visit, void *ctx );
void VM_StaticRegions( ssVisit_t visit, void *ctx );
void AAS_StaticRegions( ssVisit_t visit, void *ctx );
#ifdef HWR_ALONE
/* the one renderer of a core with no OpenGL (code/renderergl1/hwr_names.h) */
#undef R_StaticRegions
#ifdef WOLF
#define R_StaticRegions wolf_hwr_R_StaticRegions
#else
#define R_StaticRegions hwr_R_StaticRegions
#endif
#endif
void R_StaticRegions( ssVisit_t visit, void *ctx );

typedef struct {
	byte	*p;
	size_t	n;
} ssRange_t;

static ssRange_t	ss_static[SS_MAX_STATIC];
static int			ss_numStatic;

static unsigned	ss_nonce[2];
static size_t	ss_sizeHigh;

qboolean CL_SavestateBlocked( void );

/* Over half of a state is pages of zeros: tables sized for the worst case, and
 * the VMs' memory, rounded up to a power of two. After the data of a large
 * block comes a map with a byte for each of its pages, 0 for one of zeros. A
 * load clears such a page if it is not clear already, without reading it from
 * the state; and a state for run-ahead does not have it written either. */
#define SS_PAGE			4096
#define SS_PAGED_MIN	( 8 * SS_PAGE )

static size_t SS_MapSize( size_t len ) {
	return len < SS_PAGED_MIN ? 0 : ( len + SS_PAGE - 1 ) / SS_PAGE;
}

static qboolean SS_Fits( ssStream_t *s, size_t len ) {
	size_t	left = s->size - s->pos;

	if ( s->failed || len > left || SS_MapSize( len ) > left - len ) {
		s->failed = qtrue;
		return qfalse;
	}
	return qtrue;
}

/* The size of the page of a block of len at at */
#define SS_PAGE_LEN( len, at )	( ( len ) - ( at ) < SS_PAGE ? ( len ) - ( at ) : SS_PAGE )

static qboolean SS_IsZero( const byte *p, size_t len ) {
	const size_t	*w = (const size_t *)p;
	size_t			any = 0, words = len / sizeof( *w ), i, k;

	if ( ( (size_t)p | len ) & ( sizeof( *w ) - 1 ) ) {
		for ( i = 0; i < len; i++ ) {
			any |= p[i];
		}
		return !any;
	}
	/* most pages that are not zero show it at once; of the others, a loop
	 * that leaves only every 64 words is one that compilers vectorize */
	for ( i = 0; i < words && i < 8; i++ ) {
		any |= w[i];
	}
	for ( ; !any && i + 64 <= words; i += 64 ) {
		for ( k = 0; k < 64; k++ ) {
			any |= w[i + k];
		}
	}
	for ( ; i < words; i++ ) {
		any |= w[i];
	}
	return !any;
}

void SS_Write( ssStream_t *s, const void *src, size_t len ) {
	const byte	*from = (const byte *)src;
	byte		*to, *map;
	size_t		at, end, pages = SS_MapSize( len );

	if ( !SS_Fits( s, len ) ) {
		return;
	}
	if ( s->data && !pages ) {
		Com_Memcpy( s->data + s->pos, src, len );
	} else if ( s->data ) {
		to = s->data + s->pos;
		map = to + len;
		for ( at = 0; at < len; at += SS_PAGE ) {
			map[at / SS_PAGE] = !SS_IsZero( from + at, SS_PAGE_LEN( len, at ) );
		}
		/* runs of pages that are alike */
		for ( at = 0; at < len; at = end ) {
			for ( end = at + SS_PAGE; end < len
				&& map[end / SS_PAGE] == map[at / SS_PAGE]; end += SS_PAGE ) {
				continue;
			}
			if ( end > len ) {
				end = len;
			}
			if ( map[at / SS_PAGE] ) {
				Com_Memcpy( to + at, from + at, end - at );
			} else if ( !s->scratch ) {
				Com_Memset( to + at, 0, end - at );
			}
		}
	}
	s->pos += len + pages;
}

qboolean SS_Read( ssStream_t *s, void *dst, size_t len ) {
	byte		*to = (byte *)dst;
	const byte	*from, *map;
	size_t		at, end, n, pages = SS_MapSize( len );

	if ( !SS_Fits( s, len ) ) {
		return qfalse;
	}
	from = s->data + s->pos;
	if ( !pages ) {
		Com_Memcpy( dst, from, len );
	} else {
		map = from + len;
		for ( at = 0; at < len; at = end ) {
			end = at + SS_PAGE;
			if ( map[at / SS_PAGE] ) {
				while ( end < len && map[end / SS_PAGE] ) {
					end += SS_PAGE;
				}
				Com_Memcpy( to + at, from + at, ( end < len ? end : len ) - at );
			} else {
				n = SS_PAGE_LEN( len, at );
				if ( !SS_IsZero( to + at, n ) ) {
					Com_Memset( to + at, 0, n );
				}
			}
		}
	}
	s->pos += len + pages;
	return qtrue;
}

qboolean SS_Skip( ssStream_t *s, size_t len ) {
	if ( !SS_Fits( s, len ) ) {
		return qfalse;
	}
	s->pos += len + SS_MapSize( len );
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
	if ( !SS_Read( s, &l, sizeof( l ) ) || l > cap || !SS_Skip( s, l ) ) {
		s->failed = qtrue;
	}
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

/* Collects a static range: only whole ranges inside the marked hunk, kept
 * sorted; one overlapping a range already taken is dropped. */
static void SS_VisitStatic( void *ctx, void *ptr, size_t len, size_t cap ) {
	byte	*p = (byte *)ptr;
	int		i, j;

	(void)ctx;
	(void)cap;
	if ( !p || !len || ss_numStatic == SS_MAX_STATIC
		|| !Hunk_BelowMarks( p ) || !Hunk_BelowMarks( p + len - 1 ) ) {
		return;
	}
	for ( i = 0; i < ss_numStatic && ss_static[i].p < p; i++ ) {
		continue;
	}
	if ( ( i > 0 && ss_static[i - 1].p + ss_static[i - 1].n > p )
		|| ( i < ss_numStatic && p + len > ss_static[i].p ) ) {
		return;
	}
	for ( j = ss_numStatic; j > i; j-- ) {
		ss_static[j] = ss_static[j - 1];
	}
	ss_static[i].p = p;
	ss_static[i].n = len;
	ss_numStatic++;
}

static void SS_StaticRanges( ssHeader_t *h ) {
	int			k;
	unsigned	hash = 2166136261u;
#ifdef SS_CHECK_STATIC
	size_t		i;
#endif

	ss_numStatic = 0;
	CM_StaticRegions( SS_VisitStatic, NULL );
	VM_StaticRegions( SS_VisitStatic, NULL );
	AAS_StaticRegions( SS_VisitStatic, NULL );
	R_StaticRegions( SS_VisitStatic, NULL );
	h->staticBytes = 0;
	for ( k = 0; k < ss_numStatic; k++ ) {
		h->staticBytes += ss_static[k].n;
		hash = ( hash ^ (unsigned)( ss_static[k].p - h->hunkLowBase ) ) * 16777619u;
		hash = ( hash ^ (unsigned)ss_static[k].n ) * 16777619u;
	}
	h->staticHash = hash;
#ifdef SS_CHECK_STATIC
	hash = 2166136261u;
	for ( k = 0; k < ss_numStatic; k++ ) {
		for ( i = 0; i < ss_static[k].n; i++ ) {
			hash = ( hash ^ ss_static[k].p[i] ) * 16777619u;
		}
	}
	h->staticSum = hash;
#endif
}

/* The marked hunk less the static ranges, written, read or skipped. */
typedef enum { SS_HUNK_WRITE, SS_HUNK_READ, SS_HUNK_SKIP } ssHunkOp_t;

static void SS_HunkPieces( ssStream_t *s, byte *base, int len, ssHunkOp_t op ) {
	byte	*cursor = base, *end = base + len, *stop;
	int		k;

	for ( k = 0; k <= ss_numStatic; k++ ) {
		if ( k < ss_numStatic && ( ss_static[k].p < base || ss_static[k].p >= end ) ) {
			continue;
		}
		stop = k < ss_numStatic ? ss_static[k].p : end;
		if ( op == SS_HUNK_WRITE ) {
			SS_Write( s, cursor, stop - cursor );
		} else if ( op == SS_HUNK_READ ) {
			SS_Read( s, cursor, stop - cursor );
		} else {
			SS_Skip( s, stop - cursor );
		}
		if ( k < ss_numStatic ) {
			cursor = ss_static[k].p + ss_static[k].n;
		}
	}
}

static void SS_Hunk( ssStream_t *s, const ssHeader_t *h, ssHunkOp_t op ) {
	SS_HunkPieces( s, h->hunkLowBase, h->hunkLow, op );
	SS_HunkPieces( s, h->hunkHighBase, h->hunkHigh, op );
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
	SS_StaticRanges( h );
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
	SS_Hunk( s, &h, SS_HUNK_WRITE );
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

static void SS_VisitClear( void *ctx, void *ptr, size_t len, size_t cap ) {
	(void)ctx;
	Com_Memset( ptr, 0, cap > len ? cap : len );
}

/* All that a state holds as it was when the core was loaded, for the next
 * game that is run: the engine has been shut down. */
void SS_Clear( void ) {
	size_t	i;

	for ( i = 0; i < SS_NUM_REGIONS; i++ ) {
		ss_regions[i]( SS_VisitClear, NULL );
	}
	ss_sizeHigh = 0;
}

/* scratch: for the same instance to load, and nothing else; what a load does
 * not look at is then left as it was in the buffer. */
qboolean SS_Save( void *data, size_t size, qboolean scratch ) {
	ssStream_t	s;

	if ( !data || !SS_Ready() ) {
		return qfalse;
	}
	s.data = (byte *)data;
	s.size = size;
	s.pos = 0;
	s.failed = qfalse;
	s.scratch = scratch;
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
		|| h.zones[1] != live.zones[1] || h.staticBytes != live.staticBytes
		|| h.staticHash != live.staticHash || h.total > size ) {
		return qfalse;
	}
	if ( h.staticSum != live.staticSum ) {
		Com_Printf( S_COLOR_RED "SS_Load: hunk data taken as static changed\n" );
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
	SS_Hunk( &s, &live, SS_HUNK_SKIP );
	if ( s.failed || !Z_StateCheck( &s, qfalse ) || !Z_StateCheck( &s, qtrue )
		|| s.failed || s.pos != s.size ) {
		return qfalse;
	}

	s.pos = sizeof( h );
	for ( i = 0; i < SS_NUM_REGIONS; i++ ) {
		ss_regions[i]( SS_VisitLoad, &s );
	}
	SS_Hunk( &s, &live, SS_HUNK_READ );
	Z_StateRestore( &s, qfalse );
	Z_StateRestore( &s, qtrue );
	return !s.failed;
}
