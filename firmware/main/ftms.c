// Bluetooth LE Fitness Machine Service (0x1826), treadmill profile.
// An app can take control and start the belt, like the web page. When it disconnects, the belt stops.
#include "app.h"
#include <math.h>
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "host/ble_hs.h"
#include "host/util/util.h"
#include "nimble/nimble_port.h"
#include "nimble/nimble_port_freertos.h"
#include "services/gap/ble_svc_gap.h"
#include "services/gatt/ble_svc_gatt.h"

#define KMH100_PER_TENTH_MPH 16.09344 // 0.1 mph in units of 0.01 km/h
#define MAX_CONN CONFIG_BT_NIMBLE_MAX_CONNECTIONS
#define NO_CONN BLE_HS_CONN_HANDLE_NONE

enum { OP_REQUEST = 0, OP_RESET = 1, OP_SPEED = 2, OP_INCLINE = 3, OP_START = 7, OP_STOP = 8, OP_RESPONSE = 0x80 };
enum { RES_OK = 1, RES_UNSUPPORTED = 2, RES_INVALID = 3, RES_FAILED = 4, RES_NOT_PERMITTED = 5,
       NO_REPLIES = 0x81 }; // the last is an ATT error from the FTMS spec

static const char *TAG = "ftms";
static uint16_t h_data, h_status, h_control;
static uint16_t s_controller = NO_CONN; // the connection that was granted control
static atomic_bool s_in_control; // that connection gave the latest command
// QZ sends Start before every speed and incline. Only a Start with no value after it is its Start button.
static atomic_bool s_start_pending;
static volatile TickType_t s_start_at;
#define START_ALONE_MS 1000
// QZ can also send one by itself while connecting, or just after someone stopped the belt. Neither may start it.
#define CONNECT_GUARD_MS 5000
#define MOVING_GUARD_MS 2000
static volatile TickType_t s_connected_at, s_moving_at;
static uint8_t s_addr_type;
static struct { uint16_t conn; bool data, status, control; } s_peers[MAX_CONN];
typedef struct { uint16_t conn; uint8_t op, result; } reply_t;
static QueueHandle_t s_replies;

static uint16_t to_kmh100(uint8_t tenths_mph) { return lround(tenths_mph * KMH100_PER_TENTH_MPH); }
static int16_t to_tenth_pct(uint8_t incline) { return (incline - TM_INCLINE_FLAT) * 5; }
static uint8_t *put(uint8_t *p, uint32_t v, int bytes)
{
    while (bytes--) { *p++ = v; v >>= 8; }
    return p;
}

static int treadmill_data(uint8_t *out)
{
    tm_snapshot_t t;
    treadmill_snapshot(&t);
    uint8_t *p = put(out, 1 << 2 | 1 << 3 | 1 << 4 | 1 << 10, 2); // distance, incline, elevation, time
    p = put(p, to_kmh100(t.speed), 2);
    p = put(p, (uint32_t)t.session.distance_m, 3);
    p = put(p, (uint16_t)to_tenth_pct(t.incline), 2);
    p = put(p, (uint16_t)lround(atan((t.incline - TM_INCLINE_FLAT) / 200.0) * 1800 / M_PI), 2); // ramp angle, 0.1 deg
    p = put(p, (uint32_t)(t.session.ascent_m * 10), 2);
    p = put(p, (uint32_t)(t.session.descent_m * 10), 2);
    p = put(p, (uint32_t)(t.session.moving_ms / 1000), 2);
    return p - out;
}

static void start_now(void)
{
    if (!atomic_exchange(&s_start_pending, false)) return;
    tm_snapshot_t before, t;
    treadmill_snapshot(&before);
    tm_result_t r = treadmill_command(CMD_APP_START, 0);
    treadmill_snapshot(&t);
    if (r == TM_OK && before.mode != TM_RUNNING && t.mode == TM_RUNNING) s_in_control = true;
    ESP_LOGI(TAG, "app's Start button -> %s", r != TM_OK ? t.blocker ? t.blocker : "REFUSED"
             : before.speed ? "the belt is already on" : "starting the belt");
}

static uint8_t handle_control(uint16_t conn, const uint8_t *d, int n)
{
#if !CONFIG_TM_INLINE
    return RES_UNSUPPORTED;
#endif
    if (d[0] == OP_REQUEST) {
        if (s_controller == conn) start_now(); // a new exchange: an earlier Start stood alone
        if (s_controller != NO_CONN && s_controller != conn) return RES_NOT_PERMITTED;
        s_controller = conn;
        return RES_OK;
    }
    if (s_controller != conn) return RES_NOT_PERMITTED;
    if (d[0] == OP_START) {
        tm_snapshot_t t;
        treadmill_snapshot(&t);
        if (t.blocker) return RES_FAILED;
        TickType_t now = xTaskGetTickCount();
        if (t.speed || now - s_moving_at < pdMS_TO_TICKS(MOVING_GUARD_MS)) return RES_OK; // nothing to start
        if (now - s_connected_at < pdMS_TO_TICKS(CONNECT_GUARD_MS)) {
            ESP_LOGI(TAG, "a Start this soon after connecting does not start the belt");
            return RES_OK;
        }
        s_start_at = now;
        s_start_pending = true;
        return RES_OK;
    }
    s_start_pending = false; // the Start belonged to this command, or is cancelled by it
    tm_result_t r;
    switch (d[0]) {
    case OP_RESET:
        s_controller = NO_CONN;
        if (atomic_exchange(&s_in_control, false)) treadmill_abandon("The Bluetooth app gave up control.");
        return RES_OK;
    case OP_SPEED:
        if (n != 3) return RES_INVALID;
        r = treadmill_command(CMD_APP_SPEED, lround((d[1] | d[2] << 8) / KMH100_PER_TENTH_MPH));
        break;
    case OP_INCLINE:
        if (n != 3) return RES_INVALID;
        r = treadmill_command(CMD_APP_INCLINE, lround((int16_t)(d[1] | d[2] << 8) / 5.0) + TM_INCLINE_FLAT);
        break;
    case OP_STOP:
        if (n != 2 || (d[1] != 1 && d[1] != 2)) return RES_INVALID;
        r = treadmill_command(CMD_APP_STOP, 0);
        break;
    default:
        return RES_UNSUPPORTED;
    }
    if (r == TM_OK) s_in_control = true;
    return r == TM_OK ? RES_OK : r == TM_ERR_RANGE ? RES_INVALID : RES_FAILED;
}

// One line per write, so the debug box shows what an app asked for and what came of it.
static void log_control(uint16_t conn, const uint8_t *d, int n, int result)
{
    char hex[20 * 3 + 1] = "", what[40];
    for (int i = 0; i < n; i++) snprintf(hex + i * 3, 4, "%02x ", d[i]);
    double v = n >= 3 ? (int16_t)(d[1] | d[2] << 8) : 0;
    switch (d[0]) {
    case OP_REQUEST: strcpy(what, "request control"); break;
    case OP_RESET: strcpy(what, "reset"); break;
    case OP_SPEED: snprintf(what, sizeof what, "set speed %.1f mph", v / KMH100_PER_TENTH_MPH / 10); break;
    case OP_INCLINE: snprintf(what, sizeof what, "set incline %.1f%%", v / 10); break;
    case OP_START: strcpy(what, "start or resume"); break;
    case OP_STOP: strcpy(what, n > 1 && d[1] == 2 ? "pause" : "stop"); break;
    default: snprintf(what, sizeof what, "command 0x%02x", d[0]);
    }
    tm_snapshot_t t;
    treadmill_snapshot(&t);
    char refused[80];
    snprintf(refused, sizeof refused, "REFUSED: %s", t.blocker ? t.blocker
             : "the belt was stopped. Press Start in the app or a speed on the page.");
    const char *why = result == RES_OK ? "ok"
        : result == RES_UNSUPPORTED ? "REFUSED: not supported"
        : result == RES_INVALID ? "REFUSED: out of range or malformed"
        : result == RES_NOT_PERMITTED ? "REFUSED: this app has not been granted control"
        : result == NO_REPLIES ? "REFUSED: the app has not enabled replies (indications)"
        : refused;
    ESP_LOGI(TAG, "app %u: %s [%s] -> %s", conn, what, hex, why);
}

static int find_peer(uint16_t conn)
{
    for (int i = 0; i < MAX_CONN; i++) if (s_peers[i].conn == conn) return i;
    return -1;
}

static int on_access(uint16_t conn, uint16_t attr, struct ble_gatt_access_ctxt *ctxt, void *arg)
{
    uint8_t b[20];
    int n = 0;
    if (ctxt->op == BLE_GATT_ACCESS_OP_WRITE_CHR) {
        uint16_t len;
        int peer = find_peer(conn);
        if (ble_hs_mbuf_to_flat(ctxt->om, b, sizeof b, &len) || len == 0) return BLE_ATT_ERR_INVALID_ATTR_VALUE_LEN;
        if (peer < 0 || !s_peers[peer].control) { // the spec requires this
            log_control(conn, b, len, NO_REPLIES);
            return NO_REPLIES;
        }
        reply_t r = {.conn = conn, .op = b[0], .result = handle_control(conn, b, len)};
        log_control(conn, b, len, r.result);
        xQueueSend(s_replies, &r, 0); // sent from the task, after this write is acknowledged
        return 0;
    }
    switch (ble_uuid_u16(ctxt->chr->uuid)) {
    case 0x2ACC: // features: distance, inclination, elevation, elapsed time; targets: speed, inclination
        put(b, 1 << 2 | 1 << 3 | 1 << 4 | 1 << 12, 4);
#if CONFIG_TM_INLINE
        put(b + 4, 1 << 0 | 1 << 1, 4);
#else
        put(b + 4, 0, 4);
#endif
        n = 8;
        break;
    case 0x2AD4: // speed range and step
        put(put(put(b, to_kmh100(TM_SPEED_MIN), 2), to_kmh100(TM_SPEED_MAX), 2), 16, 2);
        n = 6;
        break;
    case 0x2AD5: // incline range and step
        put(put(put(b, (uint16_t)to_tenth_pct(0), 2), to_tenth_pct(TM_INCLINE_MAX), 2), 5, 2);
        n = 6;
        break;
    default:
        return BLE_ATT_ERR_READ_NOT_PERMITTED;
    }
    return os_mbuf_append(ctxt->om, b, n) ? BLE_ATT_ERR_INSUFFICIENT_RES : 0;
}

#define CHR(id, fl, ...) {.uuid = BLE_UUID16_DECLARE(id), .access_cb = on_access, .flags = fl, __VA_ARGS__}
static const struct ble_gatt_svc_def SERVICES[] = {
    {.type = BLE_GATT_SVC_TYPE_PRIMARY, .uuid = BLE_UUID16_DECLARE(0x1826),
     .characteristics = (struct ble_gatt_chr_def[]){
         CHR(0x2ACC, BLE_GATT_CHR_F_READ),
         CHR(0x2ACD, BLE_GATT_CHR_F_NOTIFY, .val_handle = &h_data),
         CHR(0x2AD4, BLE_GATT_CHR_F_READ),
         CHR(0x2AD5, BLE_GATT_CHR_F_READ),
         CHR(0x2AD9, BLE_GATT_CHR_F_WRITE | BLE_GATT_CHR_F_INDICATE, .val_handle = &h_control),
         CHR(0x2ADA, BLE_GATT_CHR_F_NOTIFY, .val_handle = &h_status),
         {0}}},
    {0}};

static void advertise(void);

static int on_gap(struct ble_gap_event *e, void *arg)
{
    int i;
    switch (e->type) {
    case BLE_GAP_EVENT_CONNECT:
        if (e->connect.status == 0 && (i = find_peer(NO_CONN)) >= 0) {
            memset(&s_peers[i], 0, sizeof s_peers[i]);
            s_peers[i].conn = e->connect.conn_handle;
            s_connected_at = xTaskGetTickCount();
            ESP_LOGI(TAG, "app %u connected", e->connect.conn_handle);
        }
        advertise(); // stay visible: a watch and a phone can both connect
        break;
    case BLE_GAP_EVENT_DISCONNECT:
        ESP_LOGI(TAG, "app %u disconnected, reason 0x%x", e->disconnect.conn.conn_handle, e->disconnect.reason);
        if ((i = find_peer(e->disconnect.conn.conn_handle)) >= 0) s_peers[i].conn = NO_CONN;
        if (s_controller == e->disconnect.conn.conn_handle) {
            s_controller = NO_CONN;
            s_start_pending = false;
            if (atomic_exchange(&s_in_control, false)) treadmill_abandon("The Bluetooth app disconnected.");
        }
        advertise();
        break;
    case BLE_GAP_EVENT_ADV_COMPLETE:
        advertise();
        break;
    case BLE_GAP_EVENT_SUBSCRIBE:
        if ((i = find_peer(e->subscribe.conn_handle)) < 0) break;
        if (e->subscribe.attr_handle == h_data) s_peers[i].data = e->subscribe.cur_notify;
        if (e->subscribe.attr_handle == h_status) s_peers[i].status = e->subscribe.cur_notify;
        if (e->subscribe.attr_handle == h_control) s_peers[i].control = e->subscribe.cur_indicate;
        ESP_LOGI(TAG, "app %u: live data %s, status %s, control replies %s", e->subscribe.conn_handle,
                 s_peers[i].data ? "on" : "off", s_peers[i].status ? "on" : "off", s_peers[i].control ? "on" : "off");
        break;
    }
    return 0;
}

static void advertise(void)
{
    static const uint8_t machine[] = {0x26, 0x18, 0x01, 0x01, 0x00}; // 0x1826, available, treadmill
    const char *name = ble_svc_gap_device_name();
    struct ble_hs_adv_fields f = {.flags = BLE_HS_ADV_F_DISC_GEN | BLE_HS_ADV_F_BREDR_UNSUP,
                                  .uuids16 = (ble_uuid16_t[]){BLE_UUID16_INIT(0x1826)}, .num_uuids16 = 1,
                                  .uuids16_is_complete = 1, .svc_data_uuid16 = machine,
                                  .svc_data_uuid16_len = sizeof machine, .name = (const uint8_t *)name,
                                  .name_len = strlen(name), .name_is_complete = 1};
    struct ble_gap_adv_params p = {.conn_mode = BLE_GAP_CONN_MODE_UND, .disc_mode = BLE_GAP_DISC_MODE_GEN};
    if (ble_gap_adv_active() || find_peer(NO_CONN) < 0) return;
    int rc = ble_gap_adv_set_fields(&f);
    if (!rc) rc = ble_gap_adv_start(s_addr_type, NULL, BLE_HS_FOREVER, &p, on_gap, NULL);
    if (rc) ESP_LOGE(TAG, "advertising failed: %d", rc);
}

static void on_sync(void)
{
    ESP_ERROR_CHECK_WITHOUT_ABORT(ble_hs_util_ensure_addr(0));
    if (ble_hs_id_infer_auto(0, &s_addr_type) == 0) advertise();
}

static void host_task(void *arg)
{
    nimble_port_run();
    nimble_port_freertos_deinit();
}

static void notify(bool status, const uint8_t *d, int n)
{
    for (int i = 0; i < MAX_CONN; i++) {
        if (s_peers[i].conn == NO_CONN || !(status ? s_peers[i].status : s_peers[i].data)) continue;
        struct os_mbuf *om = ble_hs_mbuf_from_flat(d, n);
        if (om) ble_gatts_notify_custom(s_peers[i].conn, status ? h_status : h_data, om);
    }
}

// Fitness Machine Status: tell apps what the runner did on the console
static void notify_changes(const tm_snapshot_t *a, const tm_snapshot_t *b)
{
    uint8_t d[3];
    if (a->speed && !b->speed) {
        if (!b->key_in) notify(true, (uint8_t[]){0x03}, 1);
        else notify(true, (uint8_t[]){0x02, 0x01}, 2);
    } else if (!a->speed && b->speed) {
        notify(true, (uint8_t[]){0x04}, 1);
    }
    if (b->speed && a->speed != b->speed) {
        d[0] = 0x05;
        put(d + 1, to_kmh100(b->speed), 2);
        notify(true, d, 3);
    }
    if (a->target_incline != b->target_incline) {
        d[0] = 0x06;
        put(d + 1, (uint16_t)to_tenth_pct(b->target_incline), 2);
        notify(true, d, 3);
    }
}

static void notify_task(void *arg)
{
    tm_snapshot_t last, t;
    treadmill_snapshot(&last);
    TickType_t sent = xTaskGetTickCount();
    while (true) {
        reply_t r;
        if (xQueueReceive(s_replies, &r, pdMS_TO_TICKS(100)) == pdTRUE) {
            struct os_mbuf *om = ble_hs_mbuf_from_flat((uint8_t[]){OP_RESPONSE, r.op, r.result}, 3);
            if (om) ble_gatts_indicate_custom(r.conn, h_control, om);
        }
        if (s_start_pending && xTaskGetTickCount() - s_start_at >= pdMS_TO_TICKS(START_ALONE_MS)) start_now();
        treadmill_snapshot(&t);
        if (t.speed) s_moving_at = xTaskGetTickCount();
        notify_changes(&last, &t);
        last = t;
        if (xTaskGetTickCount() - sent >= pdMS_TO_TICKS(1000)) {
            uint8_t d[20];
            sent = xTaskGetTickCount();
            notify(false, d, treadmill_data(d));
        }
    }
}

bool ftms_connected(void)
{
    for (int i = 0; i < MAX_CONN; i++) if (s_peers[i].conn != NO_CONN) return true;
    return false;
}

bool ftms_in_control(void) { return s_in_control; }
void ftms_yield(void) { s_in_control = false; }

void ftms_start(void)
{
    for (int i = 0; i < MAX_CONN; i++) s_peers[i].conn = NO_CONN;
    s_replies = xQueueCreate(8, sizeof(reply_t));
    ESP_ERROR_CHECK(nimble_port_init());
    ble_hs_cfg.sync_cb = on_sync;
    ble_svc_gap_init();
    ble_svc_gatt_init();
    ESP_ERROR_CHECK(ble_gatts_count_cfg(SERVICES));
    ESP_ERROR_CHECK(ble_gatts_add_svcs(SERVICES));
    ESP_ERROR_CHECK(ble_svc_gap_device_name_set("Treadmill"));
    nimble_port_freertos_init(host_task);
    xTaskCreate(notify_task, "ftms", 4096, NULL, 5, NULL);
}
