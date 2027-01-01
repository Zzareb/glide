// What was read and when, and the to-read list.  Both are small text files on the Kobo; nothing is sent anywhere.
#include "glide.h"
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>

DayStat *days; int ndays;            // sorted by day
BookStat *reads; int nreads;
FinStat *fins; int nfins;            // sorted by day
ToRead *todo; int ntodo;
BatPoint *bat; int nbat;
static bool bat_changed, bat_locked;
static bool changed, todo_changed, locked, todo_locked;   // locked: a file is there but could not be read, so never overwrite it

int day_of(time_t t) { struct tm tm; localtime_r(&t, &tm); tm.tm_hour = 12; tm.tm_min = tm.tm_sec = 0; return (int)(timegm(&tm) / 86400); }
void day_split(int day, int *y, int *m, int *d) { time_t t = (time_t)day * 86400; struct tm tm; gmtime_r(&t, &tm); *y = tm.tm_year + 1900; *m = tm.tm_mon; *d = tm.tm_mday; }
int day_make(int y, int m, int d) { struct tm tm = { .tm_year = y - 1900, .tm_mon = m, .tm_mday = d, .tm_hour = 12 }; return (int)(timegm(&tm) / 86400); }
enum { DAY_MIN = 19700, DAY_MAX = 60000 };   // end of 2023: an earlier date means that the clock is wrong

static void *grow(void *p, int n, size_t size) { return n & 63 ? p : realloc(p, (n + 64) * size); }   // room for one more
static char *clean(const char *s) { char *t = strdup(s ? s : ""); if (t) for (char *c = t; *c; c++) if (*c == '\t' || *c == '\n' || *c == '\r') *c = ' '; return t; }

DayStat *day_find(int day)
{
	int lo = 0, hi = ndays - 1;
	while (lo <= hi) { int m = (lo + hi) / 2; if (days[m].day == day) return &days[m]; if (days[m].day < day) lo = m + 1; else hi = m - 1; }
	return NULL;
}
static void day_add(int day, int secs, int pages)
{
	DayStat *d = day_find(day);
	if (!d) {
		void *p = grow(days, ndays, sizeof *days);
		if (!p) return;
		days = p;
		int i = ndays++;
		while (i > 0 && days[i - 1].day > day) { days[i] = days[i - 1]; i--; }
		days[i] = (DayStat){ .day = day };
		d = &days[i];
	}
	d->secs = MINI(d->secs + secs, 86400); d->pages = MINI(d->pages + pages, 100000);
}
BookStat *read_find(const char *path) { uint64_t id = hash64(path); for (int i = 0; i < nreads; i++) if (reads[i].id == id) return &reads[i]; return NULL; }
static BookStat *read_get(const LibBook *b, int day)
{
	BookStat *r = read_find(b->path);
	if (!r) {
		void *p = grow(reads, nreads, sizeof *reads);
		if (!p) return NULL;
		reads = p; r = &reads[nreads++];
		*r = (BookStat){ .id = hash64(b->path), .start = day };
	}
	if (!r->title || strcmp(r->title, b->title)) { free(r->title); r->title = clean(b->title); }
	if (!r->author || strcmp(r->author, b->author)) { free(r->author); r->author = clean(b->author); }
	return r;
}
void hist_add(const LibBook *b, int day, int secs, int pages)
{
	if (day < DAY_MIN || day > DAY_MAX) return;
	day_add(day, secs, pages);
	BookStat *r = b ? read_get(b, day) : NULL;
	if (r) { r->secs = MINI(r->secs + secs, 1 << 30); r->pages = MINI(r->pages + pages, 1 << 30); r->last = day; }
	changed = true;
}
static bool fin_add(int day, uint64_t id)
{
	void *p = grow(fins, nfins, sizeof *fins);
	if (!p) return false;
	fins = p;
	int i = nfins++;
	while (i > 0 && fins[i - 1].day > day) { fins[i] = fins[i - 1]; i--; }
	fins[i] = (FinStat){ day, id };
	return true;
}
static int year_of(int day) { int y, m, d; day_split(day, &y, &m, &d); return y; }
int hist_finished(const char *path) { uint64_t id = hash64(path); for (int i = nfins - 1; i >= 0; i--) if (fins[i].id == id) return fins[i].day; return 0; }
void hist_finish(const LibBook *b, int day, bool on)   // a book counts once a year
{
	if (day < DAY_MIN || day > DAY_MAX) return;
	uint64_t id = hash64(b->path); int y = year_of(day);
	if (on) {
		for (int i = 0; i < nfins; i++) if (fins[i].id == id && year_of(fins[i].day) == y) return;
		BookStat *r = read_get(b, day);
		if (!r || !fin_add(day, id)) return;
		if (!r->last) r->last = day;
	} else {
		int i = nfins - 1;   // takes back the latest time only
		while (i >= 0 && fins[i].id != id) i--;
		if (i >= 0) { memmove(&fins[i], &fins[i + 1], (nfins - i - 1) * sizeof *fins); nfins--; }
		BookStat *r = read_find(b->path);
		if (r && !r->secs && !hist_finished(b->path)) { free(r->title); free(r->author); *r = reads[--nreads]; }
	}
	changed = true;
}
int hist_longest(void)
{
	int best = 0, run = 0;
	for (int i = 0; i < ndays; i++) { run = i && days[i].day == days[i - 1].day + 1 ? run + 1 : 1; best = MAXI(best, run); }
	return MAXI(best, S.streak);
}
Year hist_year(int y)
{
	Year r = { 0 };
	for (int i = 0; i < ndays; i++) { int a, m, d; day_split(days[i].day, &a, &m, &d); if (a == y) { r.secs += days[i].secs; r.pages += days[i].pages; r.month[m] += days[i].secs; } }
	for (int i = 0; i < nfins; i++) r.books += year_of(fins[i].day) == y;
	return r;
}
int hist_first_year(void) { int now = year_of(day_of(time(NULL))), y = now; if (ndays) y = MINI(y, year_of(days[0].day)); if (nfins) y = MINI(y, year_of(fins[0].day)); return y; }

static void file_path(char *p, size_t n, const char *name) { snprintf(p, n, "%s/data/%s", app_dir, name); }
static char *load(const char *name, bool *lock)
{
	char p[600]; file_path(p, sizeof p, name);
	char *buf = file_read(p, NULL);
	if (!buf) { FILE *f = fopen(p, "r"); if (f) { fclose(f); *lock = true; logmsg("cannot read %s, leaving it alone", name); } }
	return buf;
}
static int read_cmp(const void *a, const void *b) { const BookStat *x = a, *y = b; return y->last != x->last ? y->last - x->last : strcasecmp(x->title, y->title); }
void reads_sort(void) { if (nreads) qsort(reads, nreads, sizeof *reads, read_cmp); }
void hist_load(void)
{
	char *save = NULL, *buf = load("history.txt", &locked);
	for (char *l = buf ? strtok_r(buf, "\n", &save) : NULL; l; l = strtok_r(NULL, "\n", &save)) {
		int day, secs, pages, start, last; unsigned long long id;
		if (sscanf(l, "day %d %d %d", &day, &secs, &pages) == 3) { if (day >= DAY_MIN && day <= DAY_MAX) day_add(day, CLAMPI(secs, 0, 86400), CLAMPI(pages, 0, 100000)); }
		else if (sscanf(l, "finished %d %llx", &day, &id) == 2) { if (day >= DAY_MIN && day <= DAY_MAX) fin_add(day, id); }
		else if (sscanf(l, "book %llx %d %d %d %d", &id, &secs, &pages, &start, &last) == 5) {
			char *t = strchr(l, '\t'), *a = t ? strchr(t + 1, '\t') : NULL; void *p;
			if (!a || !(p = grow(reads, nreads, sizeof *reads))) continue;
			*a++ = 0; reads = p;
			reads[nreads++] = (BookStat){ .id = id, .secs = MAXI(0, secs), .pages = MAXI(0, pages), .start = CLAMPI(start, DAY_MIN, DAY_MAX), .last = last ? CLAMPI(last, DAY_MIN, DAY_MAX) : 0, .title = strdup(t + 1), .author = strdup(a) };
		}
	}
	free(buf);
	if (!ndays && S.day >= DAY_MIN && S.day <= DAY_MAX) { day_add(S.day, S.day_secs, S.day_pages); changed = true; }   // from before there was a history
	buf = load("to-read.txt", &todo_locked); save = NULL;
	for (char *l = buf ? strtok_r(buf, "\n", &save) : NULL; l; l = strtok_r(NULL, "\n", &save)) {   // path (or -) \t title \t author
		char *t = strchr(l, '\t'), *a = t ? strchr(t + 1, '\t') : NULL;
		if (!a) continue;
		*t++ = *a++ = 0;
		todo_add(strcmp(l, "-") ? l : "", t, a);
	}
	free(buf); todo_changed = false;
	buf = load("battery.txt", &bat_locked); save = NULL;
	for (char *l = buf ? strtok_r(buf, "\n", &save) : NULL; l; l = strtok_r(NULL, "\n", &save)) {
		long t; int pct; char how;
		if (sscanf(l, "%ld %d %c", &t, &pct, &how) == 3 && strchr("rscx", how)) bat_add(t, pct, how);
	}
	free(buf); bat_changed = false;
}
static void write_out(const char *name, FILE *f, char **buf, size_t *n, bool *flag)
{
	char p[600]; file_path(p, sizeof p, name);
	bool ok = !ferror(f);
	if (fclose(f)) ok = false;
	if (ok && *buf && file_write_atomic(p, *buf, *n)) *flag = false;
	free(*buf);
}
void hist_save(void)
{
	char *buf = NULL; size_t n = 0; FILE *f;
	if (changed && !locked && (f = open_memstream(&buf, &n))) {
		for (int i = 0; i < ndays; i++) fprintf(f, "day %d %d %d\n", days[i].day, days[i].secs, days[i].pages);
		for (int i = 0; i < nfins; i++) fprintf(f, "finished %d %llx\n", fins[i].day, (unsigned long long)fins[i].id);
		for (int i = 0; i < nreads; i++) fprintf(f, "book %llx %d %d %d %d\t%s\t%s\n", (unsigned long long)reads[i].id, reads[i].secs, reads[i].pages, reads[i].start, reads[i].last, reads[i].title ? reads[i].title : "", reads[i].author ? reads[i].author : "");
		write_out("history.txt", f, &buf, &n, &changed);
	}
	buf = NULL; n = 0;
	if (todo_changed && !todo_locked && (f = open_memstream(&buf, &n))) {
		for (int i = 0; i < ntodo; i++) fprintf(f, "%s\t%s\t%s\n", todo[i].path[0] ? todo[i].path : "-", todo[i].title, todo[i].author);
		write_out("to-read.txt", f, &buf, &n, &todo_changed);
	}
}

// ---------------------------------------------------------------- battery
enum { BAT_MAX = 3000 };
void bat_add(time_t t, int pct, char how)
{
	if (pct < 0 || pct > 100 || t < (time_t)DAY_MIN * 86400 || t > (time_t)DAY_MAX * 86400) return;
	if (!bat && !(bat = malloc(BAT_MAX * sizeof *bat))) return;
	while (nbat && bat[nbat - 1].t > (long)t) nbat--;   // the clock was set back
	if (nbat == BAT_MAX) { nbat -= BAT_MAX / 4; memmove(bat, bat + BAT_MAX / 4, nbat * sizeof *bat); }
	if (nbat && how != 'x' && pct > bat[nbat - 1].pct) how = 'c';   // it only rises on the cable
	bat[nbat++] = (BatPoint){ (long)t, pct, how }; bat_changed = true;
}
void bat_save(void)
{
	char *buf = NULL; size_t n = 0; FILE *f;
	if (!bat_changed || bat_locked || !(f = open_memstream(&buf, &n))) return;
	for (int i = 0; i < nbat; i++) fprintf(f, "%ld %d %c\n", bat[i].t, bat[i].pct, bat[i].how);
	write_out("battery.txt", f, &buf, &n, &bat_changed);
}

// ---------------------------------------------------------------- to read
LibBook *todo_book(int i)   // the book in the library, or NULL.  A title typed in finds its book once that is on the Kobo.
{
	LibBook *b = todo[i].path[0] ? lib_find(todo[i].path) : NULL;
	for (int k = 0; !b && k < nlib; k++) if (!strcasecmp(lib[k]->title, todo[i].title)) b = lib[k];
	return b;
}
int todo_find(const LibBook *b) { for (int i = 0; i < ntodo; i++) if (todo_book(i) == b) return i; return -1; }
bool todo_add(const char *path, const char *title, const char *author)
{
	void *p = ntodo < 500 ? grow(todo, ntodo, sizeof *todo) : NULL;
	if (!p) return false;
	todo = p;
	ToRead t = { clean(path), clean(title), clean(author) };
	if (!t.path || !t.title || !t.author) { free(t.path); free(t.title); free(t.author); return false; }
	todo[ntodo++] = t;
	return todo_changed = true;
}
void todo_remove(int i)
{
	free(todo[i].path); free(todo[i].title); free(todo[i].author);
	memmove(&todo[i], &todo[i + 1], (ntodo - i - 1) * sizeof *todo); ntodo--; todo_changed = true;
}
void todo_up(int i) { if (i > 0 && i < ntodo) { ToRead t = todo[i]; todo[i] = todo[i - 1]; todo[i - 1] = t; todo_changed = true; } }
