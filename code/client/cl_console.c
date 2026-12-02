/*
===========================================================================
Copyright (C) 1999-2005 Id Software, Inc.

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
// console.c

#include "client.h"
#include "con_select.h"

#define  DEFAULT_CONSOLE_WIDTH 78
#define  MAX_CONSOLE_WIDTH 120

#define  NUM_CON_TIMES  64

#define  CON_TEXTSIZE   65536

int bigchar_width;
int bigchar_height;
int smallchar_width;
int smallchar_height;

typedef struct {
	qboolean	initialized;

	short	text[CON_TEXTSIZE];
	int		current;		// line where next message will be printed
	int		x;				// offset in current line for next print
	int		display;		// bottom of console displays this line

	int 	linewidth;		// characters across screen
	int		totallines;		// total lines in console scrollback

	float	xadjust;		// for wide aspect screens

	float	displayFrac;	// aproaches finalFrac at scr_conspeed
	float	finalFrac;		// 0.0 to 1.0 lines of console to display
	float	userFrac;		// based on con_height* cvars, different with modifier keys

	int		vislines;		// in scanlines

	int		times[NUM_CON_TIMES];	// cls.realtime time the line was generated
								// for transparent notify lines
	vec4_t	color;

	int		viswidth;
	int		vispage;

	qboolean carriageReturn;
	qboolean newline;

	char prefix[9];			// fixed width prefix, hh:mm:ss
	char date[11];			// fixed width date, YYYY-MM-DD

	// how each row of text[] came to be (CONWRAP_*), indexed like the rows: line % totallines
	byte	wrap[CON_TEXTSIZE];
	int		pendingWrap;	// for the row that con.newline will start
	unsigned short used[CON_TEXTSIZE];	// cells printed to in each row, indexed the same way

	// mouse (con_mouse)
	float	mouseX, mouseY;	// in screen pixels
	qboolean mouseDraw;		// the position comes from relative movement: there is no system cursor, draw one
	qboolean mouseMoved;	// there is a position at all
	int		textBaseY;		// screen y of the lowest row of text as last drawn...
	int		textBaseLine;	// ...and which line that was

	qboolean selecting;		// mouse1 is down
	qboolean selected;		// selAnchor .. selCursor is a selection
	conPos_t selAnchor;		// where the button went down
	conPos_t selCursor;		// where the mouse is, or was when the button came up
	qboolean selWords;		// started by a double click: extends by whole words
	int		clickTime;		// cls.realtime of the last mouse1 press
	conPos_t clickPos;
	int		scrollTime;		// last automatic scroll while dragging past the edge
} console_t;

extern  qboolean    chat_team;
extern  int         chat_playerNum;

console_t	con;

cvar_t		*con_timestamp;
cvar_t		*con_conspeed;
cvar_t		*con_autoclear;
cvar_t		*con_notifytime;
cvar_t		*con_notifylines;
cvar_t		*con_notifyx;
cvar_t		*con_notifyy;
cvar_t		*con_notifykeep;
cvar_t		*con_scale;
cvar_t		*con_height;
cvar_t		*con_heightShift;
cvar_t		*con_heightCtrl;
cvar_t		*con_heightAlt;
cvar_t		*con_timedisplay;
cvar_t		*con_mouse;
cvar_t		*con_paste_newline;
static qboolean con_timedisplay_show = qfalse;

static void Con_ClearSelection( void );

int			g_console_field_width;

#ifdef USE_PCRE2
#define PCRE2_CODE_UNIT_WIDTH 8
#include <pcre2.h>

#define		MAX_CON_FILTERS 10
static	cvar_t* con_filters[MAX_CON_FILTERS];
static	cvar_t* con_filter;
static	pcre2_code* con_filters_compiled[MAX_CON_FILTERS];
static	pcre2_match_data* con_filters_match_data[MAX_CON_FILTERS];

/*
================
Con_ShowPCREVersion_f
================
*/
static void Con_ShowPCREVersion_f( void ) {
	const int len = pcre2_config(PCRE2_CONFIG_VERSION, NULL);
	char* const version = malloc(len);
	pcre2_config(PCRE2_CONFIG_VERSION, version);
	Com_Printf( "%s\n", version );
	free(version);
}


/*
===============
Con_UpdateFilters

Prepares regular expressions in con_filter* cvars for matching.
Executed on init and on every console print.
Doesn't do anything if filter cvars have not been changed since last run.
===============
*/
static void Con_UpdateFilters( void ) {
	int		i;
	int errnumber;
	PCRE2_SIZE erroffset;
	cvar_t* cvar;
	pcre2_code** regex;
	pcre2_match_data** match_data;

	for ( i = 0; i < MAX_CON_FILTERS; ++i ) {
		cvar = con_filters[i];
		if (!cvar || !cvar->modified) {
			continue;
		}
		cvar->modified = qfalse;

		regex = con_filters_compiled + i;
		match_data = con_filters_match_data + i;
		pcre2_code_free(*regex);
		pcre2_match_data_free(*match_data);
		*regex = NULL;
		*match_data = NULL;

		const PCRE2_SIZE pattern_len = (PCRE2_SIZE)strlen(cvar->string);
		if (!pattern_len) {
			continue;
		}

		*regex = pcre2_compile((PCRE2_SPTR)cvar->string, pattern_len, 0, &errnumber, &erroffset, NULL);
		if (!*regex) {
			PCRE2_UCHAR buffer[256];
			pcre2_get_error_message(errnumber, buffer, sizeof(buffer));
			Com_Printf( S_COLOR_YELLOW "Failed to compile %s at character %i: %s\n", cvar->name, (int)erroffset, (const char*)buffer );
			Cvar_Set(cvar->name, "");
			cvar->modified = qfalse;
			continue;
		}
		*match_data = pcre2_match_data_create_from_pattern(*regex, NULL);
	}
}


/*
===============
Con_CheckFilters

Check if a string is a match for any of the regular expressions in con_filter* cvars.
===============
*/
static qboolean Con_CheckFilters( const char* txt ) {
	int		i;
	char txt_nocolor[MAXPRINTMSG];
	pcre2_code* regex;
	pcre2_match_data* match_data;

	Con_UpdateFilters();

	Q_strncpyz( txt_nocolor, txt, sizeof( txt_nocolor ) );
	Q_DecolorStr( txt_nocolor );

	const PCRE2_SPTR subject = (PCRE2_SPTR)txt_nocolor;
	const PCRE2_SIZE subject_len = (PCRE2_SIZE)strlen(txt_nocolor);

	for ( i = 0; i < MAX_CON_FILTERS; ++i ) {
		regex = con_filters_compiled[i];
		if ( !regex ) continue;
		match_data = con_filters_match_data[i];
		assert( match_data );
		if ( pcre2_match( regex, subject, subject_len, 0, 0, match_data, NULL ) >= 0 ) {
			return qtrue;
		}
	}

	return qfalse;
}


/*
===============
Con_InitFilters
===============
*/
static void Con_InitFilters( void ) {
	int		i;
	con_filter = Cvar_Get( "con_filter", "0", CVAR_ARCHIVE_ND );
	for ( i = 0; i < MAX_CON_FILTERS; ++i ) {
		con_filters[i] = Cvar_Get(va("con_filter%i", i), "", CVAR_ARCHIVE_ND);
	}
	Con_UpdateFilters();
}
#endif /* USE_PCRE2 */

/*
================
Con_ToggleConsole_f
================
*/
void Con_ToggleConsole_f( void ) {
	// Can't toggle the console when it's the only thing available
	if ( cls.state == CA_DISCONNECTED && Key_GetCatcher() == KEYCATCH_CONSOLE ) {
		return;
	}

	if ( con_autoclear->integer ) {
		Field_Clear( &g_consoleField );
	}

	Con_ResetFieldWidth();

	if (!con_notifykeep->integer) {
		Con_ClearNotify();
	}

	if ( keys[K_SHIFT].down )	{
		con.userFrac = con_heightShift->value;
	}
	else if ( keys[K_CTRL].down )	{
		con.userFrac = con_heightCtrl->value;
	}
	else if ( keys[K_ALT].down )	{
		con.userFrac = con_heightAlt->value;
	}
	else {
		con.userFrac = con_height->value;
	}

	Key_SetCatcher( Key_GetCatcher() ^ KEYCATCH_CONSOLE );
}


/*
================
Con_MessageMode_f
================
*/
static void Con_MessageMode_f( void ) {
	chat_playerNum = -1;
	chat_team = qfalse;
	Field_Clear( &chatField );
	chatField.widthInChars = 30;

	Key_SetCatcher( Key_GetCatcher() ^ KEYCATCH_MESSAGE );
}


/*
================
Con_MessageMode2_f
================
*/
static void Con_MessageMode2_f( void ) {
	chat_playerNum = -1;
	chat_team = qtrue;
	Field_Clear( &chatField );
	chatField.widthInChars = 25;
	Key_SetCatcher( Key_GetCatcher() ^ KEYCATCH_MESSAGE );
}


/*
================
Con_MessageMode3_f
================
*/
static void Con_MessageMode3_f( void ) {
	chat_playerNum = cgvm ? VM_Call( cgvm, 0, CG_CROSSHAIR_PLAYER ) : -1;
	if ( chat_playerNum < 0 || chat_playerNum >= MAX_CLIENTS ) {
		chat_playerNum = -1;
		return;
	}
	chat_team = qfalse;
	Field_Clear( &chatField );
	chatField.widthInChars = 30;
	Key_SetCatcher( Key_GetCatcher() ^ KEYCATCH_MESSAGE );
}


/*
================
Con_MessageMode4_f
================
*/
static void Con_MessageMode4_f( void ) {
	chat_playerNum = cgvm ? VM_Call( cgvm, 0, CG_LAST_ATTACKER ) : -1;
	if ( chat_playerNum < 0 || chat_playerNum >= MAX_CLIENTS ) {
		chat_playerNum = -1;
		return;
	}
	chat_team = qfalse;
	Field_Clear( &chatField );
	chatField.widthInChars = 30;
	Key_SetCatcher( Key_GetCatcher() ^ KEYCATCH_MESSAGE );
}


/*
================
Con_Clear_f
================
*/
static void Con_Clear_f( void ) {
	int		i;

	for ( i = 0 ; i < con.linewidth ; i++ ) {
		con.text[i] = ( ColorIndex( COLOR_WHITE ) << 8 ) | ' ';
	}

	con.x = 0;
	con.current = 0;
	con.carriageReturn = qfalse;
	con.newline = qtrue;
	con.pendingWrap = CONWRAP_NONE;
	Com_Memset( con.wrap, CONWRAP_NONE, sizeof( con.wrap ) );
	Com_Memset( con.used, 0, sizeof( con.used ) );
	Con_ClearSelection();

	Con_Bottom();		// go to end
}


/*
================
Con_Dump_f

Save the console contents out to a file
================
*/
static void Con_Dump_f( void )
{
	int		l, x, i, n;
	short	*line;
	fileHandle_t	f;
	int		bufferlen;
	char	*buffer;
	char	filename[ MAX_OSPATH ];
	const char *ext;

	if ( Cmd_Argc() != 2 )
	{
		Com_Printf( "usage: condump <filename>\n" );
		return;
	}

	Q_strncpyz( filename, Cmd_Argv( 1 ), sizeof( filename ) );
	COM_DefaultExtension( filename, sizeof( filename ), ".txt" );

	if ( !FS_AllowedExtension( filename, qfalse, &ext ) ) {
		Com_Printf( "%s: Invalid filename extension '%s'.\n", __func__, ext );
		return;
	}

	f = FS_FOpenFileWrite( filename );
	if ( f == FS_INVALID_HANDLE )
	{
		Com_Printf( "ERROR: couldn't open %s.\n", filename );
		return;
	}

	Com_Printf( "Dumped console text to %s.\n", filename );

	if ( con.current >= con.totallines ) {
		n = con.totallines;
		l = con.current + 1;
	} else {
		n = con.current + 1;
		l = 0;
	}

	bufferlen = con.linewidth + ARRAY_LEN( Q_NEWLINE ) * sizeof( char );
	buffer = Hunk_AllocateTempMemory( bufferlen );

	// write the remaining lines
	buffer[ bufferlen - 1 ] = '\0';

	for ( i = 0; i < n ; i++, l++ )
	{
		line = con.text + (l % con.totallines) * con.linewidth;
		// store line
		for( x = 0; x < con.linewidth; x++ )
			buffer[ x ] = line[ x ] & 0xff;
		buffer[ con.linewidth ] = '\0';
		// terminate on ending space characters
		for ( x = con.linewidth - 1 ; x >= 0 ; x-- ) {
			if ( buffer[ x ] == ' ' )
				buffer[ x ] = '\0';
			else
				break;
		}
		Q_strcat( buffer, bufferlen, Q_NEWLINE );
		FS_Write( buffer, strlen( buffer ), f );
	}

	Hunk_FreeTempMemory( buffer );
	FS_FCloseFile( f );
}


/*
================
Con_ClearNotify
================
*/
void Con_ClearNotify( void ) {
	int		i;

	for ( i = 0 ; i < NUM_CON_TIMES ; i++ ) {
		con.times[i] = 0;
	}
}


/*
================
Con_CheckResize

If the line width has changed, reformat the buffer.
================
*/
void Con_CheckResize( void )
{
	int		i, j, width, oldwidth, oldtotallines, oldcurrent, numlines, numchars;
	short	tbuf[CON_TEXTSIZE], *src, *dst;
	static int old_width, old_vispage;
	int		vispage;
	float	scale;

	if ( con.viswidth == cls.glconfig.vidWidth && !con_scale->modified ) {
		return;
	}

	scale = con_scale->value;

	con.viswidth = cls.glconfig.vidWidth;

	smallchar_width = SMALLCHAR_WIDTH * scale * cls.con_factor;
	smallchar_height = SMALLCHAR_HEIGHT * scale * cls.con_factor;
	bigchar_width = BIGCHAR_WIDTH * scale * cls.con_factor;
	bigchar_height = BIGCHAR_HEIGHT * scale * cls.con_factor;

	if ( cls.glconfig.vidWidth == 0 ) // video hasn't been initialized yet
	{
		g_console_field_width = DEFAULT_CONSOLE_WIDTH;
		width = DEFAULT_CONSOLE_WIDTH * scale;
		con.linewidth = width;
		con.totallines = CON_TEXTSIZE / con.linewidth;
		con.vispage = 4;

		Con_Clear_f();
	}
	else
	{
		width = ((cls.glconfig.vidWidth / smallchar_width) - 2);

		g_console_field_width = width;
		Con_ResetFieldWidth();

		if ( width > MAX_CONSOLE_WIDTH )
			width = MAX_CONSOLE_WIDTH;

		vispage = cls.glconfig.vidHeight / ( smallchar_height * 2 ) - 1;

		if ( old_vispage == vispage && old_width == width )
			return;

		oldwidth = con.linewidth;
		oldtotallines = con.totallines;
		oldcurrent = con.current;

		con.linewidth = width;
		con.totallines = CON_TEXTSIZE / con.linewidth;
		con.vispage = vispage;

		old_vispage = vispage;
		old_width = width;

		numchars = oldwidth;
		if ( numchars > con.linewidth )
			numchars = con.linewidth;

		if ( oldcurrent > oldtotallines )
			numlines = oldtotallines;
		else
			numlines = oldcurrent + 1;

		if ( numlines > con.totallines )
			numlines = con.totallines;

		Com_Memcpy( tbuf, con.text, CON_TEXTSIZE * sizeof( short ) );

		for ( i = 0; i < CON_TEXTSIZE; i++ )
			con.text[i] = (ColorIndex(COLOR_WHITE)<<8) | ' ';

		for ( i = 0; i < numlines; i++ )
		{
			src = &tbuf[ ((oldcurrent - i + oldtotallines) % oldtotallines) * oldwidth ];
			dst = &con.text[ (numlines - 1 - i) * con.linewidth ];
			for ( j = 0; j < numchars; j++ )
				*dst++ = *src++;
		}

		Con_ClearNotify();

		con.current = numlines - 1;

		// the rows were cut or padded to the new width: which of them continue which no longer holds,
		// and a selection would point at other text
		Com_Memset( con.wrap, CONWRAP_NONE, sizeof( con.wrap ) );
		con.pendingWrap = CONWRAP_NONE;
		// how far each row was printed is not carried over either: take it to its last non-blank cell
		for ( i = 0; i < con.totallines; i++ ) {
			src = &con.text[ i * con.linewidth ];
			for ( j = con.linewidth; j > 0 && ( src[j - 1] & 0xff ) == ' '; j-- )
				;
			con.used[i] = j;
		}
		Con_ClearSelection();
	}

	con.display = con.current;

	con_scale->modified = qfalse;
}


/*
==================
Con_ResetFieldWidth
==================
*/
void Con_ResetFieldWidth( void )
{
	g_consoleField.widthInChars = g_console_field_width -
		(con_timedisplay && con_timedisplay->integer & 1 ? sizeof(con.prefix) : 0) -
		(con_timedisplay && con_timedisplay->integer & 2 ? sizeof(con.prefix) + sizeof(con.date) : 0);
	if ( g_consoleField.widthInChars <= 10 ) {
		g_consoleField.widthInChars = g_console_field_width;
		con_timedisplay_show = qfalse;
	} else {
		con_timedisplay_show = qtrue;
	}
}


/*
==================
Cmd_CompleteTxtName
==================
*/
static void Cmd_CompleteTxtName(const char *args, int argNum ) {
	if ( argNum == 2 ) {
		Field_CompleteFilename( "", "txt", qfalse, FS_MATCH_EXTERN | FS_MATCH_STICK );
	}
}


/*
===============
Con_UpdateDateTime
===============
*/
static void Con_UpdateDateTime( void )
{
	qtime_t	now;

	Com_RealTime( &now );
	assert( sizeof(con.prefix) == 9 );
	Com_sprintf( con.prefix, sizeof(con.prefix), "%02d:%02d:%02d", now.tm_hour, now.tm_min, now.tm_sec );
	assert( sizeof(con.date) == 11 );
	Com_sprintf( con.date, sizeof(con.date), "%04d-%02d-%02d", 1900 + now.tm_year, 1 + now.tm_mon, now.tm_mday );
}


/*
================
Con_Init
================
*/
void Con_Init( void )
{
	con_timestamp = Cvar_Get( "con_timestamp", "1", CVAR_ARCHIVE );
	con_notifytime = Cvar_Get( "con_notifyTime", "3", CVAR_ARCHIVE );
	Cvar_SetDescription( con_notifytime, "Defines how long messages (from players or the system) are on the screen (in seconds)." );
	con_notifylines = Cvar_Get( "con_notifyLines", "3", CVAR_ARCHIVE );
	Cvar_CheckRange( con_notifylines, "0", XSTRING( NUM_CON_TIMES ), CV_INTEGER );
	con_notifyx = Cvar_Get( "con_notifyX", "0", CVAR_ARCHIVE );
	con_notifyy = Cvar_Get( "con_notifyY", "0", CVAR_ARCHIVE );
	con_notifykeep = Cvar_Get( "con_notifyKeep", "0", CVAR_ARCHIVE );
	con_conspeed = Cvar_Get( "con_togglespeed", "3", 0 );
	Cvar_SetDescription( con_conspeed, "Console opening/closing scroll speed." );
	con_height = Cvar_Get( "con_height", "0.5", CVAR_ARCHIVE_ND );
	con_heightShift = Cvar_Get( "con_heightShift", "0.5", CVAR_ARCHIVE_ND ); // same default because Shift+Esc opens the console too 
	con_heightCtrl = Cvar_Get( "con_heightCtrl", "0.25", CVAR_ARCHIVE_ND );
	con_heightAlt = Cvar_Get( "con_heightAlt", "1.0", CVAR_ARCHIVE_ND );
	Cvar_CheckRange( con_height, "0.1", "1.0", CV_FLOAT ); // 0.1 to prevent the console from being completely hidden
	Cvar_CheckRange( con_heightShift, "0.1", "1.0", CV_FLOAT );
	Cvar_CheckRange( con_heightCtrl, "0.1", "1.0", CV_FLOAT );
	Cvar_CheckRange( con_heightAlt, "0.1", "1.0", CV_FLOAT );
	con_timedisplay = Cvar_Get( "con_timedisplay", "3", CVAR_ARCHIVE_ND );

	Con_UpdateDateTime();

	con_autoclear = Cvar_Get("con_autoclear", "1", CVAR_ARCHIVE_ND);
	Cvar_SetDescription( con_autoclear, "Enable/disable clearing console input text when console is closed." );
	con_scale = Cvar_Get( "con_scale", "1", CVAR_ARCHIVE_ND );
	Cvar_CheckRange( con_scale, "0.5", "8", CV_FLOAT );
	Cvar_SetDescription( con_scale, "Console font size scale." );
	con_paste_newline = Cvar_Get( "con_paste_newline", "0", CVAR_ARCHIVE_ND );
	Cvar_CheckRange( con_paste_newline, "0", "1", CV_INTEGER );
	Cvar_SetDescription( con_paste_newline, "Pasting text of several lines into the console:\n"
		" 0 - only the first line is pasted\n"
		" 1 - every line is pasted and entered, as if Enter was pressed after each; "
		"a line that does not start with / or \\ gets Tab pressed first, which makes it a command; "
		"a last line that does not end with a line break is left in the input line" );
	con_mouse = Cvar_Get( "con_mouse", "1", CVAR_ARCHIVE_ND );
	Cvar_CheckRange( con_mouse, "0", "2", CV_INTEGER );
	Cvar_SetDescription( con_mouse, "Mouse in the console: drag with mouse1 to select text, double click for a word, "
		"Ctrl+C or mouse2 to copy the selection, mouse2 without a selection or mouse3 to paste.\n"
		" 0 - off\n"
		" 1 - on\n"
		" 2 - on, and a selection is copied as soon as the button is released" );

	Field_Clear( &g_consoleField );
	Con_ResetFieldWidth();

	Cmd_AddCommand( "clear", Con_Clear_f );
	Cmd_AddCommand( "clearnotify", Con_ClearNotify );
	Cmd_AddCommand( "condump", Con_Dump_f );
	Cmd_SetCommandCompletionFunc( "condump", Cmd_CompleteTxtName );
	Cmd_AddCommand( "toggleconsole", Con_ToggleConsole_f );
	Cmd_AddCommand( "messagemode", Con_MessageMode_f );
	Cmd_AddCommand( "messagemode2", Con_MessageMode2_f );
	Cmd_AddCommand( "messagemode3", Con_MessageMode3_f );
	Cmd_AddCommand( "messagemode4", Con_MessageMode4_f );
#ifdef USE_PCRE2
	Cmd_AddCommand( "pcre2_version", Con_ShowPCREVersion_f );
	Con_InitFilters();
#endif /* USE_PCRE2 */
}


/*
================
Con_Shutdown
================
*/
void Con_Shutdown( void )
{
	Cmd_RemoveCommand( "clear" );
	Cmd_RemoveCommand( "clearnotify" );
	Cmd_RemoveCommand( "condump" );
	Cmd_RemoveCommand( "toggleconsole" );
	Cmd_RemoveCommand( "messagemode" );
	Cmd_RemoveCommand( "messagemode2" );
	Cmd_RemoveCommand( "messagemode3" );
	Cmd_RemoveCommand( "messagemode4" );
#ifdef USE_PCRE2
	Cmd_RemoveCommand( "pcre2_version" );
#endif /* USE_PCRE2 */
}


/*
===============
Con_Fixup
===============
*/
static void Con_Fixup( void ) 
{
	int filled;

	if ( con.current >= con.totallines ) {
		filled = con.totallines;
	} else {
		filled = con.current + 1;
	}

	if ( filled <= con.vispage ) {
		con.display = con.current;
	} else if ( con.current - con.display > filled - con.vispage ) {
		con.display = con.current - filled + con.vispage;
	} else if ( con.display > con.current ) {
		con.display = con.current;
	}
}


/*
===============
Con_Prefix
===============
*/
static void Con_Prefix( void )
{
	assert( con.x == 0 );

	if ( con_timestamp && con_timestamp->integer ) {
		Con_UpdateDateTime();
		assert( strlen(con.prefix) == sizeof(con.prefix) - 1 );
		con.x = sizeof(con.prefix); // prefix + ' '
		short *s = &con.text[ ( con.current % con.totallines ) * con.linewidth ];
		for ( int i = 0; i < sizeof(con.prefix) - 1; ++i )
			*s++ = (9<<8) | con.prefix[i];
		*s++ = (ColorIndex(COLOR_WHITE)<<8) | ' ';
	}
}


/*
===============
Con_NewLine

Move to newline only when we _really_ need this
===============
*/
static void Con_NewLine( void )
{
	short *s;
	int i;

	assert( con.newline == qtrue );
	assert( con.x == 0 );

	// follow last line
	if ( con.display == con.current )
		con.display++;
	con.current++;

	con.wrap[ con.current % con.totallines ] = con.pendingWrap;
	con.pendingWrap = CONWRAP_NONE;

	Con_Prefix();

	s = &con.text[ ( con.current % con.totallines ) * con.linewidth + con.x];
	for ( i = con.x; i < con.linewidth ; i++ )
		*s++ = (ColorIndex(COLOR_WHITE)<<8) | ' ';
	con.used[ con.current % con.totallines ] = con.x;
}


/*
===============
Con_CarriageReturn
===============
*/
static void Con_CarriageReturn( void )
{
	con.carriageReturn = qtrue;
	con.x = 0;
}


/*
===============
Con_Linefeed
===============
*/
static void Con_Linefeed( qboolean skipnotify, int wrap )
{
	// mark time for transparent overlay
	if ( con.current >= 0 )	{
		if ( skipnotify )
			con.times[ con.current % NUM_CON_TIMES ] = 0;
		else
			con.times[ con.current % NUM_CON_TIMES ] = cls.realtime;
	}

	if ( con.newline ) {
		Con_NewLine();
	} else {
		con.newline = qtrue;
	}
	con.pendingWrap = wrap; // for the row that the next character will start
	con.x = 0;

	Con_Fixup();
}


static int Con_WordLength( const char *txt )
{
	assert( *txt );
	int l = 0;
	while ( *txt > ' ' ) {
		if ( Q_IsColorString( txt ) ) {
			txt += 2;
		} else {
			++l;
			++txt;
		}
	}
	return l;
}


/*
================
CL_ConsolePrint

Handles cursor positioning, line wrapping, etc
All console printing must go through this in order to be logged to disk
If no console is visible, the text will appear at the top of the game window
================
*/
void CL_ConsolePrint( const char *txt ) {
	int		y;
	int		c, l;
	int		colorIndex;
	qboolean skipnotify = qfalse;		// NERVE - SMF
	int prev;							// NERVE - SMF

	// for some demos we don't want to ever show anything on the console
	if ( cl_noprint && cl_noprint->integer ) {
		return;
	}

#ifdef USE_PCRE2
	if ( con_filter && con_filter->integer && Con_CheckFilters( txt ) ) {
		return;
	}
#endif /* USE_PCRE2 */

	// TTimo - prefix for text that shows up in console but not in notify
	// backported from RTCW
	if ( !Q_strncmp( txt, "[skipnotify]", 12 ) ) {
		skipnotify = qtrue;
		txt += 12;
	}

	if ( !con.initialized ) {
		static cvar_t null_cvar = { 0 };
		con.color[0] =
		con.color[1] =
		con.color[2] =
		con.color[3] = 1.0f;
		con.viswidth = -9999;
		cls.con_factor = 1.0f;
		con_scale = &null_cvar;
		con_scale->value = 1.0f;
		con_scale->modified = qtrue;
		Con_CheckResize();
		con.initialized = qtrue;
	}

	l = 0;
	colorIndex = ColorIndex( COLOR_WHITE );

	while ( (c = *txt) != 0 ) {
		if ( Q_IsColorString( txt ) ) {
			colorIndex = ColorIndexFromChar( *(txt+1) );
			txt += 2;
			continue;
		}

		switch( c )
		{
		case '\n':
			Con_Linefeed( skipnotify, CONWRAP_NONE );
			break;
		case '\r':
			Con_CarriageReturn();
			break;
		default:
			if ( con.x == con.linewidth ) {
				Con_Linefeed( skipnotify, CONWRAP_HARD );
			}

			if ( con.newline ) {
				Con_NewLine();
				Con_Fixup();
				con.carriageReturn = qfalse;
				con.newline = qfalse;
			} else if ( con.carriageReturn ) {
				Con_Prefix();
				con.carriageReturn = qfalse;
				assert( con.newline == qfalse );
			}

			if ( l == 0 ) {
				l = Con_WordLength(txt);
				l = l ? l : 1; // if no word, just advance by 1

				// word wrap
				if ( con.x + l > con.linewidth && (con_timestamp && con_timestamp->integer ? sizeof(con.prefix) : 0) + l < con.linewidth ) {
					Con_Linefeed( skipnotify, CONWRAP_WORD );
					continue;
				}
			}
			assert( l > 0 );

			// display character and advance
			assert( con.x < con.linewidth );
			y = con.current % con.totallines;
			con.text[y * con.linewidth + con.x ] = (colorIndex << 8) | (c & 255);
			con.x++;
			if ( con.used[y] < con.x )
				con.used[y] = con.x; // not smaller: a carriage return prints over the row again
			--l;
			break;
		}

		txt++;
	}

	// mark time for transparent overlay
	if ( con.current >= 0 ) {
		if ( skipnotify ) {
			prev = con.current % NUM_CON_TIMES - 1;
			if ( prev < 0 )
				prev = NUM_CON_TIMES - 1;
			con.times[ prev ] = 0;
		} else {
			con.times[ con.current % NUM_CON_TIMES ] = cls.realtime;
		}
	}
}


/*
==============================================================================

MOUSE AND SELECTION

With con_mouse the console has a mouse pointer: drag with mouse1 to select text,
double click to select a word, Ctrl+C or mouse2 to copy.

The pointer's position comes from one of two places. While the mouse is grabbed
(full screen on a single monitor) the system code reports movement, which
CL_MouseEvent hands to Con_MouseMove, and the pointer is drawn here. While the
console is open on a desktop the grab is released (IN_Frame); then the system's
own pointer is used and the window code reports its position to Con_MouseSet.

==============================================================================
*/

static void Con_ClearSelection( void ) {
	con.selecting = qfalse;
	con.selected = qfalse;
}


/*
================
Con_MouseActive

Is the mouse the console's right now?
================
*/
qboolean Con_MouseActive( void ) {
	return con_mouse && con_mouse->integer && ( Key_GetCatcher() & KEYCATCH_CONSOLE ) && con.linewidth > 0;
}


/*
================
Con_MouseCell

The text cell under the pointer, as the console was last drawn.
Past the top or bottom of the text it is the first or last row shown.
================
*/
static conPos_t Con_MouseCell( void ) {
	conPos_t pos;
	int rowsUp, top;

	// rows are drawn upwards from textBaseY, each smallchar_height tall
	if ( con.mouseY >= con.textBaseY ) {
		rowsUp = 0;
	} else {
		rowsUp = ( con.textBaseY - (int)con.mouseY + smallchar_height - 1 ) / smallchar_height;
	}
	pos.line = con.textBaseLine - rowsUp;

	// not above what is on screen, and not above what exists
	top = con.textBaseLine - con.textBaseY / smallchar_height;
	if ( top < con.current - con.totallines + 1 )
		top = con.current - con.totallines + 1;
	if ( top < 0 )
		top = 0;
	if ( pos.line < top )
		pos.line = top;
	if ( pos.line > con.textBaseLine )
		pos.line = con.textBaseLine;

	// cell x is drawn at xadjust + (x + 1) * smallchar_width
	pos.col = (int)floor( ( con.mouseX - con.xadjust ) / smallchar_width ) - 1;
	if ( pos.col < 0 )
		pos.col = 0;
	if ( pos.col > con.linewidth - 1 )
		pos.col = con.linewidth - 1;

	return pos;
}


/*
================
Con_SelectionRange

The selection in reading order, widened to whole words after a double click.
================
*/
static void Con_SelectionRange( conPos_t *start, conPos_t *end ) {
	qboolean backwards = ConSel_Before( con.selCursor, con.selAnchor );

	*start = backwards ? con.selCursor : con.selAnchor;
	*end = backwards ? con.selAnchor : con.selCursor;

	if ( con.selWords ) {
		int first, last;
		if ( ConSel_RowExists( start->line, con.current, con.totallines ) ) {
			ConSel_Word( con.text, con.linewidth, con.totallines, *start, &first, &last );
			start->col = first;
		}
		if ( ConSel_RowExists( end->line, con.current, con.totallines ) ) {
			ConSel_Word( con.text, con.linewidth, con.totallines, *end, &first, &last );
			end->col = last;
		}
	}
}


/*
================
Con_UpdateSelection

While the button is down the selection ends where the pointer is.
================
*/
static void Con_UpdateSelection( void ) {
	if ( !con.selecting )
		return;

	con.selCursor = Con_MouseCell();
	if ( con.selWords || con.selCursor.line != con.selAnchor.line || con.selCursor.col != con.selAnchor.col )
		con.selected = qtrue; // a click that never leaves its cell selects nothing
}


/*
================
Con_MouseMove

Relative movement, while the mouse is grabbed.
================
*/
void Con_MouseMove( int dx, int dy ) {
	if ( !con.mouseMoved ) {
		con.mouseX = cls.glconfig.vidWidth * 0.5f;
		con.mouseY = con.vislines * 0.5f;
		con.mouseMoved = qtrue;
	}
	con.mouseDraw = qtrue;

	// with supersampling what is rendered is larger than the window the mouse moves in
	con.mouseX += dx * cls.con_factor;
	con.mouseY += dy * cls.con_factor;
	if ( con.mouseX < 0 )
		con.mouseX = 0;
	if ( con.mouseX > cls.glconfig.vidWidth - 1 )
		con.mouseX = cls.glconfig.vidWidth - 1;
	if ( con.mouseY < 0 )
		con.mouseY = 0;
	if ( con.mouseY > cls.glconfig.vidHeight - 1 )
		con.mouseY = cls.glconfig.vidHeight - 1;

	Con_UpdateSelection();
}


/*
================
Con_MouseSet

Position of the system's pointer inside the window, while the mouse is not grabbed.
================
*/
void Con_MouseSet( int x, int y, int width, int height ) {
	// the window is not always as large as what is rendered (r_renderScale, r_renderWidth),
	// and the console is laid out in rendered pixels
	if ( width > 0 && height > 0 ) {
		con.mouseX = ( x + 0.5f ) * cls.glconfig.vidWidth / width;
		con.mouseY = ( y + 0.5f ) * cls.glconfig.vidHeight / height;
	} else {
		con.mouseX = x;
		con.mouseY = y;
	}
	con.mouseMoved = qtrue;
	con.mouseDraw = qfalse;

	Con_UpdateSelection();
}


/*
================
Con_CopySelection

Returns qfalse if there is nothing selected.
================
*/
qboolean Con_CopySelection( void ) {
	// one character per cell and one more per row
	static char buf[ CON_TEXTSIZE * 2 ];
	conPos_t start, end;

	if ( !con.selected )
		return qfalse;

	Con_SelectionRange( &start, &end );
	if ( ConSel_Extract( con.text, con.wrap, con.used, con.linewidth, con.totallines, con.current, start, end, buf, sizeof( buf ) ) <= 0 )
		return qfalse;

	Sys_SetClipboardData( buf );
	return qtrue;
}


/*
================
Con_MouseDown

mouse1 pressed in the console. Returns qfalse if the mouse is not the console's.
================
*/
qboolean Con_MouseDown( void ) {
	conPos_t pos;

	if ( !Con_MouseActive() || !con.mouseMoved )
		return qfalse;

	pos = Con_MouseCell();

	// a second press on the same cell soon after the first selects the word
	con.selWords = cls.realtime - con.clickTime < 400 && pos.line == con.clickPos.line && pos.col == con.clickPos.col
		&& !con.selWords;
	con.clickTime = cls.realtime;
	con.clickPos = pos;

	con.selAnchor = pos;
	con.selCursor = pos;
	con.selecting = qtrue;
	con.selected = con.selWords;
	con.scrollTime = cls.realtime;

	return qtrue;
}


/*
================
Con_MouseUp
================
*/
void Con_MouseUp( void ) {
	if ( !con.selecting )
		return;

	Con_UpdateSelection();
	con.selecting = qfalse;

	if ( con.selected && con_mouse && con_mouse->integer == 2 )
		Con_CopySelection();
}


/*
================
Con_HasSelection
================
*/
qboolean Con_HasSelection( void ) {
	return con.selected;
}


/*
================
Con_Deselect
================
*/
void Con_Deselect( void ) {
	Con_ClearSelection();
}


/*
================
Con_DrawSelection

Highlights the selected cells of one row; y is the row's screen position.
Returns qtrue if it drew (and changed the colour).
================
*/
static qboolean Con_DrawSelection( int line, int y ) {
	static const vec4_t color = { 0.20f, 0.40f, 0.85f, 0.75f };
	conPos_t start, end;
	int c0, c1;

	if ( !con.selected )
		return qfalse;

	Con_SelectionRange( &start, &end );
	if ( line < start.line || line > end.line )
		return qfalse;

	c0 = line == start.line ? start.col : 0;
	c1 = line == end.line ? end.col : con.linewidth - 1;
	if ( c1 < c0 )
		return qfalse;

	re.SetColor( color );
	re.DrawStretchPic( con.xadjust + ( c0 + 1 ) * smallchar_width, y, ( c1 - c0 + 1 ) * smallchar_width, smallchar_height,
		0, 0, 1, 1, cls.whiteShader );
	return qtrue;
}


/*
================
Con_DrawMouse

An I-beam, for when there is no system pointer to show where the mouse is.
================
*/
static void Con_DrawMouse( void ) {
	static const vec4_t dark = { 0.0f, 0.0f, 0.0f, 1.0f };
	static const vec4_t light = { 1.0f, 1.0f, 1.0f, 1.0f };
	int pass, t, w, h, x, y;

	if ( !Con_MouseActive() || !con.mouseDraw || !con.mouseMoved )
		return;

	t = smallchar_width / 6; // line thickness
	if ( t < 1 )
		t = 1;
	w = smallchar_width;  // width of the two bars
	h = smallchar_height; // height of the stem
	x = (int)con.mouseX;
	y = (int)con.mouseY - h / 2;

	// drawn twice: a dark outline, then the shape itself
	for ( pass = 0; pass < 2; pass++ ) {
		int o = pass == 0 ? 1 : 0;
		re.SetColor( pass == 0 ? dark : light );
		re.DrawStretchPic( x - t / 2 - o, y - o, t + 2 * o, h + 2 * o, 0, 0, 1, 1, cls.whiteShader );
		re.DrawStretchPic( x - w / 2 - o, y - o, w + 2 * o, t + 2 * o, 0, 0, 1, 1, cls.whiteShader );
		re.DrawStretchPic( x - w / 2 - o, y + h - t - o, w + 2 * o, t + 2 * o, 0, 0, 1, 1, cls.whiteShader );
	}
}


/*
==============================================================================

DRAWING

==============================================================================
*/


/*
================
Con_DrawInput

Draw the editline after a ] prompt
================
*/
static void Con_DrawInput( void ) {
	int		y;
	int		offset = 0;

	if ( cls.state != CA_DISCONNECTED && !(Key_GetCatcher( ) & KEYCATCH_CONSOLE ) ) {
		return;
	}

	y = con.vislines - ( smallchar_height * 2 );

	if ( con_timedisplay->integer & 1 && con_timedisplay_show ) {
		offset = sizeof(con.prefix);
		re.SetColor( g_color_table[ColorIndexFromChar('8')] );
		SCR_DrawSmallString( con.xadjust + smallchar_width, y, con.prefix, sizeof(con.prefix) - 1 );
	}
	re.SetColor( con.color );

	SCR_DrawSmallChar( con.xadjust + (offset + 1) * smallchar_width, y, ']' );

	Field_Draw( &g_consoleField, con.xadjust + (offset + 2) * smallchar_width, y,
		SCREEN_WIDTH - 3 * smallchar_width, qtrue, qtrue );
}


/*
================
Con_DrawNotify

Draws the last few lines of output transparently over the game top
================
*/
static void Con_DrawNotify( void )
{
	int		x, v;
	short	*text;
	int		i;
	int		time;
	int		skip;
	int		currentColorIndex;
	int		colorIndex;
	
	float notifyx = con_notifyx->value;
	float notifyy = con_notifyy->value;
	SCR_AdjustFrom640(&notifyx, &notifyy, NULL, NULL);

	currentColorIndex = ColorIndex( COLOR_WHITE );
	re.SetColor( g_color_table[ currentColorIndex ] );

	v = 0;
	for (i = con.current - con_notifylines->integer + 1; i <= con.current; i++)
	{
		if (i < 0)
			continue;
		time = con.times[i % NUM_CON_TIMES];
		if (time == 0)
			continue;
		time = cls.realtime - time;
		if (con_notifytime->value != -1 && time >= con_notifytime->value*1000 )
			continue;
		text = con.text + (i % con.totallines)*con.linewidth;

		if (cl.snap.ps.pm_type != PM_INTERMISSION && Key_GetCatcher( ) & (KEYCATCH_UI | KEYCATCH_CGAME) ) {
			continue;
		}

		for (x = con_timestamp->integer ? sizeof(con.prefix) : 0; x < con.linewidth ; x++) {
			if ( ( text[x] & 0xff ) == ' ' ) {
				continue;
			}
			colorIndex = ( text[x] >> 8 ) & 63;
			if ( currentColorIndex != colorIndex ) {
				currentColorIndex = colorIndex;
				re.SetColor( g_color_table[ colorIndex ] );
			}
			SCR_DrawSmallChar( (int)notifyx + con.xadjust + (x + 1 - (con_timestamp->integer ? sizeof(con.prefix) : 0)) * smallchar_width, v + (int)notifyy, text[x] & 0xff );
		}

		v += smallchar_height;
	}

	re.SetColor( NULL );

	if ( Key_GetCatcher() & (KEYCATCH_UI | KEYCATCH_CGAME) ) {
		return;
	}

	// draw the chat line
	if ( Key_GetCatcher( ) & KEYCATCH_MESSAGE )
	{
		v += (int)notifyy;
		// rescale to virtual 640x480 space
		v /= cls.glconfig.vidHeight / 480.0;

		if (chat_team)
		{
			SCR_DrawBigString( smallchar_width, v, "say_team:", 1.0f, qfalse );
			skip = 10;
		}
		else
		{
			SCR_DrawBigString( smallchar_width, v, "say:", 1.0f, qfalse );
			skip = 5;
		}

		Field_BigDraw( &chatField, skip * BIGCHAR_WIDTH, v,
			SCREEN_WIDTH - ( skip + 1 ) * BIGCHAR_WIDTH, qtrue, qtrue );
	}
}


/*
================
Con_DrawSolidConsole

Draws the console with the solid background
================
*/
static void Con_DrawSolidConsole( float frac ) {

	static float conColorValue[4] = { 0.0, 0.0, 0.0, 0.0 };
	// for cvar value change tracking
	static char  conColorString[ MAX_CVAR_VALUE_STRING ] = { '\0' };

	int				i, x, y;
	int				rows;
	short			*text;
	int				row;
	int				lines;
	int				currentColorIndex;
	int				colorIndex;
	float			yf, wf;
	char			buf[ MAX_CVAR_VALUE_STRING ], *v[4];

	lines = cls.glconfig.vidHeight * frac;
	if ( lines <= 0 )
		return;

	if ( re.FinishBloom )
		re.FinishBloom();

	if ( lines > cls.glconfig.vidHeight )
		lines = cls.glconfig.vidHeight;

	wf = SCREEN_WIDTH;

	// draw the background
	yf = frac * SCREEN_HEIGHT;

	// on wide screens, we will center the text
	con.xadjust = 0;
	SCR_AdjustFrom640( &con.xadjust, &yf, &wf, NULL );

	if ( yf < 1.0 ) {
		yf = 0;
	} else {
		// custom console background color
		if ( cl_conColor->string[0] ) {
			// track changes
			if ( strcmp( cl_conColor->string, conColorString ) )
			{
				Q_strncpyz( conColorString, cl_conColor->string, sizeof( conColorString ) );
				Q_strncpyz( buf, cl_conColor->string, sizeof( buf ) );
				Com_Split( buf, v, 4, ' ' );
				for ( i = 0; i < 4 ; i++ ) {
					conColorValue[ i ] = Q_atof( v[ i ] ) / 255.0f;
					if ( conColorValue[ i ] > 1.0f ) {
						conColorValue[ i ] = 1.0f;
					} else if ( conColorValue[ i ] < 0.0f ) {
						conColorValue[ i ] = 0.0f;
					}
				}
			}
			re.SetColor( conColorValue );
			re.DrawStretchPic( 0, 0, wf, yf, 0, 0, 1, 1, cls.whiteShader );
		} else {
			re.SetColor( g_color_table[ ColorIndex( COLOR_WHITE ) ] );
			re.DrawStretchPic( 0, 0, wf, yf, 0, 0, 1, 1, cls.consoleShader );
		}

	}

	re.SetColor( g_color_table[ ColorIndex( COLOR_CYAN ) ] );
	re.DrawStretchPic( 0, yf, wf, 2, 0, 0, 1, 1, cls.whiteShader );

	//y = yf;

	// draw the version number
	SCR_DrawSmallString( cls.glconfig.vidWidth - ( ARRAY_LEN( Q3_VERSION ) ) * smallchar_width,
		lines - smallchar_height, Q3_VERSION, ARRAY_LEN( Q3_VERSION ) - 1 );

	if ( con_timedisplay->integer && con_timedisplay_show ) {
		Con_UpdateDateTime();
	}

	// draw date and time
	if ( con_timedisplay->integer & 2 && con_timedisplay_show ) {
		SCR_DrawSmallString( cls.glconfig.vidWidth - (sizeof(con.prefix) + sizeof(con.date)) * smallchar_width,
			lines - smallchar_height * 2, con.prefix, sizeof(con.prefix) - 1 );
		SCR_DrawSmallString( cls.glconfig.vidWidth - sizeof(con.date) * smallchar_width,
			lines - smallchar_height * 2, con.date, sizeof(con.date) - 1 );
	}

	// draw the text
	con.vislines = lines;
	rows = lines / smallchar_width - 1;	// rows of text to draw

	y = lines - (smallchar_height * 3);

	row = con.display;

	// draw from the bottom up
	if ( con.display != con.current )
	{
		// draw arrows to show the buffer is backscrolled
		re.SetColor( g_color_table[ ColorIndex( COLOR_CYAN ) ] );
		for ( x = 0 ; x < con.linewidth ; x += 4 )
			SCR_DrawSmallChar( con.xadjust + (x+1)*smallchar_width, y, '^' );
		y -= smallchar_height;
		row--;
	}

#ifdef USE_CURL
	if ( download.progress[ 0 ] )
	{
		currentColorIndex = ColorIndex( COLOR_CYAN );
		re.SetColor( g_color_table[ currentColorIndex ] );

		i = strlen( download.progress );
		for ( x = 0 ; x < i ; x++ )
		{
			SCR_DrawSmallChar( ( x + 1 ) * smallchar_width,
				lines - smallchar_height, download.progress[x] );
		}
	}
#endif

	currentColorIndex = ColorIndex( COLOR_WHITE );
	re.SetColor( g_color_table[ currentColorIndex ] );

	// for the mouse: where the text is on screen
	con.textBaseY = y;
	con.textBaseLine = row;

	for ( i = 0 ; i < rows ; i++, y -= smallchar_height, row-- )
	{
		if ( row < 0 )
			break;

		if ( con.current - row >= con.totallines ) {
			// past scrollback wrap point
			continue;
		}

		text = con.text + (row % con.totallines) * con.linewidth;

		if ( Con_DrawSelection( row, y ) ) {
			currentColorIndex = -1; // the colour was changed
		}

		for ( x = 0 ; x < con.linewidth ; x++ ) {
			// skip rendering whitespace
			if ( ( text[x] & 0xff ) == ' ' ) {
				continue;
			}
			// track color changes
			colorIndex = ( text[ x ] >> 8 ) & 63;
			if ( currentColorIndex != colorIndex ) {
				currentColorIndex = colorIndex;
				re.SetColor( g_color_table[ colorIndex ] );
			}
			SCR_DrawSmallChar( con.xadjust + (x + 1) * smallchar_width, y, text[x] & 0xff );
		}
	}

	// draw the input prompt, user text, and cursor if desired
	Con_DrawInput();

	Con_DrawMouse();

	re.SetColor( NULL );
}


/*
==================
Con_DrawConsole
==================
*/
void Con_DrawConsole( void ) {

	// check for console width changes from a vid mode change
	Con_CheckResize();

	// if disconnected, render console full screen
	if ( cls.state == CA_DISCONNECTED ) {
		if ( !( Key_GetCatcher( ) & (KEYCATCH_UI | KEYCATCH_CGAME)) ) {
			Con_DrawSolidConsole( 1.0 );
			return;
		}
	}

	if ( con.displayFrac ) {
		Con_DrawSolidConsole( con.displayFrac );
	} else {
		// draw notify lines
		if ( cls.state == CA_ACTIVE ) {
			Con_DrawNotify();
		}
	}
}

//================================================================

/*
==================
Con_RunConsole

Scroll it up or down
==================
*/
void Con_RunConsole( void )
{
	// dragging a selection past the top or bottom of the text scrolls it
	if ( con.selecting ) {
		if ( !Con_MouseActive() ) {
			con.selecting = qfalse; // the console was closed with the button down
		} else if ( cls.realtime - con.scrollTime >= 40 ) {
			con.scrollTime = cls.realtime;
			if ( con.mouseY < smallchar_height ) {
				Con_PageUp( 1 );
			} else if ( con.mouseY > con.textBaseY + smallchar_height ) {
				Con_PageDown( 1 );
			}
			// textBaseLine is from the last draw; move it along so the selection follows at once
			con.textBaseLine = con.display - ( con.display != con.current ? 1 : 0 );
			Con_UpdateSelection();
		}
	}

	// decide on the destination height of the console
	if ( Key_GetCatcher( ) & KEYCATCH_CONSOLE )
		con.finalFrac = con.userFrac;	// based on con_height* cvars, different with modifier keys
	else
		con.finalFrac = 0.0;	// none visible

	// scroll towards the destination height
	if ( con.finalFrac < con.displayFrac )
	{
		con.displayFrac -= con_conspeed->value * cls.realFrametime * 0.001;
		if ( con.finalFrac > con.displayFrac )
			con.displayFrac = con.finalFrac;

	}
	else if ( con.finalFrac > con.displayFrac )
	{
		con.displayFrac += con_conspeed->value * cls.realFrametime * 0.001;
		if ( con.finalFrac < con.displayFrac )
			con.displayFrac = con.finalFrac;
	}
}


void Con_PageUp( int lines )
{
	if ( lines == 0 )
		lines = con.vispage - 2;

	con.display -= lines;

	Con_Fixup();
}


void Con_PageDown( int lines )
{
	if ( lines == 0 )
		lines = con.vispage - 2;

	con.display += lines;

	Con_Fixup();
}


void Con_Top( void )
{
	// this is generally incorrect but will be adjusted in Con_Fixup()
	con.display = con.current - con.totallines;

	Con_Fixup();
}


void Con_Bottom( void )
{
	con.display = con.current;

	Con_Fixup();
}


void Con_Close( void )
{
	if ( !com_cl_running->integer )
		return;

	Field_Clear( &g_consoleField );
	Con_ClearNotify();
	Key_SetCatcher( Key_GetCatcher( ) & ~KEYCATCH_CONSOLE );
	con.finalFrac = 0.0;			// none visible
	con.displayFrac = 0.0;
}
