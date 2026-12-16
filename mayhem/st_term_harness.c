/*
 * Headless st terminal driver: feeds a file through st's own tty input path
 * (ttynew(line) -> ttyread -> twrite -> tputc -> CSI/OSC/DCS/sixel parsers ->
 * screen/scrollback model) without an X server. The X11 window layer (x.c)
 * is replaced by the stubs below; st.c, sixel.c and the enabled patch/ code
 * are upstream, unmodified.
 *
 * Input layout:  6 header bytes, then the raw byte stream the "shell" sends.
 *   h[0],h[1]  initial columns / rows      (tnew)
 *   h[2],h[3]  columns / rows after the first half of the stream (tresize,
 *              when they differ from h[0],h[1])
 *   h[4]       scrollback lines to scroll up then down after the stream
 *   h[5]       selection: drag from (0,0) to (h[5]%cols, h[5]/cols%rows)
 *
 * The stream is written into a pipe that st opens as its line ("st -l"),
 * so replies st sends with ttywrite() (DA, DSR, ...) come back as input,
 * just like on a loopback serial line. One input per process run.
 *
 * Built with -DST_DUMP it prints the final screen, title and colour
 * changes: mayhem/test.sh diffs that against known answers.
 */
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>
#include <wchar.h>

#include "st.h"
#include "win.h"

#if SCROLLBACK_PATCH || REFLOW_PATCH
/* exported by patch/scrollback.c / patch/reflow.c (declared in their patch/*.h) */
void kscrollup(const Arg *);
void kscrolldown(const Arg *);
#endif

/* ---- config.h globals that x.c normally defines (upstream defaults) ---- */
char *utmp = NULL;
char *scroll = NULL;
char *stty_args = "stty raw pass8 nl -echo -iexten -cstopb 38400";
#if SIXEL_PATCH
char *vtiden = "\033[?62;4c";
int const sixelbyteorder = LSBFirst;
#else
char *vtiden = "\033[?6c";
#endif
wchar_t *worddelimiters = L" ";
#if KEYBOARDSELECT_PATCH && REFLOW_PATCH
wchar_t *kbds_sdelim = L"!\"#$%&'()*+,-./:;<=>?@[\\]^`{|}~ ";
wchar_t *kbds_ldelim = L" ";
#endif
int allowaltscreen = 1;
/* upstream default is 0; 1 reaches the window-op / title-stack code paths */
int allowwindowops = 1;
char *termname = "st-256color";
unsigned int tabspaces = 8;
unsigned int defaultfg = 259;
unsigned int defaultbg = 258;
unsigned int defaultcs = 256;
unsigned int defaultrcs = 257;
#if BOXDRAW_PATCH
const int boxdraw = 0, boxdraw_bold = 0, boxdraw_braille = 0;
#endif
#if ALPHA_PATCH
float alpha = 0.8;
#endif

/* ---- x.c globals ---- */
Term term;
DC dc;
XWindow xw;
XSelection xsel;
TermWindow win;

#define NCOLORS 260

#ifdef ST_DUMP
#define LOG(...) printf(__VA_ARGS__)
#else
#define LOG(...) do { } while (0)
#endif

/* ---- win.h: the X11 window layer, stubbed ---- */
void xbell(void) { LOG("BELL\n"); }
void xclipcopy(void) { }
#if LIGATURES_PATCH
void xdrawcursor(int cx, int cy, Glyph g, int ox, int oy, Glyph og, Line line, int len) { }
#else
void xdrawcursor(int cx, int cy, Glyph g, int ox, int oy, Glyph og) { }
#endif
void xdrawline(Line line, int x1, int y1, int x2) { }
void xfinishdraw(void) { }
void xloadcols(void) { }
int
xsetcolorname(int x, const char *name)
{
	if (x < 0 || x >= NCOLORS)
		return 1;
	LOG("COLOR %d %s\n", x, name ? name : "(default)");
	return 0;
}
int
xgetcolor(int x, unsigned char *r, unsigned char *g, unsigned char *b)
{
	if (x < 0 || x >= NCOLORS)
		return 1;
	*r = x; *g = x >> 1; *b = x >> 2;
	return 0;
}
void xseticontitle(char *p) { LOG("ICON %s\n", p ? p : ""); }
#if CSI_22_23_PATCH
void xfreetitlestack(void) { }
void xsettitle(char *p, int pop) { LOG("TITLE %s\n", p ? p : ""); }
void xpushtitle(void) { }
#else
void xsettitle(char *p) { LOG("TITLE %s\n", p ? p : ""); }
#endif
int xsetcursor(int c) { return !(0 <= c && c <= 8); }
void xsetmode(int set, unsigned int flags) { win.mode = set ? win.mode | flags : win.mode & ~flags; }
void xsetpointermotion(int set) { }
void xsetsel(char *str) { free(str); }
int xstartdraw(void) { return 1; }
void xximspot(int x, int y) { }
void xclearwin(void) { }
#if REFLOW_PATCH && KEYBOARDSELECT_PATCH
void xdrawglyph(Glyph g, int x, int y) { }
#endif

static void
feed(int wfd, int rfd, const char *p, size_t n)
{
	while (n > 0) {
		size_t c = n > 4096 ? 4096 : n;
		ssize_t w = write(wfd, p, c);
		int avail;

		if (w <= 0) {
			perror("write");
			exit(1);
		}
		p += w;
		n -= w;
		/* drain everything st has not read yet, including its own replies */
		while (ioctl(rfd, FIONREAD, &avail) == 0 && avail > 0)
			ttyread();
	}
}

#ifdef ST_DUMP
static void
dump(void)
{
	char u[8];
	int x, y, end;

	for (y = 0; y < term.row; y++) {
		end = term.col;
		while (end > 0 && (term.line[y][end - 1].u == ' ' || term.line[y][end - 1].u == 0))
			end--;
		printf("|");
		for (x = 0; x < end; x++) {
			Glyph *g = &term.line[y][x];
			size_t l;

			if (g->mode & ATTR_WDUMMY)
				continue;
			l = utf8encode(g->u ? g->u : ' ', u);
			u[l] = '\0';
			fputs(u, stdout);
		}
		printf("|\n");
	}
	printf("CURSOR %d %d\n", term.c.x, term.c.y);
	printf("ATTR00 fg=%u bg=%u mode=%u\n", term.line[0][0].fg, term.line[0][0].bg,
	       (unsigned)term.line[0][0].mode);
}
#endif

int
main(int argc, char **argv)
{
	static unsigned char h[6] = { 80, 24, 80, 24, 0, 0 };
	char *data = NULL, *body, *sel, path[64];
	size_t len = 0, cap = 0, blen, half;
	int pfd[2], fd, cols, rows;
	ssize_t r;
	FILE *f;

	if (argc < 2) {
		fprintf(stderr, "usage: %s <input>\n", argv[0]);
		return 2;
	}
	if (!(f = fopen(argv[1], "rb"))) {
		perror(argv[1]);
		return 2;
	}
	for (;;) {
		if (len == cap && !(data = realloc(data, cap = cap ? cap * 2 : 65536)))
			return 2;
		if ((r = fread(data + len, 1, cap - len, f)) <= 0)
			break;
		len += r;
	}
	fclose(f);
	if (len >= sizeof(h)) {
		memcpy(h, data, sizeof(h));
		body = data + sizeof(h);
		blen = len - sizeof(h);
	} else {
		body = data;
		blen = 0;
	}

	dc.collen = NCOLORS;
	dc.col = calloc(NCOLORS, sizeof(*dc.col));
	win.cw = 6;
	win.ch = 12;
	win.mode = MODE_VISIBLE | MODE_FOCUSED;

	cols = 1 + h[0] % 160;
	rows = 1 + h[1] % 64;
	win.tw = cols * win.cw;
	win.th = rows * win.ch;
	tnew(cols, rows);

	/* the line st reads: a pipe, opened by path like "st -l <line>" does */
	if (pipe(pfd) < 0) {
		perror("pipe");
		return 2;
	}
	snprintf(path, sizeof(path), "/proc/self/fd/%d", pfd[0]);
	fd = ttynew(path, NULL, NULL, NULL);

	half = blen / 2;
	feed(pfd[1], fd, body, half);
	draw();
	/* like a window ConfigureNotify: only a real size change resizes */
	if (1 + h[2] % 160 != cols || 1 + h[3] % 64 != rows) {
		cols = 1 + h[2] % 160;
		rows = 1 + h[3] % 64;
		win.tw = cols * win.cw;
		win.th = rows * win.ch;
		tresize(cols, rows);
	}
	feed(pfd[1], fd, body + half, blen - half);
	draw();

#if SCROLLBACK_PATCH || REFLOW_PATCH
	if (h[4]) {
		kscrollup(&((Arg){ .i = h[4] }));
		draw();
		kscrolldown(&((Arg){ .i = h[4] / 2 }));
		draw();
	}
#endif
	selstart(0, 0, 0);
	/* pointer motion, then button release, as x.c's mouse handlers do */
	selextend(h[5] % term.col, (h[5] / term.col) % term.row, SEL_REGULAR, 0);
	selextend(h[5] % term.col, (h[5] / term.col) % term.row, SEL_REGULAR, 1);
	sel = getsel();
#ifdef ST_DUMP
	dump();
	printf("SEL %s\n", sel ? sel : "");
#endif
	free(sel);
	selclear();
	draw();
	return 0;
}
