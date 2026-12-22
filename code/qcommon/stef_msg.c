/*
===========================================================================
Copyright (C) 1999-2005 Id Software, Inc.
Copyright (C) 2006-2012 Thilo Schulz, Zack Middleton (ioEF, Lilium Voyager)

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
/* stef_msg.c -- Star Trek: Voyager - Elite Force's network messages
 *
 * Protocol 26 is the engine's own encoding with Elite Force's fields.
 * Protocol 24 is the original game's, older than Quake III 1.17: a message
 * is not Huffman coded but packed in plain bits, text and data in it begin
 * on a byte, and what changed of an entity is told by a vector of bits. */

#include "q_shared.h"
#include "qcommon.h"

#define ES_OFS( x )	(int)(size_t)&( (entityState_t *)0 )->x
#define PS_OFS( x )	(int)(size_t)&( (playerState_t *)0 )->x
#define NETF( x )	#x, ES_OFS( x )
#define PSF( x )	#x, PS_OFS( x )
/* one that is kept in a field of Quake III's: STEF_PS_* in stef.h */
#define PSF_IN( x, y )	#x, PS_OFS( y )

netField_t stef_entityStateFields[STEF_NUM_ENTITYSTATE_FIELDS] = {
	{ NETF( eType ), 8 },
	{ NETF( eFlags ), 24 },
	{ NETF( pos.trType ), 8 },
	{ NETF( pos.trTime ), 32 },
	{ NETF( pos.trDuration ), 32 },
	{ NETF( pos.trBase[0] ), 0 },
	{ NETF( pos.trBase[1] ), 0 },
	{ NETF( pos.trBase[2] ), 0 },
	{ NETF( pos.trDelta[0] ), 0 },
	{ NETF( pos.trDelta[1] ), 0 },
	{ NETF( pos.trDelta[2] ), 0 },
	{ NETF( apos.trType ), 8 },
	{ NETF( apos.trTime ), 32 },
	{ NETF( apos.trDuration ), 32 },
	{ NETF( apos.trBase[0] ), 0 },
	{ NETF( apos.trBase[1] ), 0 },
	{ NETF( apos.trBase[2] ), 0 },
	{ NETF( apos.trDelta[0] ), 0 },
	{ NETF( apos.trDelta[1] ), 0 },
	{ NETF( apos.trDelta[2] ), 0 },
	{ NETF( time ), 32 },
	{ NETF( time2 ), 32 },
	{ NETF( origin[0] ), 0 },
	{ NETF( origin[1] ), 0 },
	{ NETF( origin[2] ), 0 },
	{ NETF( origin2[0] ), 0 },
	{ NETF( origin2[1] ), 0 },
	{ NETF( origin2[2] ), 0 },
	{ NETF( angles[0] ), 0 },
	{ NETF( angles[1] ), 0 },
	{ NETF( angles[2] ), 0 },
	{ NETF( angles2[0] ), 0 },
	{ NETF( angles2[1] ), 0 },
	{ NETF( angles2[2] ), 0 },
	{ NETF( otherEntityNum ), GENTITYNUM_BITS },
	{ NETF( otherEntityNum2 ), GENTITYNUM_BITS },
	{ NETF( groundEntityNum ), GENTITYNUM_BITS },
	{ NETF( loopSound ), 16 },
	{ NETF( constantLight ), 32 },
	{ NETF( modelindex ), 8 },
	{ NETF( modelindex2 ), 8 },
	{ NETF( frame ), 16 },
	{ NETF( clientNum ), 8 },
	{ NETF( solid ), 24 },
	{ NETF( event ), 10 },
	{ NETF( eventParm ), 8 },
	{ NETF( powerups ), 16 },
	{ NETF( weapon ), 8 },
	{ NETF( legsAnim ), 8 },
	{ NETF( torsoAnim ), 8 }
};

netField_t stef_playerStateFields[STEF_NUM_PLAYERSTATE_FIELDS] = {
	{ PSF( commandTime ), 32 },
	{ PSF( pm_type ), 8 },
	{ PSF( bobCycle ), 8 },
	{ PSF( pm_flags ), 16 },
	{ PSF( pm_time ), -16 },
	{ PSF( origin[0] ), 0 },
	{ PSF( origin[1] ), 0 },
	{ PSF( origin[2] ), 0 },
	{ PSF( velocity[0] ), 0 },
	{ PSF( velocity[1] ), 0 },
	{ PSF( velocity[2] ), 0 },
	{ PSF( weaponTime ), -16 },
	{ PSF( gravity ), 16 },
	{ PSF( speed ), 16 },
	{ PSF( delta_angles[0] ), 16 },
	{ PSF( delta_angles[1] ), 16 },
	{ PSF( delta_angles[2] ), 16 },
	{ PSF( groundEntityNum ), GENTITYNUM_BITS },
	{ PSF( legsTimer ), 8 },
	{ PSF( torsoTimer ), 12 },
	{ PSF( legsAnim ), 8 },
	{ PSF( torsoAnim ), 8 },
	{ PSF( movementDir ), 4 },
	{ PSF( eFlags ), 16 },
	{ PSF( eventSequence ), 16 },
	{ PSF( events[0] ), 8 },
	{ PSF( events[1] ), 8 },
	{ PSF_IN( events[2], grapplePoint[0] ), 8 },
	{ PSF_IN( events[3], grapplePoint[1] ), 8 },
	{ PSF( eventParms[0] ), 8 },
	{ PSF( eventParms[1] ), 8 },
	{ PSF_IN( eventParms[2], grapplePoint[2] ), 8 },
	{ PSF_IN( eventParms[3], generic1 ), 8 },
	{ PSF( externalEvent ), 10 },
	{ PSF( externalEventParm ), 8 },
	{ PSF( clientNum ), 8 },
	{ PSF( weapon ), 5 },
	{ PSF( weaponstate ), 4 },
	{ PSF( viewangles[0] ), 0 },
	{ PSF( viewangles[1] ), 0 },
	{ PSF( viewangles[2] ), 0 },
	{ PSF( viewheight ), -8 },
	{ PSF( damageEvent ), 8 },
	{ PSF( damageYaw ), 8 },
	{ PSF( damagePitch ), 8 },
	{ PSF( damageCount ), 8 },
	{ PSF_IN( damageShieldCount, jumppad_frame ), 8 },
	{ PSF_IN( introTime, pmove_framecount ), 32 }
};

/*
=============================================================================

protocol 24: bits

=============================================================================
*/

void STEF_WriteBits( msg_t *msg, int value, int bits )
{
	if ( msg->bit + bits > msg->maxsize * 8 ) {
		msg->overflowed = qtrue;
		return;
	}
	if ( bits < 32 )
		value &= ( 1 << bits ) - 1;

	while ( bits ) {
		const int used = msg->bit & 7;
		const int at = msg->bit >> 3;
		int put = 8 - used;

		if ( put > bits )
			put = bits;
		msg->data[at] &= ( 1 << used ) - 1;
		msg->data[at] |= ( value & ( ( 1 << put ) - 1 ) ) << used;
		value >>= put;
		bits -= put;
		msg->bit += put;
	}
	msg->cursize = ( msg->bit + 7 ) >> 3;
}

int STEF_ReadBits( msg_t *msg, int bits )
{
	unsigned value = 0;
	int got = 0;

	if ( msg->bit + bits > msg->cursize * 8 ) {
		msg->readcount = msg->cursize + 1;
		return 0;
	}
	while ( got < bits ) {
		const int used = msg->bit & 7;
		int get = 8 - used;

		if ( get > bits - got )
			get = bits - got;
		value |= (unsigned)( ( msg->data[msg->bit >> 3] >> used ) & ( ( 1 << get ) - 1 ) ) << got;
		msg->bit += get;
		got += get;
	}
	msg->readcount = ( msg->bit + 7 ) >> 3;
	return (int)value;
}

/* Text and data begin on a byte, and not on the next one but the one after:
 * the original counts the byte the last bits went in as still to be begun. */
void STEF_AlignWrite( msg_t *msg )
{
	if ( !( msg->bit & 7 ) )
		return;
	if ( msg->cursize < msg->maxsize )
		msg->data[msg->cursize] = 0;
	msg->bit = ++msg->cursize << 3;
}

void STEF_AlignRead( msg_t *msg )
{
	if ( msg->bit & 7 )
		msg->bit = ++msg->readcount << 3;
}

/*
=============================================================================

protocol 24: entities

=============================================================================
*/

#define	FLOAT_INT_BITS	13
#define	FLOAT_INT_BIAS	( 1 << ( FLOAT_INT_BITS - 1 ) )

#define VECTOR_INDEX_BITS	5
#define VECTOR_BYTES		( ( STEF_NUM_ENTITYSTATE_FIELDS + 7 ) / 8 )
#define NUM_VECTORS			( ( 1 << VECTOR_INDEX_BITS ) - 1 )	/* that number: spelled out */

/* the vectors of changes that come up most have a number */
static const byte stef_vectors[NUM_VECTORS][VECTOR_BYTES] = {
	{ 0x60, 0x80, 0x00, 0x00, 0x00, 0x00, 0x00 },
	{ 0x60, 0xc0, 0x00, 0x00, 0x00, 0x00, 0x00 },
	{ 0x60, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00 },
	{ 0x40, 0x80, 0x00, 0x00, 0x00, 0x00, 0x00 },
	{ 0x20, 0x80, 0x00, 0x00, 0x00, 0x00, 0x00 },
	{ 0x02, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00 },
	{ 0x20, 0xc0, 0x00, 0x00, 0x00, 0x00, 0x00 },
	{ 0x40, 0xc0, 0x00, 0x00, 0x00, 0x00, 0x00 },
	{ 0x60, 0x40, 0x00, 0x00, 0x00, 0x00, 0x00 },
	{ 0x20, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00 },
	{ 0x40, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00 },
	{ 0x60, 0x80, 0x00, 0x00, 0x00, 0x10, 0x00 },
	{ 0x60, 0x80, 0x00, 0x00, 0x01, 0x00, 0x00 },
	{ 0x00, 0x00, 0x00, 0x00, 0x00, 0x10, 0x00 },
	{ 0x00, 0xc0, 0x00, 0x00, 0x00, 0x00, 0x00 },
	{ 0xe0, 0xc0, 0x00, 0x00, 0x00, 0x00, 0x00 },
	{ 0x60, 0xc0, 0x00, 0x00, 0x01, 0x00, 0x00 },
	{ 0x60, 0xc0, 0x00, 0x00, 0x00, 0x10, 0x00 },
	{ 0x00, 0x80, 0x00, 0x00, 0x00, 0x00, 0x00 },
	{ 0x60, 0xc0, 0x00, 0x00, 0x01, 0x00, 0x01 },
	{ 0x60, 0xc0, 0x00, 0x00, 0x00, 0x10, 0x02 },
	{ 0x60, 0x80, 0x00, 0x00, 0x01, 0x00, 0x01 },
	{ 0x60, 0x00, 0x00, 0x00, 0x00, 0x10, 0x00 },
	{ 0xe1, 0x00, 0xc0, 0x01, 0x90, 0x00, 0x00 },
	{ 0xed, 0x07, 0x00, 0x00, 0x00, 0x30, 0x00 },
	{ 0x60, 0xc0, 0x00, 0x00, 0x00, 0x00, 0x02 },
	{ 0x62, 0xc0, 0x00, 0x00, 0x00, 0x00, 0x02 },
	{ 0x02, 0x00, 0x00, 0x00, 0x00, 0x10, 0x00 },
	{ 0xe0, 0x80, 0x00, 0x00, 0x00, 0x00, 0x00 },
	{ 0xe0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00 },
	{ 0x60, 0x80, 0x00, 0x00, 0x00, 0x00, 0x02 }
};

static void STEF_VectorBits( msg_t *msg, byte *vector, qboolean write )
{
	int i;

	for ( i = 0; i < STEF_NUM_ENTITYSTATE_FIELDS; i += 8 ) {
		const int left = STEF_NUM_ENTITYSTATE_FIELDS - i;
		const int bits = left < 8 ? left : 8;

		if ( write )
			MSG_WriteBits( msg, vector[i >> 3], bits );
		else
			vector[i >> 3] = MSG_ReadBits( msg, bits );
	}
}

/* what follows the entity's number and that it is not removed */
void STEF_WriteDeltaEntity( msg_t *msg, const entityState_t *from,
	const entityState_t *to, qboolean force )
{
	const netField_t *field;
	byte vector[VECTOR_BYTES];
	int i, index;
	qboolean changed = qfalse;

	Com_Memset( vector, 0, sizeof( vector ) );
	for ( i = 0, field = stef_entityStateFields; i < STEF_NUM_ENTITYSTATE_FIELDS; i++, field++ ) {
		if ( *(const int *)( (const byte *)from + field->offset )
			!= *(const int *)( (const byte *)to + field->offset ) ) {
			vector[i >> 3] |= 1 << ( i & 7 );
			changed = qtrue;
		}
	}

	if ( !changed && !force )
		return;
	MSG_WriteBits( msg, to->number, GENTITYNUM_BITS );
	MSG_WriteBits( msg, 0, 1 );		/* not removed */
	MSG_WriteBits( msg, changed, 1 );
	if ( !changed )
		return;

	for ( index = 0; index < NUM_VECTORS; index++ )
		if ( !memcmp( vector, stef_vectors[index], sizeof( vector ) ) )
			break;
	MSG_WriteBits( msg, index, VECTOR_INDEX_BITS );
	if ( index == NUM_VECTORS )
		STEF_VectorBits( msg, vector, qtrue );

	for ( i = 0, field = stef_entityStateFields; i < STEF_NUM_ENTITYSTATE_FIELDS; i++, field++ ) {
		const int *value = (const int *)( (const byte *)to + field->offset );

		if ( !( vector[i >> 3] & ( 1 << ( i & 7 ) ) ) )
			continue;
		if ( field->bits ) {
			MSG_WriteBits( msg, *value, field->bits );
		} else {
			const float full = *(const float *)value;
			const int trunc = (int)full;

			if ( trunc == full && trunc + FLOAT_INT_BIAS >= 0
				&& trunc + FLOAT_INT_BIAS < ( 1 << FLOAT_INT_BITS ) ) {
				MSG_WriteBits( msg, 0, 1 );
				MSG_WriteBits( msg, trunc + FLOAT_INT_BIAS, FLOAT_INT_BITS );
			} else {
				MSG_WriteBits( msg, 1, 1 );
				MSG_WriteBits( msg, *value, 32 );
			}
		}
	}
}

/* what follows that the entity is not removed and has changed */
void STEF_ReadDeltaEntity( msg_t *msg, const entityState_t *from, entityState_t *to, int number )
{
	const netField_t *field;
	byte vector[VECTOR_BYTES];
	int i, index;

	*to = *from;
	to->number = number;

	index = MSG_ReadBits( msg, VECTOR_INDEX_BITS );
	if ( index == NUM_VECTORS )
		STEF_VectorBits( msg, vector, qfalse );
	else
		Com_Memcpy( vector, stef_vectors[index], sizeof( vector ) );

	for ( i = 0, field = stef_entityStateFields; i < STEF_NUM_ENTITYSTATE_FIELDS; i++, field++ ) {
		int *value = (int *)( (byte *)to + field->offset );

		if ( !( vector[i >> 3] & ( 1 << ( i & 7 ) ) ) )
			continue;
		if ( field->bits )
			*value = MSG_ReadBits( msg, field->bits );
		else if ( MSG_ReadBits( msg, 1 ) )
			*value = MSG_ReadBits( msg, 32 );
		else
			*(float *)value = MSG_ReadBits( msg, FLOAT_INT_BITS ) - FLOAT_INT_BIAS;
	}
}

/*
=============================================================================

protocol 24: packets

=============================================================================
*/

#define	SCRAMBLE_START	6

/* Everything after a packet's sequence number and qport is scrambled. */
void STEF_ScramblePacket( msg_t *msg, qboolean unscramble )
{
	int			seq[MAX_MSGLEN_STEF_PACKET];
	unsigned	seed;
	int			i, n, mask;
	const int	size = msg->cursize;
	byte		*data = msg->data;

	if ( size <= SCRAMBLE_START || size > MAX_MSGLEN_STEF_PACKET )
		return;

	Com_Memcpy( &i, data, 4 );
	seed = ( (unsigned)LittleLong( i ) * 3 ) ^ ( size * 123 ) ^ 0x87243987;
	for ( i = 0; i < size; i++ ) {
		seed = 69069 * seed + 1;
		seq[i] = (int)seed;
	}
	for ( mask = 1; mask < size - SCRAMBLE_START; mask = ( mask << 1 ) + 1 )
		;
	mask >>= 1;

	if ( !unscramble )
		for ( i = SCRAMBLE_START; i < size; i++ )
			data[i] ^= (byte)seq[i];
	for ( n = SCRAMBLE_START; n < size; n++ ) {
		int		j;
		byte	swap;

		i = unscramble ? size - 1 - ( n - SCRAMBLE_START ) : n;
		j = SCRAMBLE_START + ( seq[i] & mask );
		swap = data[j];
		data[j] = data[i];
		data[i] = swap;
	}
	if ( unscramble )
		for ( i = SCRAMBLE_START; i < size; i++ )
			data[i] ^= (byte)seq[i];
}
