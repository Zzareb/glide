// A pretend Libra 2 kernel: just enough framebuffer, e-ink, input and light behaviour to run the real device code.
#define FAKEHW_IMPL
#include "fakehw.h"
#include <linux/fb.h>
#include <linux/types.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
static char names[256][48];
static struct fb_var_screeninfo v = { .xres = 1680, .yres = 1264, .bits_per_pixel = 32, .rotate = 0 };   // as Kobo's software leaves it (different on purpose)
static const char *map(const char *p, char *b)
{
	static const char *pre[] = { "/dev/", "/sys/", "/mnt/onboard/.kobo", "/proc/" };
	for (int i = 0; i < 4; i++) if (!strncmp(p, pre[i], strlen(pre[i]))) { snprintf(b, 512, "%s%s", getenv("FAKE_ROOT"), p); return b; }
	return p;
}
int fake_open(const char *p, int fl, ...)
{
	char b[512]; va_list ap; va_start(ap, fl); int mode = fl & O_CREAT ? va_arg(ap, int) : 0; va_end(ap);
	const char *q = map(p, b); struct stat st;
	if (q != p && !stat(q, &st) && S_ISFIFO(st.st_mode)) fl = (fl & ~O_ACCMODE) | O_RDWR;
	if (q != p && !strncmp(p, "/sys/", 5) && (fl & O_ACCMODE) == O_WRONLY) fl |= O_APPEND;
	int fd = open(q, fl, mode);
	if (fd >= 0 && fd < 256) snprintf(names[fd], 48, "%s", p);
	return fd;
}
FILE *fake_fopen(const char *p, const char *m) { char b[512]; return fopen(map(p, b), m); }
int fake_access(const char *p, int m) { char b[512]; return access(map(p, b), m); }
int fake_settimeofday(const void *tv, const void *tz) { fprintf(stderr, "HW clock set\n"); return 0; }   // never the real one
int fake_system(const char *c) { fprintf(stderr, "HW system: %s\n", c); return 0; }
static void geometry(void)   // the panel is portrait at odd native rotations
{
	int port = v.rotate & 1;
	v.xres = port ? 1264 : 1680; v.yres = port ? 1680 : 1264;
	v.xres_virtual = port ? 1280 : 1696; v.yres_virtual = port ? 3584 : 2560;
}
int fake_ioctl(int fd, unsigned long req, ...)
{
	va_list ap; va_start(ap, req); void *a = va_arg(ap, void *); va_end(ap);
	const char *n = fd >= 0 && fd < 256 ? names[fd] : "?";
	unsigned type = req >> 8 & 255, nr = req & 255, size = req >> 16 & 0x3FFF;
	geometry();
	if (!strcmp(n, "/dev/fb0")) {
		if (req == FBIOGET_VSCREENINFO) { memcpy(a, &v, sizeof v); return 0; }
		if (req == FBIOPUT_VSCREENINFO) { struct fb_var_screeninfo *w = a; v.rotate = w->rotate; v.bits_per_pixel = w->bits_per_pixel; v.grayscale = w->grayscale; geometry(); memcpy(a, &v, sizeof v); fprintf(stderr, "HW fb %u bpp rotate %u gray %u\n", v.bits_per_pixel, v.rotate, v.grayscale); return 0; }
		if (req == FBIOGET_FSCREENINFO) { struct fb_fix_screeninfo f = { .id = "mxc_epdc_fb", .line_length = v.xres_virtual * v.bits_per_pixel / 8 }; f.smem_len = f.line_length * v.yres_virtual; memcpy(a, &f, sizeof f); return 0; }
		if (type == 'F' && nr == 0x2E) {   // struct mxcfb_update_data: region {top,left,width,height}, waveform, mode, marker, temp, flags
			uint32_t *u = a;
			if (u[0] + u[3] > v.yres || u[1] + u[2] > v.xres || !u[2] || !u[3]) { fprintf(stderr, "HW BAD REGION %u %u %u %u\n", u[0], u[1], u[2], u[3]); abort(); }
			fprintf(stderr, "HW refresh top %u left %u w %u h %u wfm %u %s temp 0x%x flags 0x%x (struct %u bytes)\n", u[0], u[1], u[2], u[3], u[4], u[5] ? "FULL" : "partial", u[7], u[8], size);
			return 0;
		}
		return 0;
	}
	if (!strncmp(n, "/dev/input/", 11) && type == 'E') {
		if (nr == 3) {   // key repeat
			if (req >> 30 == 1) { fprintf(stderr, "HW repeat %u %u\n", ((unsigned *)a)[0], ((unsigned *)a)[1]); return 0; }
			((unsigned *)a)[0] = 400; ((unsigned *)a)[1] = strcmp(n, "/dev/input/event0") ? 0 : 80; return 0;
		}
		unsigned char *b = a; memset(b, 0, size);
		if (!strcmp(n, "/dev/input/event0") && nr == 0x21) { int k[] = { 59, 116, 193, 194 }; for (int i = 0; i < 4; i++) b[k[i] / 8] |= 1 << k[i] % 8; }
		if (!strcmp(n, "/dev/input/event1") && nr == 0x23) { int k[] = { 0x35, 0x36, 0x39, 0x3a }; for (int i = 0; i < 4; i++) b[k[i] / 8] |= 1 << k[i] % 8; }
		if (!strcmp(n, "/dev/input/event2") && nr == 0x23) b[0] = 7;   // raw accelerometer: must be ignored
		return size;
	}
	if (!strcmp(n, "/dev/ntx_io")) { fprintf(stderr, "HW ntx_io %lu %ld\n", req, (long)a); return 0; }
	return -1;
}
