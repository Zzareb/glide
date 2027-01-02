// Book engine: a thin, paranoid layer over MuPDF. Every MuPDF call is wrapped so that a
// damaged file can only ever produce an error message or a blank page.
#include "glide.h"
#include <sys/stat.h>
#include <ctype.h>
#include <dirent.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#define PT (DPI / 72.f)   // pixels per typographic point

// ---------------------------------------------------------------- fonts
typedef struct { char family[64]; char file[4][512]; } Family;   // regular, bold, italic, bold italic
static Family fam[64];
static int nfam;

static void fonts_dir(const char *dir)
{
	DIR *d = opendir(dir);
	struct dirent *e;
	if (!d) return;
	while ((e = readdir(d))) {
		const char *dot = strrchr(e->d_name, '.');
		char path[512], name[64] = "";
		fz_font *f = NULL;
		if (e->d_name[0] == '.' || !dot || (strcasecmp(dot, ".ttf") && strcasecmp(dot, ".otf") && strcasecmp(dot, ".ttc"))) continue;
		if (!strncmp(e->d_name, "GlideUI", 7)) continue;
		if (snprintf(path, sizeof path, "%s/%s", dir, e->d_name) >= (int)sizeof path) continue;
		int bold = 0, ital = 0;
		fz_var(f);
		fz_try(ctx) {
			f = fz_new_font_from_file(ctx, NULL, path, 0, 0);
			snprintf(name, sizeof name, "%s", fz_font_name(ctx, f));
			bold = fz_font_is_bold(ctx, f); ital = fz_font_is_italic(ctx, f);
		}
		fz_always(ctx) fz_drop_font(ctx, f);
		fz_catch(ctx) { fz_report_error(ctx); continue; }
		// strip a trailing style from the full name to obtain the family
		static const char *st[] = { "regular", "bold", "italic", "oblique", "roman", "book", "medium", "bolditalic" };
		char *last = strrchr(name, ' ');
		if (strlen(name) == 31 && last) for (int i = 0; i < LEN(st); i++) if (!strncasecmp(last + 1, st[i], strlen(last + 1))) { *last = 0; break; }   // MuPDF cuts long names, possibly within the style
		for (bool again = true; again;) {
			again = false;
			for (int i = 0; i < LEN(st); i++) {
				size_t n = strlen(name), m = strlen(st[i]);
				if (n > m + 1 && !strcasecmp(name + n - m, st[i]) && (name[n - m - 1] == ' ' || name[n - m - 1] == '-')) { name[n - m - 1] = 0; again = true; }
			}
		}
		for (char *c = name; *c; c++) if (*c == '"' || *c == '\\' || *c == ';' || *c == '}') *c = ' ';
		if (!name[0]) continue;
		int i;
		for (i = 0; i < nfam && strcmp(fam[i].family, name); i++);
		if (i == nfam) { if (nfam == LEN(fam)) break; memset(&fam[nfam], 0, sizeof fam[0]); snprintf(fam[nfam++].family, 64, "%s", name); }
		char *slot = fam[i].file[bold + 2 * ital];
		if (!*slot) snprintf(slot, 512, "%s", path);
	}
	closedir(d);
}
static int fam_cmp(const void *a, const void *b) { return strcasecmp(((Family *)a)->family, ((Family *)b)->family); }

int fonts_scan(void)
{
	char p[700];
	nfam = 0;
	snprintf(p, sizeof p, "%s/fonts", app_dir); fonts_dir(p);
	snprintf(p, sizeof p, "%s/fonts", plat_books_root()); fonts_dir(p);
	qsort(fam, nfam, sizeof fam[0], fam_cmp);
	return nfam;
}
int fonts_count(void) { return nfam; }
const char *fonts_name(int i) { return i >= 0 && i < nfam ? fam[i].family : ""; }

static fz_font *sys_font(fz_context *c, const char *name, int bold, int ital, int exact)
{
	for (int i = 0; i < nfam; i++) {
		if (strcmp(fam[i].family, name)) continue;
		int want = (bold ? 1 : 0) + (ital ? 2 : 0);
		int order[4] = { want, want & 2 ? 2 : want & 1, 0, 1 };
		for (int k = 0; k < 4; k++)
			if (fam[i].file[order[k]][0]) return fz_new_font_from_file(c, NULL, fam[i].file[order[k]], 0, 0);
	}
	return NULL;
}
fz_font *fonts_open(int i)
{
	fz_font *f = NULL;
	if (i < 0 || i >= nfam) return NULL;
	fz_var(f);
	fz_try(ctx) f = sys_font(ctx, fam[i].family, 0, 0, 0);
	fz_catch(ctx) { fz_report_error(ctx); f = NULL; }
	return f;
}
static fz_font *sys_cjk(fz_context *c, const char *n, int o, int s) { return NULL; }
static fz_font *sys_fallback(fz_context *c, int script, int lang, int serif, int b, int i) { return NULL; }
void fonts_install(void) { fz_install_load_system_font_funcs(ctx, sys_font, sys_cjk, sys_fallback); }

// ---------------------------------------------------------------- language, for hyphenation
extern int glide_default_lang;   // added to MuPDF by patches/mupdf-default-language.patch

static void lang_from(const char *text, const char *tag)   // <tag ...>en-GB</tag>
{
	const char *p = text ? strstr(text, tag) : NULL;
	char l[12]; int n = 0;
	if (!p || !(p = strchr(p, '>'))) return;
	for (p++; *p == ' ' || *p == '\n'; p++);
	while (isalpha((unsigned char)*p) && n < 3) l[n++] = tolower((unsigned char)*p++);
	l[n] = 0;
	if (n >= 2) glide_default_lang = fz_text_language_from_string(l);
}
static bool mobi_locked;
static void find_language(const char *path)
{
	fz_archive *a = NULL; fz_buffer *b = NULL;
	char opf[512] = "";
	const char *e = strrchr(path, '.');
	glide_default_lang = 0;
	if (e && !strcasecmp(e, ".fb2")) {
		char head[16385]; FILE *f = fopen(path, "rb");
		if (f) { head[fread(head, 1, 16384, f)] = 0; fclose(f); lang_from(head, "<lang"); }
		return;
	}
	if (e && (!strcasecmp(e, ".mobi") || !strcasecmp(e, ".prc") || !strcasecmp(e, ".azw") || !strcasecmp(e, ".azw3"))) {   // Windows language id in the first record
		static const struct { int id; const char *l; } ids[] = { { 9, "en" }, { 12, "fr" }, { 7, "de" }, { 10, "es" }, { 16, "it" }, { 22, "pt" }, { 19, "nl" }, { 25, "ru" }, { 29, "sv" }, { 21, "pl" }, { 6, "da" }, { 20, "no" }, { 11, "fi" }, { 8, "el" }, { 14, "hu" }, { 31, "tr" }, { 34, "uk" }, { 2, "bg" }, { 24, "ro" }, { 3, "ca" } };
		unsigned char h[96]; FILE *f = fopen(path, "rb");
		if (!f) return;
		if (fread(h, 1, 82, f) == 82 && !fseek(f, (long)(h[78] << 24 | h[79] << 16 | h[80] << 8 | h[81]), SEEK_SET) && fread(h, 1, 96, f) == 96 && !memcmp(h + 16, "MOBI", 4))
		{
			mobi_locked = h[12] || h[13];
			for (int i = 0; i < LEN(ids); i++) if (h[95] == ids[i].id) glide_default_lang = fz_text_language_from_string(ids[i].l);
		}
		fclose(f);
		return;
	}
	if (!e || strcasecmp(e, ".epub")) return;
	fz_var(a); fz_var(b);
	fz_try(ctx) {
		a = fz_open_archive(ctx, path);
		b = fz_read_archive_entry(ctx, a, "META-INF/container.xml");
		const char *p = strstr(fz_string_from_buffer(ctx, b), "full-path=");
		if (p) { char q = p[10]; const char *z = strchr(p + 11, q); if (z && z - p - 11 < (int)sizeof opf) { memcpy(opf, p + 11, z - p - 11); opf[z - p - 11] = 0; } }
		fz_drop_buffer(ctx, b); b = NULL;
		if (opf[0]) { b = fz_read_archive_entry(ctx, a, opf); lang_from(fz_string_from_buffer(ctx, b), "<dc:language"); }
	}
	fz_always(ctx) { fz_drop_buffer(ctx, b); fz_drop_archive(ctx, a); }
	fz_catch(ctx) fz_report_error(ctx);
}

// ---------------------------------------------------------------- opening
Book *book_open(const char *path, char *err, int errlen)
{
	Book *b = calloc(1, sizeof *b);
	const char *msg = NULL;
	if (!b) return NULL;
	snprintf(err, errlen, "This book could not be opened.");
	mobi_locked = false;
	find_language(path);
	fz_var(msg);
	fz_try(ctx) {
		if (mobi_locked) fz_throw(ctx, FZ_ERROR_ARGUMENT, "DRM protected");   // MuPDF would show gibberish
		b->doc = fz_open_document(ctx, path);
		if (fz_needs_password(ctx, b->doc)) fz_throw(ctx, FZ_ERROR_ARGUMENT, "password protected");
		b->reflow = fz_is_document_reflowable(ctx, b->doc);
	}
	fz_catch(ctx) {
		msg = fz_convert_error(ctx, NULL);
		logmsg("open failed: %s", msg);
		if (strstr(msg, "ncrypt") || strstr(msg, "DRM") || strstr(msg, "password"))
			snprintf(err, errlen, "This book is copy-protected, so it can only be read in Kobo's own software.");
		book_close(b);
		return NULL;
	}
	b->path = strdup(path);
	return b;
}

static void toc_free(Book *b)
{
	for (int i = 0; i < b->ntoc; i++) { free(b->toc[i].title); free(b->toc[i].uri); }
	free(b->toc); b->toc = NULL; b->ntoc = 0;
}

void book_close(Book *b)
{
	if (!b) return;
	toc_free(b);
	fz_drop_document(ctx, b->doc);
	fz_empty_store(ctx);
	free(b->pages); free(b->path); free(b);
}

static void make_css(const char *path, char *css, size_t n, int h)
{
	const char *ext = strrchr(path, '.');
	bool plain = ext && !strcasecmp(ext, ".txt");   // plain text arrives as one big <pre>
	float side = S.margin * 2.835f, top = S.margin_v * 2.835f;       // millimetres to points
	float bot = MAXI(top, S.footer ? 80 / PT : 0);
	size_t k = snprintf(css, n,
		"@page{margin:%.1fpt %.1fpt %.1fpt %.1fpt !important}"
		"*{overflow-wrap:break-word}"
		"body,html,FictionBook{margin:0 !important;padding:0 !important}"
		"*{color:black !important;background-color:transparent !important}"   // tinted pages and pale text only look dirty on e-ink
		"a,a:link{text-decoration:none}"
		"*{line-height:%.2f !important;hyphens:%s !important}"
		"%s",
		top, side, bot, side, S.line_height / 100.f, S.hyphens ? "auto" : "none",
		plain ? "pre{text-align:left !important}" : "pre,code,pre *{line-height:1.2 !important;hyphens:none !important}");
	if (S.font[0])
		k += snprintf(css + k, n - k, "*{font-family:\"%s\",serif !important}%s", S.font, plain ? "" : "pre,code,tt,kbd,samp,pre *{font-family:monospace !important}");
	if (S.align == 0) k += snprintf(css + k, n - k, "body{text-align:justify}");
	else k += snprintf(css + k, n - k, "p,div,li,dd,blockquote{text-align:%s !important}", S.align == 1 ? "justify" : "left");
	if (S.para_gap == 1) k += snprintf(css + k, n - k, "p{margin-top:0 !important;margin-bottom:0 !important;text-indent:1.4em !important}");
	if (S.para_gap == 2) k += snprintf(css + k, n - k, "p{margin-top:0 !important;margin-bottom:0.7em !important;text-indent:0 !important}");
}

void book_layout(Book *b, int w, int h)
{
	char css[2048], tag[2200];
	b->w = w; b->h = h;
	free(b->pages); b->pages = NULL; b->nch = 0;
	b->crop_loc = fz_make_location(-1, -1);
	make_css(b->path, css, sizeof css, h);
	struct stat fs = { 0 }; stat(b->path, &fs);   // a replaced file must be counted again
	snprintf(tag, sizeof tag, "2|%lld|%lld|%d|%d|%d|%d|%s", (long long)fs.st_size, (long long)fs.st_mtime, w, h, S.font_size, S.book_css, css);
	b->key = b->reflow ? (uint32_t)hash64(tag) : 1;
	fz_try(ctx) {
		if (b->reflow) {
			fz_style_document(ctx, b->doc, S.book_css, css);
			fz_layout_document(ctx, b->doc, w / PT, h / PT, S.font_size / 10.f);
		}
		b->nch = fz_count_chapters(ctx, b->doc);
	}
	fz_catch(ctx) { fz_report_error(ctx); b->nch = 0; }
	if (b->nch < 1) b->nch = 1;
	b->pages = malloc(b->nch * sizeof(int));
	if (!b->pages) abort();
	for (int i = 0; i < b->nch; i++) b->pages[i] = -1;
	for (int i = 0; i < b->ntoc; i++) b->toc[i].loc = fz_make_location(-2, -1);
}

int book_pages(Book *b, int ch)
{
	if (ch < 0 || ch >= b->nch) return 0;
	if (b->pages[ch] < 0) {
		int n = 0;
		fz_var(n);
		fz_try(ctx) n = fz_count_chapter_pages(ctx, b->doc, ch);
		fz_catch(ctx) { fz_report_error(ctx); n = 0; }
		b->pages[ch] = MAXI(n, 1);   // a broken chapter becomes one blank page
	}
	return b->pages[ch];
}
int book_total(Book *b)
{
	int t = 0;
	for (int i = 0; i < b->nch; i++) { if (b->pages[i] < 0) return -1; t += b->pages[i]; }
	return t;
}
int book_index(Book *b, View v)
{
	int t = v.pg;
	for (int i = 0; i < v.ch && i < b->nch; i++) { if (b->pages[i] < 0) return -1; t += b->pages[i]; }
	return t;
}
View book_from_index(Book *b, int idx)
{
	View v = { 0, 0, 0 };
	idx = MAXI(idx, 0);
	for (v.ch = 0; v.ch < b->nch; v.ch++) {
		int n = book_pages(b, v.ch);
		if (idx < n) { v.pg = idx; return v; }
		idx -= n;
	}
	v.ch = b->nch - 1; v.pg = book_pages(b, v.ch) - 1;
	return v;
}
float book_progress(Book *b, View v)
{
	int t = book_total(b);
	if (t > 1) return (float)book_index(b, v) / (t - 1);
	if (t == 1) return 1;
	return (v.ch + (float)v.pg / book_pages(b, v.ch)) / b->nch;
}
View book_from_progress(Book *b, float f)
{
	int t = book_total(b);
	if (t > 0) return book_from_index(b, (int)lroundf(f * (t - 1)));
	View v = { 0, 0, 0 };
	float x = f * b->nch;
	v.ch = CLAMPI((int)x, 0, b->nch - 1);
	int n = book_pages(b, v.ch);
	v.pg = CLAMPI((int)((x - v.ch) * n), 0, n - 1);
	return v;
}

// ---------------------------------------------------------------- fixed-layout geometry
static void find_crop(Book *b, fz_page *page, fz_location loc, fz_rect full)
{
	if (b->crop_loc.chapter == loc.chapter && b->crop_loc.page == loc.page) return;
	fz_pixmap *pm = NULL;
	fz_rect r = full;
	float s = 400.f / MAXI(1, full.x1 - full.x0);
	fz_var(pm);
	fz_try(ctx) {
		pm = fz_new_pixmap_from_page(ctx, page, fz_scale(s, s), fz_device_gray(ctx), 0);
		int w = pm->w, h = pm->h, x0 = w, y0 = h, x1 = -1, y1 = -1;
		for (int y = 0; y < h; y++) {
			const uint8_t *q = pm->samples + (size_t)y * pm->stride;
			for (int x = 0; x < w; x++) if (q[x] < 225) { x0 = MINI(x0, x); x1 = MAXI(x1, x); y0 = MINI(y0, y); y1 = MAXI(y1, y); }
		}
		if (x1 - x0 > w / 4 && y1 - y0 > h / 8) {   // ignore nearly empty pages
			int pad = w / 50;
			r.x0 = full.x0 + MAXI(0, x0 - pad) / s; r.x1 = full.x0 + MINI(w, x1 + 1 + pad) / s;
			r.y0 = full.y0 + MAXI(0, y0 - pad) / s; r.y1 = full.y0 + MINI(h, y1 + 1 + pad) / s;
		}
	}
	fz_always(ctx) fz_drop_pixmap(ctx, pm);
	fz_catch(ctx) fz_report_error(ctx);
	b->crop = r; b->crop_loc = loc;
}

typedef struct { fz_matrix m; int cols, rows; } Geo;
static int slices(float len, int view) { int ov = view / 12; return len <= view * 1.02f ? 1 : 1 + (int)ceilf((len - view) / (view - ov)); }
static float slice_off(float len, int view, int n, int i) { return n <= 1 ? (view - len) / 2 : -i * (len - view) / (n - 1); }

// Settings.fit: 0 = whole page, 1 = page width, 2.. = enlarged
static Geo geometry(Book *b, fz_page *page, View v)
{
	static const float zoom[] = { 0, 1, 1.5f, 2, 3 };
	Geo g = { fz_scale(PT, PT), 1, 1 };
	if (b->reflow) return g;
	fz_rect r = fz_bound_page(ctx, page);
	if (S.crop) { find_crop(b, page, fz_make_location(v.ch, v.pg), r); r = b->crop; }
	float rw = fz_max(1, r.x1 - r.x0), rh = fz_max(1, r.y1 - r.y0), s;
	if (S.fit == 0) s = fz_min(b->w / rw, b->h / rh); else s = b->w / rw * zoom[CLAMPI(S.fit, 1, 4)];
	g.cols = slices(rw * s, b->w); g.rows = slices(rh * s, b->h);
	int sub = CLAMPI(v.sub, 0, g.cols * g.rows - 1), col = sub % g.cols, row = sub / g.cols;
	if (S.rtl) col = g.cols - 1 - col;
	g.m = fz_make_matrix(s, 0, 0, s, slice_off(rw * s, b->w, g.cols, col) - r.x0 * s, slice_off(rh * s, b->h, g.rows, row) - r.y0 * s);
	return g;
}

int book_subs(Book *b, View v)
{
	int n = 1;
	fz_page *p = NULL;
	if (b->reflow || S.fit == 0) return 1;
	fz_var(p); fz_var(n);
	fz_try(ctx) { p = fz_load_chapter_page(ctx, b->doc, v.ch, v.pg); Geo g = geometry(b, p, v); n = g.cols * g.rows; }
	fz_always(ctx) fz_drop_page(ctx, p);
	fz_catch(ctx) fz_report_error(ctx);
	return n;
}
bool book_next(Book *b, View *v)
{
	if (v->sub + 1 < book_subs(b, *v)) { v->sub++; return true; }
	if (v->pg + 1 < book_pages(b, v->ch)) { v->pg++; v->sub = 0; return true; }
	if (v->ch + 1 < b->nch) { v->ch++; v->pg = v->sub = 0; return true; }
	return false;
}
bool book_prev(Book *b, View *v)
{
	if (v->sub > 0) { v->sub--; return true; }
	if (v->pg > 0) v->pg--;
	else if (v->ch > 0) { v->ch--; v->pg = book_pages(b, v->ch) - 1; }
	else return false;
	v->sub = 0; v->sub = book_subs(b, *v) - 1;
	return true;
}

// ---------------------------------------------------------------- rendering
bool book_render(Book *b, View v, uint8_t *px, const char *hl)
{
	fz_pixmap *pm = NULL; fz_device *d = NULL; fz_page *page = NULL; fz_stext_page *st = NULL;
	bool ok = true;
	memset(px, 255, (size_t)b->w * b->h);
	fz_var(pm); fz_var(d); fz_var(page); fz_var(st); fz_var(ok);
	fz_try(ctx) {
		page = fz_load_chapter_page(ctx, b->doc, v.ch, v.pg);
		Geo g = geometry(b, page, v);
		pm = fz_new_pixmap_with_data(ctx, fz_device_gray(ctx), b->w, b->h, NULL, 0, b->w, px);
		d = fz_new_draw_device(ctx, fz_identity, pm);
		fz_run_page(ctx, page, d, g.m, NULL);
		fz_close_device(ctx, d);
		if (hl && *hl) {
			fz_quad q[64];
			st = fz_new_stext_page_from_page(ctx, page, NULL);
			int n = fz_search_stext_page(ctx, st, hl, NULL, q, LEN(q));
			for (int i = 0; i < n; i++) {
				fz_irect r = fz_round_rect(fz_transform_rect(fz_rect_from_quad(q[i]), g.m));
				for (int y = MAXI(r.y0, 0); y < MINI(r.y1, b->h); y++)
					for (int x = MAXI(r.x0, 0); x < MINI(r.x1, b->w); x++) px[(size_t)y * b->w + x] = px[(size_t)y * b->w + x] * 3 / 4;
			}
		}
	}
	fz_always(ctx) { fz_drop_stext_page(ctx, st); fz_drop_device(ctx, d); fz_drop_pixmap(ctx, pm); fz_drop_page(ctx, page); }
	fz_catch(ctx) { fz_report_error(ctx); ok = false; }
	if (S.weight) {   // darken anti-aliased edges: heavier strokes without changing the layout
		static uint8_t lut[256]; static int have = -1;
		if (have != S.weight) { have = S.weight; for (int i = 0; i < 256; i++) lut[i] = (uint8_t)(255 * powf(i / 255.f, 1 + 0.45f * S.weight) + 0.5f); }
		for (size_t i = 0, n = (size_t)b->w * b->h; i < n; i++) px[i] = lut[px[i]];
	}
	return ok;
}

// ---------------------------------------------------------------- positions that survive a new layout
static char *page_text(Book *b, int ch, int pg)   // visible characters only, caller frees
{
	fz_stext_page *st = NULL;
	char *out = NULL; size_t n = 0, cap = 0;
	fz_var(st); fz_var(out); fz_var(n); fz_var(cap);
	fz_try(ctx) {
		st = fz_new_stext_page_from_chapter_page_number(ctx, b->doc, ch, pg, NULL);
		for (fz_stext_block *bl = st->first_block; bl; bl = bl->next) {
			if (bl->type != FZ_STEXT_BLOCK_TEXT) continue;
			for (fz_stext_line *l = bl->u.t.first_line; l; l = l->next)
				for (fz_stext_char *c = l->first_char; c; c = c->next) {
					if (c->c <= 32 || c->c == 0xA0 || c->c == '-' || c->c == 0xAD || c->c == 0x2010) continue;
					if (n + 8 > cap) { char *t = realloc(out, cap = cap * 2 + 256); if (!t) fz_throw(ctx, FZ_ERROR_SYSTEM, "no memory"); out = t; }
					n += fz_runetochar(out + n, c->c);
				}
		}
	}
	fz_always(ctx) fz_drop_stext_page(ctx, st);
	fz_catch(ctx) fz_report_error(ctx);
	if (out) out[n] = 0;
	return out ? out : strdup("");
}

static bool split_word(fz_stext_line *l) { return l->last_char && l->last_char->c == 0xAD; }   // hyphenated by the layout: no space before the next line
static void readable_start(Book *b, View v, char *dst, int cap)
{
	fz_stext_page *st = NULL;
	int n = 0;
	fz_var(st); fz_var(n);
	fz_try(ctx) {
		st = fz_new_stext_page_from_chapter_page_number(ctx, b->doc, v.ch, v.pg, NULL);
		for (fz_stext_block *bl = st->first_block; bl && n < cap - 8; bl = bl->next) {
			if (bl->type != FZ_STEXT_BLOCK_TEXT) continue;
			for (fz_stext_line *l = bl->u.t.first_line; l && n < cap - 8; l = l->next) {
				for (fz_stext_char *c = l->first_char; c && n < cap - 8; c = c->next) if (c->c >= 32 && c->c != 0xAD) n += fz_runetochar(dst + n, c->c);
				if (n && dst[n - 1] != ' ' && !split_word(l)) dst[n++] = ' ';
			}
		}
	}
	fz_always(ctx) fz_drop_stext_page(ctx, st);
	fz_catch(ctx) fz_report_error(ctx);
	dst[n] = 0;
}

Mark book_mark(Book *b, View v)
{
	Mark m = { 0 };
	m.ch = v.ch;
	m.frac = (float)v.pg / book_pages(b, v.ch);
	if (b->reflow) {
		char *t = page_text(b, v.ch, v.pg);
		int n = MINI((int)strlen(t), (int)sizeof m.anchor - 1);
		while (n > 0 && ((unsigned char)t[n] & 0xC0) == 0x80) n--;
		memcpy(m.anchor, t, n); m.anchor[n] = 0;
		free(t);
	}
	readable_start(b, v, m.text, sizeof m.text);
	return m;
}

View book_find_mark(Book *b, const Mark *m)
{
	View v = { CLAMPI(m->ch, 0, b->nch - 1), 0, 0 };
	int n = book_pages(b, v.ch), guess = CLAMPI((int)(m->frac * n + 0.02f), 0, n - 1);
	v.pg = guess;
	if (!b->reflow || !m->anchor[0] || guess == 0) return v;
	// The saved page starts with `anchor`. Look for it near the guess, nearest first. Text cut by a
	// page break is caught by joining each page with the start of the next one.
	int span = MAXI(4, n / 25);
	for (int k = 0; k <= 2 * span; k++) {
		int p = guess + (k & 1 ? (k + 1) / 2 : -k / 2);
		if (p < 0 || p >= n) continue;
		char *a = page_text(b, v.ch, p), *c = p + 1 < n ? page_text(b, v.ch, p + 1) : strdup("");
		size_t la = strlen(a), take = MINI(strlen(c), sizeof m->anchor);
		char *j = realloc(a, la + take + 1);
		bool hit = false;
		if (j) { a = j; memcpy(a + la, c, take); a[la + take] = 0; char *f = strstr(a, m->anchor); hit = f && (size_t)(f - a) < la; }
		free(a); free(c);
		if (hit) { v.pg = p; return v; }
	}
	return v;
}

// ---------------------------------------------------------------- contents, links, search
static void toc_walk(Book *b, fz_outline *o, int level)
{
	for (; o && b->ntoc < 5000; o = o->next) {
		if (o->title && o->uri) {
			TocItem *t = realloc(b->toc, (b->ntoc + 1) * sizeof *t);
			if (!t) return;
			b->toc = t; t += b->ntoc++;
			while (isspace((unsigned char)*o->title)) memmove(o->title, o->title + 1, strlen(o->title));
			for (char *c = o->title; *c; c++) if (*c == '\n' || *c == '\r' || *c == '\t') *c = ' ';
			t->title = strdup(o->title); t->uri = strdup(o->uri); t->level = level; t->loc = fz_make_location(-2, -1);
		}
		if (level < 8) toc_walk(b, o->down, level + 1);
	}
}
void book_load_toc(Book *b)
{
	fz_outline *o = NULL;
	if (b->toc_loaded) return;
	b->toc_loaded = true;
	fz_var(o);
	fz_try(ctx) { o = fz_load_outline(ctx, b->doc); toc_walk(b, o, 0); }
	fz_always(ctx) fz_drop_outline(ctx, o);
	fz_catch(ctx) fz_report_error(ctx);
}
static fz_location resolve(Book *b, const char *uri)
{
	fz_location l = { -1, -1 };
	fz_var(l);
	fz_try(ctx) { fz_link_dest d = fz_resolve_link_dest(ctx, b->doc, uri); l = d.loc; }
	fz_catch(ctx) fz_report_error(ctx);
	return l;
}
View book_toc_view(Book *b, TocItem *t)
{
	if (t->loc.chapter == -2 || t->loc.page < 0) t->loc = resolve(b, t->uri);
	View v = { MAXI(t->loc.chapter, 0), MAXI(t->loc.page, 0), 0 };
	v.ch = MINI(v.ch, b->nch - 1); v.pg = MINI(v.pg, book_pages(b, v.ch) - 1);
	return v;
}
static void toc_chapter(Book *b, TocItem *t)   // which chapter an entry is in; finding that alone needs no layout
{
	if (t->loc.chapter != -2) return;
	char *hash = b->nch > 1 ? strchr(t->uri, '#') : NULL;
	if (hash) *hash = 0;
	t->loc = resolve(b, t->uri);
	if (hash) { *hash = '#'; t->loc.page = -1; }
}
static void toc_page(Book *b, TocItem *t)
{
	int ch = t->loc.chapter;
	if (ch < 0 || t->loc.page >= 0) return;
	t->loc = resolve(b, t->uri);
	if (t->loc.chapter < 0 || t->loc.page < 0) t->loc = fz_make_location(ch, 0);
}
// Background work after opening: lays out one more chapter and finds the contents entries in it while it is still in memory.
bool book_count_step(Book *b)
{
	for (int i = 0; i < b->nch; i++) if (b->pages[i] < 0) {
		book_pages(b, i); book_load_toc(b);
		for (int k = 0; k < b->ntoc; k++) { toc_chapter(b, &b->toc[k]); if (b->toc[k].loc.chapter == i) toc_page(b, &b->toc[k]); }
		return true;
	}
	book_load_toc(b);
	for (int k = 0; k < b->ntoc; k++) { toc_chapter(b, &b->toc[k]); if (b->toc[k].loc.chapter >= 0 && b->toc[k].loc.page < 0) { toc_page(b, &b->toc[k]); return true; } }
	return false;
}
const char *book_section(Book *b, View v)
{
	const char *best = NULL;
	book_load_toc(b);
	for (int i = 0; i < b->ntoc; i++) {
		TocItem *t = &b->toc[i];
		toc_chapter(b, t);
		if (t->loc.chapter == v.ch) toc_page(b, t);
		if (t->loc.chapter < 0) continue;
		if (t->loc.chapter < v.ch || (t->loc.chapter == v.ch && t->loc.page <= v.pg)) best = t->title;
	}
	return best;
}

bool book_link_at(Book *b, View v, int x, int y, View *dest)
{
	fz_page *p = NULL; fz_link *links = NULL;
	bool hit = false;
	fz_var(p); fz_var(links); fz_var(hit);
	fz_try(ctx) {
		p = fz_load_chapter_page(ctx, b->doc, v.ch, v.pg);
		links = fz_load_links(ctx, p);
		if (links) {
			fz_matrix inv = fz_invert_matrix(geometry(b, p, v).m);
			fz_point q = fz_transform_point_xy(x, y, inv);
			float slop = 20 * fz_matrix_expansion(inv);
			for (fz_link *l = links; l; l = l->next) {
				if (!fz_is_point_inside_rect(q, fz_expand_rect(l->rect, slop)) || fz_is_external_link(ctx, l->uri)) continue;
				fz_location loc = fz_resolve_link_dest(ctx, b->doc, l->uri).loc;
				if (loc.chapter < 0 || loc.page < 0) continue;
				dest->ch = MINI(loc.chapter, b->nch - 1); dest->pg = loc.page; dest->sub = 0; hit = true; break;
			}
		}
	}
	fz_always(ctx) { fz_drop_link(ctx, links); fz_drop_page(ctx, p); }
	fz_catch(ctx) { fz_report_error(ctx); hit = false; }
	if (hit) dest->pg = CLAMPI(dest->pg, 0, book_pages(b, dest->ch) - 1);
	return hit;
}

// ---------------------------------------------------------------- footnotes
typedef struct { float x0, x1, y0, y1; bool link; int first; } TextRow;   // one line of text; link: it starts with a link
enum { MAX_ROWS = 160 };
static int row_cmp(const void *a, const void *b) { float d = ((const TextRow *)a)->y0 - ((const TextRow *)b)->y0; return d < 0 ? -1 : d > 0; }
static int text_rows(fz_stext_page *st, fz_link *links, TextRow *r)
{
	int n = 0;
	for (fz_stext_block *bl = st->first_block; bl; bl = bl->next) {
		if (bl->type != FZ_STEXT_BLOCK_TEXT) continue;
		for (fz_stext_line *l = bl->u.t.first_line; l; l = l->next) {
			fz_stext_char *c = l->first_char;
			while (c && (c->c <= 32 || c->c == 0xA0)) c = c->next;
			if (!c) continue;
			float x0 = fz_rect_from_quad(c->quad).x0; fz_rect q = l->bbox; int i;
			for (i = 0; i < n; i++) {   // raised numbers are lines of their own: join them to the text beside them
				float o = fz_min(q.y1, r[i].y1) - fz_max(q.y0, r[i].y0);
				if (o > 0.45f * fz_min(q.y1 - q.y0, r[i].y1 - r[i].y0)) break;
			}
			if (i == n) { if (n == MAX_ROWS) return n; r[n++] = (TextRow){ x0, q.x1, q.y0, q.y1, false, c->c }; continue; }
			if (x0 < r[i].x0) { r[i].x0 = x0; r[i].first = c->c; }
			r[i].x1 = fz_max(r[i].x1, q.x1); r[i].y0 = fz_min(r[i].y0, q.y0); r[i].y1 = fz_max(r[i].y1, q.y1);
		}
	}
	qsort(r, n, sizeof *r, row_cmp);
	for (int i = 0; i < n; i++) for (fz_link *l = links; l; l = l->next)
		if (l->rect.x0 < r[i].x0 + 2 && l->rect.x1 > r[i].x0 && l->rect.y0 < r[i].y1 && l->rect.y1 > r[i].y0 && (l->rect.y0 + l->rect.y1) / 2 > r[i].y0 && (l->rect.y0 + l->rect.y1) / 2 < r[i].y1) r[i].link = true;
	return n;
}
static bool sign(int c) { return c == '*' || c == 0x2020 || c == 0x2021 || c == 0xA7 || c == 0xB6 || c == 0xB9 || c == 0xB2 || c == 0xB3 || (c >= 0x2070 && c <= 0x2079); }
static bool opens_note(const TextRow *r) { return r->link || r->first == '[' || (r->first >= '0' && r->first <= '9') || sign(r->first); }
// Is this link a reference to a note?  Its text is a number, a sign, one letter or something short in brackets, and it stands in running text:
// a number that opens a paragraph is the way back from a note, or an entry of a contents page.
static bool note_ref(fz_stext_page *st, fz_rect link, const TextRow *r, int n)
{
	int digits = 0, signs = 0, letters = 0, other = 0, brackets = 0;
	for (fz_stext_block *bl = st->first_block; bl; bl = bl->next) {
		if (bl->type != FZ_STEXT_BLOCK_TEXT) continue;
		for (fz_stext_line *l = bl->u.t.first_line; l; l = l->next) for (fz_stext_char *c = l->first_char; c; c = c->next) {
			fz_rect q = fz_rect_from_quad(c->quad);
			if (!fz_is_point_inside_rect(fz_make_point((q.x0 + q.x1) / 2, (q.y0 + q.y1) / 2), link) || c->c <= 32 || c->c == 0xA0) continue;
			if (c->c >= '0' && c->c <= '9') digits++; else if (sign(c->c)) signs++; else if (strchr("[](){}", c->c < 128 ? c->c : 'x')) brackets++;
			else if (isalpha(c->c < 128 ? c->c : 0) || c->c > 0xBF) letters++; else other++;
		}
	}
	int len = digits + signs + letters + other;
	if (!len || len > (brackets >= 2 ? 6 : 4) || (brackets < 2 && (letters > 1 || other))) return false;
	float mid = (link.y0 + link.y1) / 2, left = 1e9f, right = 0; int at = -1;
	for (int i = 0; i < n; i++) { left = fz_min(left, r[i].x0); right = fz_max(right, r[i].x1); if (mid > r[i].y0 && mid < r[i].y1) at = i; }
	if (at < 0) return false;
	if (link.x0 > r[at].x0 + 3) return true;
	return at > 0 && r[at].x0 < left + 3 && r[at - 1].x1 > right - 0.1f * (right - left);   // first on its line, but the sentence comes from the line before
}
int book_note_at(Book *b, View v, int x, int y, int maxh, Strip s[2], View *dest, bool *more)
{
	fz_page *p = NULL; fz_link *links = NULL; fz_stext_page *st = NULL; fz_link_dest to = fz_make_link_dest_none();
	static TextRow r[MAX_ROWS];
	int out = 0; bool ref = false;
	*more = false;
	if (!b->reflow) return 0;
	fz_var(p); fz_var(links); fz_var(st); fz_var(to); fz_var(ref);
	fz_try(ctx) {
		p = fz_load_chapter_page(ctx, b->doc, v.ch, v.pg); links = fz_load_links(ctx, p);
		fz_point q = { x / PT, y / PT };
		for (fz_link *l = links; l && !ref; l = l->next) {
			if (!fz_is_point_inside_rect(q, fz_expand_rect(l->rect, 20 / PT)) || fz_is_external_link(ctx, l->uri)) continue;
			st = fz_new_stext_page_from_page(ctx, p, NULL);
			if (!note_ref(st, l->rect, r, text_rows(st, links, r))) break;   // the same link that book_link_at() would take
			to = fz_resolve_link_dest(ctx, b->doc, l->uri); ref = to.loc.chapter >= 0 && to.loc.page >= 0;
			break;
		}
	}
	fz_always(ctx) { fz_drop_stext_page(ctx, st); fz_drop_link(ctx, links); fz_drop_page(ctx, p); }
	fz_catch(ctx) { fz_report_error(ctx); ref = false; }
	if (!ref) return 0;
	View w = { MINI(to.loc.chapter, b->nch - 1), 0, 0 };
	w.pg = CLAMPI(to.loc.page, 0, book_pages(b, w.ch) - 1);
	*dest = w;
	float from = (to.y > 0 ? to.y : 0) + S.margin_v * 2.835f;   // MuPDF counts from the top of the text
	int used = 0; bool marked = false, open = true;
	for (int part = 0; part < 2 && open; part++, w.pg++) {
		if (w.pg >= book_pages(b, w.ch)) break;
		int n = 0;
		p = NULL; links = NULL; st = NULL;
		fz_var(n);
		fz_try(ctx) {
			p = fz_load_chapter_page(ctx, b->doc, w.ch, w.pg); links = fz_load_links(ctx, p);
			st = fz_new_stext_page_from_page(ctx, p, NULL); n = text_rows(st, links, r);
		}
		fz_always(ctx) { fz_drop_stext_page(ctx, st); fz_drop_link(ctx, links); fz_drop_page(ctx, p); }
		fz_catch(ctx) { fz_report_error(ctx); n = 0; }
		int i = 0, a;
		if (!part) { while (i < n && (r[i].y0 + r[i].y1) / 2 < from) i++; if (i < n) marked = opens_note(&r[i]); }
		if (i >= n) { if (!part) continue; break; }
		float right = 0, step = 0;
		for (int k = 0; k < n; k++) { right = fz_max(right, r[k].x1); if (k && (step == 0 || r[k].y0 - r[k - 1].y0 < step)) step = r[k].y0 - r[k - 1].y0; }
		int top = (int)((i ? (r[i - 1].y1 + r[i].y0) / 2 : fz_max(0, r[i].y0 - 3)) * PT), bottom = top;
		if (i && r[i - 1].y1 > r[i].y0) top = bottom = (int)(r[i].y0 * PT);
		for (a = i; i < n; i++) {
			if (i > a || part) {   // does another note begin here?
				bool far = i > a && r[i].y0 - r[i - 1].y0 > step * 1.3f, fresh = far || i == a || r[i - 1].x1 < right * 0.93f || r[i].x0 > r[i - 1].x0 + 4;
				if (far && w.ch == v.ch) { open = false; break; }   // a note among the text itself: the text goes on after it
				if (marked ? opens_note(&r[i]) && (fresh || r[i].link) : far || (i > a && r[i].link)) { open = false; break; }
			}
			int end = (int)((i + 1 < n ? fz_max((r[i].y1 + r[i + 1].y0) / 2, r[i].y1 - 1) : r[i].y1 + 3) * PT);
			if (used + end - top > maxh) { *more = true; open = false; break; }
			bottom = end;
		}
		bottom = MINI(bottom, b->h);
		if (bottom > top) { s[out++] = (Strip){ w, MAXI(0, top), bottom }; used += bottom - top; }
	}
	return out;
}

int book_search_page(Book *b, View v, const char *needle, Hit *hits, int max)
{
	fz_stext_page *st = NULL;
	int found = 0;
	fz_var(st); fz_var(found);
	fz_try(ctx) {
		fz_quad q[32]; int mark[32];
		st = fz_new_stext_page_from_chapter_page_number(ctx, b->doc, v.ch, v.pg, NULL);
		int n = fz_search_stext_page(ctx, st, needle, mark, q, LEN(q));
		for (int i = 0; i < n && found < max; i++) {
			if (i && !mark[i]) continue;   // continuation of the previous hit on the next line
			fz_point c = { (q[i].ul.x + q[i].ur.x) / 2, (q[i].ul.y + q[i].ll.y) / 2 };
			Hit *h = &hits[found];
			int k = 0;
			h->v = v; h->text[0] = 0;
			for (fz_stext_block *bl = st->first_block; bl && !k; bl = bl->next) {
				if (bl->type != FZ_STEXT_BLOCK_TEXT) continue;
				for (fz_stext_line *l = bl->u.t.first_line; l && !k; l = l->next)
					if (fz_is_point_inside_rect(c, l->bbox))
						for (int part = 0; part < 2 && l; part++, l = l->next ? l->next : l) {
							for (fz_stext_char *s = l->first_char; s && k < (int)sizeof h->text - 8; s = s->next) if (s->c >= 32 && s->c != 0xAD) k += fz_runetochar(h->text + k, s->c);
							if (!l->next) break;
							if (k < (int)sizeof h->text - 8 && !split_word(l)) h->text[k++] = ' ';
						}
			}
			h->text[k] = 0;
			found++;
		}
	}
	fz_always(ctx) fz_drop_stext_page(ctx, st);
	fz_catch(ctx) fz_report_error(ctx);
	return found;
}
