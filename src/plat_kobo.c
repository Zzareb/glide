// Kobo Libra 2 hardware: e-ink panel (through FBInk), touch, buttons, light, battery, sleep.
// Hardware behaviour follows what KOReader and FBInk document for this model.
#include "glide.h"
#include "fbink.h"
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>

static int fbfd = -1, lightfd = -1, devs[8], ndev;
static FBInkConfig cfg;
static FBInkState st;
static uint8_t *fb; static size_t fblen;
static char mixer[80], battery[80];
static TouchState touch;

static bool put(const char *path, const char *val)
{
	int fd = open(path, O_WRONLY | O_CLOEXEC);
	if (fd < 0) return false;
	ssize_t n = write(fd, val, strlen(val));
	int e = errno;
	close(fd);
	if (n < 0) { logmsg("write %s: %s", path, strerror(e)); errno = e; }
	return n >= 0;
}
static bool get(const char *path, char *buf, int n)
{
	int fd = open(path, O_RDONLY | O_CLOEXEC);
	if (fd < 0) return false;
	ssize_t k = read(fd, buf, n - 1);
	close(fd);
	if (k <= 0) return false;
	buf[k] = 0; buf[strcspn(buf, "\n")] = 0;
	return true;
}
const char *plat_books_root(void) { const char *e = getenv("GLIDE_BOOKS"); return e ? e : "/mnt/onboard"; }

static bool map_fb(void)
{
	fbink_get_state(&cfg, &st);
	fb = fbink_get_fb_pointer(fbfd, &fblen);
	logmsg("screen: %s %ux%u @%ubpp stride %u rota %u", st.device_name, st.screen_width, st.screen_height, st.bpp, st.scanline_stride, st.current_rota);
	return fb && st.screen_width == PANEL_W && st.screen_height == PANEL_H && (st.bpp == 8 || st.bpp == 16 || st.bpp == 32)
		&& (size_t)st.scanline_stride * PANEL_H <= fblen;
}

// Used by the launcher to hand the screen back exactly as Kobo's software left it.
int plat_fbset(int bpp, int rota)
{
	FBInkConfig c = { .is_quiet = true };
	int fd = fbink_open();
	if (fd < 0 || fbink_init(fd, &c) < 0) return 1;
	int r = fbink_set_fb_info(fd, rota, bpp, bpp == 8 ? 1 : 0, &c);
	fbink_close(fd);
	return r < 0;
}
int plat_ntx(int cmd, int arg)
{
	int fd = open("/dev/ntx_io", O_RDWR | O_CLOEXEC);
	if (fd < 0) return 1;
	int r = ioctl(fd, cmd, (long)arg);
	close(fd);
	return r != 0;
}

bool plat_init(void)
{
	cfg.is_quiet = true;
	if ((fbfd = fbink_open()) < 0 || fbink_init(fbfd, &cfg) < 0) { logmsg("cannot open the screen"); return false; }
	fbink_get_state(&cfg, &st);
	if (strcmp(st.device_name, "Libra 2")) { logmsg("this is a %s, not a Libra 2", st.device_name); return false; }
	if (fbink_set_fb_info(fbfd, fbink_rota_canonical_to_native(0), 8, 1, &cfg) < 0) logmsg("could not switch the screen to 8-bit portrait");
	if (!map_fb()) { logmsg("unexpected screen layout"); return false; }

	for (int i = 0; i < 10 && ndev < LEN(devs); i++) {
		char p[40]; unsigned long ab[2] = { 0 }; unsigned char key[96] = { 0 };
		snprintf(p, sizeof p, "/dev/input/event%d", i);
		int fd = open(p, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
		if (fd < 0) continue;
		ioctl(fd, _IOC(_IOC_READ, 'E', 0x20 + 3, sizeof ab), ab);        // EVIOCGBIT(EV_ABS)
		ioctl(fd, _IOC(_IOC_READ, 'E', 0x20 + 1, sizeof key), key);      // EVIOCGBIT(EV_KEY)
#define HASKEY(k) (key[(k) / 8] >> ((k) % 8) & 1)
		bool is_touch = ab[1] >> (0x35 - 32) & 1, is_keys = HASKEY(116) || HASKEY(193) || HASKEY(194) || HASKEY(59);
		logmsg("input %s: touch=%d keys=%d", p, is_touch, is_keys);
		if (is_touch || is_keys) devs[ndev++] = fd; else close(fd);
	}
	if (!ndev) { logmsg("no input devices"); return false; }

	lightfd = open("/dev/ntx_io", O_RDWR | O_CLOEXEC);
	static const char *mix[] = { "/sys/class/leds/aw99703-bl_FL1/color", "/sys/class/backlight/lm3630a_led/color", "/sys/class/backlight/tlc5947_bl/color" };
	for (int i = 0; i < LEN(mix) && !mixer[0]; i++) if (!access(mix[i], W_OK)) strcpy(mixer, mix[i]);
	static const char *bat[] = { "mc13892_bat", "battery", "bd71827_bat" };
	for (int i = 0; i < LEN(bat) && !battery[0]; i++) { char p[80]; snprintf(p, sizeof p, "/sys/class/power_supply/%s", bat[i]); if (!access(p, F_OK)) strcpy(battery, p); }
	logmsg("light mixer: %s, battery: %s", mixer, battery);
	return true;
}
void plat_exit(void)
{
	for (int i = 0; i < ndev; i++) close(devs[i]);
	ndev = 0;
	if (lightfd >= 0) close(lightfd);
	if (fbfd >= 0) fbink_close(fbfd);
	lightfd = fbfd = -1;
}

static void blit(const uint8_t *px, int x, int y, int w, int h, bool night, bool bw)
{
	uint8_t inv = night ? 0xFF : 0;
	for (int r = y; r < y + h; r++) {
		const uint8_t *s = px + (size_t)r * PANEL_W + x;
		uint8_t *d = fb + (size_t)r * st.scanline_stride + (size_t)x * (st.bpp / 8);
		for (int i = 0; i < w; i++) {
			uint8_t v = s[i];
			if (bw) v = v < 0xA0 ? 0 : 0xFF;
			v ^= inv;
			if (st.bpp == 8) d[i] = v;
			else if (st.bpp == 16) ((uint16_t *)d)[i] = (v >> 3) << 11 | (v >> 2) << 5 | v >> 3;
			else ((uint32_t *)d)[i] = 0xFF000000u | v << 16 | v << 8 | v;
		}
	}
}

void plat_update(const uint8_t *px, int x, int y, int w, int h, Refresh mode, bool night)
{
	FBInkConfig c = cfg;
	if (!fb) return;
	blit(px, x, y, w, h, night, mode == RF_FAST);
	c.is_flashing = mode == RF_FULL;
	switch (mode) {
	case RF_FAST: c.wfm_mode = WFM_DU; break;
	case RF_UI: c.wfm_mode = night ? WFM_GLKW16 : WFM_AUTO; break;
	case RF_TEXT: c.wfm_mode = night ? WFM_GLKW16 : WFM_REAGL; break;
	case RF_CRISP: c.wfm_mode = night ? WFM_GLKW16 : WFM_GC16; break;
	case RF_FULL: c.wfm_mode = night ? WFM_GCK16 : WFM_GC16; break;
	}
	fbink_wakeup_epdc();
	int r = fbink_refresh(fbfd, y, x, w, h, &c);
	if (r < 0) logmsg("refresh failed: %d", r);
}

// The kernel always sends 16-byte records on this 32-bit device. musl's own struct is larger.
typedef struct { uint32_t sec, usec; uint16_t type, code; int32_t value; } RawEvent;
_Static_assert(sizeof(RawEvent) == 16, "evdev record size");
static RawEvent q[256]; static int qh, qn;

static bool refill(int timeout)
{
	struct pollfd p[8];
	for (int i = 0; i < ndev; i++) p[i] = (struct pollfd){ devs[i], POLLIN, 0 };
	int r = poll(p, ndev, timeout);
	if (r < 0 && errno != EINTR) usleep(50000);   // never spin on a lasting error
	if (r <= 0) return false;
	for (int i = 0; i < ndev; i++) {
		if (p[i].revents & POLLIN) {
			ssize_t n = read(devs[i], q, sizeof q);
			if (n >= (ssize_t)sizeof q[0]) { qh = 0; qn = (int)(n / sizeof q[0]); return true; }
			if (n < 0 && (errno == EINTR || errno == EAGAIN)) continue;
			p[i].revents = POLLERR;   // it would be reported as readable for ever
		}
		if (p[i].revents & (POLLERR | POLLHUP | POLLNVAL)) { logmsg("input device lost"); close(devs[i]); devs[i] = devs[--ndev]; if (!ndev) exit(3); return false; }
	}
	return false;
}
bool plat_wait(Event *ev, int timeout)
{
	int64_t t0 = now_ms();
	for (;;) {
		if (stop_flag) { ev->type = EV_QUIT; return true; }
		while (qh < qn) { RawEvent *e = &q[qh++]; if (input_decode(&touch, e->type, e->code, e->value, ev)) return true; }
		int left = timeout;
		if (timeout > 0) { int64_t ms = timeout - (now_ms() - t0); left = (int)MAXI(0, ms); }
		if (!refill(left) && timeout >= 0 && now_ms() - t0 >= timeout) return false;
	}
}
bool plat_pending(void)
{
	struct pollfd p[8];
	if (qh < qn) return true;
	for (int i = 0; i < ndev; i++) p[i] = (struct pollfd){ devs[i], POLLIN, 0 };
	return poll(p, ndev, 0) > 0;
}

static int light_b = -1, light_w = -1;   // as last set
void plat_light(int b, int warmth)
{
	char t[16];
	if (warmth != light_w && mixer[0]) { snprintf(t, sizeof t, "%d", 10 - CLAMPI(warmth, 0, 10)); if (put(mixer, t)) light_w = warmth; }
	if (b != light_b) {
		b = CLAMPI(b, 0, 100);
		if (lightfd < 0 || ioctl(lightfd, 241, (long)b)) { snprintf(t, sizeof t, "%d", b); put("/sys/class/backlight/mxc_msp430.0/brightness", t); }
		light_b = b;
	}
}
int plat_battery(bool *charging)
{
	char p[120], t[32];
	if (charging) { snprintf(p, sizeof p, "%s/status", battery); *charging = get(p, t, sizeof t) && !strcmp(t, "Charging"); }
	snprintf(p, sizeof p, "%s/capacity", battery);
	return battery[0] && get(p, t, sizeof t) ? CLAMPI(atoi(t), 0, 100) : -1;
}

bool plat_plugged(void)   // a full battery on the cable says "Full" or "Not charging"
{
	char p[120], t[32];
	snprintf(p, sizeof p, "%s/status", battery);
	return !get(p, t, sizeof t) || strcmp(t, "Discharging");
}

static void alarm_set(int secs)
{
	char t[24];
	put("/sys/class/rtc/rtc0/wakealarm", "0");
	if (secs <= 0) return;
	char now[24];
	if (get("/sys/class/rtc/rtc0/since_epoch", now, sizeof now)) { snprintf(t, sizeof t, "%ld", atol(now) + secs); put("/sys/class/rtc/rtc0/wakealarm", t); }
}
// The hardware clock keeps running while suspended; Linux's own clock may not.
long plat_clock(void)
{
	char t[24];
	long s = get("/sys/class/rtc/rtc0/since_epoch", t, sizeof t) ? atol(t) : 0;
	return s > 0 ? s : (long)time(NULL);
}
static long rtc0, sys0;
static unsigned rep[8][2];
long plat_sleep_begin(void)
{
	// A held cover switch must not keep sending repeats.  Remember the setting, since held page buttons use it.
	unsigned off[2] = { 0, 0 };
	for (int i = 0; i < ndev; i++) { rep[i][0] = rep[i][1] = 0; if (ioctl(devs[i], _IOR('E', 0x03, unsigned[2]), rep[i]) >= 0 && rep[i][1]) ioctl(devs[i], _IOW('E', 0x03, unsigned[2]), off); }
	sys0 = (long)time(NULL);
	return rtc0 = plat_clock();
}
bool plat_suspend_prepare(void) { return put("/sys/power/state-extended", "1"); }   // wait 2 seconds after this
// One suspend attempt. Returns once the device wakes up, for whatever reason; false if the kernel refused.
bool plat_suspend(int wake_after)
{
	alarm_set(wake_after);
	sync();
	bool ok = put("/sys/power/state", "mem");
	if (!ok) put("/sys/power/state-extended", "0");
	return ok;
}
void plat_screen_on(void) { put("/sys/power/state-extended", "0"); usleep(100000); light_b = light_w = -1; }   // and set the light again when asked
void plat_sleep_end(void)
{
	put("/sys/power/state-extended", "0");
	usleep(100000);
	alarm_set(0);
	for (int i = 0; i < ndev; i++) if (rep[i][1]) ioctl(devs[i], _IOW('E', 0x03, unsigned[2]), rep[i]);
	long want = sys0 + (plat_clock() - rtc0), lag = want - (long)time(NULL);
	if (lag > 2) {   // only ever forwards
		struct timeval tv = { .tv_sec = want };
		if (settimeofday(&tv, NULL)) logmsg("could not correct the clock"); else logmsg("clock was %ld s behind after sleeping, corrected", lag);
	}
	light_b = light_w = -1;   // set the light again even if it seems unchanged
}
void plat_poweroff(void)
{
	alarm_set(0);
	sync();
	if (system("sleep 1; /sbin/poweroff -f || poweroff -f")) logmsg("poweroff failed");
}
