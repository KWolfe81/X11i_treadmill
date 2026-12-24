#include "tm_core.h"
#include <string.h>

#define CHANGED_FRAMES 2 // so one corrupted frame cannot end control

static uint8_t sum8(const uint8_t *d, int n)
{
    uint8_t s = 0;
    while (n--) s += *d++;
    return s;
}

void tm_parser_init(tm_parser_t *p, uint8_t head, uint8_t len)
{
    memset(p, 0, sizeof *p);
    p->head = head;
    p->len = len;
}

static void drop_first(tm_parser_t *p)
{
    memmove(p->buf, p->buf + 1, --p->n);
    p->dropped++;
}

bool tm_parser_push(tm_parser_t *p, uint8_t byte)
{
    if (p->n == p->len) p->n = 0; // previous frame was delivered
    p->buf[p->n++] = byte;
    while (p->n) {
        if (p->buf[0] != p->head || (p->n > 1 && p->buf[1] != p->len)) {
            drop_first(p);
        } else if (p->n < p->len) {
            return false;
        } else if (sum8(p->buf, p->len - 1) == p->buf[p->len - 1]) {
            p->good++;
            return true;
        } else {
            drop_first(p);
        }
    }
    return false;
}

// The 8-bit sum misses some two-bit errors, so also reject values that cannot be real.
bool tm_decode_cmd(const uint8_t *f, tm_targets_t *out)
{
    if (f[2] > TM_SPEED_MAX || f[3] > TM_INCLINE_MAX) return false;
    *out = (tm_targets_t){.speed = f[2], .incline = f[3], .fan = f[4], .volume = f[5]};
    return true;
}

bool tm_decode_status(const uint8_t *f, tm_status_t *out)
{
    if (f[3] > TM_INCLINE_MAX) return false;
    *out = (tm_status_t){.incline = f[3], .button = f[11] | f[12] << 8,
                         .key_in = f[13] & 1, .incline_moving = f[13] & 4};
    return true;
}

void tm_build_cmd(uint8_t out[TM_CMD_LEN], const tm_targets_t *t)
{
    memset(out, 0, TM_CMD_LEN);
    out[0] = TM_CMD_HEAD;
    out[1] = TM_CMD_LEN;
    out[2] = t->speed;
    out[3] = t->incline;
    out[4] = t->fan;
    out[5] = t->volume;
    out[7] = 1; // meaning unknown, constant in every capture
    out[8] = 2;
    out[TM_CMD_LEN - 1] = sum8(out, TM_CMD_LEN - 1);
}

void tm_control_init(tm_control_t *c, bool enabled, bool belt_may_move, bool was_held, int64_t now)
{
    memset(c, 0, sizeof *c);
    c->enabled = enabled;
    c->last_speed = belt_may_move;
    c->was_held = was_held;
    c->stopped = was_held || belt_may_move;
    c->tablet_ms = now;
    c->reason = "";
    c->target.incline = TM_INCLINE_FLAT;
}

bool tm_control_tablet_link(const tm_control_t *c, int64_t now)
{
    return c->tablet_seen && now - c->tablet_ms < TM_LINK_TIMEOUT_MS;
}

bool tm_control_controller_link(const tm_control_t *c, int64_t now)
{
    return c->controller_seen && now - c->controller_ms < TM_LINK_TIMEOUT_MS;
}

void tm_control_stop(tm_control_t *c, const char *reason)
{
    c->stopped = true;
    if (!tm_control_driving(c)) return;
    c->target.speed = 0;
    if (c->mode == TM_RUNNING) {
        c->reason = reason;
        c->target.incline = c->status.incline; // hold the deck where it is
        c->mode = TM_HOLD;
    }
}

// Send speed 0 until the tablet asks for a different speed, or only for 0.
static void wait_for_tablet(tm_control_t *c, const char *reason, bool need_zero)
{
    c->stopped = true;
    c->need_zero = need_zero;
    c->baseline = c->tablet;
    c->changed_frames = 0;
    c->target = (tm_targets_t){.speed = 0, .incline = c->status.incline, .fan = c->tablet.fan, .volume = c->tablet.volume};
    c->reason = reason;
    c->mode = TM_RELEASING;
}

static void hand_back(tm_control_t *c, const char *reason)
{
    c->reason = reason;
    c->last_speed = c->target.speed;
    c->mode = TM_PASSTHROUGH;
}

void tm_control_release(tm_control_t *c, const char *reason)
{
    c->stopped = true;
    if (!tm_control_driving(c)) return;
    if (c->tablet.speed == 0) hand_back(c, reason);
    else wait_for_tablet(c, reason, false);
}

void tm_control_abandon(tm_control_t *c, const char *reason)
{
    if (!tm_control_masking(c)) return;
    c->stopped = true;
    if (c->mode == TM_RUNNING) tm_control_release(c, reason);
    else if (c->tablet.speed == 0) hand_back(c, reason);
    else wait_for_tablet(c, reason, true);
}

void tm_control_renew(tm_control_t *c, int64_t now) { c->lease_ms = now; }

const char *tm_control_blocker(const tm_control_t *c, int64_t now)
{
    if (!c->enabled) return "This firmware was built for listening only.";
    if (!tm_control_controller_link(c, now)) return "No signal from the controller.";
    if (!tm_control_tablet_link(c, now)) return "No signal from the tablet.";
    if (!c->status.key_in) return "The safety key is out.";
    return NULL;
}

static void take(tm_control_t *c, int64_t now)
{
    c->lease_ms = now;
    if (tm_control_masking(c)) return;
    if (c->mode == TM_PASSTHROUGH) c->target = c->tablet; // carry on from whatever the tablet was doing
    c->baseline = c->tablet;
    c->changed_frames = 0;
    c->last_button = c->status.button; // a button already held down is not a new press
    c->reason = "";
    c->mode = c->target.speed ? TM_RUNNING : TM_HOLD;
}

// Never refused, whatever else is wrong
static void take_and_stop(tm_control_t *c, const char *reason, int64_t now)
{
    if (c->mode == TM_PASSTHROUGH && c->tablet.speed) take(c, now);
    tm_control_stop(c, reason);
}

tm_result_t tm_control_take(tm_control_t *c, int64_t now)
{
    if (!c->enabled) return TM_ERR_DISABLED;
    if (tm_control_blocker(c, now)) return TM_ERR_NOT_READY;
    take(c, now);
    return TM_OK;
}

tm_result_t tm_control_take_speed(tm_control_t *c, int tenths, int64_t now)
{
    if (!c->enabled) return TM_ERR_DISABLED;
    if (tenths == 0) {
        take_and_stop(c, "Stopped from the web page.", now);
        return TM_OK;
    }
    if (tenths < TM_SPEED_MIN || tenths > TM_SPEED_MAX) return TM_ERR_RANGE;
    if (tm_control_blocker(c, now)) return TM_ERR_NOT_READY;
    take(c, now);
    c->target.speed = tenths;
    c->reason = "";
    c->stopped = false;
    c->mode = TM_RUNNING;
    return TM_OK;
}

tm_result_t tm_control_take_incline(tm_control_t *c, int incline, int64_t now)
{
    if (!c->enabled) return TM_ERR_DISABLED;
    if (incline < 0 || incline > TM_INCLINE_MAX) return TM_ERR_RANGE;
    if (tm_control_blocker(c, now)) return TM_ERR_NOT_READY;
    take(c, now);
    c->target.incline = incline;
    return TM_OK;
}

tm_result_t tm_control_app_speed(tm_control_t *c, int tenths, int64_t now)
{
    if (!c->enabled) return TM_ERR_DISABLED;
    if (tenths == 0) { // part of a course, so a later speed may continue it
        bool stopped = c->stopped;
        take_and_stop(c, "The Bluetooth app set the speed to 0.", now);
        c->stopped = stopped;
        return TM_OK;
    }
    if (c->stopped) return TM_ERR_STOPPED;
    // Apps count up from 0 in small steps, below what the treadmill can do
    if (tenths > 0 && tenths < TM_SPEED_MIN) tenths = TM_SPEED_MIN;
    return tm_control_take_speed(c, tenths, now);
}

tm_result_t tm_control_app_incline(tm_control_t *c, int incline, int64_t now)
{
    if (!c->enabled) return TM_ERR_DISABLED;
    if (c->stopped) return TM_ERR_STOPPED; // someone may be stepping off
    return tm_control_take_incline(c, incline, now);
}

tm_result_t tm_control_app_start(tm_control_t *c, int64_t now)
{
    if (!c->enabled) return TM_ERR_DISABLED;
    if (tm_control_blocker(c, now)) return TM_ERR_NOT_READY;
    if (c->mode == TM_RUNNING || (c->mode == TM_PASSTHROUGH && c->tablet.speed)) { // already moving
        c->stopped = false;
        return TM_OK;
    }
    return tm_control_take_speed(c, TM_SPEED_MIN, now);
}

void tm_control_app_stop(tm_control_t *c, int64_t now)
{
    if (c->enabled) take_and_stop(c, "Stopped from the Bluetooth app.", now);
}

tm_result_t tm_control_set_speed(tm_control_t *c, int tenths)
{
    if (!c->enabled) return TM_ERR_DISABLED;
    if (c->mode != TM_RUNNING) return TM_ERR_NOT_RUNNING;
    if (tenths == 0) {
        tm_control_stop(c, "Speed was set to 0.");
        return TM_OK;
    }
    if (tenths < TM_SPEED_MIN || tenths > TM_SPEED_MAX) return TM_ERR_RANGE;
    c->target.speed = tenths;
    return TM_OK;
}

tm_result_t tm_control_set_incline(tm_control_t *c, int incline)
{
    if (!c->enabled) return TM_ERR_DISABLED;
    if (!tm_control_masking(c)) return TM_ERR_NOT_RUNNING;
    if (incline < 0 || incline > TM_INCLINE_MAX) return TM_ERR_RANGE;
    c->target.incline = incline;
    return TM_OK;
}

// Buttons we act on ourselves while in control, and so hide from the tablet
static bool is_ours(uint16_t b)
{
    return (b >= TM_KEY_START && b <= TM_KEY_INCLINE_DOWN) || (b >= 1000 && b < 1012) || (b >= 1224 && b <= 1270);
}

static void on_button(tm_control_t *c, uint16_t b, int64_t now)
{
    if (!tm_control_masking(c)) return;
    switch (b) {
    case TM_KEY_START:
        if (c->mode != TM_HOLD || c->no_start || tm_control_blocker(c, now)) break;
        c->target.speed = TM_SPEED_MIN;
        c->stopped = false;
        c->reason = "";
        c->mode = TM_RUNNING;
        break;
    case TM_KEY_SPEED_UP: tm_control_set_speed(c, c->target.speed + 1); break;
    case TM_KEY_SPEED_DOWN: // at the minimum this is out of range and ignored; Stop is what stops
        tm_control_set_speed(c, c->target.speed - 1); break;
    case TM_KEY_INCLINE_UP: tm_control_set_incline(c, c->target.incline + 1); break;
    case TM_KEY_INCLINE_DOWN: tm_control_set_incline(c, c->target.incline - 1); break;
    default:
        if (b >= 1000 && b < 1012) tm_control_set_speed(c, (b - 999) * 10);
        else if (b >= 1224 && b <= 1270) tm_control_set_incline(c, (b - 1230 + 6) * 2);
    }
}

void tm_control_on_tablet(tm_control_t *c, const uint8_t *frame, int64_t now)
{
    tm_targets_t t;
    if (!tm_decode_cmd(frame, &t)) return;
    if (c->tablet.speed && !t.speed) c->stopped = true; // stopped or finished on the tablet
    if (!c->tablet.speed && t.speed) c->stopped = false;
    c->tablet = t;
    c->tablet_ms = now;
    c->tablet_seen = true;
    if (!c->enabled) return;
    if (t.speed == 0) c->was_held = false;
    c->target.volume = t.volume; // always the tablet's

    switch (c->mode) {
    case TM_PASSTHROUGH:
        if (c->was_held) wait_for_tablet(c, "The device restarted while the belt was stopped.", true);
        break;
    case TM_RELEASING:
        if (!c->need_zero) {
            c->target.incline = t.incline;
            c->target.fan = t.fan;
        }
        if (t.speed == c->baseline.speed) c->changed_frames = 0;
        else if (c->changed_frames < CHANGED_FRAMES) c->changed_frames++;
        if (t.speed == 0 || (!c->need_zero && c->changed_frames >= CHANGED_FRAMES)) {
            hand_back(c, "");
            c->stopped = t.speed == 0;
        }
        break;
    case TM_HOLD:
    case TM_RUNNING:
        c->target.fan = t.fan; // the fan stays with the tablet
        if (t.speed == c->baseline.speed && t.incline == c->baseline.incline) {
            c->changed_frames = 0;
        } else if (++c->changed_frames >= CHANGED_FRAMES) {
            c->changed_frames = CHANGED_FRAMES;
            // Stopped belt, tablet workout running: a programmed change must not start the belt.
            if (c->mode == TM_RUNNING || c->baseline.speed == 0 || t.speed == 0)
                hand_back(c, "The tablet asked for something new.");
        }
    }
    if (c->mode == TM_PASSTHROUGH) c->last_speed = t.speed; // this frame is forwarded
}

void tm_control_on_hello(tm_control_t *c, const uint8_t *frame, int64_t now)
{
    static const uint8_t HELLO[TM_HELLO_LEN] = {0x01, 0x06, 0x01, 0x02, 0x80, 0x8a};
    if (!c->enabled || memcmp(frame, HELLO, sizeof HELLO) || tm_control_tablet_link(c, now)) return;
    // It repeats every 100 ms, so stop the belt on this one and hand back on the next.
    if (c->mode == TM_RUNNING) {
        tm_control_stop(c, "The tablet restarted.");
    } else if (c->mode == TM_PASSTHROUGH) {
        if (c->last_speed) wait_for_tablet(c, "The tablet restarted.", true);
    } else {
        c->stopped = true;
        c->was_held = false;
        c->tablet.speed = 0; // whatever it asked for before is gone
        hand_back(c, "The tablet restarted.");
    }
}

bool tm_control_muted(const tm_control_t *c, int64_t now)
{
    return tm_control_driving(c) && !tm_control_tablet_link(c, now);
}

bool tm_control_direct_white(const tm_control_t *c)
{
    // After a restart while holding the belt stopped, the first command has to be checked before it may pass.
    return !tm_control_driving(c) && !c->was_held;
}

bool tm_control_direct_green(const tm_control_t *c, int64_t now)
{
    return !tm_control_masking(c) && !tm_control_muted(c, now);
}

void tm_control_on_controller(tm_control_t *c, const uint8_t *frame, int64_t now)
{
    tm_status_t s;
    if (!tm_decode_status(frame, &s)) return;
    c->status = s;
    memcpy(c->status_raw, frame, TM_STS_LEN);
    c->controller_ms = now;
    c->controller_seen = true;
    if (s.button && s.button != c->last_button) {
        c->last_press = s.button;
        c->presses++;
    }
    if (!s.key_in) tm_control_stop(c, "The safety key was pulled.");
    else if (s.button == TM_KEY_STOP) tm_control_stop(c, "Stop was pressed on the console.");
    else if (s.button && s.button != c->last_button) on_button(c, s.button, now);
    c->last_button = s.button;
}

void tm_control_tick(tm_control_t *c, int64_t now)
{
    if (!c->enabled) return;
    if (c->mode == TM_PASSTHROUGH) {
        // The controller would run on at its last speed for ever, so stop the belt for the tablet.
        if (c->last_speed && c->controller_seen && now - c->tablet_ms >= TM_SILENT_MS)
            wait_for_tablet(c, "The tablet went silent while the belt was on.", true);
        return;
    }
    // Without the controller we cannot see Stop or the key; without the tablet there is no fallback.
    if (!tm_control_controller_link(c, now)) tm_control_stop(c, "Lost the signal from the controller.");
    if (!tm_control_tablet_link(c, now)) tm_control_stop(c, "Lost the signal from the tablet.");
    if (now - c->lease_ms > TM_LEASE_MS) tm_control_abandon(c, "The controlling page or app went away.");
}

uint8_t tm_control_speed(const tm_control_t *c, int64_t now)
{
    if (!c->status.key_in || !tm_control_controller_link(c, now)) return 0;
    if (tm_control_driving(c)) return c->target.speed;
    return tm_control_tablet_link(c, now) ? c->tablet.speed : 0;
}

void tm_control_build_status(const tm_control_t *c, uint8_t out[TM_STS_LEN])
{
    memcpy(out, c->status_raw, TM_STS_LEN);
    out[3] = c->baseline.incline;
    out[13] &= ~4; // incline not moving
    uint16_t b = out[11] | out[12] << 8;
    if (!b || is_ours(b)) { // the raw matrix can show a press one frame before its code
        memset(out + 7, 0xff, 4);
        out[11] = out[12] = 0;
    }
    out[TM_STS_LEN - 1] = sum8(out, TM_STS_LEN - 1);
}

void tm_session_add(tm_session_t *s, uint8_t speed, uint8_t incline, int64_t dt_ms)
{
    if (!speed || dt_ms <= 0) return;
    double d = speed * 0.044704 * dt_ms / 1000.0; // 0.1 mph = 0.044704 m/s
    double grade = (incline - TM_INCLINE_FLAT) / 200.0;
    s->distance_m += d;
    s->moving_ms += dt_ms;
    if (grade > 0) s->ascent_m += d * grade;
    else s->descent_m -= d * grade;
}
