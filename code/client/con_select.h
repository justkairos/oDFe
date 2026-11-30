/*
===========================================================================
Console text selection: the part that only looks at the text buffer.

Kept free of client state so that it can be compiled and tested on its own
(see the comment at the end of this file); cl_console.c is the only user.

The console stores its text as rows of `linewidth` cells (character in the low
byte, colour index above it). Row r of the scrollback lives at
text[(r % totallines) * linewidth], where r counts up from 0 forever and
`current` is the newest row; rows older than current - totallines + 1 are gone.

Two more values are kept per row, indexed the same way: how the row came to be
(CONWRAP_*) and how many of its cells have been printed to. With those a
selection can be turned back into exactly the text that was printed, however the
console had to break it up.
===========================================================================
*/
#ifndef CON_SELECT_H
#define CON_SELECT_H

// how a row came to be: by a line feed, or because the text before it did not fit
#define CONWRAP_NONE 0 // starts a new line
#define CONWRAP_WORD 1 // continues the row above; the word that starts it was moved down
#define CONWRAP_HARD 2 // continues the row above, which ran into the right edge

#define CON_TIMESTAMP_COLOR 9 // Con_Prefix writes the time stamp in this colour index...
#define CON_TIMESTAMP_CELLS 9 // ...into this many cells: "hh:mm:ss" and a space

typedef struct {
	int line; // row number, counting up from 0
	int col;  // 0 .. linewidth - 1
} conPos_t;


static int ConSel_Before( conPos_t a, conPos_t b ) {
	return a.line < b.line || ( a.line == b.line && a.col < b.col );
}


// does this row start with a time stamp?
static int ConSel_HasTimestamp( const short *row, int linewidth ) {
	int i;
	if ( linewidth <= CON_TIMESTAMP_CELLS )
		return 0;
	for ( i = 0; i < CON_TIMESTAMP_CELLS - 1; i++ ) {
		if ( ( ( row[i] >> 8 ) & 63 ) != CON_TIMESTAMP_COLOR || ( row[i] & 0xff ) == ' ' )
			return 0;
	}
	return ( row[CON_TIMESTAMP_CELLS - 1] & 0xff ) == ' ';
}


static int ConSel_RowExists( int line, int current, int totallines ) {
	return line >= 0 && line <= current && current - line < totallines;
}


/*
The word under a position: the run of non-blank cells around it, or of blank ones.
A time stamp counts as a word of its own.
*/
static void ConSel_Word( const short *text, int linewidth, int totallines, conPos_t at, int *first, int *last ) {
	const short *row = text + ( at.line % totallines ) * linewidth;
	int lo = 0, hi = linewidth - 1, a, b, blank;

	if ( ConSel_HasTimestamp( row, linewidth ) ) {
		if ( at.col < CON_TIMESTAMP_CELLS ) {
			*first = 0;
			*last = CON_TIMESTAMP_CELLS - 2;
			return;
		}
		lo = CON_TIMESTAMP_CELLS;
	}
	blank = ( row[at.col] & 0xff ) == ' ';
	for ( a = at.col; a > lo && ( ( row[a - 1] & 0xff ) == ' ' ) == blank; a-- )
		;
	for ( b = at.col; b < hi && ( ( row[b + 1] & 0xff ) == ' ' ) == blank; b++ )
		;
	*first = a;
	*last = b;
}


/*
The text between two positions (both included, in either order) as it was printed:
rows that the console wrapped are put back together, real line ends become '\n',
blanks at the end of a line are dropped, and time stamps are left out unless
nothing but (part of) one time stamp is selected.

used[] is the number of cells printed to in each row. A row that was wrapped ends
with the blanks that stood before the word that was moved down; those are part of
the line and are copied, which is why no blank has to be invented at the joint.

Returns the length written; out is always terminated. Needs room for one character
per selected cell plus one per row.
*/
static int ConSel_Extract( const short *text, const unsigned char *wrap, const unsigned short *used,
		int linewidth, int totallines, int current, conPos_t a, conPos_t b, char *out, int outSize ) {
	conPos_t start = ConSel_Before( b, a ) ? b : a;
	conPos_t end = ConSel_Before( b, a ) ? a : b;
	int n = 0, line;

	if ( outSize <= 0 )
		return 0;
	out[0] = '\0';
	if ( linewidth <= 0 || totallines <= 0 )
		return 0;

	// rows that have scrolled out of the buffer cannot be copied any more
	if ( start.line < current - totallines + 1 ) {
		start.line = current - totallines + 1;
		start.col = 0;
	}
	if ( start.line < 0 ) {
		start.line = 0;
		start.col = 0;
	}
	if ( end.line > current ) {
		end.line = current;
		end.col = linewidth - 1;
	}

	for ( line = start.line; line <= end.line; line++ ) {
		const short *row = text + ( line % totallines ) * linewidth;
		int c0 = line == start.line ? start.col : 0;
		int c1 = line == end.line ? end.col : linewidth - 1;
		// what joins this row to the next one
		int next = line < end.line ? wrap[( line + 1 ) % totallines] : -1;
		int c, len;

		if ( !ConSel_RowExists( line, current, totallines ) )
			continue;
		if ( c0 < 0 )
			c0 = 0;
		if ( c1 > linewidth - 1 )
			c1 = linewidth - 1;

		if ( ConSel_HasTimestamp( row, linewidth ) && !( start.line == end.line && c1 < CON_TIMESTAMP_CELLS ) ) {
			if ( c0 < CON_TIMESTAMP_CELLS )
				c0 = CON_TIMESTAMP_CELLS;
		}

		// only what was printed: the cells behind that are blank because nothing is there
		if ( c1 > (int)used[line % totallines] - 1 )
			c1 = (int)used[line % totallines] - 1;
		len = c1 - c0 + 1;
		if ( len < 0 )
			len = 0;
		// a line's own blanks at its end are dropped; in a row that continues below they are inside the line
		if ( next != CONWRAP_WORD && next != CONWRAP_HARD ) {
			while ( len > 0 && ( row[c0 + len - 1] & 0xff ) == ' ' )
				len--;
		}
		for ( c = 0; c < len && n < outSize - 1; c++ ) {
			int ch = row[c0 + c] & 0xff;
			out[n++] = ch < ' ' ? ' ' : ch; // the font's symbols below space have no text form
		}

		if ( next == CONWRAP_NONE && n < outSize - 1 )
			out[n++] = '\n';
	}

	out[n] = '\0';
	return n;
}

/*
To test: code/client/tests/con_select_test.c builds a small console that prints the
way CL_ConsolePrint does and checks ConSel_Extract and ConSel_Word against it.
  gcc -fsanitize=address,undefined code/client/tests/con_select_test.c -o con_select_test && ./con_select_test
*/

#endif // CON_SELECT_H
