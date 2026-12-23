/* The mixer's inner loops (code/client/snd_kernel.h): what they work out four
 * or eight at a time must be what one at a time gives, at every length and
 * from every place, and the 16-bit output must be rounded without an offset. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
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

int main( void )
{
	static short	pcm[4096], s[600];
	static float	in[1200], a[1200], b[1200], coef[256];
	static const uint32_t steps[][2] = { { 0, 0x3ADEB3A5u }, { 0, 0x80000000u }, { 1, 0 }, { 1, 0x9A3C1177u } };
	int				n, k, i;

	srand( 5 );
	for ( i = 0; i < 4096; i++ )
		pcm[i] = (short)( rand() >> 7 );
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
