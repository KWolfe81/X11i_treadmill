#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "sdkconfig.h"
#include "tm_core.h"

// treadmill.c: UARTs, takeover, totals
typedef enum {
    CMD_TAKE, CMD_TAKE_SPEED, CMD_TAKE_INCLINE, // from the page: take control if needed
    CMD_APP_SPEED, CMD_APP_INCLINE, CMD_APP_START, CMD_APP_STOP, // from Bluetooth: the same, see tm_core.h
    CMD_RENEW, CMD_RELEASE, CMD_RESET,
} tm_cmd_t;
typedef struct {
    tm_mode_t mode;
    bool tablet_link, controller_link, key_in, incline_moving, need_zero, direct;
    uint8_t speed, incline, target_incline, fan, tablet_speed, tablet_incline; // units as in tm_core.h
    const char *reason, *blocker; // see tm_core.h; blocker is NULL when the page can take control
    tm_session_t session;
    uint32_t tablet_frames, tablet_dropped, controller_frames, controller_dropped;
} tm_snapshot_t;
void treadmill_start(void);
void treadmill_snapshot(tm_snapshot_t *out);
tm_result_t treadmill_command(tm_cmd_t cmd, int value);
void treadmill_abandon(const char *reason); // the page in control went away
bool treadmill_begin_update(void); // stops the belt if we are in control; false only if already updating or restarting
void treadmill_end_update(void);

bool treadmill_begin_restart(void); // false while the belt moves; blocks starting it from the page

// log.c
void log_init(void);
uint32_t log_read(uint32_t after, char *out, size_t size); // text since a position; returns the next position

// debug_tcp.c: raw traffic as JSON lines, the same format sniff.py records
void debug_tcp_init(void);
void debug_tcp_listen(void); // needs the network stack
void debug_tcp_push(const char *src, int64_t t_us, const uint8_t *data, size_t len, int err);

// wifi.c
void wifi_start(void);
bool wifi_setup_active(void); // the Treadmill-XXXX network is up
bool wifi_save(const char *ssid, const char *password);
int wifi_scan(char names[][33], int max);
void wifi_describe(char ssid[33], char ip[16]);

void web_start(void);
void ftms_start(void);
bool ftms_connected(void);
bool ftms_in_control(void); // an app gave the latest command, so it keeps control instead of the page
void ftms_yield(void);      // the page took over
