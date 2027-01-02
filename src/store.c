// Everything that is written to disk. All writes go to a temporary file first and are then
// renamed, so a flat battery can't leave a half-written settings or progress file.
#include "glide.h"
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

uint64_t hash64(const char *s) { uint64_t h = 1469598103934665603ull; while (*s) { h ^= (unsigned char)*s++; h *= 1099511628211ull; } return h ^ h >> 32; }

bool file_write_atomic(const char *path, const void *data, size_t n)
{
	char tmp[700];
	snprintf(tmp, sizeof tmp, "%s.tmp", path);
	int fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
	if (fd < 0) { logmsg("cannot write %s: %s", tmp, strerror(errno)); return false; }
	const char *p = data; size_t left = n; bool ok = true;
	while (left) {
		ssize_t k = write(fd, p, left);
		if (k < 0 && errno == EINTR) continue;
		if (k <= 0) { ok = false; break; }
		p += k; left -= k;
	}
	if (fsync(fd)) ok = false;
	if (close(fd)) ok = false;
	if (!ok || rename(tmp, path)) { logmsg("cannot save %s: %s", path, strerror(errno)); unlink(tmp); return false; }
	return true;
}
char *file_read(const char *path, size_t *n)
{
	FILE *f = fopen(path, "rb");
	struct stat st;
	char *buf = NULL;
	if (!f) return NULL;
	if (!fstat(fileno(f), &st) && st.st_size < 32 << 20 && (buf = malloc(st.st_size + 1))) {
		size_t k = fread(buf, 1, st.st_size, f);
		buf[k] = 0;
		if (n) *n = k;
	}
	fclose(f);
	return buf;
}

// ---------------------------------------------------------------- settings
Settings S;
static const struct { const char *key; int *v; int def, lo, hi; } ints[] = {
	{ "font_size", &S.font_size, 105, 60, 320 }, { "line_height", &S.line_height, 140, 100, 220 }, { "margin", &S.margin, 5, 0, 16 }, { "margin_v", &S.margin_v, 6, 0, 16 },
	{ "align", &S.align, 0, 0, 2 }, { "hyphens", &S.hyphens, 1, 0, 1 }, { "weight", &S.weight, 1, 0, 4 }, { "book_css", &S.book_css, 1, 0, 1 }, { "para_gap", &S.para_gap, 0, 0, 2 },
	{ "light_on", &S.light_on, 1, 0, 1 }, { "brightness", &S.brightness, 20, 1, 100 }, { "warmth", &S.warmth, 3, 0, 10 }, { "night", &S.night, 0, 0, 1 }, { "auto_light", &S.auto_light, 0, 0, 2 }, { "bedtime", &S.bedtime, 23, 20, 26 },
	{ "refresh", &S.refresh, 1, 0, 2 }, { "full_every", &S.full_every, 20, 0, 50 }, { "full_chapter", &S.full_chapter, 1, 0, 1 },
	{ "swap_buttons", &S.swap_buttons, 0, 0, 1 }, 
	{ "tap0", &S.tap[0], 1, 0, 6 }, { "tap1", &S.tap[1], 0, 0, 6 }, { "tap2", &S.tap[2], 0, 0, 6 }, { "tap3", &S.tap[3], 1, 0, 6 }, { "tap4", &S.tap[4], 2, 0, 6 }, { "tap5", &S.tap[5], 0, 0, 6 }, { "tap6", &S.tap[6], 1, 0, 6 }, { "tap7", &S.tap[7], 0, 0, 6 }, { "tap8", &S.tap[8], 0, 0, 6 },
	{ "rotation", &S.rotation, 0, 0, 5 }, { "rtl", &S.rtl, 0, 0, 1 },
	{ "sleep_min", &S.sleep_min, 10, 0, 60 }, { "poweroff_h", &S.poweroff_h, 48, 0, 168 }, { "sleep_cover", &S.sleep_cover, 1, 0, 1 }, { "footer", &S.footer, 1, 0, 1 },
	{ "footer_left", &S.foot[0], 2, 0, 11 }, { "footer_middle", &S.foot[1], 1, 0, 11 }, { "footer_right", &S.foot[2], 11, 0, 11 },
	{ "fit", &S.fit, 0, 0, 4 }, { "crop", &S.crop, 1, 0, 1 }, { "sort", &S.sort, 0, 0, 3 }, { "plain", &S.plain, 0, 0, 1 }, { "deghost", &S.deghost, 1, 0, 2 }, { "goal", &S.goal, 12, 0, 1000 }, { "goal_min", &S.goal_min, 30, 0, 1000 }, { "goal_run", &S.goal_run, 7, 0, 1000 }, { "sleep_screen", &S.sleep_screen, 0, 0, 1 }, { "cover_open", &S.cover_open, 0, 0, 1 },
	{ "stat_day", &S.day, 0, 0, 1 << 20 }, { "stat_seconds", &S.day_secs, 0, 0, 86400 }, { "stat_pages", &S.day_pages, 0, 0, 1 << 20 }, { "stat_streak", &S.streak, 0, 0, 1 << 20 },
};
bool look_own; Look look_base;
static int *const look_v[12] = { &S.font_size, &S.line_height, &S.margin, &S.margin_v, &S.align, &S.hyphens, &S.weight, &S.book_css, &S.para_gap, &S.fit, &S.crop, &S.rtl };   // saved in this order
void look_get(Look *l) { for (int i = 0; i < LEN(look_v); i++) l->v[i] = *look_v[i]; memcpy(l->font, S.font, sizeof l->font); }
void look_set(const Look *l)
{
	for (int i = 0; i < LEN(look_v); i++) for (int k = 0; k < LEN(ints); k++) if (ints[k].v == look_v[i]) *look_v[i] = CLAMPI(l->v[i], ints[k].lo, ints[k].hi);
	memcpy(S.font, l->font, sizeof S.font);
}
void settings_load(void)
{
	char p[600], *buf, *save = NULL;
	for (int i = 0; i < LEN(ints); i++) *ints[i].v = ints[i].def;
	strcpy(S.font, "Literata"); bool goals = false;
	snprintf(p, sizeof p, "%s/data/settings.txt", app_dir);
	if (!(buf = file_read(p, NULL))) return;
	for (char *l = strtok_r(buf, "\n", &save); l; l = strtok_r(NULL, "\n", &save)) {
		char *eq = strchr(l, '=');
		if (!eq) continue;
		*eq++ = 0;
		if (!strcmp(l, "goal_min")) goals = true;
		if (!strcmp(l, "font")) snprintf(S.font, sizeof S.font, "%s", eq);
		for (int i = 0; i < LEN(ints); i++) if (!strcmp(l, ints[i].key)) *ints[i].v = CLAMPI(atoi(eq), ints[i].lo, ints[i].hi);
	}
	free(buf);
	if (!goals && !S.goal) S.goal = 12;   // from before 2.0, when there was no circle to fill
	if (S.sort == 3) S.sort = 0;          // the to-read list was a way of sorting
}
void settings_save(void)
{
	static char last[2048];
	char p[600], buf[2048]; Look book;
	if (look_own) { look_get(&book); look_set(&look_base); }   // only the usual look belongs in this file
	int n = snprintf(buf, sizeof buf, "font=%s\n", S.font);
	for (int i = 0; i < LEN(ints); i++) n += snprintf(buf + n, sizeof buf - n, "%s=%d\n", ints[i].key, *ints[i].v);
	if (look_own) look_set(&book);
	if (!strcmp(buf, last)) return;
	snprintf(p, sizeof p, "%s/data/settings.txt", app_dir);
	if (file_write_atomic(p, buf, n)) strcpy(last, buf);
}

// ---------------------------------------------------------------- per-book state
static void data_path(char *out, size_t n, const char *dir, const char *book, const char *ext)
{
	snprintf(out, n, "%s/data/%s/%016llx.%s", app_dir, dir, (unsigned long long)hash64(book), ext);
}
static void parse_mark(char *s, Mark *m)   // ch \t frac \t anchor \t text
{
	char *f[4] = { s, "", "", "" };
	for (int i = 1; i < 4; i++) { char *t = strchr(f[i - 1], '\t'); if (!t) break; *t = 0; f[i] = t + 1; }
	memset(m, 0, sizeof *m);
	m->ch = MAXI(0, atoi(f[0])); m->frac = atof(f[1]);
	if (!(m->frac >= 0 && m->frac <= 1)) m->frac = 0;
	snprintf(m->anchor, sizeof m->anchor, "%s", f[2]); snprintf(m->text, sizeof m->text, "%s", f[3]);
}
void state_load(const char *path, BookState *st)
{
	char p[600], *buf, *save = NULL;
	memset(st, 0, sizeof *st);
	st->sec_per_page = 45;
	data_path(p, sizeof p, "books", path, "txt");
	if (!(buf = file_read(p, NULL))) return;
	for (char *l = strtok_r(buf, "\n", &save); l; l = strtok_r(NULL, "\n", &save)) {
		if (!strncmp(l, "pos=", 4)) parse_mark(l + 4, &st->pos);
		else if (!strncmp(l, "mark=", 5) && st->nmarks < MAX_MARKS) parse_mark(l + 5, &st->marks[st->nmarks++]);
		else if (!strncmp(l, "pace=", 5)) { st->sec_per_page = atof(l + 5); if (!(st->sec_per_page >= 3 && st->sec_per_page <= 600)) st->sec_per_page = 45; }
		else if (!strncmp(l, "look=", 5)) {   // in use, 12 values \t font
			char *q = l + 5, *f = strchr(l, '\t'), *e; int i;
			if (!f) continue;
			*f++ = 0; st->own = strtol(q, &q, 10) == 1;
			for (i = 0; i < LEN(st->look.v); i++, q = e) { st->look.v[i] = (int)strtol(q, &e, 10); if (e == q) break; }
			st->has_look = i == LEN(st->look.v); st->own = st->own && st->has_look;
			snprintf(st->look.font, sizeof st->look.font, "%s", f);
		}
		else if (!strncmp(l, "pages=", 6)) {
			char *q = l + 6;
			st->layout_key = strtoul(q, &q, 16);
			int n = strtol(q, &q, 10);
			if (n > 0 && n < 100000 && (st->counts = malloc(n * sizeof(int)))) {
				for (int i = 0; i < n; i++) { st->counts[i] = strtol(q, &q, 10); if (st->counts[i] < 1) n = 0; }
				st->ncounts = n;
			}
		}
	}
	free(buf);
}
static void clean(FILE *f, const Mark *m, const char *key)
{
	char t[96];
	snprintf(t, sizeof t, "%s", m->text);
	for (char *c = t; *c; c++) if (*c == '\t' || *c == '\n') *c = ' ';
	fprintf(f, "%s=%d\t%.6f\t%s\t%s\n", key, m->ch, m->frac, m->anchor, t);
}
void state_save(const char *path, const BookState *st)
{
	char p[600], *buf = NULL; size_t n = 0;
	FILE *f = open_memstream(&buf, &n);
	if (!f) return;
	fprintf(f, "book=%s\npace=%.1f\n", path, st->sec_per_page);
	clean(f, &st->pos, "pos");
	for (int i = 0; i < st->nmarks; i++) clean(f, &st->marks[i], "mark");
	if (st->has_look) { fprintf(f, "look=%d", st->own); for (int i = 0; i < LEN(st->look.v); i++) fprintf(f, " %d", st->look.v[i]); fprintf(f, "\t%s\n", st->look.font); }
	if (st->ncounts) { fprintf(f, "pages=%x %d", st->layout_key, st->ncounts); for (int i = 0; i < st->ncounts; i++) fprintf(f, " %d", st->counts[i]); fputc('\n', f); }
	fclose(f);
	data_path(p, sizeof p, "books", path, "txt");
	if (buf) file_write_atomic(p, buf, n);
	free(buf);
}
void state_free(BookState *st) { free(st->counts); st->counts = NULL; st->ncounts = 0; }

// ---------------------------------------------------------------- crash guard
static void guard_path(char *p, size_t n) { snprintf(p, n, "%s/data/opening", app_dir); }
void guard_set(const char *path)
{
	char p[600]; guard_path(p, sizeof p);
	int fd = open(p, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
	if (fd >= 0) { if (write(fd, path, strlen(path)) < 0) logmsg("guard"); close(fd); }
}
void guard_clear(void) { char p[600]; guard_path(p, sizeof p); unlink(p); }

// ---------------------------------------------------------------- library
LibBook **lib;
int nlib;

bool lib_supported(const char *name)
{
	static const char *ok[] = { "epub", "kepub", "pdf", "mobi", "prc", "pdb", "azw", "azw3", "fb2", "cbz", "cbr", "cb7", "cbt", "txt", "md", "html", "htm", "xhtml", "xps", "docx", "svg" };
	const char *e = strrchr(name, '.');
	if (!e || name[0] == '.') return false;
	for (int i = 0; i < LEN(ok); i++) if (!strcasecmp(e + 1, ok[i])) return true;
	return false;
}
LibBook *lib_find(const char *path) { for (int i = 0; i < nlib; i++) if (!strcmp(lib[i]->path, path)) return lib[i]; return NULL; }

static void lib_free(LibBook *b) { free(b->path); free(b->title); free(b->author); free(b->thumb); free(b); }
static LibBook *lib_add(const char *path)
{
	static int cap;
	if (nlib == cap) { int c = cap ? cap * 2 : 64; LibBook **t = realloc(lib, c * sizeof *t); if (!t) return NULL; lib = t; cap = c; }
	LibBook *b = calloc(1, sizeof *b);
	if (!b) return NULL;
	b->path = strdup(path);
	const char *base = strrchr(path, '/'); base = base ? base + 1 : path;
	b->title = strdup(base); b->author = strdup("");
	char *dot = strrchr(b->title, '.'); if (dot) *dot = 0;
	size_t n = strlen(b->title); if (n > 6 && !strcasecmp(b->title + n - 6, ".kepub")) b->title[n - 6] = 0;
	for (char *c = b->title; *c; c++) if (*c == '_') *c = ' ';
	return lib[nlib++] = b;
}

static void walk(const char *dir, int depth, LibBook **old, int nold)
{
	DIR *d = opendir(dir);
	struct dirent *e;
	if (!d) return;
	while ((e = readdir(d))) {
		char p[1024]; struct stat st;
		if (e->d_name[0] == '.') continue;
		if (snprintf(p, sizeof p, "%s/%s", dir, e->d_name) >= (int)sizeof p || stat(p, &st)) continue;
		if (S_ISDIR(st.st_mode)) { if (depth < 8 && !(depth == 0 && !strcmp(e->d_name, "fonts"))) walk(p, depth + 1, old, nold); continue; }
		if (!S_ISREG(st.st_mode) || st.st_size == 0 || !lib_supported(e->d_name)) continue;
		LibBook *b = lib_add(p);
		if (!b) break;
		b->size = (long)st.st_size; b->mtime = (long)st.st_mtime;
		int lo = 0, hi = nold - 1;   // `old` is sorted by path
		while (lo <= hi) {
			int mid = (lo + hi) / 2, c = strcmp(p, old[mid]->path);
			if (c < 0) hi = mid - 1; else if (c > 0) lo = mid + 1;
			else {
				LibBook *o = old[mid];
				b->last_read = o->last_read; b->progress = o->progress; b->finished = o->finished;
				if (o->size == b->size && o->mtime == b->mtime) {
					b->indexed = o->indexed; b->bad = o->bad;
					char *t = b->title; b->title = o->title; o->title = t;
					t = b->author; b->author = o->author; o->author = t;
				}
				break;
			}
		}
	}
	closedir(d);
}
static int by_path(const void *a, const void *b) { return strcmp((*(LibBook **)a)->path, (*(LibBook **)b)->path); }

void lib_scan(void)
{
	char p[600], *buf, *save = NULL, *bad;
	snprintf(p, sizeof p, "%s/data/library.txt", app_dir);
	if (!lib && (buf = file_read(p, NULL))) {   // size mtime last progress flags \t title \t author \t path
		for (char *l = strtok_r(buf, "\n", &save); l; l = strtok_r(NULL, "\n", &save)) {
			long sz, mt, lr; int pr, fl;
			char *t = strchr(l, '\t'), *a = t ? strchr(t + 1, '\t') : NULL, *q = a ? strchr(a + 1, '\t') : NULL;
			if (!q || sscanf(l, "%ld %ld %ld %d %d", &sz, &mt, &lr, &pr, &fl) != 5) continue;
			*t++ = *a++ = *q++ = 0;
			LibBook *b = lib_add(q);
			if (!b) break;
			free(b->title); free(b->author); b->title = strdup(t); b->author = strdup(a);
			b->size = sz; b->mtime = mt; b->last_read = lr; b->progress = pr; b->indexed = fl & 1; b->bad = fl & 2; b->finished = fl & 4;
			if (!(fl & 8) && !b->bad) for (const char *s = t; s < q; s++) if ((unsigned char)*s > 127) b->indexed = false;   // before 1.6 some accented letters were lost: read these names again
		}
		free(buf);
	}
	LibBook **old = malloc((nlib + 1) * sizeof *old);
	int nold = nlib;
	if (!old) return;
	if (nold) memcpy(old, lib, nold * sizeof *old);
	qsort(old, nold, sizeof *old, by_path);
	nlib = 0;
	walk(plat_books_root(), 0, old, nold);
	for (int i = 0; i < nold; i++) lib_free(old[i]);
	free(old);
	snprintf(p, sizeof p, "%s/data/opening", app_dir);
	if ((bad = file_read(p, NULL))) {   // we crashed while handling this book: leave it alone from now on
		LibBook *b = lib_find(bad);
		logmsg("previous run stopped while processing: %s", bad);
		if (b) { b->bad = b->indexed = true; lib_save(); }
		free(bad); guard_clear();
	}
	logmsg("library: %d books", nlib);
}
void lib_save(void)
{
	char p[600], *buf = NULL; size_t n = 0;
	FILE *f = open_memstream(&buf, &n);
	if (!f) return;
	for (int i = 0; i < nlib; i++) { LibBook *b = lib[i]; fprintf(f, "%ld %ld %ld %d %d\t%s\t%s\t%s\n", b->size, b->mtime, b->last_read, b->progress, b->indexed | b->bad << 1 | b->finished << 2 | 8, b->title, b->author, b->path); }
	fclose(f);
	snprintf(p, sizeof p, "%s/data/library.txt", app_dir);
	if (buf) file_write_atomic(p, buf, n);
	free(buf);
}

static int sort_how;
static const char *sort_title(const char *s)
{
	if (!strncasecmp(s, "the ", 4)) return s + 4;
	if (!strncasecmp(s, "a ", 2)) return s + 2;
	return s;
}
static const char *surname(const char *s) { if (strchr(s, ',')) return s; const char *p = strrchr(s, ' '); return p ? p + 1 : s; }
static int sort_cmp(const void *pa, const void *pb)
{
	const LibBook *a = *(LibBook **)pa, *b = *(LibBook **)pb;
	int c = 0;
	if (sort_how == 0 || sort_how == 3) {
		long x = a->last_read ? a->last_read : 0, y = b->last_read ? b->last_read : 0;
		if (x != y) return x < y ? 1 : -1;
		if (a->mtime != b->mtime) return a->mtime < b->mtime ? 1 : -1;
	}
	if (sort_how == 2) { if (!*a->author != !*b->author) return *a->author ? -1 : 1; c = strcasecmp(surname(a->author), surname(b->author)); }
	if (!c) c = strcasecmp(sort_title(a->title), sort_title(b->title));
	return c ? c : strcmp(a->path, b->path);
}
void lib_sort(int how) { sort_how = how; if (nlib) qsort(lib, nlib, sizeof *lib, sort_cmp); }

static void set_meta(fz_document *doc, const char *key, char **dst)
{
	char t[300] = "";
	fz_lookup_metadata(ctx, doc, key, t, sizeof t);
	char *s = t;
	while (*s == ' ') s++;
	for (char *c = s; *c; c++) if ((unsigned char)*c < 32) *c = ' ';
	size_t n = strlen(s);
	if (n == sizeof t - 1) while (n && ((unsigned char)s[n] & 0xC0) == 0x80) s[--n] = 0;
	while (n && s[n - 1] == ' ') s[--n] = 0;
	if (n && strcasecmp(s, "untitled") && strcasecmp(s, "unknown")) { free(*dst); *dst = strdup(s); }
}

static bool cover_from(fz_document *doc, const char *path, uint8_t *px, int w, int h, bool fill)
{
	fz_page *pg = NULL; fz_pixmap *pm = NULL; fz_device *d = NULL; fz_stext_page *st = NULL;
	fz_stext_options o = { 0 };
	bool cover = false;
	struct stat sb;
	const char *e = strrchr(path, '.');
	bool flow = fz_is_document_reflowable(ctx, doc);
	if (!e || !strcasecmp(e, ".txt") || !strcasecmp(e, ".md") || (flow && !stat(path, &sb) && sb.st_size > 40 << 20)) return false;
	fz_var(pg); fz_var(pm); fz_var(d); fz_var(st); fz_var(cover);
	fz_try(ctx) {
		if (flow) { fz_style_document(ctx, doc, 1, "@page{margin:0 !important}body,html{margin:0 !important;padding:0 !important}"); fz_layout_document(ctx, doc, w, h, h / 30.f); }
		pg = fz_load_chapter_page(ctx, doc, 0, 0);
		fz_rect r = fz_bound_page(ctx, pg);
		bool use = true;
		if (flow) {   // only use the first page if it really is a picture
			int nimg = 0, nchar = 0;
			o.flags = FZ_STEXT_PRESERVE_IMAGES;
			st = fz_new_stext_page_from_page(ctx, pg, &o);
			for (fz_stext_block *bl = st->first_block; bl; bl = bl->next) {
				if (bl->type == FZ_STEXT_BLOCK_IMAGE && bl->bbox.y1 - bl->bbox.y0 > h / 3) { nimg++; r = bl->bbox; }
				if (bl->type == FZ_STEXT_BLOCK_TEXT) for (fz_stext_line *l = bl->u.t.first_line; l; l = l->next) for (fz_stext_char *c = l->first_char; c; c = c->next) nchar++;
			}
			use = nimg && nchar <= 60;
		}
		if (use) {
			float sx = w / fz_max(1, r.x1 - r.x0), sy = h / fz_max(1, r.y1 - r.y0), s = fill ? fz_max(sx, sy) : fz_min(sx, sy);
			memset(px, 255, (size_t)w * h);
			pm = fz_new_pixmap_with_data(ctx, fz_device_gray(ctx), w, h, NULL, 0, w, px);
			d = fz_new_draw_device(ctx, fz_identity, pm);
			fz_run_page(ctx, pg, d, fz_make_matrix(s, 0, 0, s, (w - (r.x1 - r.x0) * s) / 2 - r.x0 * s, (h - (r.y1 - r.y0) * s) / 2 - r.y0 * s), NULL);
			fz_close_device(ctx, d);
			cover = true;
		}
	}
	fz_always(ctx) { fz_drop_stext_page(ctx, st); fz_drop_device(ctx, d); fz_drop_pixmap(ctx, pm); fz_drop_page(ctx, pg); }
	fz_catch(ctx) { fz_report_error(ctx); cover = false; }
	return cover;
}

bool cover_render(const char *path, uint8_t *px, int w, int h, bool fill)
{
	fz_document *doc = NULL;
	bool ok = false;
	fz_var(doc); fz_var(ok);
	fz_try(ctx) { doc = fz_open_document(ctx, path); if (!fz_needs_password(ctx, doc)) ok = cover_from(doc, path, px, w, h, fill); }
	fz_always(ctx) fz_drop_document(ctx, doc);
	fz_catch(ctx) { fz_report_error(ctx); ok = false; }
	return ok;
}

// Reads the title and author and makes the cover thumbnail. Called for one book at a time while idle.
bool lib_index_one(LibBook *b)
{
	fz_document *doc = NULL;
	static uint8_t px[THUMB_W * THUMB_H];
	bool cover = false, ok = true;
	char p[600];
	if (b->indexed) return false;
	guard_set(b->path);
	fz_var(doc); fz_var(cover); fz_var(ok);
	fz_try(ctx) {
		doc = fz_open_document(ctx, b->path);
		if (fz_needs_password(ctx, doc)) fz_throw(ctx, FZ_ERROR_ARGUMENT, "password");
		set_meta(doc, FZ_META_INFO_TITLE, &b->title);
		set_meta(doc, FZ_META_INFO_AUTHOR, &b->author);
		cover = cover_from(doc, b->path, px, THUMB_W, THUMB_H, true);
	}
	fz_always(ctx) { fz_drop_document(ctx, doc); fz_empty_store(ctx); }
	fz_catch(ctx) { logmsg("index %s: %s", b->path, fz_convert_error(ctx, NULL)); ok = false; }
	data_path(p, sizeof p, "covers", b->path, "raw");
	if (cover) file_write_atomic(p, px, sizeof px); else unlink(p);
	b->indexed = true; free(b->thumb); b->thumb = NULL; b->thumb_tried = false;
	guard_clear();
	return ok;
}
const uint8_t *lib_thumb(LibBook *b)
{
	if (!b->thumb_tried && b->indexed) {
		char p[600]; size_t n = 0;
		b->thumb_tried = true;
		data_path(p, sizeof p, "covers", b->path, "raw");
		b->thumb = (uint8_t *)file_read(p, &n);
		if (b->thumb && n != THUMB_W * THUMB_H) { free(b->thumb); b->thumb = NULL; }
	}
	return b->thumb;
}
void lib_drop_thumbs(void) { for (int i = 0; i < nlib; i++) { free(lib[i]->thumb); lib[i]->thumb = NULL; lib[i]->thumb_tried = false; } }
