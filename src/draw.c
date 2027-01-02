// UI drawing: text, rounded boxes and line icons, rendered with MuPDF into an 8-bit canvas.
#include "glide.h"
#include <string.h>
#include <math.h>

Canvas C;
static fz_font *ui[2];

static fz_font *load_ui(const char *name, const char *builtin)
{
	char p[700];
	fz_font *f = NULL;
	snprintf(p, sizeof p, "%s/fonts/%s", app_dir, name);
	fz_try(ctx) f = fz_new_font_from_file(ctx, NULL, p, 0, 0);
	fz_catch(ctx) { fz_report_error(ctx); f = NULL; }
	if (!f) f = fz_new_base14_font(ctx, builtin);
	return f;
}

void draw_init(void)
{
	ui[0] = load_ui("GlideUI-Regular.ttf", "Helvetica");
	ui[1] = load_ui("GlideUI-Bold.ttf", "Helvetica-Bold");
}

void draw_target(uint8_t *px, int w, int h) { C.px = px; C.w = w; C.h = h; }

void draw_fill(int x, int y, int w, int h, int g)
{
	int x1 = MINI(x + w, C.w), y1 = MINI(y + h, C.h);
	x = MAXI(x, 0); y = MAXI(y, 0);
	if (x1 <= x) return;
	for (; y < y1; y++) memset(C.px + (size_t)y * C.w + x, g, x1 - x);
}

static fz_device *dev;
static fz_pixmap *pix;

// Only the affected rectangle is wrapped, so small draws stay cheap.
static bool begin(int x0, int y0, int x1, int y1)
{
	x0 = MAXI(x0, 0); y0 = MAXI(y0, 0); x1 = MINI(x1, C.w); y1 = MINI(y1, C.h);
	if (x1 <= x0 || y1 <= y0) return false;
	pix = fz_new_pixmap_with_data(ctx, fz_device_gray(ctx), x1 - x0, y1 - y0, NULL, 0, C.w, C.px + (size_t)y0 * C.w + x0);
	pix->x = x0; pix->y = y0;
	dev = NULL;
	fz_try(ctx) dev = fz_new_draw_device(ctx, fz_identity, pix);
	fz_catch(ctx) { fz_drop_pixmap(ctx, pix); pix = NULL; return false; }
	return true;
}
static void end(void)
{
	fz_try(ctx) fz_close_device(ctx, dev);
	fz_always(ctx) { fz_drop_device(ctx, dev); fz_drop_pixmap(ctx, pix); dev = NULL; pix = NULL; }
	fz_catch(ctx) fz_report_error(ctx);
}

static void path_paint(fz_path *p, int fill, int stroke, float lw)
{
	float g;
	fz_stroke_state *ss = NULL;
	fz_var(ss);
	fz_try(ctx) {
		if (fill >= 0) { g = fill / 255.f; fz_fill_path(ctx, dev, p, 0, fz_identity, fz_device_gray(ctx), &g, 1, fz_default_color_params); }
		if (stroke >= 0) {
			ss = fz_new_stroke_state(ctx);
			ss->linewidth = lw;
			ss->start_cap = ss->end_cap = ss->dash_cap = FZ_LINECAP_ROUND;
			ss->linejoin = FZ_LINEJOIN_ROUND;
			g = stroke / 255.f;
			fz_stroke_path(ctx, dev, p, ss, fz_identity, fz_device_gray(ctx), &g, 1, fz_default_color_params);
		}
	}
	fz_always(ctx) { fz_drop_stroke_state(ctx, ss); fz_drop_path(ctx, p); }
	fz_catch(ctx) fz_report_error(ctx);
}

static void arc(fz_path *p, float cx, float cy, float r, float a0, float a1, bool move)
{
	int n = MAXI(1, (int)ceilf(fabsf(a1 - a0) / 1.5708f));
	float d = (a1 - a0) / n, k = 4.f / 3.f * tanf(d / 4);
	if (move) fz_moveto(ctx, p, cx + r * cosf(a0), cy + r * sinf(a0));
	for (int i = 0; i < n; i++, a0 += d) {
		float c0 = cosf(a0), s0 = sinf(a0), c1 = cosf(a0 + d), s1 = sinf(a0 + d);
		fz_curveto(ctx, p, cx + r * (c0 - k * s0), cy + r * (s0 + k * c0), cx + r * (c1 + k * s1), cy + r * (s1 - k * c1), cx + r * c1, cy + r * s1);
	}
}

void draw_round(int x, int y, int w, int h, int r, int fill, int stroke)
{
	const float PI = 3.14159265f;
	if (!begin(x - 3, y - 3, x + w + 3, y + h + 3)) return;
	float X = x, Y = y, W = w, H = h, R = MINI(r, MINI(w, h) / 2);
	if (stroke >= 0) { X += 1; Y += 1; W -= 2; H -= 2; }
	fz_path *p = fz_new_path(ctx);
	if (R < 1) fz_rectto(ctx, p, X, Y, X + W, Y + H);
	else {
		fz_moveto(ctx, p, X, Y + R);
		arc(p, X + R, Y + R, R, PI, 1.5f * PI, false);
		fz_lineto(ctx, p, X + W - R, Y); arc(p, X + W - R, Y + R, R, -PI / 2, 0, false);
		fz_lineto(ctx, p, X + W, Y + H - R); arc(p, X + W - R, Y + H - R, R, 0, PI / 2, false);
		fz_lineto(ctx, p, X + R, Y + H); arc(p, X + R, Y + H - R, R, PI / 2, PI, false);
		fz_closepath(ctx, p);
	}
	path_paint(p, fill, stroke, 2);
	end();
}
static void mix(int x, int y, float cover, int g)   // g < 0: the opposite of what is there
{
	if (x < 0 || y < 0 || x >= C.w || y >= C.h || cover <= 0) return;
	uint8_t *p = &C.px[(size_t)y * C.w + x]; int to = g < 0 ? 255 - *p : g;
	*p = (uint8_t)(*p + (to - *p) * fz_min(cover, 1) + 0.5f);
}
static float corner(int i, int j, int w, int h, int r)   // how much of this pixel lies inside the rounded box
{
	float a = fz_max(r - i - 0.5f, i + 0.5f - (w - r)), b = fz_max(r - j - 0.5f, j + 0.5f - (h - r));
	return a <= 0 || b <= 0 ? 1 : fz_clamp(r - sqrtf(a * a + b * b) + 0.5f, 0, 1);
}
void draw_level(int x, int y, int w, int h, int r, int from, int g)
{
	for (int j = MAXI(0, from - y); j < h; j++) for (int i = 0; i < w; i++) mix(x + i, y + j, corner(i, j, w, h, r), g);
}

static fz_font *with;                 // draw text in this font instead of the interface's
void draw_with(fz_font *f) { with = f; }
#define FACE(bold) (with ? with : ui[bold])
static float measure(const char *s, int size, bool bold)
{
	fz_matrix m = fz_make_matrix(size, 0, 0, size, 0, 0);
	fz_try(ctx) m = fz_measure_string(ctx, FACE(bold), m, s, 0, 0, FZ_BIDI_LTR, FZ_LANG_UNSET);
	fz_catch(ctx) fz_report_error(ctx);
	return m.e;
}
int text_width(const char *s, int size, bool bold) { return (int)ceilf(measure(s, size, bold)); }

static int utf8_back(const char *s, int n) { while (n > 0 && ((unsigned char)s[n] & 0xC0) == 0x80) n--; return n; }

int draw_text(int x, int y, int w, const char *s, int size, bool bold, int align, int g)
{
	char buf[512];
	if (!s || !*s) return 0;
	snprintf(buf, sizeof buf, "%s", s);
	int n = (int)strlen(buf);
	buf[utf8_back(buf, n == sizeof buf - 1 ? n - 1 : n)] = 0;   // never end inside a character
	float tw = measure(buf, size, bold);
	if (w > 0 && tw > w) {
		n = (int)strlen(buf);
		int lo = 0, hi = MINI(n, (int)sizeof buf - 5), best = 0;
		while (lo <= hi) {
			int mid = (lo + hi) / 2, m = utf8_back(buf, mid);
			char t[516]; memcpy(t, buf, m); strcpy(t + m, "\xe2\x80\xa6");
			if (measure(t, size, bold) <= w) { best = m; lo = mid + 1; } else hi = mid - 1;
		}
		while (best > 0 && buf[best - 1] == ' ') best--;
		strcpy(buf + best, "\xe2\x80\xa6");
		tw = measure(buf, size, bold);
	}
	float px = align == AL_C ? x + (w - tw) / 2 : align == AL_R ? x + w - tw : x;
	if (!begin((int)px - size / 3, y - size * 5 / 4, (int)(px + tw) + size / 3, y + size / 2)) return (int)tw;
	fz_text *t = NULL;
	float col = g / 255.f;
	fz_var(t);
	fz_try(ctx) {
		t = fz_new_text(ctx);
		fz_show_string(ctx, t, FACE(bold), fz_make_matrix(size, 0, 0, -size, px, y), buf, 0, 0, FZ_BIDI_LTR, FZ_LANG_UNSET);
		fz_fill_text(ctx, dev, t, fz_identity, fz_device_gray(ctx), &col, 1, fz_default_color_params);
	}
	fz_always(ctx) fz_drop_text(ctx, t);
	fz_catch(ctx) fz_report_error(ctx);
	end();
	return (int)tw;
}

int draw_text_wrap(int x, int y, int w, int maxlines, const char *s, int size, bool bold, int align, int g, int lh)
{
	char line[512];
	int used = 0;
	while (*s && used < maxlines) {
		while (*s == ' ') s++;
		if (!*s) break;
		if (used == maxlines - 1) { draw_text(x, y, w, s, size, bold, align, g); return used + 1; }
		int fit = 0;
		for (int i = 1; ; i++) {
			if (s[i] == ' ' || !s[i]) {
				if (i >= (int)sizeof line) break;
				memcpy(line, s, i); line[i] = 0;
				if (measure(line, size, bold) > w) break;
				fit = i;
				if (!s[i]) break;
			}
		}
		if (!fit) {   // a single word wider than the box: let draw_text shorten it
			while (s[fit] && s[fit] != ' ' && fit < (int)sizeof line - 1) fit++;
			fit = s[fit] ? utf8_back(s, fit) : fit;
		}
		memcpy(line, s, fit); line[fit] = 0;
		draw_text(x, y, w, line, size, bold, align, g);
		s += fit; y += lh; used++;
	}
	return used;
}

void draw_image(const uint8_t *src, int sw, int sh, int x, int y)
{
	for (int r = 0; r < sh; r++) {
		if (y + r < 0 || y + r >= C.h) continue;
		int a = MAXI(0, -x), b = MINI(sw, C.w - x);
		if (b > a) memcpy(C.px + (size_t)(y + r) * C.w + x + a, src + (size_t)r * sw + a, b - a);
	}
}

void draw_scaled(const uint8_t *src, int stride, int sw, int sh, int x, int y, int w, int h)
{
	if (w <= 0 || h <= 0) return;
	float kx = (float)sw / w, ky = (float)sh / h;
	for (int j = MAXI(0, -y); j < h && y + j < C.h; j++) for (int i = MAXI(0, -x); i < w && x + i < C.w; i++) {
		int v;
		if (kx <= 1 && ky <= 1) {   // larger: blend the four nearest
			float u = fz_clamp((i + 0.5f) * kx - 0.5f, 0, sw - 1), t = fz_clamp((j + 0.5f) * ky - 0.5f, 0, sh - 1);
			int a = (int)u, b = (int)t, a1 = MINI(a + 1, sw - 1), b1 = MINI(b + 1, sh - 1); float fu = u - a, ft = t - b;
			v = (int)((src[(size_t)b * stride + a] * (1 - fu) + src[(size_t)b * stride + a1] * fu) * (1 - ft) + (src[(size_t)b1 * stride + a] * (1 - fu) + src[(size_t)b1 * stride + a1] * fu) * ft + 0.5f);
		} else {   // smaller: average
			int a = MINI(sw - 1, (int)(i * kx)), b = CLAMPI((int)((i + 1) * kx + 0.5f), a + 1, sw), c = MINI(sh - 1, (int)(j * ky)), e = CLAMPI((int)((j + 1) * ky + 0.5f), c + 1, sh), sum = 0;
			for (int q = c; q < e; q++) for (int p = a; p < b; p++) sum += src[(size_t)q * stride + p];
			v = sum / ((b - a) * (e - c));
		}
		C.px[(size_t)(y + j) * C.w + x + i] = (uint8_t)v;
	}
}
void draw_corners(int x, int y, int w, int h, int r, int g)
{
	for (int j = 0; j < h; j++) { if (j == r && h > 2 * r) j = h - r; for (int i = 0; i < w; i++) { if (i == r && w > 2 * r) i = w - r; mix(x + i, y + j, 1 - corner(i, j, w, h, r), g); } }
}
void draw_ring(int cx, int cy, int r, int lw, float f, int g, int track)
{
	const float PI = 3.14159265f; int e = r + lw / 2 + 2;
	if (!begin(cx - e, cy - e, cx + e, cy + e)) return;
	fz_path *p = fz_new_path(ctx);
	if (track >= 0) { arc(p, cx, cy, r, 0, 2 * PI, true); fz_closepath(ctx, p); path_paint(p, -1, track, lw); }
	else {
	arc(p, cx, cy, r + lw / 2.f, 0, 2 * PI, true); fz_closepath(ctx, p); arc(p, cx, cy, r - lw / 2.f, 0, 2 * PI, true); fz_closepath(ctx, p);
	path_paint(p, -1, 77, 2);
	}
	if (f > 0) {
		p = fz_new_path(ctx);
		arc(p, cx, cy, r, -PI / 2, -PI / 2 + 2 * PI * fz_min(f, 1), true); path_paint(p, -1, g, lw);
	}
	end();
}

// Icons live on a 24x24 grid.
#define M(a, b) fz_moveto(ctx, p, X + (a) * k, Y + (b) * k)
#define L(a, b) fz_lineto(ctx, p, X + (a) * k, Y + (b) * k)
void draw_icon(Icon ic, int cx, int cy, int size, int g)
{
	const float PI = 3.14159265f;
	float k = size / 24.f, X = cx - size / 2.f, Y = cy - size / 2.f;
	if (ic == IC_TEXT) {
		int w = text_width("A", size * 3 / 4, true);
		draw_text(cx - w, cy + size * 3 / 10, 0, "A", size * 3 / 4, true, AL_L, g);
		draw_text(cx + 2, cy + size * 3 / 10, 0, "a", size * 3 / 4, false, AL_L, g);
		return;
	}
	if (!begin((int)X - 4, (int)Y - 4, (int)X + size + 5, (int)Y + size + 5)) return;
	fz_path *p = fz_new_path(ctx);
	int fill = -1;
	switch (ic) {
	case IC_BACK: M(20, 12); L(4, 12); M(11, 5); L(4, 12); L(11, 19); break;
	case IC_LEFT: M(15, 5); L(8, 12); L(15, 19); break;
	case IC_RIGHT: M(9, 5); L(16, 12); L(9, 19); break;
	case IC_CLOSE: M(6, 6); L(18, 18); M(18, 6); L(6, 18); break;
	case IC_SEARCH: arc(p, X + 10.5f * k, Y + 10.5f * k, 6.5f * k, 0, 2 * PI, true); M(15.5f, 15.5f); L(20.5f, 20.5f); break;
	case IC_MARKED: fill = g; // fall through
	case IC_MARK: M(6, 3); L(18, 3); L(18, 21); L(12, 16.5f); L(6, 21); fz_closepath(ctx, p); break;
	case IC_LIST: for (int i = 0; i < 3; i++) { M(8.5f, 6 + 6 * i); L(20, 6 + 6 * i); M(4, 6 + 6 * i); L(4.3f, 6 + 6 * i); } break;
	case IC_SUN:
		arc(p, X + 12 * k, Y + 12 * k, 4 * k, 0, 2 * PI, true);
		for (int i = 0; i < 8; i++) { float c = cosf(i * PI / 4), s = sinf(i * PI / 4); M(12 + 7 * c, 12 + 7 * s); L(12 + 9.5f * c, 12 + 9.5f * s); }
		break;
	case IC_GEAR:   // sliders
		M(3, 7); L(11.5f, 7); M(17.5f, 7); L(21, 7); arc(p, X + 14.5f * k, Y + 7 * k, 3 * k, 0, 2 * PI, true);
		M(3, 17); L(6.5f, 17); M(12.5f, 17); L(21, 17); arc(p, X + 9.5f * k, Y + 17 * k, 3 * k, 0, 2 * PI, true);
		break;
	case IC_MOON: {   // a circle with another cut out of it towards the top right; both arcs end where the circles cross
		const float R = 8.5f, D = 5.8f, r = 7, c = (R * R + D * D - r * r) / (2 * R * D), t = acosf(c), u = atan2f(R * sinf(t), R * c - D), x = 11.6f, y = 12.4f, q = -PI / 4;
		arc(p, X + x * k, Y + y * k, R * k, q + t, q - t + 2 * PI, true);
		arc(p, X + (x + D * 0.70711f) * k, Y + (y - D * 0.70711f) * k, r * k, q - u + 2 * PI, q + u, false); fz_closepath(ctx, p); break; }
	case IC_POWER: arc(p, X + 12 * k, Y + 13 * k, 8 * k, -PI / 2 + 0.7f, 1.5f * PI - 0.7f, true); M(12, 3); L(12, 12); break;
	case IC_MINUS: M(6, 12); L(18, 12); break;
	case IC_PLUS: M(6, 12); L(18, 12); M(12, 6); L(12, 18); break;
	case IC_RETURN: M(9, 5); L(4, 10); L(9, 15); M(4, 10); L(14, 10); arc(p, X + 14 * k, Y + 15 * k, 5 * k, -PI / 2, PI / 2, false); L(10, 20); break;
	case IC_BOLT: M(13, 3); L(6, 13); L(12, 13); L(11, 21); L(18, 11); L(12, 11); fz_closepath(ctx, p); fill = g; break;
	case IC_CHECK: M(5, 12.5f); L(10, 17.5f); L(19, 7); break;
	case IC_STATS: M(4, 20); L(20, 20); M(7, 16); L(7, 12); M(12, 16); L(12, 5); M(17, 16); L(17, 9); break;
	case IC_UP: M(5, 15); L(12, 8); L(19, 15); break;
	case IC_DROP: M(12, 3); fz_curveto(ctx, p, X + 16 * k, Y + 8 * k, X + 18 * k, Y + 10.5f * k, X + 18 * k, Y + 14 * k); arc(p, X + 12 * k, Y + 14 * k, 6 * k, 0, PI, false); fz_curveto(ctx, p, X + 6 * k, Y + 10.5f * k, X + 8 * k, Y + 8 * k, X + 12 * k, Y + 3 * k); fz_closepath(ctx, p); break;
	case IC_CLOCK: arc(p, X + 12 * k, Y + 12 * k, 9 * k, 0, 2 * PI, true); M(12, 7); L(12, 12); L(15.5f, 14); break;
	case IC_TURN: M(7.5f, 3); L(16.5f, 3); L(16.5f, 21); L(7.5f, 21); fz_closepath(ctx, p); M(3.5f, 9); L(3.5f, 15); M(20.5f, 9); L(20.5f, 15); break;
	case IC_ZAP: M(13, 3); L(6, 13); L(12, 13); L(11, 21); L(18, 10); L(12, 10); fz_closepath(ctx, p); break;
	case IC_FOOT: M(5, 3); L(19, 3); L(19, 21); L(5, 21); fz_closepath(ctx, p); M(8.5f, 17); L(15.5f, 17); break;
	case IC_BTN: M(5, 3); L(19, 3); L(19, 21); L(5, 21); fz_closepath(ctx, p); M(15.5f, 8); L(15.5f, 11); M(15.5f, 14); L(15.5f, 17); break;
	case IC_COVER: M(4, 4); L(11, 4); L(11, 20); L(4, 20); fz_closepath(ctx, p); M(11, 4); L(19, 6); L(19, 22); L(11, 20); break;
	case IC_DASH: M(4, 4); L(20, 4); L(20, 10); L(4, 10); fz_closepath(ctx, p); M(4, 14); L(10.5f, 14); L(10.5f, 20); L(4, 20); fz_closepath(ctx, p); M(14, 14); L(20, 14); L(20, 20); L(14, 20); fz_closepath(ctx, p); break;
	case IC_EXIT: M(10, 4); L(4.5f, 4); L(4.5f, 20); L(10, 20); M(15, 8); L(19.5f, 12); L(15, 16); M(19, 12); L(9.5f, 12); break;
	case IC_GRID: M(4, 4); L(20, 4); L(20, 20); L(4, 20); fz_closepath(ctx, p); M(4, 9.3f); L(20, 9.3f); M(4, 14.7f); L(20, 14.7f); M(9.3f, 4); L(9.3f, 20); M(14.7f, 4); L(14.7f, 20); break;
	case IC_PAGE: M(5.5f, 3); L(14, 3); L(18.5f, 7.5f); L(18.5f, 21); L(5.5f, 21); fz_closepath(ctx, p); M(9, 12); L(15, 12); M(9, 16); L(15, 16); break;
	case IC_BAT: M(2.5f, 7.5f); L(18.5f, 7.5f); L(18.5f, 16.5f); L(2.5f, 16.5f); fz_closepath(ctx, p); M(21.5f, 10.5f); L(21.5f, 13.5f); M(6.5f, 11); L(6.5f, 13); M(9.5f, 11); L(9.5f, 13); break;
	case IC_BOOK: M(12, 6.5f); fz_curveto(ctx, p, X + 9.5f * k, Y + 4.8f * k, X + 6.5f * k, Y + 4.5f * k, X + 3.5f * k, Y + 4.5f * k); L(3.5f, 18.5f); fz_curveto(ctx, p, X + 6.5f * k, Y + 18.5f * k, X + 9.5f * k, Y + 18.8f * k, X + 12 * k, Y + 20.5f * k);
		fz_curveto(ctx, p, X + 14.5f * k, Y + 18.8f * k, X + 17.5f * k, Y + 18.5f * k, X + 20.5f * k, Y + 18.5f * k); L(20.5f, 4.5f); fz_curveto(ctx, p, X + 17.5f * k, Y + 4.5f * k, X + 14.5f * k, Y + 4.8f * k, X + 12 * k, Y + 6.5f * k); L(12, 20.5f); break;
	case IC_CAL: M(4, 5.5f); L(20, 5.5f); L(20, 20); L(4, 20); fz_closepath(ctx, p); M(4, 10); L(20, 10); M(8.5f, 3); L(8.5f, 7); M(15.5f, 3); L(15.5f, 7); break;
	case IC_GOAL: arc(p, X + 12 * k, Y + 12 * k, 9 * k, 0, 2 * PI, true); arc(p, X + 12 * k, Y + 12 * k, 4.2f * k, 0, 2 * PI, true); break;
	case IC_TRASH: M(4, 6.5f); L(20, 6.5f); M(9, 6.5f); L(9, 3.5f); L(15, 3.5f); L(15, 6.5f); M(6, 6.5f); L(7, 20.5f); L(17, 20.5f); L(18, 6.5f); break;
	default: break;
	}
	path_paint(p, fill, g, MAXI(3, size / 13));
	end();
}
