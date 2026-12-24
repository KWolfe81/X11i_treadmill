// Protocol, takeover state machine and session totals. Plain C with no ESP-IDF
// dependencies, so tests/ can run it on a PC against real captures.
// Wire format: see PROTOCOL.md.
#pragma once
#include <stdbool.h>
#include <stdint.h>

#define TM_CMD_HEAD 0x71 // white wire, tablet -> controller
#define TM_CMD_LEN 19
#define TM_STS_HEAD 0x61 // green wire, controller -> tablet
#define TM_STS_LEN 26
#define TM_HELLO_HEAD 0x01 // white wire, repeated by a tablet that has just started
#define TM_HELLO_LEN 6

// Speeds are tenths of a mph. Inclines are the wire encoding, (percent + 6) * 2.
#define TM_INCLINE_FLAT 12
#define TM_INCLINE_MAX 92 // 40%
#define TM_SPEED_MAX 120  // 12 mph
#define TM_SPEED_MIN 10   // slowest nonzero speed we have seen on the wire
#define TM_LINK_TIMEOUT_MS 500
#define TM_SILENT_MS 1000 // tablet silent this long with the belt on: we stop the belt ourselves
#define TM_LEASE_MS 3000  // takeover ends unless someone supervising renews it this often

enum { TM_KEY_STOP = 1, TM_KEY_START = 2, TM_KEY_SPEED_UP = 3, TM_KEY_SPEED_DOWN = 4, TM_KEY_INCLINE_UP = 5, TM_KEY_INCLINE_DOWN = 6 };

typedef struct { uint8_t speed, incline, fan, volume; } tm_targets_t;
typedef struct { uint8_t incline; uint16_t button; bool key_in, incline_moving; } tm_status_t;

typedef struct {
    uint8_t head, len, n;
    uint8_t buf[TM_STS_LEN];
    uint32_t good, dropped; // frames accepted, bytes discarded
} tm_parser_t;

void tm_parser_init(tm_parser_t *p, uint8_t head, uint8_t len);
bool tm_parser_push(tm_parser_t *p, uint8_t byte); // true: p->buf holds a valid frame until the next push
bool tm_decode_cmd(const uint8_t *f, tm_targets_t *out);
bool tm_decode_status(const uint8_t *f, tm_status_t *out);
void tm_build_cmd(uint8_t out[TM_CMD_LEN], const tm_targets_t *t);

// Who is in charge. The rules:
//  - The page and a Bluetooth app may take control at any time, also in the middle of a tablet workout.
//  - After someone stops the belt or hands back, an app's automatic changes must not start it again:
//    that takes the app's Start button, a speed on the page, or a new start on the tablet.
//  - While we are in control, the console's Start, speed and incline buttons are ours and hidden from
//    the tablet. Start is the only one that starts the belt. Stop always reaches both.
//  - A new speed or incline from the tablet (touchscreen or programmed workout) takes it back at once while the belt is moving.
//  - Handing back stops the belt. It stays at 0 until the tablet asks for a different speed, which
//    is then respected. The tablet's incline applies straight away.
//  - A tablet that restarts gets control back with the belt stopped: it needs the controller to answer
//    its hello before it sends any commands, so holding on would lock it out.
//  - Stricter after a Stop or a fault: a programmed workout moving on must not start the belt, so
//    then the tablet has to ask for 0 first (or the page hands back on purpose).
typedef enum {
    TM_PASSTHROUGH, // tablet in charge, its bytes are forwarded unchanged
    TM_HOLD,        // we are in charge, belt target 0
    TM_RUNNING,     // we are in charge, belt moving
    TM_RELEASING,   // handed back, but sending speed 0 until the tablet asks for another speed
} tm_mode_t;

typedef enum { TM_OK, TM_ERR_DISABLED, TM_ERR_NOT_READY, TM_ERR_NOT_RUNNING, TM_ERR_RANGE, TM_ERR_STOPPED } tm_result_t;

typedef struct {
    bool enabled; // wired inline, so we can drive
    bool need_zero;     // while releasing: only speed 0 from the tablet will do
    bool stopped;       // stopped or handed back on purpose: an app needs its Start button
    bool was_held;      // restarted while we were holding the belt stopped
    uint8_t last_speed; // last speed the controller was given, by us or the tablet
    const char *reason; // why we last stopped or handed back, for people to read
    tm_mode_t mode;
    tm_targets_t target;   // what we send while driving
    tm_targets_t tablet;   // last targets heard from the tablet
    tm_targets_t baseline; // what the tablet was asking for when we took control
    uint8_t changed_frames; // tablet frames in a row that differ from the baseline
    tm_status_t status;    // last status heard from the controller
    uint8_t status_raw[TM_STS_LEN];
    bool tablet_seen, controller_seen;
    int64_t tablet_ms, controller_ms, lease_ms;
    uint16_t last_button;
    uint32_t presses;      // console buttons pressed so far, for the log
    uint16_t last_press;
    bool no_start;         // about to restart or update: the console's Start must not start the belt
} tm_control_t;

void tm_control_init(tm_control_t *c, bool enabled, bool belt_may_move, bool was_held, int64_t now_ms);
void tm_control_on_tablet(tm_control_t *c, const uint8_t *frame, int64_t now_ms);
void tm_control_on_hello(tm_control_t *c, const uint8_t *frame, int64_t now_ms);
void tm_control_on_controller(tm_control_t *c, const uint8_t *frame, int64_t now_ms);
void tm_control_tick(tm_control_t *c, int64_t now_ms);

const char *tm_control_blocker(const tm_control_t *c, int64_t now_ms); // why the page cannot take control, or NULL
// From the page: take control if needed, then apply. Speed may start the belt; 0 stops it.
tm_result_t tm_control_take(tm_control_t *c, int64_t now_ms); // changes nothing else: a moving belt carries on
tm_result_t tm_control_take_speed(tm_control_t *c, int tenths_mph, int64_t now_ms);
tm_result_t tm_control_take_incline(tm_control_t *c, int incline, int64_t now_ms);
void tm_control_renew(tm_control_t *c, int64_t now_ms);
void tm_control_release(tm_control_t *c, const char *reason); // deliberate
void tm_control_abandon(tm_control_t *c, const char *reason); // page closed or lost
void tm_control_stop(tm_control_t *c, const char *reason); // only while driving
// From a Bluetooth app: the same, except after a deliberate stop.
tm_result_t tm_control_app_speed(tm_control_t *c, int tenths_mph, int64_t now_ms);
tm_result_t tm_control_app_incline(tm_control_t *c, int incline, int64_t now_ms);
tm_result_t tm_control_app_start(tm_control_t *c, int64_t now_ms); // the slowest speed, if stopped
void tm_control_app_stop(tm_control_t *c, int64_t now_ms);
// From the console's buttons, while we are in control. Speed only adjusts a belt that is already moving.
tm_result_t tm_control_set_speed(tm_control_t *c, int tenths_mph);
tm_result_t tm_control_set_incline(tm_control_t *c, int incline);

// Driving: the controller gets our commands instead of the tablet's.
static inline bool tm_control_driving(const tm_control_t *c) { return c->mode != TM_PASSTHROUGH; }
// Masking: the tablet gets the safety key, the buttons that are not ours, and an incline that matches what it asked for.
static inline bool tm_control_masking(const tm_control_t *c) { return c->mode == TM_HOLD || c->mode == TM_RUNNING; }
// Direct: the wire can be joined straight through, because nothing on it needs replacing or holding back.
bool tm_control_direct_white(const tm_control_t *c);
bool tm_control_direct_green(const tm_control_t *c, int64_t now_ms);
// Muted: the tablet is probably restarting. The controller only speaks when spoken to, so the replies to
// our own commands must not reach a tablet that is not asking.
bool tm_control_muted(const tm_control_t *c, int64_t now_ms);
bool tm_control_tablet_link(const tm_control_t *c, int64_t now_ms);
bool tm_control_controller_link(const tm_control_t *c, int64_t now_ms);
uint8_t tm_control_speed(const tm_control_t *c, int64_t now_ms); // commanded speed; actual is not on the wire
void tm_control_build_status(const tm_control_t *c, uint8_t out[TM_STS_LEN]); // what the tablet sees while masking

typedef struct { double distance_m, ascent_m, descent_m; int64_t moving_ms; } tm_session_t;
void tm_session_add(tm_session_t *s, uint8_t speed, uint8_t incline, int64_t dt_ms);
