// Turns raw evdev records into Glide events. Shared by the device backend and the tests.
#include "glide.h"

enum { T_SYN = 0, T_KEY = 1, T_ABS = 3, T_MSC = 4 };
enum { A_X = 0, A_Y = 1, A_MT_X = 0x35, A_MT_Y = 0x36, A_MT_ID = 0x39, A_MT_SLOT = 0x2f };

bool input_decode(TouchState *t, int type, int code, int value, Event *out)
{
	out->type = EV_NONE;
	if (t->dropped) {   // the kernel lost some records: ignore the rest of this report, then start afresh
		if (type != T_SYN || code != 0) return false;
		t->dropped = false;
		for (int i = 0; i < SLOTS; i++) t->f[i].down = false;
		t->active = t->slot = 0; t->was_down = t->moved = t->fresh = false;
		out->type = EV_CANCEL;
		return true;
	}
	switch (type) {
	case T_KEY:
		switch (code) {
		case 0x14a:                                                                  // BTN_TOUCH: any finger at all
			if (!value) for (int i = 0; i < SLOTS; i++) t->f[i].down = false;
			else if (!t->f[t->active].down) { t->f[t->active].down = true; t->fresh = true; }
			return false;
		case 116: if (value == 2) return false; out->type = value ? EV_POWER_DOWN : EV_POWER_UP; return true;
		case 59: case 35: if (value == 2) return false; out->type = value ? EV_COVER_CLOSE : EV_COVER_OPEN; return true;
		case 193: if (value == 0) return false; out->type = EV_BTN_BACK; out->x = value; return true;  // x = 2: auto-repeat
		case 194: if (value == 0) return false; out->type = EV_BTN_FWD; out->x = value; return true;
		}
		return false;
	case T_ABS: {
		if (code == A_MT_SLOT) { t->slot = value; return false; }
		if (t->slot < 0 || t->slot >= SLOTS) return false;
		// Plain X and Y repeat the oldest finger; they only count on a panel without the MT ones.
		if (code == A_MT_X || code == A_MT_Y) t->mt = true;
		else if ((code == A_X || code == A_Y) && t->mt) return false;
		// The Libra 2 panel reports its axes swapped, without mirroring.
		int *v = code == A_MT_X || code == A_X ? &t->f[t->slot].y : code == A_MT_Y || code == A_Y ? &t->f[t->slot].x : NULL;
		if (v) { if (*v != value && t->slot == t->active) t->moved = true; *v = value; }
		else if (code == A_MT_ID) {
			// The newest finger is the one that counts, so a thumb resting on the edge does not block taps.
			if (value >= 0 && !t->f[t->slot].down) { t->active = t->slot; t->fresh = true; }
			t->f[t->slot].down = value >= 0;
		}
		return false;
	}
	case T_MSC:
		if (code == 3 && value >= 0x17 && value <= 0x1a) {                            // accelerometer
			static const int turn[4] = { 2, 0, 1, 3 };
			out->type = EV_GYRO; out->x = turn[value - 0x17];
			return true;
		}
		return false;
	case T_SYN: {
		if (code == 3) { t->dropped = true; return false; }                           // SYN_DROPPED
		if (code != 0) return false;
		bool down = t->f[t->active].down, fresh = t->fresh && down, moved = t->moved;
		t->fresh = t->moved = false;
		if (down == t->was_down && !fresh && !(down && moved)) return false;
		out->type = fresh || (down && !t->was_down) ? EV_DOWN : down ? EV_MOVE : EV_UP;
		out->x = CLAMPI(t->f[t->active].x, 0, PANEL_W - 1); out->y = CLAMPI(t->f[t->active].y, 0, PANEL_H - 1);
		t->was_down = down;
		return true;
	}
	}
	return false;
}
