/* What the renderer works out for every vertex of a model
 * (code/renderergl1/tr_kernel.h): four at a time must give what one at a time
 * gives, to the bit, at every length, and must leave what is after them alone.
 * With an argument the time of each is printed. */
#include <stdio.h>
#include <stdlib.h>
#include <time.h>

#define TRK_NO_SIMD
#define trk_rsqrt1		plain_rsqrt1
#define trk_lerp		plain_lerp
#define trk_copy		plain_copy
#define trk_specular	plain_specular
#define trk_diffuse		plain_diffuse
#define trk_environment	plain_environment
#define trk_indexes	plain_indexes
#define trk_pairs4	plain_pairs4
#define trk_pairsTo4	plain_pairsTo4
#define trk_colors	plain_colors
#define trk_alphas	plain_alphas
#include "../code/renderergl1/tr_kernel.h"
#undef TR_KERNEL_H
#undef TRK_NO_SIMD
#undef trk_rsqrt1
#undef trk_lerp
#undef trk_copy
#undef trk_specular
#undef trk_diffuse
#undef trk_environment
#undef trk_indexes
#undef trk_pairs4
#undef trk_pairsTo4
#undef trk_colors
#undef trk_alphas
#define trkNormals_t	trkNormalsAgain_t
#include "../code/renderergl1/tr_kernel.h"
#undef trkNormals_t

#define MOST	500

static int				fails;
static trkNormals_t		angles;
static short			in[2][MOST * 4];
static float			xyz[2][MOST * 4 + 4], normal[2][MOST * 4 + 4], st[2][MOST * 2 + 4];
static unsigned char	colors[2][MOST * 4 + 4];

/* The copies, at every length: right, and no further than they are to go */
static void copies( void )
{
	static uint32_t	from[104], to[104];
	static float	pairs[104 * 2], four[104 * 4], back[104 * 2];
	unsigned char	color[4] = { 1, 2, 3, 4 }, *bytes = (unsigned char *)to;
	int				n, i, ok;

	for ( i = 0; i < 104; i++ ) {
		from[i] = (uint32_t)( i * 7 );
		pairs[i * 2] = (float)i;
		pairs[i * 2 + 1] = (float)-i;
	}
	for ( n = 0; n < 100; n++ ) {
		memset( to, 0xEE, sizeof( to ) );
		trk_indexes( to, from, n, 1000 );
		for ( i = 0, ok = to[n] == 0xEEEEEEEEu; i < n; i++ )
			ok &= to[i] == from[i] + 1000;
		trk_colors( to, n, color );
		for ( i = 0, ok &= to[n] == 0xEEEEEEEEu; i < n; i++ )
			ok &= !memcmp( to + i, color, 4 );
		trk_alphas( to, n, 200 );
		for ( i = 0, ok &= to[n] == 0xEEEEEEEEu; i < n; i++ )
			ok &= bytes[i * 4] == 1 && bytes[i * 4 + 1] == 2 && bytes[i * 4 + 2] == 3 && bytes[i * 4 + 3] == 200;
		memset( four, 0, sizeof( four ) );
		memset( back, 0, sizeof( back ) );
		trk_pairsTo4( four, pairs, n );
		trk_pairs4( back, four, n );
		for ( i = 0, ok &= four[n * 4] == 0 && back[n * 2] == 0; i < n; i++ )
			ok &= four[i * 4] == i && four[i * 4 + 1] == -i && four[i * 4 + 2] == 0 && back[i * 2] == i && back[i * 2 + 1] == -i;
		if ( !ok && fails++ < 10 )
			printf( "FAIL copies, %d elements\n", n );
	}
}

static float any( float from, float to )
{
	return (float)( from + rand() / (double)RAND_MAX * ( to - from ) );
}

/* The fourth float of a vertex is nobody's */
static void same3( const float *a, const float *b, int n, const char *what )
{
	int i, bad = 0;

	for ( i = 0; i < n; i++ )
		bad |= memcmp( a + i * 4, b + i * 4, 3 * sizeof( float ) );
	if ( ( bad || memcmp( a + n * 4, b + n * 4, 4 * sizeof( float ) ) ) && fails++ < 10 )
		printf( "FAIL %s, %d vertexes\n", what, n );
}

static void same( const void *a, const void *b, size_t size, const char *what, int n )
{
	if ( memcmp( a, b, size ) && fails++ < 10 )
		printf( "FAIL %s, %d vertexes\n", what, n );
}

int main( int argc, char **argv )
{
	const trkNormalsAgain_t	*again = (const trkNormalsAgain_t *)&angles;
	int						n, i, k, round;

	(void)argv;
	srand( 7 );
	copies();
	for ( i = 0; i < 256; i++ ) {
		const float	s = (float)sin( i * 3.14159265358979 / 128 ), c = (float)cos( i * 3.14159265358979 / 128 );

		angles.lat[i][0] = c;
		angles.lat[i][1] = s;
		angles.lat[i][2] = 1.0f;
		angles.lng[i][0] = angles.lng[i][1] = s;
		angles.lng[i][2] = c;
	}
	for ( n = 0; n < MOST; n = n < 40 ? n + 1 : n + 37 ) {
		for ( round = 0; round < 20; round++ ) {
			const float		back = any( 0, 1 );
			float			light[3], eye[3], ambient[3], directed[3];
			unsigned char	alone[4];

			for ( k = 0; k < 3; k++ ) {
				light[k] = any( -900, 900 );
				eye[k] = any( -500, 500 );
				ambient[k] = any( 0, 255 );
				directed[k] = any( 0, 300 );
				alone[k] = (unsigned char)lrintf( ambient[k] );
			}
			alone[3] = 255;
			for ( i = 0; i < MOST * 4; i++ ) {
				in[0][i] = (short)( rand() >> 5 );
				in[1][i] = (short)( rand() >> 5 );
			}
			for ( i = 0; i < MOST * 4 + 4; i++ )
				colors[0][i] = colors[1][i] = (unsigned char)( rand() >> 5 );

			memset( xyz, 0, sizeof( xyz ) );
			memset( normal, 0, sizeof( normal ) );
			memset( st, 0, sizeof( st ) );
			plain_copy( in[0], n, 1.0f / 64, &angles, xyz[0], normal[0] );
			trk_copy( in[0], n, 1.0f / 64, again, xyz[1], normal[1] );
			same3( xyz[0], xyz[1], n, "copied points" );
			same3( normal[0], normal[1], n, "copied normals" );

			plain_lerp( in[0], in[1], n, ( 1 - back ) / 64, back / 64, 1 - back, back, &angles, xyz[0], normal[0] );
			trk_lerp( in[0], in[1], n, ( 1 - back ) / 64, back / 64, 1 - back, back, again, xyz[1], normal[1] );
			same3( xyz[0], xyz[1], n, "blended points" );
			same3( normal[0], normal[1], n, "blended normals" );

			plain_specular( xyz[0], normal[0], n, light, round & 1, eye, colors[0] );
			trk_specular( xyz[0], normal[0], n, light, round & 1, eye, colors[1] );
			same( colors[0], colors[1], sizeof( colors[0] ), "highlights", n );

			plain_diffuse( normal[0], n, ambient, directed, light, alone, colors[0] );
			trk_diffuse( normal[0], n, ambient, directed, light, alone, colors[1] );
			same( colors[0], colors[1], sizeof( colors[0] ), "light", n );
			light[0] /= 900; light[1] /= 900; light[2] /= 900;
			plain_diffuse( normal[0], n, ambient, directed, light, alone, colors[0] );
			trk_diffuse( normal[0], n, ambient, directed, light, alone, colors[1] );
			same( colors[0], colors[1], sizeof( colors[0] ), "low light", n );

			plain_environment( xyz[0], normal[0], n, eye, st[0] );
			trk_environment( xyz[0], normal[0], n, eye, st[1] );
			same( st[0], st[1], sizeof( st[0] ), "environment", n );
		}
	}
	if ( argc > 1 ) {
		static const float	light[3] = { -960, 1980, 96 }, eye[3] = { 30, 40, 50 }, dir[3] = { 0.5f, 0.5f, 0.7f };
		static const float	ambient[3] = { 40, 50, 60 }, directed[3] = { 200, 180, 160 };
		static const unsigned char	alone[4] = { 40, 50, 60, 255 };
		static const char	*names[] = { "copy", "blend", "highlights", "light", "environment" };

		for ( k = 0; k < 10; k++ ) {
			const clock_t	start = clock();

			for ( i = 0; i < 100000; i++ ) {
				switch ( k ) {
				case 0: plain_copy( in[0], 300, 1.0f / 64, &angles, xyz[0], normal[0] ); break;
				case 1: trk_copy( in[0], 300, 1.0f / 64, again, xyz[0], normal[0] ); break;
				case 2: plain_lerp( in[0], in[1], 300, 0.01f, 0.005f, 0.7f, 0.3f, &angles, xyz[0], normal[0] ); break;
				case 3: trk_lerp( in[0], in[1], 300, 0.01f, 0.005f, 0.7f, 0.3f, again, xyz[0], normal[0] ); break;
				case 4: plain_specular( xyz[0], normal[0], 300, light, 0, eye, colors[0] ); break;
				case 5: trk_specular( xyz[0], normal[0], 300, light, 0, eye, colors[0] ); break;
				case 6: plain_diffuse( normal[0], 300, ambient, directed, dir, alone, colors[0] ); break;
				case 7: trk_diffuse( normal[0], 300, ambient, directed, dir, alone, colors[0] ); break;
				case 8: plain_environment( xyz[0], normal[0], 300, eye, st[0] ); break;
				case 9: trk_environment( xyz[0], normal[0], 300, eye, st[0] ); break;
				}
			}
			printf( "%s%s: %.2f ns a vertex\n", names[k >> 1], k & 1 ? ", four at a time" : "",
				(double)( clock() - start ) / CLOCKS_PER_SEC / 100000 / 300 * 1e9 );
		}
	}
	printf( "%s model vertexes, four at a time as one\n", fails ? "FAIL" : "ok  " );
	return fails != 0;
}
