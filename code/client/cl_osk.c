/*
 * On-screen keyboard for the gamepad.
 *
 * Menus have text fields (player name, server address, file names) that a
 * gamepad has no way to fill. While a menu has the pad, Y opens this
 * keyboard over it: the D-pad or stick picks a key, A types it into the
 * field the menu has focused, X deletes, L shifts, R types a space, L2 and
 * R2 put the field's cursor at its start or end, Start presses Enter, B or
 * Y closes it. Characters reach the menu as SE_CHAR
 * events, the same way a real keyboard's do, so any field takes them.
 */

#include "client.h"
#include "../qcommon/engine.h"

#define OSK_COLS	10
#define OSK_ROWS	5
#define OSK_CELL_W	48
#define OSK_CELL_H	28
/* in the 640x480 screen the menus draw on */
#define OSK_X		( ( 640 - OSK_COLS * OSK_CELL_W ) / 2 )
#define OSK_Y		( 480 - OSK_ROWS * OSK_CELL_H - 34 )

/* the bottom row's wide keys, by column */
enum { OSK_KEY_SHIFT = 1, OSK_KEY_SPACE, OSK_KEY_DELETE, OSK_KEY_ENTER };

static const char osk_chars[2][OSK_ROWS - 1][OSK_COLS + 1] = {
	{ "1234567890", "qwertyuiop", "asdfghjkl.", "zxcvbnm_-/" },
	{ "!@#$%^&*()", "QWERTYUIOP", "ASDFGHJKL:", "ZXCVBNM?=\\" }
};

typedef struct {
	int		open;
	int		placed;		/* row and col hold a position */
	int		row, col;
	int		shift;
} oskState_t;

static oskState_t osk;

/* the bottom row's key under a column, and the first column of each */
static int OSK_BottomKey( int col ) {
	if ( col < 2 )
		return OSK_KEY_SHIFT;
	if ( col < 6 )
		return OSK_KEY_SPACE;
	if ( col < 8 )
		return OSK_KEY_DELETE;
	return OSK_KEY_ENTER;
}

static const int osk_bottom_first[5] = { 0, 0, 2, 6, 8 };
static const int osk_bottom_cols[5]  = { 0, 2, 4, 2, 2 };
static const char * const osk_bottom_label[5] = { "", "SHIFT", "SPACE", "DEL", "ENTER" };

qboolean OSK_IsOpen( void ) {
	return osk.open ? qtrue : qfalse;
}

void OSK_Open( void ) {
	osk.open  = 1;
	osk.shift = 0;
	if ( !osk.placed ) {
		/* start on the letters; later it opens where it was left */
		osk.placed = 1;
		osk.row = 1;
		osk.col = 0;
	}
}

void OSK_Close( void ) {
	osk.open = 0;
}

static void OSK_Char( int ch, int time ) {
	Com_QueueEvent( time, SE_CHAR, ch, 0, 0, NULL );
}

static void OSK_Press( int time ) {
	if ( osk.row < OSK_ROWS - 1 ) {
		OSK_Char( osk_chars[osk.shift][osk.row][osk.col], time );
		osk.shift = 0;	/* shift holds for one character, as on a phone */
		return;
	}
	switch ( OSK_BottomKey( osk.col ) ) {
	case OSK_KEY_SHIFT:
		osk.shift ^= 1;
		break;
	case OSK_KEY_SPACE:
		OSK_Char( ' ', time );
		break;
	case OSK_KEY_DELETE:
		OSK_Char( 'h' - 'a' + 1, time );	/* backspace, as fields take it */
		break;
	default:
		Com_QueueEvent( time, SE_KEY, K_ENTER, qtrue, 0, NULL );
		Com_QueueEvent( time, SE_KEY, K_ENTER, qfalse, 0, NULL );
		break;
	}
}

static void OSK_Move( int drow, int dcol ) {
	if ( drow ) {
		osk.row = ( osk.row + drow + OSK_ROWS ) % OSK_ROWS;
		return;
	}
	if ( osk.row == OSK_ROWS - 1 ) {
		/* the wide keys step as one */
		int k = OSK_BottomKey( osk.col ) + dcol;
		if ( k < OSK_KEY_SHIFT )
			k = OSK_KEY_ENTER;
		else if ( k > OSK_KEY_ENTER )
			k = OSK_KEY_SHIFT;
		osk.col = osk_bottom_first[k];
		return;
	}
	osk.col = ( osk.col + dcol + OSK_COLS ) % OSK_COLS;
}

/*
 * A pad button, given as the key the pad sends in a menu. Only presses
 * act; the arrows repeat as they do in menus.
 */
void OSK_PadKey( int key, qboolean down, int time ) {
	if ( !osk.open || !down )
		return;
	switch ( key ) {
	case K_UPARROW:		OSK_Move( -1, 0 ); break;
	case K_DOWNARROW:	OSK_Move( 1, 0 ); break;
	case K_LEFTARROW:	OSK_Move( 0, -1 ); break;
	case K_RIGHTARROW:	OSK_Move( 0, 1 ); break;
	case K_ENTER:		OSK_Press( time ); break;
	case K_BACKSPACE:	OSK_Char( 'h' - 'a' + 1, time ); break;
	case K_PGUP:		osk.shift ^= 1; break;
	case K_PGDN:		OSK_Char( ' ', time ); break;
	case K_KP_ENTER:
		Com_QueueEvent( time, SE_KEY, K_ENTER, qtrue, 0, NULL );
		Com_QueueEvent( time, SE_KEY, K_ENTER, qfalse, 0, NULL );
		break;
	case K_HOME:
	case K_END:
		/* the field's cursor to its start or end */
		Com_QueueEvent( time, SE_KEY, key, qtrue, 0, NULL );
		Com_QueueEvent( time, SE_KEY, key, qfalse, 0, NULL );
		break;
	case K_ESCAPE:		OSK_Close(); break;
	default:			break;
	}
}

static void OSK_Label( float x, float y, float w, const char *s, const float *color ) {
	int		len = (int)strlen( s );

	SCR_DrawStringExt( (int)( x + ( w - len * BIGCHAR_WIDTH ) / 2 ),
		(int)( y + ( OSK_CELL_H - BIGCHAR_HEIGHT ) / 2 ), BIGCHAR_WIDTH, s,
		(float *)color, qtrue, qtrue );
}

void OSK_Draw( void ) {
	static const float panel[4]  = { 0.0f, 0.0f, 0.0f, 0.85f };
	static const float cell[4]   = { 0.18f, 0.22f, 0.30f, 0.9f };
	static const float picked[4] = { 0.95f, 0.70f, 0.15f, 1.0f };
	static const float on[4]     = { 0.45f, 0.35f, 0.10f, 0.9f };
	static const float text[4]   = { 1.0f, 1.0f, 1.0f, 1.0f };
	static const float dark[4]   = { 0.0f, 0.0f, 0.0f, 1.0f };
	static const float hint[4]   = { 0.8f, 0.8f, 0.8f, 1.0f };
	int		r, c, k;
	char	s[2];

	if ( !osk.open )
		return;

	SCR_FillRect( OSK_X - 8, OSK_Y - 8, OSK_COLS * OSK_CELL_W + 16,
		OSK_ROWS * OSK_CELL_H + 38, panel );
	s[1] = '\0';
	for ( r = 0; r < OSK_ROWS - 1; r++ ) {
		for ( c = 0; c < OSK_COLS; c++ ) {
			float	x = OSK_X + c * OSK_CELL_W, y = OSK_Y + r * OSK_CELL_H;
			int		sel = r == osk.row && c == osk.col;

			SCR_FillRect( x + 2, y + 2, OSK_CELL_W - 4, OSK_CELL_H - 4, sel ? picked : cell );
			s[0] = osk_chars[osk.shift][r][c];
			OSK_Label( x, y, OSK_CELL_W, s, sel ? dark : text );
		}
	}
	for ( k = OSK_KEY_SHIFT; k <= OSK_KEY_ENTER; k++ ) {
		float	x = OSK_X + osk_bottom_first[k] * OSK_CELL_W;
		float	y = OSK_Y + ( OSK_ROWS - 1 ) * OSK_CELL_H;
		float	w = osk_bottom_cols[k] * OSK_CELL_W;
		int		sel = osk.row == OSK_ROWS - 1 && OSK_BottomKey( osk.col ) == k;
		const float *bg = sel ? picked : ( k == OSK_KEY_SHIFT && osk.shift ? on : cell );

		SCR_FillRect( x + 2, y + 2, w - 4, OSK_CELL_H - 4, bg );
		OSK_Label( x, y, w, osk_bottom_label[k], sel ? dark : text );
	}
	SCR_DrawStringExt( OSK_X, OSK_Y + OSK_ROWS * OSK_CELL_H + 8, SMALLCHAR_WIDTH,
		"A type X delete L shift R space L2/R2 start/end START enter B close",
		(float *)hint, qtrue, qtrue );
}

SS_REGIONS( SS_ClOsk ) {
	SS_VAR( osk );
}
