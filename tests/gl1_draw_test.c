/* Regression tests for renderergl1 vertex submission and cinematic uploads,
 * run against the real renderer objects with a mock GL.
 *
 * - Batches must draw straight from tess: at every tess draw the vertex,
 *   colour and texcoord pointers point into tess, and each emitted vertex
 *   is tess at tess.indexes[k]. Dlight draws are an ordered subset of the
 *   batch's triangles.
 * - RE_UploadCinematic respecifies the texture only on a size change,
 *   updates it in place only for a new frame, and does nothing otherwise.
 * - A batch's indexes, and a multi-pass batch's positions, go into a buffer
 *   object at most once, however many draws the batch makes; every draw
 *   still reads exactly the batch, and client-memory draws find no index
 *   buffer bound.
 * - World surfaces of a static shader draw from tr.worldVbo: they add only
 *   offset indexes, no vertexes, and the draw uses the VBO's attributes.
 *   Dlit surfaces fall back to copying, flushing a VBO batch first.
 * - No glFinish is issued by any of these paths. */

#include "tr_local.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>

static int failures;

#define CHECK(cond, ...) do { if (!(cond)) { failures++; printf("FAIL: " __VA_ARGS__); printf("\n"); } } while (0)

typedef struct { GLint size; GLenum type; GLsizei stride; const unsigned char *p; int on; } array_t;

static array_t vtx_arr, col_arr, tc_arr;
static GLuint bound_tex;
static int n_finish, n_teximage, n_texsubimage;

/* What the current test expects each emitted vertex to be. */
static const unsigned char *exp_color;	/* 4 bytes per vertex, or NULL */
static const void *exp_tc[2];		/* allowed texcoord arrays */
static GLsizei exp_tc_stride;		/* their stride in bytes */
static int dlight_mode;
static int tri_cursor;			/* next tess triangle a dlight draw may match */
static int n_draws;
static GLuint bound_buffer, bound_element_buffer;
/* Buffer objects the renderer fills: id 5 is tr.worldVbo, which has no
 * store here; the stream buffers get ids from 6 on. */
#define MOCK_BUFFERS 8
static struct { unsigned char *store; size_t size; int uploads; } mock_buf[MOCK_BUFFERS];
static GLuint next_buffer_id = 6;
static int vbo_expect, vbo_draws, vbo_draw_indexes;

static void APIENTRY m_noop(void) {}
/* a pointer into the buffer bound to target, as the GL would read it */
static const unsigned char *in_buffer(GLuint id, const void *p)
{
	if (id && id < MOCK_BUFFERS && mock_buf[id].store)
		return mock_buf[id].store + (size_t)p;
	return p;
}
static void APIENTRY m_vp(GLint s, GLenum t, GLsizei st, const void *p) { vtx_arr.size = s; vtx_arr.type = t; vtx_arr.stride = st; vtx_arr.p = in_buffer(bound_buffer, p); }
static void APIENTRY m_cp(GLint s, GLenum t, GLsizei st, const void *p) { col_arr.size = s; col_arr.type = t; col_arr.stride = st; col_arr.p = p; }
static void APIENTRY m_tp(GLint s, GLenum t, GLsizei st, const void *p) { tc_arr.size = s; tc_arr.type = t; tc_arr.stride = st; tc_arr.p = p; }
static void APIENTRY m_enable_cs(GLenum a)
{
	if (a == GL_COLOR_ARRAY) col_arr.on = 1;
	if (a == GL_TEXTURE_COORD_ARRAY) tc_arr.on = 1;
}
static void APIENTRY m_disable_cs(GLenum a)
{
	if (a == GL_COLOR_ARRAY) col_arr.on = 0;
	if (a == GL_TEXTURE_COORD_ARRAY) tc_arr.on = 0;
}
static void APIENTRY m_bind(GLenum t, GLuint id) { (void)t; bound_tex = id; }
static void APIENTRY m_finish(void) { n_finish++; }
static void APIENTRY m_teximage(GLenum t, GLint l, GLint i, GLsizei w, GLsizei h, GLint b, GLenum f, GLenum ty, const GLvoid *p)
{
	(void)t; (void)l; (void)i; (void)w; (void)h; (void)b; (void)f; (void)ty; (void)p;
	n_teximage++;
}
static void APIENTRY m_texsubimage(GLenum t, GLint l, GLint x, GLint y, GLsizei w, GLsizei h, GLenum f, GLenum ty, const GLvoid *p)
{
	(void)t; (void)l; (void)x; (void)y; (void)w; (void)h; (void)f; (void)ty; (void)p;
	n_texsubimage++;
}

static const float *xyz_at(unsigned v)
{
	size_t st = vtx_arr.stride ? (size_t)vtx_arr.stride : (size_t)vtx_arr.size * sizeof(float);
	return (const float *)(vtx_arr.p + v * st);
}

static void APIENTRY m_bind_buffer(GLenum target, GLuint id)
{
	if (target == GL_ARRAY_BUFFER) bound_buffer = id;
	if (target == GL_ELEMENT_ARRAY_BUFFER) bound_element_buffer = id;
}
static void APIENTRY m_gen_buffers(GLsizei n, GLuint *ids)
{
	while (n--) {
		CHECK(next_buffer_id < MOCK_BUFFERS, "too many buffer objects");
		ids[n] = next_buffer_id < MOCK_BUFFERS ? next_buffer_id++ : 5;
	}
}
static GLuint bound_to(GLenum target) { return target == GL_ELEMENT_ARRAY_BUFFER ? bound_element_buffer : bound_buffer; }
static void APIENTRY m_buffer_data(GLenum target, ptrdiff_t size, const void *data, GLenum usage)
{
	GLuint id = bound_to(target);

	(void)usage;
	if (id < 6 || id >= MOCK_BUFFERS)
		return;	/* tr.worldVbo */
	free(mock_buf[id].store);
	mock_buf[id].store = malloc((size_t)size);
	mock_buf[id].size = (size_t)size;
	if (data)
		memcpy(mock_buf[id].store, data, (size_t)size);
}
static void APIENTRY m_buffer_sub_data(GLenum target, ptrdiff_t ofs, ptrdiff_t size, const void *data)
{
	GLuint id = bound_to(target);

	CHECK(id >= 6 && id < MOCK_BUFFERS && mock_buf[id].store, "BufferSubData with no stream buffer bound");
	if (id < 6 || id >= MOCK_BUFFERS || !mock_buf[id].store)
		return;
	CHECK(ofs >= 0 && (size_t)(ofs + size) <= mock_buf[id].size, "BufferSubData past the store");
	memcpy(mock_buf[id].store + ofs, data, (size_t)size);
	mock_buf[id].uploads++;
}
static int stream_uploads(GLuint id) { return id && id < MOCK_BUFFERS ? mock_buf[id].uploads : 0; }

static void APIENTRY m_draw_elements(GLenum mode, GLsizei n, GLenum type, const void *ix)
{
	const GLuint *idx;
	GLsizei k;

	if (dlight_mode)
		CHECK(bound_element_buffer == 0, "client-memory indexes with an index buffer bound");
	ix = in_buffer(bound_element_buffer, ix);
	idx = ix;

	if (vbo_expect) {
		vbo_draws++;
		vbo_draw_indexes = n;
		CHECK(bound_buffer == tr.worldVbo, "VBO draw without tr.worldVbo bound");
		CHECK(vtx_arr.p == (const void *)offsetof(worldVert_t, xyz) && vtx_arr.stride == sizeof(worldVert_t),
			"VBO draw does not read positions from the VBO");
		CHECK(!tc_arr.on || (tc_arr.stride == sizeof(worldVert_t) &&
			(tc_arr.p == (const void *)offsetof(worldVert_t, st) || tc_arr.p == (const void *)offsetof(worldVert_t, lightmap))),
			"VBO draw does not read texcoords from the VBO");
		CHECK(n == tess.numIndexes && !memcmp(ix, tess.indexes, n * sizeof(GLuint)), "VBO draw indexes are not the batch");
		return;
	}
	CHECK(bound_buffer == 0, "CPU draw with a VBO still bound");

	n_draws++;
	CHECK(mode == GL_TRIANGLES, "tess draw mode %#x", mode);
	CHECK(type == GL_UNSIGNED_INT, "index type %#x", type);
	CHECK(vtx_arr.stride == 16, "vertex array stride %d", (int)vtx_arr.stride);
	if (tc_arr.on && !dlight_mode && exp_tc[0])
		CHECK((tc_arr.p == exp_tc[0] || tc_arr.p == exp_tc[1]) && tc_arr.stride == exp_tc_stride,
			"texcoord array is not the stage's tess array (copied?)");

	if (dlight_mode) {
		/* Each triangle must be a tess triangle, in order. */
		for (k = 0; k + 2 < n; k += 3) {
			while (tri_cursor < tess.numIndexes &&
			       memcmp(&tess.indexes[tri_cursor], &idx[k], 3 * sizeof(GLuint)))
				tri_cursor += 3;
			CHECK(tri_cursor < tess.numIndexes, "dlight triangle %d not a tess triangle in order", (int)k / 3);
			tri_cursor += 3;
		}
		return;
	}

	CHECK(n == tess.numIndexes, "draw count %d, batch has %d", (int)n, tess.numIndexes);
	if (col_arr.on && exp_color)
		CHECK(col_arr.p == exp_color && col_arr.stride == 0, "colour array is not the stage's tess array (copied?)");
	CHECK(!memcmp(ix, tess.indexes, n * sizeof(GLuint)), "indexes are not the batch's");
	for (k = 0; k < n && k < tess.numIndexes; k++) {
		if (memcmp(xyz_at(idx[k]), tess.xyz[tess.indexes[k]], 3 * sizeof(float))) {
			CHECK(0, "vertex %d position mismatch", (int)k);
			return;
		}
	}
}

static void APIENTRY m_draw_arrays(GLenum mode, GLint first, GLsizei n) { (void)mode; (void)first; (void)n; }

static long m_ftol(float f) { return (long)f; }
static void QDECL m_error(int level, const char *fmt, ...)
{
	va_list ap;
	(void)level;
	failures++;
	printf("FAIL: engine error: ");
	va_start(ap, fmt);
	vprintf(fmt, ap);
	va_end(ap);
	printf("\n");
	exit(1);
}

static void QDECL m_printf(int level, const char *fmt, ...)
{
	va_list ap;
	(void)level;
	printf("engine: ");
	va_start(ap, fmt);
	vprintf(fmt, ap);
	va_end(ap);
}

static cvar_t zero_cvar;
static image_t img0, img1, img_misc;
static shader_t sh;
static shaderStage_t stage;
static dlight_t dlights[1];
static unsigned seed = 12345;

static unsigned rnd(void) { seed = seed * 1103515245u + 12345u; return seed >> 8; }
static float rf(void) { return (rnd() % 20001) / 100.0f - 100.0f; }

static void fill_tess(int nv, int ni)
{
	int i;

	tess.numVertexes = nv;
	tess.numIndexes = ni;
	for (i = 0; i < nv; i++) {
		tess.xyz[i][0] = rf(); tess.xyz[i][1] = rf(); tess.xyz[i][2] = rf(); tess.xyz[i][3] = 0;
		tess.normal[i][0] = rf() / 100; tess.normal[i][1] = rf() / 100; tess.normal[i][2] = rf() / 100;
		tess.texCoords[i][0][0] = rf(); tess.texCoords[i][0][1] = rf();
		tess.texCoords[i][1][0] = rf(); tess.texCoords[i][1][1] = rf();
		tess.vertexColors[i][0] = rnd(); tess.vertexColors[i][1] = rnd();
		tess.vertexColors[i][2] = rnd(); tess.vertexColors[i][3] = rnd();
	}
	for (i = 0; i < ni; i++)
		tess.indexes[i] = rnd() % nv;
}

static void setup_shader(int multitexture, int dlight)
{
	memset(&sh, 0, sizeof(sh));
	memset(&stage, 0, sizeof(stage));
	stage.active = qtrue;
	stage.bundle[0].image[0] = &img0;
	stage.bundle[0].numImageAnimations = 1;
	stage.bundle[0].tcGen = TCGEN_TEXTURE;
	if (multitexture) {
		stage.bundle[1].image[0] = &img1;
		stage.bundle[1].numImageAnimations = 1;
		stage.bundle[1].tcGen = TCGEN_LIGHTMAP;
	}
	stage.rgbGen = CGEN_EXACT_VERTEX;
	stage.alphaGen = AGEN_SKIP;
	stage.stateBits = GLS_DEFAULT;
	sh.stages[0] = &stage;
	sh.numUnfoggedPasses = 1;
	sh.sort = SS_OPAQUE;
	tess.shader = &sh;
	tess.xstages = sh.stages;
	tess.fogNum = 0;
	tess.dlightBits = dlight;
	backEnd.refdef.dlights = dlights;
	backEnd.refdef.num_dlights = dlight ? 1 : 0;
	VectorSet(dlights[0].transformed, 1, 2, 3);
	dlights[0].radius = 150;
	VectorSet(dlights[0].color, 0.5f, 0.25f, 1);
	backEnd.currentEntity = &tr.worldEntity;
}

/* Dlight draws come after the stage draws; count stage draws to tell them apart. */
static int stage_draws;
static void APIENTRY m_draw_elements_dl(GLenum mode, GLsizei n, GLenum type, const void *ix)
{
	if (stage_draws > 0) {
		stage_draws--;
		m_draw_elements(mode, n, type, ix);
		return;
	}
	dlight_mode = 1;
	m_draw_elements(mode, n, type, ix);
	dlight_mode = 0;
}

static void run_iterator(const char *name, void (*fn)(void), int multitexture, int dlight,
	int nv, int ni, int passes)
{
	int k, before = failures;

	for (k = 0; k < 16; k++) {
		int index_uploads, xyz_uploads;

		/* a new batch, as the renderer starts one */
		setup_shader(multitexture, dlight);
		RB_BeginSurface(&sh, 0);
		fill_tess(nv, ni);
		setup_shader(multitexture, dlight);
		memset(&col_arr, 0, sizeof(col_arr));
		memset(&tc_arr, 0, sizeof(tc_arr));
		tri_cursor = 0;
		stage_draws = passes;
		n_draws = 0;
		index_uploads = stream_uploads(tr.streamIndexBuffer);
		xyz_uploads = stream_uploads(tr.streamXyzBuffer);
		fn();
		CHECK(n_draws >= passes, "%s: %d draws, expected at least %d", name, n_draws, passes);
		CHECK(stream_uploads(tr.streamIndexBuffer) - index_uploads <= 1, "%s: indexes uploaded %d times in one batch",
			name, stream_uploads(tr.streamIndexBuffer) - index_uploads);
		CHECK(stream_uploads(tr.streamXyzBuffer) - xyz_uploads <= 1, "%s: positions uploaded %d times in one batch",
			name, stream_uploads(tr.streamXyzBuffer) - xyz_uploads);
		CHECK(bound_buffer == 0 && bound_element_buffer == 0, "%s: a buffer left bound after the batch", name);
	}
	printf("%s %s\n", failures == before ? "ok  " : "FAIL", name);
}

static void it_generic(void)
{
	exp_color = (const unsigned char *)tess.svars.colors;
	exp_tc[0] = tess.svars.texcoords[0];
	exp_tc[1] = tess.svars.texcoords[1];
	exp_tc_stride = 0;
	RB_StageIteratorGeneric();
}

static void it_vertexlit(void)
{
	exp_color = (const unsigned char *)tess.svars.colors;
	exp_tc[0] = exp_tc[1] = tess.texCoords[0][0];
	exp_tc_stride = 16;
	RB_StageIteratorVertexLitTexture();
}

static void it_lightmapped(void)
{
	exp_color = (const unsigned char *)tess.constantColor255;
	exp_tc[0] = tess.texCoords[0][0];
	exp_tc[1] = tess.texCoords[0][1];
	exp_tc_stride = 16;
	RB_StageIteratorLightmappedMultitexture();
}

static void test_cinematic(void)
{
	static byte frame[256 * 256 * 4];
	int before = failures;

	tr.scratchImage[0] = &img_misc;
	img_misc.width = img_misc.height = 32;

	n_teximage = n_texsubimage = 0;
	RE_UploadCinematic(256, 256, 256, 256, frame, 0, qtrue);
	CHECK(n_teximage == 1 && n_texsubimage == 0, "first upload: %d teximage, %d subimage", n_teximage, n_texsubimage);

	n_teximage = n_texsubimage = 0;
	RE_UploadCinematic(256, 256, 256, 256, frame, 0, qfalse);
	CHECK(n_teximage == 0 && n_texsubimage == 0, "unchanged frame uploaded: %d teximage, %d subimage", n_teximage, n_texsubimage);

	n_teximage = n_texsubimage = 0;
	RE_UploadCinematic(256, 256, 256, 256, frame, 0, qtrue);
	CHECK(n_teximage == 0 && n_texsubimage == 1, "new frame: %d teximage, %d subimage", n_teximage, n_texsubimage);

	n_teximage = n_texsubimage = 0;
	RE_UploadCinematic(512, 256, 512, 256, frame, 0, qtrue);
	CHECK(n_teximage == 1 && n_texsubimage == 0, "size change: %d teximage, %d subimage", n_teximage, n_texsubimage);

	printf("%s cinematic upload\n", failures == before ? "ok  " : "FAIL");
}

static void test_world_vbo(void)
{
	static union { srfSurfaceFace_t face; byte space[1024]; } u;
	srfSurfaceFace_t *face = &u.face;
	unsigned *indices;
	int before = failures, k;

	/* A quad: 4 points, 2 triangles, its indexes stored after the points. */
	memset(&u, 0, sizeof(u));
	face->surfaceType = SF_FACE;
	face->numPoints = 4;
	face->numIndices = 6;
	face->ofsIndices = (int)((byte *)&face->points[4] - (byte *)face);
	face->vboFirstVertex = 100;
	indices = (unsigned *)((byte *)face + face->ofsIndices);
	indices[0] = 0; indices[1] = 1; indices[2] = 2; indices[3] = 0; indices[4] = 2; indices[5] = 3;
	for (k = 0; k < 4; k++) {
		float *pt = face->points[0] + k * VERTEXSIZE;
		pt[0] = (float)k;
		pt[1] = 2.0f * k;
		pt[2] = 3.0f * k;
	}

	/* no dlights here: every draw is the batch's */
	stage_draws = 1 << 20;

	/* RB_EndSurface treats a set last slot as an overflow. */
	memset(&tess, 0, sizeof(tess));
	tr.worldVbo = 5;
	setup_shader(0, 0);
	stage.vboColor[0] = stage.vboColor[1] = stage.vboColor[2] = stage.vboColor[3] = 255;
	sh.staticVbo = qtrue;
	sh.optimalStageIteratorFunc = RB_StageIteratorGeneric;

	/* Two static faces: one batch, indexes only, offset into the VBO. */
	RB_BeginSurface(&sh, 0);
	CHECK(tess.vboAllowed, "static shader not allowed to use the VBO");
	rb_surfaceTable[SF_FACE](face);
	rb_surfaceTable[SF_FACE](face);
	CHECK(tess.vboMode && tess.numVertexes == 0 && tess.numIndexes == 12, "static faces were copied into tess");
	CHECK(tess.indexes[0] == 100 && tess.indexes[5] == 103 && tess.indexes[11] == 103, "VBO indexes not offset by vboFirstVertex");
	vbo_expect = 1; vbo_draws = 0;
	RB_EndSurface();
	vbo_expect = 0;
	CHECK(vbo_draws == 1 && vbo_draw_indexes == 12, "VBO batch drew %d times", vbo_draws);
	CHECK(bound_buffer == 0, "VBO left bound after the batch");

	/* A dlit face copies; after a static one it flushes the VBO batch first. */
	RB_BeginSurface(&sh, 0);
	rb_surfaceTable[SF_FACE](face);
	face->dlightBits = 1;
	vbo_expect = 1; vbo_draws = 0;
	rb_surfaceTable[SF_FACE](face);
	vbo_expect = 0;
	CHECK(vbo_draws == 1, "VBO batch not flushed before a copied surface");
	CHECK(!tess.vboMode && tess.numVertexes == 4 && tess.numIndexes == 6, "dlit face not copied into tess");
	CHECK(tess.dlightBits == 1, "dlight bits lost across the flush");
	CHECK(!memcmp(tess.xyz[3], face->points[0] + 3 * VERTEXSIZE, 3 * sizeof(float)), "copied face positions wrong");
	tess.numIndexes = tess.numVertexes = 0;
	face->dlightBits = 0;

	/* Not static: copied. */
	sh.staticVbo = qfalse;
	RB_BeginSurface(&sh, 0);
	rb_surfaceTable[SF_FACE](face);
	CHECK(!tess.vboMode && tess.numVertexes == 4, "non-static shader drew from the VBO");
	tess.numIndexes = tess.numVertexes = 0;

	tr.worldVbo = 0;
	stage_draws = 0;
	printf("%s world VBO batches\n", failures == before ? "ok  " : "FAIL");
}

#define MOCK(fp, fn) (*(void **)&(fp) = (void *)(fn))

static void install_mocks(void)
{
	/* Everything the renderer calls through, as a no-op unless overridden. */
	MOCK(qglBlendFunc, m_noop); MOCK(qglTexImage2D, m_teximage); MOCK(qglTexParameteri, m_noop);
	MOCK(qglBindFramebuffer, m_noop); MOCK(qglGenerateMipmap, m_noop); MOCK(qglTexSubImage2D, m_texsubimage);
	MOCK(qglDepthMask, m_noop); MOCK(qglPushMatrix, m_noop); MOCK(qglRotatef, m_noop);
	MOCK(qglTranslatef, m_noop); MOCK(qglDepthRange, m_noop); MOCK(qglClear, m_noop);
	MOCK(qglEnable, m_noop); MOCK(qglDisable, m_noop); MOCK(qglPopMatrix, m_noop);
	MOCK(qglGetFloatv, m_noop); MOCK(qglOrtho, m_noop); MOCK(qglFrustum, m_noop);
	MOCK(qglLoadMatrixf, m_noop); MOCK(qglLoadIdentity, m_noop); MOCK(qglMatrixMode, m_noop);
	MOCK(qglBindTexture, m_bind); MOCK(qglReadPixels, m_noop); MOCK(qglPolygonMode, m_noop);
	MOCK(qglVertexPointer, m_vp); MOCK(qglColorPointer, m_cp); MOCK(qglTexCoordPointer, m_tp);
	MOCK(qglDrawElements, m_draw_elements_dl); MOCK(qglDrawArrays, m_draw_arrays);
	MOCK(qglClearColor, m_noop); MOCK(qglCullFace, m_noop); MOCK(qglViewport, m_noop);
	MOCK(qglDeleteTextures, m_noop); MOCK(qglClearStencil, m_noop); MOCK(qglColor4f, m_noop);
	MOCK(qglScissor, m_noop); MOCK(qglEnableClientState, m_enable_cs); MOCK(qglDisableClientState, m_disable_cs);
	MOCK(qglStencilFunc, m_noop); MOCK(qglStencilOp, m_noop); MOCK(qglScalef, m_noop);
	MOCK(qglDepthFunc, m_noop); MOCK(qglTexEnvi, m_noop); MOCK(qglAlphaFunc, m_noop);
	MOCK(qglClearDepth, m_noop); MOCK(qglFinish, m_finish); MOCK(qglGenTextures, m_noop);
	MOCK(qglPolygonOffset, m_noop); MOCK(qglClipPlane, m_noop); MOCK(qglColorMask, m_noop);
	MOCK(qglLineWidth, m_noop); MOCK(qglStencilMask, m_noop);
	MOCK(qglGenBuffers, m_gen_buffers); MOCK(qglBindBuffer, m_bind_buffer);
	MOCK(qglBufferData, m_buffer_data); MOCK(qglBufferSubData, m_buffer_sub_data);
	MOCK(qglDeleteBuffers, m_noop);
	MOCK(ri.ftol, m_ftol);
	MOCK(ri.Printf, m_printf);
	MOCK(ri.Error, m_error);
}

int main(void)
{
	install_mocks();
	/* Every renderer cvar reads as 0. */
	r_flareSize = r_flareFade = r_flareCoeff = r_railWidth = r_railCoreWidth =
	r_railSegmentLength = r_ignore = r_verbose = r_ignoreFastPath = r_znear =
	r_zproj = r_stereoSeparation = r_measureOverdraw = r_lodbias =
	r_lodscale = r_primitives = r_inGameVideo = r_fastsky = r_drawSun =
	r_dynamiclight = r_dlightBacks = r_norefresh = r_drawentities =
	r_drawworld = r_speeds = r_detailTextures = r_novis = r_nocull =
	r_facePlaneCull = r_nocurves = r_showcluster = r_gamma =
	r_displayRefresh = r_nobind = r_singleShader = r_roundImagesDown =
	r_colorMipLevels = r_picmip = r_textureMode = r_offsetFactor =
	r_offsetUnits = r_fullbright = r_lightmap = r_vertexLight =
	r_uiFullScreen = r_logFile = r_showtris = r_showsky = r_shownormals =
	r_clear = r_shadows = r_flares = r_intensity = r_lockpvs = r_noportals =
	r_portalOnly = r_subdivisions = r_lodCurveError = r_skipBackEnd =
	r_anaglyphMode = r_greyscale = r_ignoreGLErrors = r_widescreen =
	r_overBrightBits = r_mapOverBrightBits = r_debugSurface =
	r_simpleMipMaps = r_showImages = r_debugSort = r_printShaders =
	r_marksOnTriangleMeshes = &zero_cvar;
	Com_Memset(tess.constantColor255, 255, sizeof(tess.constantColor255));
	img0.texnum = 7; img1.texnum = 9; img_misc.texnum = 11;
	tr.dlightImage = tr.fogImage = tr.whiteImage = &img_misc;
	tr.identityLight = 1.0f;
	tr.identityLightByte = 255;

	run_iterator("generic, single texture", it_generic, 0, 0, 300, 900, 1);
	run_iterator("generic, multitexture", it_generic, 1, 0, 300, 900, 2);
	run_iterator("generic, dlight", it_generic, 0, 1, 300, 900, 1);
	run_iterator("generic, full batch", it_generic, 1, 0, SHADER_MAX_VERTEXES, SHADER_MAX_INDEXES, 2);
	run_iterator("vertex lit", it_vertexlit, 0, 0, 300, 900, 1);
	run_iterator("vertex lit, dlight", it_vertexlit, 0, 1, 300, 900, 1);
	run_iterator("lightmapped multitexture", it_lightmapped, 1, 0, 300, 900, 2);
	run_iterator("lightmapped, full batch", it_lightmapped, 1, 0, SHADER_MAX_VERTEXES, SHADER_MAX_INDEXES, 2);
	test_cinematic();
	test_world_vbo();

	CHECK(n_finish == 0, "glFinish called %d times", n_finish);
	printf("%s no glFinish\n", n_finish ? "FAIL" : "ok  ");

	if (failures)
		printf("%d failure(s)\n", failures);
	return failures ? 1 : 0;
}
