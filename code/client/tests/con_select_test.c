/*
Test for code/client/con_select.h: a small console that prints the way CL_ConsolePrint
does (word wrap, wrap at the edge, optional time stamps, scrollback that wraps around),
and checks that selections come back as the text that was printed.

  gcc -fsanitize=address,undefined code/client/tests/con_select_test.c -o con_select_test && ./con_select_test
*/
#include "../con_select.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define TEXTSIZE 4096
static short         text[TEXTSIZE];
static unsigned char wrap[TEXTSIZE];
static unsigned short used[TEXTSIZE];
static int linewidth, totallines, current, cx, newline, pendingWrap, stamps;

static void con_init( int width, int withStamps ) {
	int i;
	linewidth = width;
	totallines = TEXTSIZE / width;
	stamps = withStamps;
	for ( i = 0; i < TEXTSIZE; i++ ) text[i] = ( 7 << 8 ) | ' ';
	memset( wrap, 0, sizeof( wrap ) );
	memset( used, 0, sizeof( used ) );
	current = 0; cx = 0; newline = 1; pendingWrap = CONWRAP_NONE;
}

static void con_newline( void ) {
	short *s;
	int i;
	current++;
	wrap[current % totallines] = pendingWrap;
	pendingWrap = CONWRAP_NONE;
	s = &text[( current % totallines ) * linewidth];
	cx = 0;
	if ( stamps ) {
		const char *p = "12:34:56";
		for ( i = 0; i < 8; i++ ) *s++ = ( CON_TIMESTAMP_COLOR << 8 ) | p[i];
		*s++ = ( 7 << 8 ) | ' ';
		cx = 9;
	}
	for ( i = cx; i < linewidth; i++ ) *s++ = ( 7 << 8 ) | ' ';
	used[current % totallines] = cx;
}

static void con_linefeed( int how ) {
	if ( newline ) con_newline(); else newline = 1;
	pendingWrap = how;
	cx = 0;
}

static void con_print( const char *t ) {
	int l = 0;
	while ( *t ) {
		if ( *t == '\n' ) { con_linefeed( CONWRAP_NONE ); t++; continue; }
		if ( cx == linewidth ) con_linefeed( CONWRAP_HARD );
		if ( newline ) { con_newline(); newline = 0; }
		if ( l == 0 ) {
			const char *w = t;
			while ( (unsigned char)*w > ' ' ) { w++; l++; }
			if ( !l ) l = 1;
			if ( cx + l > linewidth && ( stamps ? 9 : 0 ) + l < linewidth ) { con_linefeed( CONWRAP_WORD ); l = 0; continue; }
		}
		text[( current % totallines ) * linewidth + cx] = ( 7 << 8 ) | (unsigned char)*t;
		cx++; l--; t++;
		used[current % totallines] = cx;
	}
}

static int fails, passes;
#define EXPECT( c ) do { if ( !( c ) ) { printf( "FAIL line %d: %s\n", __LINE__, #c ); fails++; } else passes++; } while ( 0 )

static char out[TEXTSIZE * 2];
static const char *sel( int l0, int c0, int l1, int c1 ) {
	conPos_t a = { l0, c0 }, b = { l1, c1 };
	ConSel_Extract( text, wrap, used, linewidth, totallines, current, a, b, out, sizeof( out ) );
	return out;
}
static const char *all( void ) { return sel( 1, 0, current, linewidth - 1 ); } // row 0 is the empty row a cleared console starts on

static void basics( int withStamps ) {
	int p = withStamps ? 9 : 0, first, last;
	conPos_t at;

	con_init( 40, withStamps );
	con_print( "hello world\nsecond line here\n\nafter blank\n" );
	EXPECT( !strcmp( all(), "hello world\nsecond line here\n\nafter blank" ) );
	// rows are 1.. (row 0 is the empty row a cleared console starts on)
	EXPECT( !strcmp( sel( 1, p + 6, 1, p + 10 ), "world" ) );
	EXPECT( !strcmp( sel( 1, p + 10, 1, p + 6 ), "world" ) );             // dragged right to left
	EXPECT( !strcmp( sel( 1, p + 6, 2, p + 5 ), "world\nsecond" ) );
	EXPECT( !strcmp( sel( 2, p + 5, 1, p + 6 ), "world\nsecond" ) );      // dragged upwards
	EXPECT( !strcmp( sel( 1, p + 6, 1, 39 ), "world" ) );                 // blanks behind the text are not copied
	EXPECT( !strcmp( sel( 1, p, 4, 39 ), "hello world\nsecond line here\n\nafter blank" ) );
	EXPECT( !strcmp( sel( 3, 0, 3, 39 ), "" ) );                          // an empty line alone
	EXPECT( !strcmp( sel( -5, 0, 1, p + 4 ), "\nhello" ) );               // before the start: from row 0, which is empty
	EXPECT( !strcmp( sel( 4, p, 99, 5 ), "after blank" ) );               // past the end
	if ( withStamps ) {
		EXPECT( !strcmp( sel( 1, 0, 1, 39 ), "hello world" ) );            // the time is not part of the text...
		EXPECT( !strcmp( sel( 1, 3, 2, 39 ), "hello world\nsecond line here" ) );
		EXPECT( !strcmp( sel( 1, 0, 1, 7 ), "12:34:56" ) );                // ...unless only the time is selected
		EXPECT( !strcmp( sel( 1, 3, 1, 4 ), "34" ) );
	}

	// words
	at.line = 2; at.col = p + 8;
	ConSel_Word( text, linewidth, totallines, at, &first, &last );
	EXPECT( first == p + 7 && last == p + 10 );                            // "line"
	at.col = p;
	ConSel_Word( text, linewidth, totallines, at, &first, &last );
	EXPECT( first == p && last == p + 5 );                                 // "second", at the start of the row
	at.col = p + 15;
	ConSel_Word( text, linewidth, totallines, at, &first, &last );
	EXPECT( first == p + 12 && last == p + 15 );                           // "here", the last word
	at.col = p + 6;
	ConSel_Word( text, linewidth, totallines, at, &first, &last );
	EXPECT( first == p + 6 && last == p + 6 );                             // the blank between two words
	at.col = 39;
	ConSel_Word( text, linewidth, totallines, at, &first, &last );
	EXPECT( first == p + 16 && last == 39 );                               // the blanks behind the text
	if ( withStamps ) {
		at.col = 4;
		ConSel_Word( text, linewidth, totallines, at, &first, &last );
		EXPECT( first == 0 && last == 7 );
	}

	// wrapped by words, and wrapped at the edge
	con_init( 40, withStamps );
	con_print( "one two three four five six seven eight nine ten eleven twelve thirteen\n" );
	con_print( "0123456789012345678901234567890123456789012345678901234567890123456789ABCDEFGHIJKLMNOPQRSTUVWXYZ\n" );
	con_print( "end\n" );
	EXPECT( !strcmp( all(), "one two three four five six seven eight nine ten eleven twelve thirteen\n"
		"0123456789012345678901234567890123456789012345678901234567890123456789ABCDEFGHIJKLMNOPQRSTUVWXYZ\nend" ) );
	EXPECT( wrap[2] == ( withStamps ? CONWRAP_WORD : CONWRAP_HARD ) ); // without time stamps the blank after "eight" fills the row
	// part of a wrapped line, across the wrap
	{
		const char *got = sel( 1, p + 4, 2, p + 2 );
		EXPECT( strstr( "one two three four five six seven eight nine ten eleven twelve thirteen", got ) != NULL && strlen( got ) > 20 );
	}

	// a blank that lands exactly on the edge stays inside the line
	con_init( 20, 0 );
	con_print( "aaaaaaaaaaaaaaaaaaa bbbbbbbbbbbbbbbbbbbbbbbbbbbbbb\n" ); // 19 a, blank in the last cell, then a word too long for a row
	EXPECT( !strcmp( all(), "aaaaaaaaaaaaaaaaaaa bbbbbbbbbbbbbbbbbbbbbbbbbbbbbb" ) );
	con_init( 20, 0 );
	con_print( "aaaaaaaaaaaaaaaaaaaa\nbbbb\n" ); // exactly one row wide, then a real line end
	EXPECT( !strcmp( all(), "aaaaaaaaaaaaaaaaaaaa\nbbbb" ) );
}

// random text: whatever is printed comes back exactly, also after the scrollback has wrapped around
static void random_text( unsigned seed ) {
	static char printed[200][400];
	static char want[200 * 400];
	int n, i, w, k, widths[] = { 20, 40, 78, 120 }, kept;

	srand( seed );
	con_init( widths[seed % 4], ( seed / 4 ) % 2 );
	n = 5 + rand() % 150;
	for ( i = 0; i < n; i++ ) {
		char *o = printed[i];
		int words = rand() % 12;
		for ( w = 0; w < words; w++ ) {
			int len = 1 + rand() % ( rand() % 6 ? 9 : 60 );
			if ( w ) { *o++ = ' '; if ( rand() % 10 == 0 ) *o++ = ' '; }
			for ( k = 0; k < len; k++ ) *o++ = (char)( 'a' + rand() % 26 );
		}
		*o = 0;
		con_print( printed[i] );
		con_print( "\n" );
	}
	// the newest lines that are still whole in the buffer
	all();
	kept = 0;
	for ( i = n - 1; i >= 0; i-- ) {
		size_t wantLen;
		want[0] = 0;
		for ( k = i; k < n; k++ ) { strcat( want, printed[k] ); if ( k + 1 < n ) strcat( want, "\n" ); }
		wantLen = strlen( want );
		if ( wantLen > strlen( out ) || strcmp( out + strlen( out ) - wantLen, want ) ) break;
		kept++;
	}
	// blanks at the end of a printed line are dropped by design; these lines have none
	if ( kept == n ? strcmp( out, want ) != 0 : current < totallines - 1 ) {
		printf( "FAIL random seed %u: only the last %d of %d lines came back\n", seed, kept, n );
		fails++;
	} else if ( kept < 3 ) {
		printf( "FAIL random seed %u: %d lines\n", seed, kept );
		fails++;
	} else {
		passes++;
	}
}

int main( void ) {
	unsigned seed;
	basics( 0 );
	basics( 1 );
	for ( seed = 1; seed <= 2000; seed++ ) random_text( seed );
	printf( "%d passed, %d failed\n", passes, fails );
	return fails != 0;
}
