// Start-up, logging and the small command-line helpers used by the launcher.
#include "glide.h"
#include <signal.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

fz_context *ctx;
char app_dir[512] = ".";
volatile int stop_flag;
int64_t sim_skew;
int app_run(void);
int plat_fbset(int bpp, int rota);
int plat_ntx(int cmd, int arg);

int64_t now_ms(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (int64_t)t.tv_sec * 1000 + t.tv_nsec / 1000000 + sim_skew; }
void logmsg(const char *fmt, ...)
{
	char ts[24]; time_t t = time(NULL); struct tm tm;
	strftime(ts, sizeof ts, "%m-%d %H:%M:%S", localtime_r(&t, &tm));
	fprintf(stderr, "%s ", ts);
	va_list ap; va_start(ap, fmt); vfprintf(stderr, fmt, ap); va_end(ap);
	fputc('\n', stderr);
}
static void quiet(void *u, const char *m) { if (getenv("GLIDE_DEBUG")) logmsg("mupdf: %s", m); }
static void on_term(int s) { stop_flag = 1; }

int main(int argc, char **argv)
{
	setvbuf(stderr, NULL, _IOLBF, 1024);
	if (argc == 2 && !strcmp(argv[1], "--version")) { puts("Glide " VERSION); return 0; }
	if (argc == 4 && !strcmp(argv[1], "--fb")) return plat_fbset(atoi(argv[2]), atoi(argv[3]));
	if (argc == 4 && !strcmp(argv[1], "--ntx")) return plat_ntx(atoi(argv[2]), atoi(argv[3]));
	if (argc == 2) snprintf(app_dir, sizeof app_dir, "%s", argv[1]);
	char p[600];
	static const char *dirs[] = { "data", "data/books", "data/covers" };
	for (int i = 0; i < LEN(dirs); i++) { snprintf(p, sizeof p, "%s/%s", app_dir, dirs[i]); mkdir(p, 0755); }
	struct sigaction sa = { .sa_handler = on_term };
	sigaction(SIGTERM, &sa, NULL); sigaction(SIGINT, &sa, NULL); sigaction(SIGHUP, &sa, NULL);
	signal(SIGPIPE, SIG_IGN);

	ctx = fz_new_context(NULL, NULL, 64 << 20);
	if (!ctx) { logmsg("out of memory"); return 2; }
	fz_set_warning_callback(ctx, quiet, NULL); fz_set_error_callback(ctx, quiet, NULL);
	fz_try(ctx) fz_register_document_handlers(ctx);
	fz_catch(ctx) { logmsg("mupdf did not start"); return 2; }
	fonts_install();
	settings_load();
	draw_init();
	if (!plat_init()) { logmsg("screen or input not available"); return 3; }
	int r = app_run();
	plat_exit();
	logmsg("bye (%d)", r);
	return r;
}
