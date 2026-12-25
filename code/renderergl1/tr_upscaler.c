/*
===========================================================================
The frontend's temporal upscaler (DLSS, FSR, XeSS through
RETRO_ENVIRONMENT_GET_HW_RENDER_UPSCALER_INTERFACE), for the backends that
can hand it their frames: Vulkan and Direct3D 12. See tr_hwr.h.

While the frontend asks for frames, everything is drawn at the render size
it wants: the game goes on laying out at its own resolution and the
viewports and scissors are scaled, so nothing is restarted when the size
changes. The perspective views are moved by a sub-pixel jitter, a Halton
(2, 3) sequence as long as the ratio of the sizes asks.

Quake III has a camera, so the motion vectors are where each surface was
seen last frame, through last frame's matrices:
- the world does not move: a full-screen pass takes each pixel's depth
  back through this frame's view and projection and forward through last
  frame's (that covers the sky as well, at the far plane);
- an entity (a player, a projectile, a door, the gun in hand) is matched
  with the one of the frame before drawn with the same model, skin and
  shader, counting those alike in the scene's order, and its opaque draws
  are drawn again over the depth with both matrices. One that has no
  match, or went further than anything goes in a frame, moves with the
  camera only. What moves within it - the frames of a model, the bones of
  a skeleton - is in its vectors where it is drawn from the GPU's memory
  (tr_model_gpu.c), which has it as it stood last frame as well.
The vectors go from where a pixel is to where it was, in half the view's
clip space units; the frontend gets the view's size in render pixels as
their scale. Both frames' matrices are jittered alike, so the jitter
cancels out of them.

This file is part of Quake III Arena source code, under the GNU General
Public License, version 2 or later.
===========================================================================
*/

#include "tr_local.h"

#ifdef HAVE_HWR

#include <libretro.h>

#define UPS_MAX_DRAWS      4096
/* Further than this, in world units, nothing is the same thing a frame
 * later; the camera too (a teleport) */
#define UPS_FARTHEST       256.0f

typedef struct
{
	uint32_t  signature;
	vec3_t    origin;
	vec3_t    axis[3];
	int       frame, oldframe;
	float     backlerp;
} upsEntity_t;

#ifdef WOLF
#define UPS_MAX_SKINS      512
#define UPS_MAX_BONES      4096

/* The bones that a surface of an entity was drawn with */
typedef struct
{
	int         entity;
	const void *surface;
	int         first;            /* of its frame's bones */
} upsSkin_t;
#endif

static struct
{
	const struct retro_hw_render_upscaler_interface *iface;
	struct retro_hw_upscaler_request request;
	qboolean   requested;         /* this frame is drawn for the upscaler */
	qboolean   resetPending;
	unsigned   jitterIndex;
	float      jitter[2];         /* this frame's, render pixels, x right y down */

	/* the main view */
	qboolean   inView;            /* drawing it: its draws are recorded */
	qboolean   haveView;          /* drawn this frame */
	int        viewport[4];       /* GL's, the game's pixels */
	float      view[16];          /* world to eye */
	float      proj[16];          /* unjittered */
	vec3_t     viewOrigin;
	int        time;
	const void *world;

	/* the main view of the frame before */
	qboolean   havePrev;
	int        prevViewport[4];
	float      prevView[16];
	float      prevProj[16];
	vec3_t     prevViewOrigin;
	int        prevTime;
	const void *prevWorld;

	/* entities: this frame's and the one before's, and for each of this
	 * frame's its modelview last frame */
	upsEntity_t entities[2][MAX_REFENTITIES];
	int        numEntities[2];
	int        current;
	float      prevModelview[MAX_REFENTITIES][16];
	int        matches[MAX_REFENTITIES];   /* the one before's it is, or -1 */

	/* the model from the GPU's memory that is being drawn */
	qboolean   posed;
	hwr_motion_draw_t pose;
#ifdef WOLF
	upsSkin_t  skins[2][UPS_MAX_SKINS];
	int        numSkins[2];
	float      bones[2][UPS_MAX_BONES][12];
	int        numBones[2];
#endif

	hwr_motion_draw_t draws[UPS_MAX_DRAWS];
	hwr_motion_t motion;
	struct retro_hw_upscaler_inputs inputs;
	float      frameTimeMs;
} ups;

/* out = a * b, column-major */
static void UPS_MatMul( const float *a, const float *b, float *out )
{
	int r, c;

	for ( c = 0; c < 4; c++ )
		for ( r = 0; r < 4; r++ )
			out[c * 4 + r] = a[0 * 4 + r] * b[c * 4 + 0] + a[1 * 4 + r] * b[c * 4 + 1] +
				a[2 * 4 + r] * b[c * 4 + 2] + a[3 * 4 + r] * b[c * 4 + 3];
}

/* An entity's model matrix, as R_RotateForEntity makes it */
static void UPS_ModelMatrix( const vec3_t origin, vec3_t axis[3], float *m )
{
	m[0] = axis[0][0]; m[4] = axis[1][0]; m[8]  = axis[2][0]; m[12] = origin[0];
	m[1] = axis[0][1]; m[5] = axis[1][1]; m[9]  = axis[2][1]; m[13] = origin[1];
	m[2] = axis[0][2]; m[6] = axis[1][2]; m[10] = axis[2][2]; m[14] = origin[2];
	m[3] = 0.0f;       m[7] = 0.0f;       m[11] = 0.0f;       m[15] = 1.0f;
}

/*
===============================================================================
the frontend
===============================================================================
*/

void UPS_SetInterface( const struct retro_hw_render_upscaler_interface *iface )
{
	ups.iface     = iface;
	ups.requested = qfalse;
	UPS_Reset();
}

void UPS_Reset( void )
{
	ups.resetPending = qtrue;
	ups.jitterIndex  = 0;
	ups.havePrev     = qfalse;
	ups.numEntities[0] = ups.numEntities[1] = 0;
#ifdef WOLF
	ups.numSkins[0] = ups.numSkins[1] = 0;
#endif
}

qboolean UPS_Active( void )
{
	return ups.requested;
}

/* Halton (2, 3), over the phase the ratio of the sizes asks for: at least
 * 8 frames, about 8 times the number of output pixels to a render pixel */
static float UPS_Halton( unsigned index, unsigned base )
{
	float r = 0.0f, f = 1.0f;

	for ( index++; index > 0; index /= base )
	{
		f /= (float)base;
		r += f * (float)( index % base );
	}
	return r;
}

static unsigned UPS_JitterPhase( void )
{
	float ratio;
	unsigned phase;

	if ( hwr.renderWidth <= 0 )
		return 8;
	ratio = (float)ups.request.output_width / (float)hwr.renderWidth;
	phase = (unsigned)ceil( 8.0f * ratio * ratio );
	return phase < 8 ? 8 : phase > 64 ? 64 : phase;
}

void UPS_BeginFrame( void )
{
	struct retro_hw_upscaler_request req;
	qboolean wanted = qfalse;
	int w = hwr.width, h = hwr.height;

	if ( ups.iface && hwr_backend && hwr_backend->clipCorrection && hwr_backend->UpscalerReady )
	{
		memset( &req, 0, sizeof( req ) );
		wanted = ups.iface->get_request( ups.iface->handle, &req ) ? qtrue : qfalse;
	}
	/* what the backend needs for it, made the first time */
	if ( wanted && !hwr_backend->UpscalerReady() )
		wanted = qfalse;
	if ( wanted )
	{
		/* the size it wants, within what it takes, and no larger than the
		 * frame the backend has: the game's resolution */
		w = (int)req.render_width;
		h = (int)req.render_height;
		if ( req.max_render_width && w > (int)req.max_render_width )
			w = (int)req.max_render_width;
		if ( req.max_render_height && h > (int)req.max_render_height )
			h = (int)req.max_render_height;
		if ( w > hwr.width )
			w = hwr.width;
		if ( h > hwr.height )
			h = hwr.height;
		if ( w <= 0 || h <= 0 || w < (int)req.min_render_width || h < (int)req.min_render_height )
		{
			wanted = qfalse;
			w = hwr.width;
			h = hwr.height;
		}
	}
	if ( wanted != ups.requested || w != hwr.renderWidth || h != hwr.renderHeight )
	{
		UPS_Reset();
		hwr.dirty |= HWR_DIRTY_VIEWPORT | HWR_DIRTY_SCISSOR | HWR_DIRTY_MVP;
	}
	ups.requested = wanted;
	if ( wanted )
		ups.request = req;
	hwr.renderWidth    = w;
	hwr.renderHeight   = h;
	hwr.renderScale[0] = (float)w / (float)hwr.width;
	hwr.renderScale[1] = (float)h / (float)hwr.height;
	/* textures keep the detail of the output size */
	hwr.lodBias = wanted ? req.mip_bias : 0.0f;

	if ( wanted )
	{
		unsigned i = ups.jitterIndex % UPS_JitterPhase();
		ups.jitter[0] = UPS_Halton( i, 2 ) - 0.5f;
		ups.jitter[1] = UPS_Halton( i, 3 ) - 0.5f;
	}
	else
		ups.jitter[0] = ups.jitter[1] = 0.0f;

	ups.haveView = qfalse;
	ups.inView   = qfalse;
	ups.motion.numDraws = 0;
}

/* The jitter in the clip space of a GL projection drawn into the current
 * viewport: x' = x + kx w, y' = y + ky w (y up in GL's) */
static void UPS_JitterMatrix( float *proj, int viewportWidth, int viewportHeight )
{
	float kx, ky;
	int c;

	if ( viewportWidth <= 0 || viewportHeight <= 0 )
		return;
	kx =  2.0f * ups.jitter[0] / ( (float)viewportWidth * hwr.renderScale[0] );
	ky = -2.0f * ups.jitter[1] / ( (float)viewportHeight * hwr.renderScale[1] );
	for ( c = 0; c < 4; c++ )
	{
		proj[c * 4 + 0] += kx * proj[c * 4 + 3];
		proj[c * 4 + 1] += ky * proj[c * 4 + 3];
	}
}

void UPS_ApplyJitter( float *proj )
{
	/* perspective views only: 2D stays where it is */
	if ( !ups.requested || proj[11] == 0.0f )
		return;
	UPS_JitterMatrix( proj, hwr.viewport[2], hwr.viewport[3] );
}

/*
===============================================================================
the main view
===============================================================================
*/

static uint32_t UPS_Signature( const refEntity_t *e )
{
	uint32_t h = 2166136261u;
	uint32_t words[6];
	int i;

	words[0] = (uint32_t)e->reType;
	words[1] = (uint32_t)e->hModel;
	words[2] = (uint32_t)e->customShader;
	words[3] = (uint32_t)e->customSkin;
	words[4] = (uint32_t)( e->renderfx & ( RF_FIRST_PERSON | RF_THIRD_PERSON | RF_DEPTHHACK ) );
	words[5] = 0;
	for ( i = 0; i < 6; i++ )
	{
		h ^= words[i];
		h *= 16777619u;
	}
	return h;
}

/* Last frame's modelview of each of this frame's entities: of the one it
 * matches, else its own now under last frame's view */
static void UPS_MatchEntities( qboolean reset )
{
	upsEntity_t *now  = ups.entities[ups.current];
	upsEntity_t *then = ups.entities[ups.current ^ 1];
	int numThen = reset ? 0 : ups.numEntities[ups.current ^ 1];
	int num = backEnd.refdef.num_entities;
	int i, j;

	if ( num > MAX_REFENTITIES )
		num = MAX_REFENTITIES;
	for ( i = 0; i < num; i++ )
	{
		const refEntity_t *e = &backEnd.refdef.entities[i].e;
		const upsEntity_t *match = NULL;
		int ordinal = 0;
		float model[16];

		now[i].signature = UPS_Signature( e );
		VectorCopy( e->origin, now[i].origin );
		VectorCopy( e->axis[0], now[i].axis[0] );
		VectorCopy( e->axis[1], now[i].axis[1] );
		VectorCopy( e->axis[2], now[i].axis[2] );
		now[i].frame    = e->frame;
		now[i].oldframe = e->oldframe;
		now[i].backlerp = e->backlerp;
		/* the how-manyth of its kind this is... */
		for ( j = 0; j < i; j++ )
			if ( now[j].signature == now[i].signature )
				ordinal++;
		/* ...is matched with the how-manyth of its kind last frame */
		for ( j = 0; j < numThen && !match; j++ )
			if ( then[j].signature == now[i].signature && ordinal-- == 0 )
				match = &then[j];
		if ( match && Distance( match->origin, now[i].origin ) > UPS_FARTHEST )
			match = NULL;
		ups.matches[i] = match ? (int)( match - then ) : -1;
		if ( match )
			UPS_ModelMatrix( match->origin, (vec3_t *)match->axis, model );
		else
			UPS_ModelMatrix( now[i].origin, now[i].axis, model );
		UPS_MatMul( ups.prevView, model, ups.prevModelview[i] );
	}
	ups.numEntities[ups.current] = num;
#ifdef WOLF
	ups.numSkins[ups.current] = ups.numBones[ups.current] = 0;
#endif
}

void UPS_BeginView( void )
{
	const viewParms_t *vp = &backEnd.viewParms;
	qboolean reset;

	if ( !ups.requested || ( backEnd.refdef.rdflags & RDF_NOWORLDMODEL ) ||
		vp->isPortal || vp->isMirror )
		return;
#ifdef WOLF
	/* (the sky that is another place is drawn before the main view, from a
	 * camera of its own; the main view has nothing at its depth there, and so
	 * it turns with the camera as a sky does) */
	if ( backEnd.refdef.rdflags & RDF_SKYBOXPORTAL )
		return;
#endif

	memcpy( ups.view, vp->world.modelMatrix, sizeof( ups.view ) );
	memcpy( ups.proj, vp->projectionMatrix, sizeof( ups.proj ) );
	ups.viewport[0] = vp->viewportX;
	ups.viewport[1] = vp->viewportY;
	ups.viewport[2] = vp->viewportWidth;
	ups.viewport[3] = vp->viewportHeight;
	VectorCopy( vp->or.origin, ups.viewOrigin );
	ups.time  = backEnd.refdef.time;
	ups.world = tr.world;

	reset = ups.resetPending || !ups.havePrev || ups.prevWorld != ups.world ||
		memcmp( ups.prevViewport, ups.viewport, sizeof( ups.viewport ) ) ||
		Distance( ups.prevViewOrigin, ups.viewOrigin ) > UPS_FARTHEST;
	if ( reset )
	{
		/* nothing of before: last frame is this one */
		memcpy( ups.prevView, ups.view, sizeof( ups.view ) );
		memcpy( ups.prevProj, ups.proj, sizeof( ups.proj ) );
		ups.resetPending = qtrue;
	}
	ups.frameTimeMs = 0.0f;
	if ( !reset && ups.time > ups.prevTime && ups.time - ups.prevTime < 1000 )
		ups.frameTimeMs = (float)( ups.time - ups.prevTime );
	UPS_MatchEntities( reset );

	ups.motion.numDraws = 0;
	ups.inView   = qtrue;
	ups.haveView = qtrue;
}

void UPS_EndView( void )
{
	ups.inView = qfalse;
	ups.posed  = qfalse;
}

/* A matrix of GL's clip space, jittered as the main view is, in the API's */
static void UPS_ApiClip( const float *proj, const float *modelview, float *out )
{
	float p[16], api[16];

	memcpy( p, proj, sizeof( p ) );
	UPS_JitterMatrix( p, ups.viewport[2], ups.viewport[3] );
	UPS_MatMul( hwr_backend->clipCorrection, p, api );
	UPS_MatMul( api, modelview, out );
}

/* Which of this frame's entities is drawn, or -1 */
static int UPS_CurrentEntity( void )
{
	int entity;

	if ( !ups.inView || !backEnd.currentEntity || backEnd.currentEntity == &tr.worldEntity )
		return -1;
	entity = (int)( backEnd.currentEntity - backEnd.refdef.entities );
	return entity >= 0 && entity < ups.numEntities[ups.current] ? entity : -1;
}

void UPS_ModelPose( int framesAt, int frameSize, float scale )
{
	const int entity = UPS_CurrentEntity();
	const upsEntity_t *now, *then;
	float *lerps, back;

	ups.posed = qfalse;
	if ( entity < 0 )
		return;
	lerps = (float *)HWR_RingVertexes( 16, 16, &ups.pose.lerpsOffset );
	if ( !lerps )
		return;
	now  = &ups.entities[ups.current][entity];
	then = ups.matches[entity] >= 0 ? &ups.entities[ups.current ^ 1][ups.matches[entity]] : now;
	/* as RB_SurfaceMesh and RB_DrawModelGpu have it */
	back = now->oldframe == now->frame ? 0.0f : now->backlerp;
	lerps[0] = scale * ( 1.0f - back );
	lerps[1] = scale * back;
	back = then->oldframe == then->frame ? 0.0f : then->backlerp;
	lerps[2] = scale * ( 1.0f - back );
	lerps[3] = scale * back;
	ups.pose.olderOffset     = (size_t)( framesAt + now->oldframe * frameSize );
	ups.pose.thenOffset      = (size_t)( framesAt + then->frame * frameSize );
	ups.pose.thenOlderOffset = (size_t)( framesAt + then->oldframe * frameSize );
	ups.posed = qtrue;
}

#ifdef WOLF
void UPS_ModelBones( const void *surface, const float *bones, int numBones )
{
	const int entity = UPS_CurrentEntity();
	const int last = ups.current ^ 1;
	int i;

	ups.posed = qfalse;
	if ( entity < 0 )
		return;
	ups.pose.bonesOffset = ups.pose.thenBonesOffset = hwr.bonesOffset;
	ups.posed = qtrue;

	/* for the next frame */
	if ( ups.numSkins[ups.current] < UPS_MAX_SKINS && ups.numBones[ups.current] + numBones <= UPS_MAX_BONES )
	{
		upsSkin_t *skin = &ups.skins[ups.current][ups.numSkins[ups.current]++];

		skin->entity  = entity;
		skin->surface = surface;
		skin->first   = ups.numBones[ups.current];
		memcpy( ups.bones[ups.current][skin->first], bones, (size_t)numBones * 48 );
		ups.numBones[ups.current] += numBones;
	}

	/* and as it stood in the last, if it was seen then */
	if ( ups.matches[entity] < 0 )
		return;
	for ( i = 0; i < ups.numSkins[last]; i++ )
		if ( ups.skins[last][i].entity == ups.matches[entity] && ups.skins[last][i].surface == surface )
		{
			size_t offset;
			byte *dst = HWR_RingVertexes( HWR_BONES_SIZE, 256, &offset );

			if ( dst )
			{
				memcpy( dst, ups.bones[last][ups.skins[last][i].first], (size_t)numBones * 48 );
				ups.pose.thenBonesOffset = offset;
			}
			return;
		}
}
#endif

void UPS_RecordDraw( size_t indexOffset, int numIndexes )
{
	hwr_motion_draw_t *d;
	int entity;

	entity = UPS_CurrentEntity();
	if ( entity < 0 )
		return;
	/* what leaves its depth: the surfaces the vectors are of */
	if ( !( hwr.stateBits & GLS_DEPTHMASK_TRUE ) || ( hwr.stateBits & GLS_DEPTHTEST_DISABLE ) )
		return;
	if ( ups.motion.numDraws >= UPS_MAX_DRAWS || hwr.src[0] < 0 ||
		( ( hwr.layout & HWR_LAYOUT_MODEL ) && !ups.posed ) )
		return;

	d = &ups.draws[ups.motion.numDraws++];
	if ( hwr.layout & HWR_LAYOUT_MODEL )
	{
		*d = ups.pose;
		d->kind = ( hwr.layout & HWR_LAYOUT_BONES ) ? HWR_MOTION_BONES : HWR_MOTION_MODEL;
	}
	else
		d->kind = HWR_LAYOUT_BASE( hwr.layout ) == HWR_LAYOUT_STREAM ? HWR_MOTION_STREAM : HWR_MOTION_WORLD;
	d->indexOffset   = indexOffset;
	d->numIndexes    = numIndexes;
	d->posSrc        = hwr.src[0];
	d->posOffset     = hwr.offset[0];
	d->cull          = hwr.cull;
	d->polygonOffset = hwr.polygonOffset;
	d->offsetFactor  = hwr.offsetFactor;
	d->offsetUnits   = hwr.offsetUnits;
	d->depthRange[0] = hwr.depthRange[0];
	d->depthRange[1] = hwr.depthRange[1];
	/* where the colour pass put it, exactly, so that the depth it left is
	 * found again... */
	HWR_ComputeMvp( hwr_backend->clipCorrection, d->mvp );
	/* ...and where it was */
	UPS_ApiClip( ups.prevProj, ups.prevModelview[entity], d->prevMvp );
}

/*
===============================================================================
the frame's inputs
===============================================================================
*/

static qboolean UPS_Invert( const float *m, float *out )
{
	float inv[16], det;
	int i;

	inv[0]  =  m[5]*m[10]*m[15] - m[5]*m[11]*m[14] - m[9]*m[6]*m[15] + m[9]*m[7]*m[14] + m[13]*m[6]*m[11] - m[13]*m[7]*m[10];
	inv[4]  = -m[4]*m[10]*m[15] + m[4]*m[11]*m[14] + m[8]*m[6]*m[15] - m[8]*m[7]*m[14] - m[12]*m[6]*m[11] + m[12]*m[7]*m[10];
	inv[8]  =  m[4]*m[9]*m[15]  - m[4]*m[11]*m[13] - m[8]*m[5]*m[15] + m[8]*m[7]*m[13] + m[12]*m[5]*m[11] - m[12]*m[7]*m[9];
	inv[12] = -m[4]*m[9]*m[14]  + m[4]*m[10]*m[13] + m[8]*m[5]*m[14] - m[8]*m[6]*m[13] - m[12]*m[5]*m[10] + m[12]*m[6]*m[9];
	inv[1]  = -m[1]*m[10]*m[15] + m[1]*m[11]*m[14] + m[9]*m[2]*m[15] - m[9]*m[3]*m[14] - m[13]*m[2]*m[11] + m[13]*m[3]*m[10];
	inv[5]  =  m[0]*m[10]*m[15] - m[0]*m[11]*m[14] - m[8]*m[2]*m[15] + m[8]*m[3]*m[14] + m[12]*m[2]*m[11] - m[12]*m[3]*m[10];
	inv[9]  = -m[0]*m[9]*m[15]  + m[0]*m[11]*m[13] + m[8]*m[1]*m[15] - m[8]*m[3]*m[13] - m[12]*m[1]*m[11] + m[12]*m[3]*m[9];
	inv[13] =  m[0]*m[9]*m[14]  - m[0]*m[10]*m[13] - m[8]*m[1]*m[14] + m[8]*m[2]*m[13] + m[12]*m[1]*m[10] - m[12]*m[2]*m[9];
	inv[2]  =  m[1]*m[6]*m[15]  - m[1]*m[7]*m[14]  - m[5]*m[2]*m[15] + m[5]*m[3]*m[14] + m[13]*m[2]*m[7]  - m[13]*m[3]*m[6];
	inv[6]  = -m[0]*m[6]*m[15]  + m[0]*m[7]*m[14]  + m[4]*m[2]*m[15] - m[4]*m[3]*m[14] - m[12]*m[2]*m[7]  + m[12]*m[3]*m[6];
	inv[10] =  m[0]*m[5]*m[15]  - m[0]*m[7]*m[13]  - m[4]*m[1]*m[15] + m[4]*m[3]*m[13] + m[12]*m[1]*m[7]  - m[12]*m[3]*m[5];
	inv[14] = -m[0]*m[5]*m[14]  + m[0]*m[6]*m[13]  + m[4]*m[1]*m[14] - m[4]*m[2]*m[13] - m[12]*m[1]*m[6]  + m[12]*m[2]*m[5];
	inv[3]  = -m[1]*m[6]*m[11]  + m[1]*m[7]*m[10]  + m[5]*m[2]*m[11] - m[5]*m[3]*m[10] - m[9]*m[2]*m[7]   + m[9]*m[3]*m[6];
	inv[7]  =  m[0]*m[6]*m[11]  - m[0]*m[7]*m[10]  - m[4]*m[2]*m[11] + m[4]*m[3]*m[10] + m[8]*m[2]*m[7]   - m[8]*m[3]*m[6];
	inv[11] = -m[0]*m[5]*m[11]  + m[0]*m[7]*m[9]   + m[4]*m[1]*m[11] - m[4]*m[3]*m[9]  - m[8]*m[1]*m[7]   + m[8]*m[3]*m[5];
	inv[15] =  m[0]*m[5]*m[10]  - m[0]*m[6]*m[9]   - m[4]*m[1]*m[10] + m[4]*m[2]*m[9]  + m[8]*m[1]*m[6]   - m[8]*m[2]*m[5];

	det = m[0] * inv[0] + m[1] * inv[4] + m[2] * inv[8] + m[3] * inv[12];
	if ( det == 0.0f )
		return qfalse;
	det = 1.0f / det;
	for ( i = 0; i < 16; i++ )
		out[i] = inv[i] * det;
	return qtrue;
}

const hwr_motion_t *UPS_Motion( void )
{
	hwr_motion_t *m = &ups.motion;

	if ( !ups.requested )
		return NULL;
	m->view  = ups.haveView;
	m->draws = ups.draws;
	if ( ups.haveView )
	{
		float now[16], then[16], inv[16];

		/* the view, top-down in render pixels, as HWR_TopDownViewport put it */
		m->viewport[0] = (float)ups.viewport[0] * hwr.renderScale[0];
		m->viewport[1] = (float)( hwr.height - ( ups.viewport[1] + ups.viewport[3] ) ) * hwr.renderScale[1];
		m->viewport[2] = (float)ups.viewport[2] * hwr.renderScale[0];
		m->viewport[3] = (float)ups.viewport[3] * hwr.renderScale[1];
		UPS_ApiClip( ups.proj, ups.view, now );
		UPS_ApiClip( ups.prevProj, ups.prevView, then );
		if ( !UPS_Invert( now, inv ) )
			m->view = qfalse;
		else
			UPS_MatMul( then, inv, m->reproject );
	}
	if ( !m->view )
		m->numDraws = 0;
	return m;
}

void UPS_Submit( const struct retro_hw_upscaler_image *motionVectors,
	const struct retro_hw_upscaler_image *depth )
{
	struct retro_hw_upscaler_inputs *in = &ups.inputs;

	if ( !ups.iface || !ups.requested )
		return;
	memset( in, 0, sizeof( *in ) );
	in->flags          = ups.resetPending ? RETRO_HW_UPSCALER_RESET : 0;
	in->motion_vectors = *motionVectors;
	in->depth          = *depth;
	in->jitter_x       = ups.jitter[0];
	in->jitter_y       = ups.jitter[1];
	/* the vectors are in halves of the view's clip space */
	in->mv_scale_x     = ups.haveView ? ups.motion.viewport[2] : 1.0f;
	in->mv_scale_y     = ups.haveView ? ups.motion.viewport[3] * hwr_backend->motionYSign : 1.0f;
	in->pre_exposure   = 1.0f;
	in->exposure_scale = 1.0f;
	in->frame_time_ms  = ups.frameTimeMs;
	ups.iface->set_inputs( ups.iface->handle, in );

	/* this frame is the next one's frame before */
	if ( ups.haveView )
	{
		memcpy( ups.prevView, ups.view, sizeof( ups.view ) );
		memcpy( ups.prevProj, ups.proj, sizeof( ups.proj ) );
		memcpy( ups.prevViewport, ups.viewport, sizeof( ups.viewport ) );
		VectorCopy( ups.viewOrigin, ups.prevViewOrigin );
		ups.prevTime  = ups.time;
		ups.prevWorld = ups.world;
		ups.havePrev  = qtrue;
		ups.current  ^= 1;
		ups.resetPending = qfalse;
	}
	ups.jitterIndex++;
}

#endif /* HAVE_HWR */
