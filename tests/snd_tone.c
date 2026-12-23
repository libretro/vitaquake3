/* Makes and checks the tones of sound.sh.
 *   snd_tone make FILE.wav RATE CHANNELS BITS SECONDS HZ
 *   snd_tone check FILE.f32 RATE HZ AMPLITUDE FROM TO SNR
 *     what the harness wrote (stereo float) holds the tone from second FROM to
 *     TO, that loud, with everything else SNR dB under it on both sides, and
 *     steps from sample to sample no larger than the tone's own
 *   snd_tone silent FILE.f32 RATE FROM TO */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define TAU 6.283185307179586

static void put( FILE *f, unsigned v, int bytes )
{
	while ( bytes-- ) {
		fputc( v & 255, f );
		v >>= 8;
	}
}

static int make( char **v )
{
	const int	rate = atoi( v[1] ), channels = atoi( v[2] ), bytes = atoi( v[3] ) / 8;
	const int	frames = (int)( rate * atof( v[4] ) );
	const int	size = frames * channels * bytes;
	FILE		*f = fopen( v[0], "wb" );
	int			i, c;

	if ( !f )
		return 1;
	fwrite( "RIFF", 1, 4, f ); put( f, 36 + size, 4 ); fwrite( "WAVEfmt ", 1, 8, f );
	put( f, 16, 4 ); put( f, 1, 2 ); put( f, channels, 2 ); put( f, rate, 4 );
	put( f, rate * channels * bytes, 4 ); put( f, channels * bytes, 2 ); put( f, bytes * 8, 2 );
	fwrite( "data", 1, 4, f ); put( f, size, 4 );
	for ( i = 0; i < frames; i++ ) {
		const double s = 0.5 * sin( TAU * atof( v[5] ) * i / rate );

		for ( c = 0; c < channels; c++ )
			put( f, bytes == 1 ? (unsigned)( 128 + (int)floor( s * 127 + 0.5 ) )
				: (unsigned)(int)floor( s * 32767 + 0.5 ), bytes );
	}
	return fclose( f ) != 0;
}

int main( int argc, char **argv )
{
	const int	silent = argc == 6 && !strcmp( argv[1], "silent" );
	FILE		*f;
	float		*p;
	long		from, to, i;
	int			rate, c, bad = 0;

	if ( argc == 8 && !strcmp( argv[1], "make" ) )
		return make( argv + 2 );
	if ( ( !silent && argc != 9 ) || !( f = fopen( argv[2], "rb" ) ) )
		return 2;
	rate = atoi( argv[3] );
	from = (long)( atof( argv[silent ? 4 : 6] ) * rate );
	to = (long)( atof( argv[silent ? 5 : 7] ) * rate ) - from;
	p = malloc( to * 2 * sizeof( float ) );
	fseek( f, from * 8, SEEK_SET );
	if ( !p || fread( p, 8, to, f ) != (size_t)to ) {
		printf( "%s is shorter than %.3f seconds\n", argv[2], (double)( from + to ) / rate );
		return 1;
	}
	fclose( f );

	if ( silent ) {
		for ( i = 0; i < to * 2; i++ )
			bad += p[i] != 0.0f;
		if ( bad )
			printf( "%s is not silent: %d samples\n", argv[2], bad );
		free( p );
		return bad != 0;
	}

	for ( c = 0; c < 2; c++ ) {
		/* the sine and cosine that fit best; the rest is noise */
		const double w = TAU * atof( argv[4] ) / rate, wanted = atof( argv[5] );
		double ss = 0, cc = 0, sc = 0, xs = 0, xc = 0, a, b, det, noise = 0, step = 0, amp, snr;

		for ( i = 0; i < to; i++ ) {
			const double s = sin( w * i ), k = cos( w * i ), x = p[i * 2 + c];

			ss += s * s; cc += k * k; sc += s * k; xs += x * s; xc += x * k;
			if ( i && fabs( x - p[i * 2 - 2 + c] ) > step )
				step = fabs( x - p[i * 2 - 2 + c] );
		}
		det = ss * cc - sc * sc;
		a = ( xs * cc - xc * sc ) / det;
		b = ( xc * ss - xs * sc ) / det;
		for ( i = 0; i < to; i++ ) {
			const double e = p[i * 2 + c] - a * sin( w * i ) - b * cos( w * i );
			noise += e * e;
		}
		amp = sqrt( a * a + b * b );
		snr = 10 * log10( amp * amp / 2 / ( noise / to + 1e-30 ) );
		printf( "%s: %s Hz, amplitude %.4f, noise at -%.1f dB, largest step %.4f\n",
			c ? "right" : "left ", argv[4], amp, snr, step );
		bad |= fabs( amp - wanted ) > wanted * 0.02 || snr < atof( argv[8] ) || step > amp * w * 1.15;
	}
	free( p );
	return bad;
}
