// Run with: ..\.venv\Scripts\python tests\run.py
#include "../main/tm_core.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int failures;
#define CHECK(x) do { if (!(x)) { printf("FAIL line %d: %s\n", __LINE__, #x); failures++; } } while (0)

static tm_control_t c;
static int64_t now;
static bool supervised;
static tm_targets_t tab;                 // what the simulated tablet keeps asking for
static uint8_t deck = TM_INCLINE_FLAT;   // where the simulated deck is

static void send_tablet(void)
{
    uint8_t f[TM_CMD_LEN];
    tm_build_cmd(f, &tab);
    tm_control_on_tablet(&c, f, now);
}

static void send_controller(uint16_t button, bool key_in)
{
    uint8_t f[TM_STS_LEN] = {TM_STS_HEAD, TM_STS_LEN, 0, deck};
    f[11] = button & 255;
    f[12] = button >> 8;
    f[13] = key_in;
    tm_control_on_controller(&c, f, now);
}

enum { NO_TABLET = 1, NO_CONTROLLER = 2, KEY_OUT = 4 };
static void run(int cycles, uint16_t button, int faults) // 100 ms each
{
    while (cycles--) {
        now += 100;
        if (!(faults & NO_TABLET)) send_tablet();
        if (!(faults & NO_CONTROLLER)) send_controller(button, !(faults & KEY_OUT));
        if (supervised) tm_control_renew(&c, now);
        tm_control_tick(&c, now);
    }
}

static void press(uint16_t b) { run(2, b, 0); run(2, 0, 0); }

// A fresh device with the tablet asking for this speed and incline
static void fresh(uint8_t speed, uint8_t incline)
{
    now = 1000;
    supervised = true;
    deck = incline;
    tab = (tm_targets_t){speed, incline, 0, 0};
    tm_control_init(&c, true, false, false, now);
    run(5, 0, 0);
    CHECK(c.mode == TM_PASSTHROUGH);
}

#define SPEED(v) tm_control_take_speed(&c, v, now)
#define INCLINE(v) tm_control_take_incline(&c, v, now)
#define APP_SPEED(v) tm_control_app_speed(&c, v, now)
#define APP_INCLINE(v) tm_control_app_incline(&c, v, now)
#define IS(m, sp) (c.mode == (m) && c.target.speed == (sp))

static void test_control(void)
{
    // Listen-only builds never drive
    now = 1000;
    tab = (tm_targets_t){30, 12, 0, 0};
    tm_control_init(&c, false, true, true, now);
    run(5, 0, 0);
    CHECK(SPEED(30) == TM_ERR_DISABLED && SPEED(0) == TM_ERR_DISABLED && INCLINE(20) == TM_ERR_DISABLED);
    run(20, 0, NO_TABLET);
    CHECK(!tm_control_driving(&c));

    // One press takes control and starts the belt
    fresh(0, 12);
    CHECK(SPEED(30) == TM_OK && IS(TM_RUNNING, 30) && c.target.incline == 12);
    run(50, 0, 0);
    CHECK(IS(TM_RUNNING, 30) && tm_control_speed(&c, now) == 30);
    CHECK(SPEED(121) == TM_ERR_RANGE && SPEED(5) == TM_ERR_RANGE && SPEED(-1) == TM_ERR_RANGE);
    CHECK(INCLINE(93) == TM_ERR_RANGE && INCLINE(-1) == TM_ERR_RANGE && IS(TM_RUNNING, 30));

    // An incline press takes control without starting the belt
    fresh(0, 12);
    CHECK(INCLINE(22) == TM_OK && IS(TM_HOLD, 0) && c.target.incline == 22);
    run(50, 0, 0);
    CHECK(IS(TM_HOLD, 0) && c.target.incline == 22);

    // Taking over in the middle of a workout keeps the other value
    fresh(40, 20);
    CHECK(INCLINE(30) == TM_OK && IS(TM_RUNNING, 40) && c.target.incline == 30);
    fresh(40, 20);
    CHECK(SPEED(50) == TM_OK && IS(TM_RUNNING, 50) && c.target.incline == 20);
    run(50, 0, 0); // the tablet repeating its old value is not something new
    CHECK(IS(TM_RUNNING, 50));

    // Refused without key, controller or tablet
    fresh(0, 12);
    run(2, 0, KEY_OUT);
    CHECK(SPEED(30) == TM_ERR_NOT_READY && INCLINE(20) == TM_ERR_NOT_READY && !tm_control_driving(&c));
    fresh(0, 12);
    run(6, 0, NO_TABLET);
    CHECK(SPEED(30) == TM_ERR_NOT_READY);
    fresh(0, 12);
    run(6, 0, NO_CONTROLLER);
    CHECK(SPEED(30) == TM_ERR_NOT_READY);

    // The tablet asks for something new: it gets control at once, but one odd frame is ignored
    for (int what = 0; what < 3; what++) {
        fresh(what == 0 ? 0 : 40, 20);
        SPEED(60);
        tm_targets_t old = tab;
        if (what == 0) tab.speed = 10;      // workout started
        else if (what == 1) tab.speed = 70; // speed changed
        else tab.incline = 24;              // incline changed
        run(1, 0, 0);
        CHECK(IS(TM_RUNNING, 60));
        tm_targets_t new = tab;
        tab = old;
        run(1, 0, 0);
        tab = new;
        run(1, 0, 0);
        CHECK(IS(TM_RUNNING, 60));
        run(1, 0, 0);
        CHECK(c.mode == TM_PASSTHROUGH);
    }

    // The fan belongs to the tablet and does not end control
    fresh(0, 12);
    SPEED(30);
    tab.fan = 40;
    run(5, 0, 0);
    CHECK(IS(TM_RUNNING, 30) && c.target.fan == 40);

    // Stopped from the page during a tablet workout: programmed changes must not start the belt
    fresh(40, 20);
    CHECK(SPEED(0) == TM_OK && IS(TM_HOLD, 0));
    tab.speed = 60;
    tab.incline = 30;
    run(50, 0, 0);
    CHECK(IS(TM_HOLD, 0));
    tab.speed = 0; // workout ended
    run(2, 0, 0);
    CHECK(c.mode == TM_PASSTHROUGH);

    // Stop with nothing moving does not take control; Stop works with the key out and no tablet
    fresh(0, 12);
    CHECK(SPEED(0) == TM_OK && !tm_control_driving(&c));
    fresh(0, 12);
    SPEED(30);
    run(6, 0, NO_TABLET | KEY_OUT);
    CHECK(SPEED(0) == TM_OK && c.target.speed == 0);

    // Console Stop and safety key stop the belt; only a new press on the page starts it again
    fresh(0, 12);
    SPEED(30);
    deck = 17;
    press(TM_KEY_STOP);
    CHECK(IS(TM_HOLD, 0) && c.target.incline == 17);
    press(1000);
    CHECK(IS(TM_HOLD, 0));
    CHECK(SPEED(20) == TM_OK && IS(TM_RUNNING, 20));
    run(1, 0, KEY_OUT);
    CHECK(IS(TM_HOLD, 0));
    run(50, 0, 0);
    CHECK(IS(TM_HOLD, 0));

    // Console buttons adjust our own values once per press, whatever the tablet is doing
    for (int tablet = 0; tablet <= 40; tablet += 40) {
        fresh(tablet, 12);
        SPEED(30);
        run(20, TM_KEY_SPEED_UP, 0);
        run(1, 0, 0);
        CHECK(IS(TM_RUNNING, 31));
        press(TM_KEY_SPEED_DOWN);
        press(TM_KEY_INCLINE_UP);
        CHECK(IS(TM_RUNNING, 30) && c.target.incline == 13);
        press(1004);
        press(1235);
        CHECK(IS(TM_RUNNING, 50) && c.target.incline == 22);
        press(1270);
        press(1011);
        CHECK(IS(TM_RUNNING, 120) && c.target.incline == 92);
        press(TM_KEY_START);
        CHECK(IS(TM_RUNNING, 120)); // already running
        // Stopped: only Start starts the belt, slowly; incline buttons move the deck
        press(TM_KEY_STOP);
        press(TM_KEY_SPEED_UP);
        press(1004);
        CHECK(IS(TM_HOLD, 0) && APP_SPEED(30) == TM_ERR_STOPPED);
        press(1224);
        CHECK(IS(TM_HOLD, 0) && c.target.incline == 0);
        c.no_start = true;
        press(TM_KEY_START);
        CHECK(IS(TM_HOLD, 0));
        c.no_start = false;
        run(2, TM_KEY_START, KEY_OUT);
        run(2, 0, 0);
        CHECK(IS(TM_HOLD, 0));
        press(TM_KEY_START);
        CHECK(IS(TM_RUNNING, 10) && APP_SPEED(30) == TM_OK);
    }
    // They are the tablet's when we are not in control
    fresh(0, 12);
    press(TM_KEY_START);
    press(1004);
    CHECK(c.mode == TM_PASSTHROUGH);
    fresh(40, 12);
    SPEED(60);
    tm_control_release(&c, "test");
    press(TM_KEY_START);
    press(1004);
    CHECK(IS(TM_RELEASING, 0));

    // The switch on the page takes control without changing anything
    fresh(40, 20);
    CHECK(tm_control_take(&c, now) == TM_OK && IS(TM_RUNNING, 40) && c.target.incline == 20);
    fresh(0, 20);
    CHECK(tm_control_take(&c, now) == TM_OK && IS(TM_HOLD, 0) && c.target.incline == 20);
    fresh(40, 20);
    SPEED(60);
    tm_control_release(&c, "test");
    CHECK(tm_control_take(&c, now) == TM_OK && IS(TM_HOLD, 0)); // a held belt stays stopped
    fresh(40, 20);
    run(2, 0, KEY_OUT);
    CHECK(tm_control_take(&c, now) == TM_ERR_NOT_READY && !tm_control_driving(&c));

    // Volume stays with the tablet, in every mode, and does not end control
    fresh(40, 12);
    SPEED(30);
    for (int v = 1; v >= 0; v--) {
        tab.volume = v;
        run(3, 0, 0);
        uint8_t cmd[TM_CMD_LEN];
        tm_build_cmd(cmd, &c.target);
        CHECK(IS(TM_RUNNING, 30) && cmd[5] == v);
    }
    tm_control_release(&c, "test");
    tab.volume = 1;
    run(3, 0, 0);
    CHECK(IS(TM_RELEASING, 0) && c.target.volume == 1);

    // A Bluetooth app can take over and start the belt, from idle or during a tablet workout
    fresh(0, 12);
    CHECK(APP_INCLINE(20) == TM_OK && IS(TM_HOLD, 0) && c.target.incline == 20);
    CHECK(APP_SPEED(3) == TM_OK && IS(TM_RUNNING, 10)); // too slow for the treadmill: its minimum
    CHECK(APP_SPEED(35) == TM_OK && IS(TM_RUNNING, 35) && APP_SPEED(130) == TM_ERR_RANGE);
    CHECK(APP_SPEED(0) == TM_OK && IS(TM_HOLD, 0));     // a pause in a course ...
    CHECK(APP_SPEED(40) == TM_OK && IS(TM_RUNNING, 40)); // ... may end by itself
    fresh(40, 20);
    CHECK(APP_INCLINE(30) == TM_OK && IS(TM_RUNNING, 40) && c.target.incline == 30);
    fresh(0, 12);
    CHECK(tm_control_app_start(&c, now) == TM_OK && IS(TM_RUNNING, 10));
    fresh(40, 12);
    CHECK(tm_control_app_start(&c, now) == TM_OK && c.mode == TM_PASSTHROUGH);
    tm_control_app_stop(&c, now);
    CHECK(IS(TM_HOLD, 0));
    fresh(0, 12);
    run(2, 0, KEY_OUT);
    CHECK(tm_control_app_start(&c, now) == TM_ERR_NOT_READY && APP_SPEED(30) != TM_OK && !tm_control_driving(&c));

    // However the belt was stopped, an app's automatic changes do not start it. Its Start button does,
    // and so does a speed on the page
    for (int tablet = 0; tablet <= 40; tablet += 40)
        for (int how = 0; how < 10; how++)
            for (int page = 0; page < 2; page++) {
                fresh(tablet, 12);
                APP_SPEED(50);
                CHECK(IS(TM_RUNNING, 50));
                switch (how) {
                case 0: press(TM_KEY_STOP); break;
                case 1: run(3, 0, KEY_OUT); break;
                case 2: SPEED(0); break;
                case 3: tm_control_app_stop(&c, now); break;
                case 4: tm_control_release(&c, "test"); break;
                case 5: tm_control_abandon(&c, "test"); break;
                case 6: run(6, 0, NO_TABLET); break;
                case 7: run(6, 0, NO_CONTROLLER); break;
                case 8: supervised = false; run(35, 0, 0); supervised = true; break;
                case 9: SPEED(0); APP_SPEED(0); break;
                }
                for (int i = 0; i < 50; i++) {
                    run(1, 0, 0);
                    CHECK(APP_SPEED(60) == TM_ERR_STOPPED && APP_INCLINE(40) == TM_ERR_STOPPED);
                    CHECK(tm_control_speed(&c, now) == 0);
                }
                if (page) CHECK(SPEED(10) == TM_OK);
                else CHECK(tm_control_app_start(&c, now) == TM_OK);
                CHECK(IS(TM_RUNNING, 10) && APP_SPEED(60) == TM_OK && IS(TM_RUNNING, 60));
            }
    // Stopped in the tablet's own workout, with the console or the touchscreen; then a new start there
    for (int console = 0; console < 2; console++) {
        fresh(40, 12);
        if (console) run(1, TM_KEY_STOP, 0);
        tab.speed = 0;
        run(10, 0, 0);
        CHECK(APP_SPEED(60) == TM_ERR_STOPPED && c.mode == TM_PASSTHROUGH);
        tab.speed = 10;
        run(2, 0, 0);
        CHECK(APP_SPEED(60) == TM_OK);
    }
    // The same after a crash
    tab.speed = 0;
    tm_control_init(&c, true, false, true, now);
    run(5, 0, 0);
    CHECK(APP_SPEED(60) == TM_ERR_STOPPED);

    // Speed adjustments never start the belt
    fresh(0, 12);
    CHECK(tm_control_set_speed(&c, 30) == TM_ERR_NOT_RUNNING && tm_control_set_incline(&c, 20) == TM_ERR_NOT_RUNNING);
    INCLINE(14);
    CHECK(tm_control_set_speed(&c, 30) == TM_ERR_NOT_RUNNING);
    SPEED(20);
    CHECK(tm_control_set_speed(&c, 30) == TM_OK && IS(TM_RUNNING, 30));

    // Handing back on purpose, or closing the page with the belt moving: the belt stops and stays
    // stopped while the tablet repeats its old speed, then a different speed is respected
    for (int closed = 0; closed < 2; closed++)
        for (int ours = 20; ours <= 60; ours += 20)
            for (int next = 0; next <= 60; next += 30) {
                fresh(40, 20);
                SPEED(ours);
                INCLINE(50);
                if (closed) { supervised = false; run(31, 0, 0); }
                else tm_control_release(&c, "test");
                CHECK(IS(TM_RELEASING, 0));
                run(100, 0, 0);
                CHECK(IS(TM_RELEASING, 0) && c.target.incline == 20 && tm_control_speed(&c, now) == 0);
                tab.incline = 24; // the incline is respected but does not start the belt
                run(20, 0, 0);
                CHECK(IS(TM_RELEASING, 0) && c.target.incline == 24);
                tab.speed = next;
                run(2, 0, 0);
                CHECK(c.mode == TM_PASSTHROUGH && tm_control_speed(&c, now) == next);
            }
    // One odd frame is not a new speed
    fresh(40, 20);
    SPEED(60);
    tm_control_release(&c, "test");
    tab.speed = 50;
    run(1, 0, 0);
    tab.speed = 40;
    run(5, 0, 0);
    CHECK(IS(TM_RELEASING, 0));
    // An idle tablet simply gets control
    fresh(0, 12);
    SPEED(60);
    tm_control_release(&c, "test");
    CHECK(c.mode == TM_PASSTHROUGH);
    fresh(0, 12);
    SPEED(60);
    supervised = false;
    run(31, 0, 0);
    CHECK(c.mode == TM_PASSTHROUGH);

    // Stopped, then the page closes: a programmed change must not start the belt either
    fresh(40, 12);
    SPEED(0);
    supervised = false;
    run(40, 0, 0);
    tab.speed = 60;
    run(400, 0, 0);
    CHECK(IS(TM_RELEASING, 0));

    // ... but a stopped belt does not start because of it
    fresh(40, 12);
    SPEED(0);
    supervised = false;
    run(100, 0, 0);
    CHECK(IS(TM_RELEASING, 0));
    CHECK(SPEED(30) == TM_OK && IS(TM_RUNNING, 30)); // the page can take it again
    SPEED(0);
    run(100, 0, 0);
    CHECK(IS(TM_RELEASING, 0));
    tm_control_release(&c, "test"); // after a deliberate hand-back a new speed counts again
    run(20, 0, 0);
    CHECK(IS(TM_RELEASING, 0));
    tab.speed = 50;
    run(2, 0, 0);
    CHECK(c.mode == TM_PASSTHROUGH);

    // Handing back to a tablet that has just died must not leave the belt running
    fresh(0, 12);
    SPEED(60);
    tm_control_release(&c, "test");
    run(11, 0, NO_TABLET);
    CHECK(IS(TM_RELEASING, 0));

    // Losing either side stops the belt, and regaining it does not restart
    for (int fault = NO_TABLET; fault <= NO_CONTROLLER; fault++) {
        fresh(0, 12);
        SPEED(30);
        run(6, 0, fault);
        CHECK(IS(TM_HOLD, 0));
        run(20, 0, 0);
        CHECK(IS(TM_HOLD, 0));
    }

    // The tablet dies during its own workout: stop, and do not restart when it comes back
    fresh(30, 20);
    run(9, 0, NO_TABLET);
    CHECK(!tm_control_driving(&c));
    run(1, 0, NO_TABLET);
    CHECK(IS(TM_RELEASING, 0) && c.target.incline == 20);
    run(50, 0, 0);
    CHECK(IS(TM_RELEASING, 0));
    tab.speed = 0;
    run(1, 0, 0);
    CHECK(!tm_control_driving(&c));
    run(50, 0, NO_TABLET); // quiet with the belt stopped is fine
    CHECK(!tm_control_driving(&c));

    // Restarts. Crash with no tablet: stop. Belt was held stopped, workout still running: stay
    // stopped. Crash while forwarding: carry on. Tablet idle: forward.
    now = 1000;
    tm_control_init(&c, true, true, false, now);
    run(12, 0, NO_TABLET);
    CHECK(IS(TM_RELEASING, 0));
    now = 1000;
    tm_control_init(&c, true, false, false, now);
    run(12, 0, NO_TABLET);
    CHECK(!tm_control_driving(&c));
    tab.speed = 30;
    tm_control_init(&c, true, false, true, now);
    run(1, 0, 0);
    CHECK(IS(TM_RELEASING, 0));
    tm_control_init(&c, true, true, false, now);
    run(20, 0, 0);
    CHECK(!tm_control_driving(&c));
    tab.speed = 0;
    tm_control_init(&c, true, false, true, now);
    run(2, 0, 0);
    tab.speed = 10;
    run(2, 0, 0);
    CHECK(!tm_control_driving(&c));

    // The tablet restarts, whoever was in control and whether or not the page stays open: the belt stops,
    // then the hello and everything after it get through. Nothing is said to it before that.
    static const uint8_t HELLO[] = {0x01, 0x06, 0x01, 0x02, 0x80, 0x8a};
    for (int how = 0; how < 6; how++) {
        fresh(how % 2 ? 40 : 0, 20);
        if (how < 2) SPEED(60);                                   // we are running the belt
        else if (how < 4) { SPEED(30); press(TM_KEY_STOP); }      // we are holding it stopped
        else if (how == 4) INCLINE(30);                           // took control, belt never started
        CHECK(!tm_control_muted(&c, now));                        // how 5: its own workout
        run(300, 0, NO_TABLET);
        CHECK(c.mode != TM_PASSTHROUGH && c.target.speed == 0 && tm_control_muted(&c, now));
        tm_parser_t h;
        tm_parser_init(&h, TM_HELLO_HEAD, TM_HELLO_LEN);
        bool whole = false;
        for (int i = 0; i < TM_HELLO_LEN; i++) whole = tm_parser_push(&h, HELLO[i]);
        CHECK(whole);
        tm_control_on_hello(&c, h.buf, now);
        CHECK(c.mode == TM_PASSTHROUGH && !tm_control_muted(&c, now) && !strcmp(c.reason, "The tablet restarted."));
        run(20, 0, NO_TABLET);
        CHECK(c.mode == TM_PASSTHROUGH && APP_SPEED(30) != TM_OK && SPEED(30) != TM_OK);
        tab = (tm_targets_t){0, 12, 0, 0};
        run(20, 0, 0);
        CHECK(c.mode == TM_PASSTHROUGH && APP_SPEED(30) == TM_ERR_STOPPED);
        tab.speed = 10; // a workout on the restarted tablet is a normal one
        run(5, 0, 0);
        CHECK(c.mode == TM_PASSTHROUGH && tm_control_speed(&c, now) == 10);
    }
    // A hello before we have noticed the silence stops the belt first, and hands back on the next one
    for (int ours = 0; ours < 2; ours++) {
        fresh(40, 20);
        if (ours) SPEED(60);
        now += 600;
        tm_control_on_hello(&c, HELLO, now);
        CHECK(tm_control_driving(&c) && c.target.speed == 0);
        now += 100;
        tm_control_on_hello(&c, HELLO, now);
        CHECK(c.mode == TM_PASSTHROUGH && c.last_speed == 0);
    }
    // Ignored while the tablet is sending normal commands, and when it is not exactly a hello
    fresh(40, 20);
    SPEED(60);
    tm_control_on_hello(&c, HELLO, now);
    CHECK(IS(TM_RUNNING, 60));
    run(20, 0, NO_TABLET);
    tm_control_on_hello(&c, (const uint8_t[]){0x01, 0x06, 0x01, 0x03, 0x80, 0x8b}, now);
    CHECK(IS(TM_HOLD, 0));

    // Joined straight through exactly when nothing has to be replaced or held back
#define DIRECT(w, g) (tm_control_direct_white(&c) == (w) && tm_control_direct_green(&c, now) == (g))
    fresh(40, 20);
    CHECK(DIRECT(true, true));
    run(8, 0, NO_TABLET | NO_CONTROLLER); // also while a tablet or the whole treadmill is starting up
    CHECK(DIRECT(true, true));
    fresh(0, 20);
    run(300, 0, NO_TABLET | NO_CONTROLLER);
    CHECK(DIRECT(true, true));
    SPEED(30);
    fresh(40, 20);
    SPEED(60);
    CHECK(DIRECT(false, false));
    SPEED(0);
    CHECK(DIRECT(false, false));
    tm_control_release(&c, "test"); // held at 0, but the tablet may see the real status
    CHECK(c.mode == TM_RELEASING && DIRECT(false, true));
    run(8, 0, NO_TABLET);
    CHECK(DIRECT(false, false));
    tab.speed = 50;
    run(3, 0, 0);
    CHECK(c.mode == TM_PASSTHROUGH && DIRECT(true, true));
    // Restarted while holding: not one command may pass before it is checked
    tm_control_init(&c, true, false, true, now);
    CHECK(DIRECT(false, true));
    run(1, 0, 0);
    CHECK(c.mode == TM_RELEASING && DIRECT(false, true));
    tm_control_init(&c, true, false, true, now);
    tab.speed = 0;
    run(1, 0, 0);
    CHECK(DIRECT(true, true));

    // While masking, the tablet sees real buttons and key but its own incline
    fresh(40, 20);
    SPEED(60);
    deck = 40;
    run(1, TM_KEY_STOP, 0);
    uint8_t f[TM_STS_LEN];
    tm_status_t s;
    tm_parser_t p;
    tm_control_build_status(&c, f);
    tm_parser_init(&p, TM_STS_HEAD, TM_STS_LEN);
    bool ok = false;
    for (int i = 0; i < TM_STS_LEN; i++) ok = tm_parser_push(&p, f[i]);
    CHECK(ok && tm_decode_status(f, &s));
    CHECK(s.incline == 20 && s.button == TM_KEY_STOP && s.key_in && !s.incline_moving);

    // Start, speed and incline buttons are hidden from it, code and matrix; the others are not
    static const struct { uint16_t button; bool hidden; } KEYS[] = {
        {1, false}, {2, true}, {3, true}, {4, true}, {5, true}, {6, true}, {50, false}, {51, false},
        {100, false}, {101, false}, {102, false}, {200, false}, {201, false}, {1000, true}, {1011, true},
        {1224, true}, {1230, true}, {1270, true}, {0, true}};
    for (size_t i = 0; i < sizeof KEYS / sizeof *KEYS; i++) {
        c.status_raw[8] = 0x5f;
        c.status_raw[11] = KEYS[i].button & 255;
        c.status_raw[12] = KEYS[i].button >> 8;
        tm_control_build_status(&c, f);
        tm_decode_status(f, &s);
        CHECK(s.button == (KEYS[i].hidden ? 0 : KEYS[i].button) && f[8] == (KEYS[i].hidden ? 0xff : 0x5f));
        uint8_t sum = 0;
        for (int k = 0; k < TM_STS_LEN - 1; k++) sum += f[k];
        CHECK(sum == f[TM_STS_LEN - 1]);
    }
}

static void test_frames(void)
{
    // Byte-for-byte what the real tablet sent at 1 mph, 5% and fan 20
    const uint8_t want[] = {0x71, 0x13, 0x0a, 0x16, 0, 0, 0, 1, 2, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0xa7};
    uint8_t got[TM_CMD_LEN];
    tm_build_cmd(got, &(tm_targets_t){10, 22, 0, 0});
    CHECK(!memcmp(got, want, sizeof want));

    tm_session_t s = {0};
    for (int i = 0; i < 36000; i++) tm_session_add(&s, 30, TM_INCLINE_FLAT + 20, 100); // 1 h, 3 mph, 10%
    CHECK(s.distance_m > 4828 && s.distance_m < 4829 && s.ascent_m > 482 && s.ascent_m < 483);
    CHECK(s.moving_ms == 3600000);
}

// Replay: file head(w/g) expected_good
static void replay(const char *path, char wire, unsigned expected)
{
    FILE *f = fopen(path, "rb");
    if (!f) { printf("FAIL cannot open %s\n", path); failures++; return; }
    tm_parser_t p;
    tm_parser_init(&p, wire == 'w' ? TM_CMD_HEAD : TM_STS_HEAD, wire == 'w' ? TM_CMD_LEN : TM_STS_LEN);
    char changes[4096] = "";
    int ch, last = -1;
    while ((ch = fgetc(f)) != EOF) {
        if (!tm_parser_push(&p, ch)) continue;
        int v;
        if (wire == 'w') {
            tm_targets_t t;
            if (!tm_decode_cmd(p.buf, &t)) continue;
            v = t.speed << 16 | t.incline << 8 | t.fan;
            if (v != last) snprintf(changes + strlen(changes), sizeof changes - strlen(changes), " %.1fmph/%.1f%%/fan%d", t.speed / 10.0, t.incline / 2.0 - 6, t.fan);
        } else {
            tm_status_t s;
            if (!tm_decode_status(p.buf, &s)) continue;
            v = s.button << 8 | s.key_in;
            if (v != last && (s.button || !s.key_in)) snprintf(changes + strlen(changes), sizeof changes - strlen(changes), s.key_in ? " %d" : " KEY-OUT", s.button);
        }
        last = v;
    }
    fclose(f);
    printf("%s: %u frames, %u bytes dropped\n  %s\n", path, p.good, p.dropped, changes);
    if (p.good != expected) { printf("FAIL expected %u frames\n", expected); failures++; }
}

int main(int argc, char **argv)
{
    test_frames();
    test_control();
    for (int i = 1; i + 2 < argc; i += 3) replay(argv[i], argv[i + 1][0], atoi(argv[i + 2]));
    printf(failures ? "\n%d FAILED\n" : "\nall passed\n", failures);
    return failures != 0;
}
