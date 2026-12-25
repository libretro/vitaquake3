/* The mixer's inner loops (code/client/snd_kernel.h): what they work out four
 * or eight at a time must be what one at a time gives, at every length and
 * from every place, and the 16-bit output must be rounded without an offset. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#include "../code/client/snd_kernel.h"

static int fails;

static void check( int ok, const char *what, int n )
{
	if ( !ok && fails++ < 10 )
		printf( "FAIL %s, length %d\n", what, n );
}

static int near_all( const float *a, const float *b, int n, float by )
{
	int i;

	for ( i = 0; i < n; i++ )
		if ( !( fabsf( a[i] - b[i] ) <= by ) )
			return 0;
	return 1;
}

/* A sound read by the table of its rates against the curve itself, from every
 * place of the round, and four at a time against one */
static void walks( const short *pcm )
{
	static const int rates[][2] = { { 44100, 48000 }, { 22050, 48000 }, { 11025, 48000 }, { 32000, 48000 },
		{ 22050, 44100 }, { 16000, 48000 }, { 8000, 48000 }, { 32075, 48000 } };
	static float	a[1200], b[1200], c[1200];
	sndkWalk_t		w;
	int				k, n, row, i, next;

	check( !sndk_walk_size( 22254, 48000 ) && !sndk_walk_size( 48000, 44100 ), "rates without a table", 0 );
	for ( k = 0; k < 8; k++ ) {
		const uint64_t	step = ( (uint64_t)rates[k][0] << 32 ) / (unsigned)rates[k][1];
		const size_t	size = sndk_walk_size( rates[k][0], rates[k][1] );
		void			*memory = malloc( size + 1 );
		double			apart = 0.0;

		if ( !size ) {
			check( rates[k][0] == 32075, "a table", rates[k][0] );
			free( memory );
			continue;
		}
		( (unsigned char *)memory )[size] = 0x5A;
		sndk_walk_set( &w, memory, rates[k][0], rates[k][1] );
		check( ( (unsigned char *)memory )[size] == 0x5A, "size of a table", rates[k][0] );
		for ( i = 0; i < w.round + 3; i++ )
			check( w.weights[i * 4] + w.weights[i * 4 + 1] + w.weights[i * 4 + 2] + w.weights[i * 4 + 3] == -32768,
				"a level", rates[k][0] );
		for ( row = 0; row < w.round; row++ ) {
			const uint64_t	from = ( (uint64_t)10 << 32 ) + step * row;
			/* (a volume on its way is rounded at each step of it) */
			const int		steady = row & 1;
			sndkGain_t		ga = { 1.0f / 32768, 0.5f / 32768, steady ? 0 : 3e-8f, steady ? 0 : -2e-8f }, gb = ga, gc = ga;
			uint32_t		at = (uint32_t)( from >> 32 ), frac = (uint32_t)from;
			int				found;

			n = 1 + ( row * 7 + k ) % 500;
			memset( a, 0, sizeof( a ) );
			memset( b, 0, sizeof( b ) );
			memset( c, 0, sizeof( c ) );
			found = sndk_walk_row( &w, frac, &next );
			check( found == row, "place in a table", row );
			sndk_mono_walk( pcm + at + next, &w, found, a, n, &ga );
			sndk_mono_walk_plain( pcm + at + next, &w, found, b, n, &gb );
			sndk_mono_plain( pcm, &at, &frac, (uint32_t)( step >> 32 ), (uint32_t)step, c, n, &gc );
			check( near_all( a, b, 1200, steady ? 2e-7f : 4e-5f ), "a voice by a table, four at a time", n );
			check( near_all( b, c, 1200, 4.0f / 32768 ), "a voice by a table", n );
			check( fabsf( ga.l - gc.l ) < 1e-9f && fabsf( ga.r - gc.r ) < 1e-9f, "gain of a voice by a table", n );
			for ( i = 0; i < n; i++ )
				apart += ( b[i * 2] - c[i * 2] ) * ( b[i * 2] - c[i * 2] ) / n;
		}
		/* (these are samples at random, up to full scale) */
		check( sqrt( apart / w.round ) < 0.7 / 32768, "noise of a table", rates[k][0] );
		free( memory );
	}
}

static double ns( clock_t start, double count )
{
	return (double)( clock() - start ) / CLOCKS_PER_SEC / count * 1e9;
}

static void times( const short *pcm )
{
	static float	out[1600];
	static short	table[( 160 + 3 ) * 6];
	sndkGain_t		g = { 1e-5f, 1e-5f, 0, 0 };
	sndkWalk_t		w;
	clock_t			start;
	int				i;

	sndk_walk_set( &w, table, 44100, 48000 );
	for ( start = clock(), i = 0; i < 100000; i++ ) {
		uint32_t	at = 1, frac = 0;

		sndk_mono( pcm, &at, &frac, 0, 3945950315u, out, 800, &g );
	}
	printf( "a voice, 44100 to 48000: %.2f ns a frame\n", ns( start, 8e7 ) );
	for ( start = clock(), i = 0; i < 100000; i++ )
		sndk_mono_walk( pcm + 1, &w, 0, out, 800, &g );
	printf( "the same by a table: %.2f ns a frame\n", ns( start, 8e7 ) );
	for ( start = clock(), i = 0; i < 100000; i++ )
		sndk_mono_direct( pcm + 1, out, 800, &g );
	printf( "at the output's rate: %.2f ns a frame\n", ns( start, 8e7 ) );
}

int main( int argc, char **argv )
{
	static short	pcm[4096], s[600];
	static float	in[1200], a[1200], b[1200], coef[256];
	static const uint32_t steps[][2] = { { 0, 0x3ADEB3A5u }, { 0, 0x80000000u }, { 1, 0 }, { 1, 0x9A3C1177u } };
	int				n, k, i;

	srand( 5 );
	for ( i = 0; i < 4096; i++ )
		pcm[i] = (short)( rand() >> 7 );
	(void)argv;
	walks( pcm );
	if ( argc > 1 )
		times( pcm );
	for ( i = 0; i < 1200; i++ )
		in[i] = (float)( rand() / (double)RAND_MAX * 1.9 - 0.95 );
	for ( i = 0; i < 256; i++ )
		coef[i] = (float)( rand() / (double)RAND_MAX - 0.5 );

	for ( n = 1; n < 260; n++ ) {
		for ( k = 0; k < 4; k++ ) {
			sndkGain_t	ga = { 2e-5f, 1e-5f, 3e-8f, -2e-8f }, gb = ga;
			uint32_t	ia = 1 + n % 7, ib = ia, fa = n * 0x1234567u, fb = fa;

			memcpy( a, in, sizeof( a ) );
			memcpy( b, in, sizeof( b ) );
			sndk_mono( pcm, &ia, &fa, steps[k][0], steps[k][1], a, n, &ga );
			sndk_mono_plain( pcm, &ib, &fb, steps[k][0], steps[k][1], b, n, &gb );
			check( ia == ib && fa == fb, "position of a voice", n );
			check( near_all( a, b, 1200, 1e-5f ), "a voice", n );
			check( fabsf( ga.l - gb.l ) < 1e-9f && fabsf( ga.r - gb.r ) < 1e-9f, "gain of a voice", n );
		}
		{
			sndkGain_t	ga = { 2e-5f, 1e-5f, 3e-8f, -2e-8f }, gb = ga;
			uint32_t	at = 1 + n % 7, frac = 0;

			memcpy( a, in, sizeof( a ) );
			memcpy( b, in, sizeof( b ) );
			sndk_mono_direct( pcm + at, a, n, &ga );
			sndk_mono_plain( pcm, &at, &frac, 1, 0, b, n, &gb );
			check( near_all( a, b, 1200, 1e-5f ), "a voice at the output's rate", n );
		}
		{
			float	peak = 0.0f, l = 0.0f, r = 0.0f, x, y;

			for ( i = 0; i < n; i++ )
				if ( fabsf( in[i] ) > peak )
					peak = fabsf( in[i] );
			check( sndk_peak( in, n ) == peak, "peak", n );
			if ( n >= 4 && n < 256 ) {
				for ( i = 0; i < ( n & ~3 ); i++ ) {
					l += in[i * 2] * coef[i];
					r += in[i * 2 + 1] * coef[i];
				}
				sndk_fir( in, coef, n & ~3, &x, &y );
				check( fabsf( x - l ) < 1e-4f && fabsf( y - r ) < 1e-4f, "filter", n );
			}
		}
		{
			/* the same dither, whether eight at a time or fewer */
			uint32_t	sa[4] = { 1, 2, 3, 4 }, sb[4] = { 1, 2, 3, 4 };

			sndk_to_s16( in, s, n & ~7, sa );
			for ( i = 0; i + 8 <= n; i += 2 ) {
				uint32_t	word[4];
				short		x[2];

				word[0] = sb[( i >> 1 ) & 3];	/* a word is for two */
				word[1] = word[2] = word[3] = 1;
				if ( i >= ( n & ~7 ) )
					break;
				sndk_to_s16( in + i, x, 2, word );
				sb[( i >> 1 ) & 3] = word[0];
				check( x[0] == s[i] && x[1] == s[i + 1], "16-bit output", n );
			}
		}
	}

	{
		/* a third of a step, over a million samples: on average still that */
		static float	level[512];
		static short	out[512];
		uint32_t		state[4] = { 0x9E3779B9u, 0x7F4A7C15u, 0xF39CC060u, 0x5CEDC834u };
		double			sum = 0.0;

		for ( i = 0; i < 512; i++ )
			level[i] = 1.0f / 3.0f / 32768.0f;
		for ( k = 0; k < 2000; k++ ) {
			sndk_to_s16( level, out, 512, state );
			for ( i = 0; i < 512; i++ )
				sum += out[i];
		}
		check( fabs( sum / ( 2000.0 * 512.0 ) - 1.0 / 3.0 ) < 0.005, "level below one step", 512 );

		/* full scale stays in range */
		for ( i = 0; i < 512; i++ )
			level[i] = i & 1 ? 1.0f : -1.0f;
		sndk_to_s16( level, out, 512, state );
		for ( i = 0; i < 512; i++ )
			check( i & 1 ? out[i] > 32700 : out[i] < -32700, "full scale", i );
	}

	if ( fails )
		printf( "snd_kernel_test: %d failures\n", fails );
	else
		printf( "snd_kernel_test: ok\n" );
	return fails != 0;
}
