// Web page, JSON status and a WebSocket. Everything is open to the local network, without a password.
//
// Control belongs to the page or Bluetooth app that last used it. A page's socket renews the takeover lease through the
// ping replies its browser sends, so closing the page, or losing it, ends takeover.
#include "app.h"
#include "build_time.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>
#include "cJSON.h"
#include "esp_app_desc.h"
#include "esp_http_server.h"
#include "esp_log.h"
#include "esp_ota_ops.h"
#include "esp_system.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static const char *TAG = "web";
static httpd_handle_t s_server;
// Only touched on the server task
static int s_owner = -1;     // socket of the page in control
static bool s_keep_for_ble;  // the owner asked to let a connected Bluetooth app keep takeover alive
static volatile bool s_push_pending;
static bool owns(int fd) { return fd >= 0 && fd == s_owner && !ftms_in_control(); }
extern const char index_html[] asm("_binary_index_html_start");

static esp_err_t fail(httpd_req_t *r, const char *status, const char *message)
{
    httpd_resp_set_status(r, status);
    httpd_resp_set_type(r, "text/plain");
    return httpd_resp_sendstr(r, message);
}

// There is no password, but other websites open in someone's browser must not be able to move the belt.
// Browsers say which site a request comes from; tools such as curl send nothing and are let through.
static bool same_site(httpd_req_t *r)
{
    char origin[96], host[80];
    esp_err_t err = httpd_req_get_hdr_value_str(r, "Origin", origin, sizeof origin);
    if (err == ESP_ERR_NOT_FOUND) return true;
    return err == ESP_OK && httpd_req_get_hdr_value_str(r, "Host", host, sizeof host) == ESP_OK &&
           !strncmp(origin, "http://", 7) && !strcasecmp(origin + 7, host);
}

static esp_err_t before_live(httpd_req_t *r)
{
    return same_site(r) ? ESP_OK : fail(r, "403 Forbidden", "Open the treadmill's own page");
}

static bool in_takeover(void)
{
    tm_snapshot_t t;
    treadmill_snapshot(&t);
    return t.mode != TM_PASSTHROUGH;
}

static cJSON *read_json(httpd_req_t *r)
{
    char body[384];
    size_t n = 0;
    if (r->content_len >= sizeof body) return NULL;
    while (n < r->content_len) {
        int k = httpd_req_recv(r, body + n, r->content_len - n);
        if (k <= 0) return NULL;
        n += k;
    }
    body[n] = 0;
    return cJSON_Parse(body);
}

static const char *text(cJSON *j, const char *name)
{
    const char *s = cJSON_GetStringValue(cJSON_GetObjectItem(j, name));
    return s ? s : "";
}

static esp_err_t page(httpd_req_t *r)
{
    httpd_resp_set_type(r, "text/html");
    httpd_resp_set_hdr(r, "X-Frame-Options", "DENY");
    httpd_resp_set_hdr(r, "Cache-Control", "no-cache");
    return httpd_resp_sendstr(r, index_html);
}

static esp_err_t not_found(httpd_req_t *r, httpd_err_code_t err)
{
    if (!wifi_setup_active()) return fail(r, "404 Not Found", "Not found");
    httpd_resp_set_status(r, "302 Found"); // phones probing for internet land on the setup page
    httpd_resp_set_hdr(r, "Location", "http://192.168.4.1/");
    return httpd_resp_sendstr(r, "");
}

static esp_err_t send_json(httpd_req_t *r, cJSON *j)
{
    char *s = cJSON_PrintUnformatted(j);
    cJSON_Delete(j);
    if (!s) return fail(r, "500 Internal Server Error", "Out of memory");
    httpd_resp_set_type(r, "application/json");
    esp_err_t err = httpd_resp_sendstr(r, s);
    free(s);
    return err;
}

static cJSON *status_json(int fd)
{
    static const char *const MODES[] = {"passthrough", "hold", "running", "releasing"};
    tm_snapshot_t t;
    char ssid[33], ip[16];
    treadmill_snapshot(&t);
    wifi_describe(ssid, ip);
    const esp_app_desc_t *app = esp_app_get_description();
    cJSON *j = cJSON_CreateObject();
    cJSON_AddStringToObject(j, "mode", MODES[t.mode]);
    cJSON_AddBoolToObject(j, "mine", owns(fd));
    cJSON_AddBoolToObject(j, "owned", owns(s_owner));
    cJSON_AddBoolToObject(j, "keep_for_ble", s_keep_for_ble);
    cJSON_AddBoolToObject(j, "ble_connected", ftms_connected());
    cJSON_AddStringToObject(j, "reason", t.reason);
    cJSON_AddStringToObject(j, "blocker", t.blocker ? t.blocker : "");
    cJSON_AddNumberToObject(j, "tablet_speed_mph", t.tablet_speed / 10.0);
    cJSON_AddNumberToObject(j, "tablet_incline_pct", t.tablet_incline / 2.0 - 6);
    cJSON_AddBoolToObject(j, "inline",
#if CONFIG_TM_INLINE
                          true
#else
                          false
#endif
    );
    cJSON_AddBoolToObject(j, "tablet_link", t.tablet_link);
    cJSON_AddBoolToObject(j, "controller_link", t.controller_link);
    cJSON_AddBoolToObject(j, "key_in", t.key_in);
    cJSON_AddBoolToObject(j, "need_zero", t.need_zero);
    cJSON_AddBoolToObject(j, "direct", t.direct);
    cJSON_AddBoolToObject(j, "incline_moving", t.incline_moving);
    cJSON_AddNumberToObject(j, "speed_mph", t.speed / 10.0);
    cJSON_AddNumberToObject(j, "incline_pct", t.incline / 2.0 - 6);
    cJSON_AddNumberToObject(j, "target_incline_pct", t.target_incline / 2.0 - 6);
    cJSON_AddNumberToObject(j, "distance_m", (int)t.session.distance_m);
    cJSON_AddNumberToObject(j, "ascent_m", (int)t.session.ascent_m);
    cJSON_AddNumberToObject(j, "moving_s", (int)(t.session.moving_ms / 1000));
    cJSON_AddNumberToObject(j, "tablet_frames", t.tablet_frames);
    cJSON_AddNumberToObject(j, "tablet_dropped", t.tablet_dropped);
    cJSON_AddNumberToObject(j, "controller_frames", t.controller_frames);
    cJSON_AddNumberToObject(j, "controller_dropped", t.controller_dropped);
    cJSON_AddStringToObject(j, "ssid", ssid);
    cJSON_AddStringToObject(j, "ip", ip);
    cJSON_AddBoolToObject(j, "setup", wifi_setup_active());
    cJSON_AddStringToObject(j, "version", app->version);
    cJSON_AddStringToObject(j, "built", BUILD_TIME);
    cJSON_AddStringToObject(j, "chip", CONFIG_IDF_TARGET);
    cJSON_AddNumberToObject(j, "free_heap", esp_get_free_heap_size());
    return j;
}

static esp_err_t status(httpd_req_t *r) { return send_json(r, status_json(-1)); }

static esp_err_t networks(httpd_req_t *r)
{
    static char names[20][33]; // handlers all run on the one server task
    // A scan holds up this task for seconds, which would end the takeover.
    if (in_takeover()) return fail(r, "409 Conflict", "Hand back to the tablet first");
    int n = wifi_scan(names, 20);
    cJSON *a = cJSON_CreateArray();
    for (int i = 0; i < n; i++) cJSON_AddItemToArray(a, cJSON_CreateString(names[i]));
    return send_json(r, a);
}

static esp_err_t save_wifi(httpd_req_t *r)
{
    if (!same_site(r)) return fail(r, "403 Forbidden", "Open the treadmill's own page");
    if (in_takeover()) return fail(r, "409 Conflict", "Hand back to the tablet first");
    cJSON *j = read_json(r);
    if (!j) return fail(r, "400 Bad Request", "Bad request");
    esp_err_t res;
    const char *password = text(j, "password");
    if (strlen(text(j, "ssid")) == 0 || strlen(text(j, "ssid")) > 32 || strlen(password) > 63 ||
               (password[0] && strlen(password) < 8)) {
        res = fail(r, "400 Bad Request", "Check the network name and password");
    } else {
        res = httpd_resp_sendstr(r, "Saved");
        vTaskDelay(pdMS_TO_TICKS(300)); // let the reply out before the radio changes channel
        if (!wifi_save(text(j, "ssid"), password)) ESP_LOGE(TAG, "could not store the Wi-Fi network");
    }
    cJSON_Delete(j);
    return res;
}

static void ws_send(int fd, httpd_ws_type_t type, const char *data, size_t len)
{
    httpd_ws_frame_t f = {.type = type, .final = true, .payload = (uint8_t *)data, .len = len};
    if (httpd_ws_send_frame_async(s_server, fd, &f) != ESP_OK) httpd_sess_trigger_close(s_server, fd);
}

static void ws_send_json(int fd, cJSON *j)
{
    char *s = cJSON_PrintUnformatted(j);
    cJSON_Delete(j);
    if (s) ws_send(fd, HTTPD_WS_TYPE_TEXT, s, strlen(s));
    free(s);
}

static void owner_gone(void)
{
    bool app = ftms_in_control();
    s_owner = -1;
    if (app) return; // the app has taken over since
    if (!(s_keep_for_ble && ftms_connected())) treadmill_abandon("The controlling page was closed.");
}

static void on_close(httpd_handle_t h, int fd)
{
    if (fd == s_owner) owner_gone();
    close(fd);
}

static void restart_task(void *arg)
{
    vTaskDelay(pdMS_TO_TICKS(1500));
    esp_restart();
}

static void restart_soon(void) { xTaskCreate(restart_task, "restart", 2048, NULL, 5, NULL); }

// The page asks for this once a second while its debug box is open. Small pieces, so that a slow
// connection cannot hold up the page in control.
static void send_log(int fd, cJSON *request)
{
    static char text[1500]; // only used on the server task
    double after = cJSON_GetNumberValue(cJSON_GetObjectItem(request, "after"));
    uint32_t next = log_read(after >= 0 && after < UINT32_MAX ? after : 0, text, sizeof text);
    cJSON *j = cJSON_CreateObject();
    cJSON_AddStringToObject(j, "log", text);
    cJSON_AddNumberToObject(j, "next", next);
    cJSON_AddNumberToObject(j, "uptime_ms", esp_log_timestamp());
    ws_send_json(fd, j);
}

// Returns a message for the person, or NULL if it worked.
static const char *run_command(int fd, cJSON *j)
{
    const char *a = text(j, "action");
    double value = cJSON_GetNumberValue(cJSON_GetObjectItem(j, "value")); // NAN when missing
    tm_result_t r = TM_OK;
    if (!strcmp(a, "stop")) {
        r = treadmill_command(CMD_TAKE_SPEED, 0);
    } else if (!strcmp(a, "reset")) {
        r = treadmill_command(CMD_RESET, 0);
    } else if (!strcmp(a, "restart")) {
        if (!treadmill_begin_restart()) return "Stop the belt before restarting the device.";
        ESP_LOGI(TAG, "restart requested from the web page");
        restart_soon();
    } else if (!strcmp(a, "release")) {
        r = treadmill_command(CMD_RELEASE, 0);
        ftms_yield();
        s_owner = -1;
    } else if (!strcmp(a, "keep_for_ble")) {
        if (owns(fd)) s_keep_for_ble = value == 1;
    } else if (!strcmp(a, "take") || (!strcmp(a, "speed") && value >= 0 && value < 100) || (!strcmp(a, "incline") && value > -100 && value < 100)) {
        r = a[0] == 't' ? treadmill_command(CMD_TAKE, 0)
          : a[0] == 's' ? treadmill_command(CMD_TAKE_SPEED, lround(value * 10))
                        : treadmill_command(CMD_TAKE_INCLINE, lround(value * 2) + TM_INCLINE_FLAT);
        if (r == TM_OK) { // the latest page to press a button is the one in control
            s_owner = fd;
            ftms_yield();
            s_keep_for_ble = cJSON_IsTrue(cJSON_GetObjectItem(j, "keep_for_ble"));
        }
    } else {
        return "Unknown request.";
    }
    if (r == TM_OK) return NULL;
    if (r == TM_ERR_RANGE) return "That is outside the treadmill's range.";
    tm_snapshot_t t;
    treadmill_snapshot(&t);
    return t.blocker ? t.blocker : "Not ready. Try again in a moment.";
}

static esp_err_t live(httpd_req_t *r)
{
    if (r->method == HTTP_GET) return ESP_OK; // handshake
    int fd = httpd_req_to_sockfd(r);
    uint8_t buf[257];
    httpd_ws_frame_t f = {0};
    esp_err_t err = httpd_ws_recv_frame(r, &f, 0); // length only
    if (err != ESP_OK) return err;
    if (f.len >= sizeof buf) return ESP_FAIL;
    f.payload = buf;
    if (f.len && (err = httpd_ws_recv_frame(r, &f, f.len)) != ESP_OK) return err;
    buf[f.len] = 0;
    if (f.type == HTTPD_WS_TYPE_CLOSE) {
        if (fd == s_owner) owner_gone();
        ws_send(fd, HTTPD_WS_TYPE_CLOSE, NULL, 0);
        return ESP_OK;
    }
    if (owns(fd)) treadmill_command(CMD_RENEW, 0);
    if (f.type == HTTPD_WS_TYPE_PING) {
        ws_send(fd, HTTPD_WS_TYPE_PONG, (char *)buf, f.len);
    } else if (f.type == HTTPD_WS_TYPE_TEXT) {
        cJSON *j = cJSON_Parse((char *)buf);
        if (!strcmp(text(j, "action"), "log")) {
            send_log(fd, j);
            cJSON_Delete(j);
            return ESP_OK;
        }
        const char *problem = run_command(fd, j);
        ESP_LOGI(TAG, "page: %.80s -> %s", (char *)buf, problem ? problem : "ok");
        cJSON_Delete(j);
        j = cJSON_CreateObject();
        cJSON_AddStringToObject(j, "message", problem ? problem : "");
        ws_send_json(fd, j);
        ws_send_json(fd, status_json(fd));
    }
    return ESP_OK;
}

// Runs on the server task
static void push(void *arg)
{
    int fds[CONFIG_LWIP_MAX_SOCKETS];
    size_t n = sizeof fds / sizeof *fds;
    s_push_pending = false;
    if (!in_takeover() || ftms_in_control()) {
        s_owner = -1;
        s_keep_for_ble = false;
    }
    if (httpd_get_client_list(s_server, &n, fds) != ESP_OK) return;
    for (size_t i = 0; i < n; i++) {
        if (httpd_ws_get_fd_info(s_server, fds[i]) != HTTPD_WS_CLIENT_WEBSOCKET) continue;
        ws_send(fds[i], HTTPD_WS_TYPE_PING, NULL, 0); // the browser answers even when the page is in the background
        ws_send_json(fds[i], status_json(fds[i]));
    }
}

static void push_task(void *arg)
{
    while (true) {
        vTaskDelay(pdMS_TO_TICKS(500));
        if ((s_keep_for_ble || ftms_in_control()) && ftms_connected()) treadmill_command(CMD_RENEW, 0);
        if (s_push_pending) continue; // the server is busy, for example with an update
        s_push_pending = true;
        if (httpd_queue_work(s_server, push, NULL) != ESP_OK) s_push_pending = false;
    }
}

static esp_err_t update(httpd_req_t *r)
{
    static char buf[2048];
    if (!same_site(r)) return fail(r, "403 Forbidden", "Open the treadmill's own page");
    if (!treadmill_begin_update()) return fail(r, "409 Conflict", "The device is already restarting. Try again in a few seconds");

    const char *error = NULL;
    const esp_partition_t *part = esp_ota_get_next_update_partition(NULL);
    esp_ota_handle_t ota = 0;
    size_t left = r->content_len;
    int timeouts = 0;
    if (!part || !left || left > part->size) error = "The file is empty or too large";
    else if (esp_ota_begin(part, OTA_WITH_SEQUENTIAL_WRITES, &ota) != ESP_OK) error = "Could not start the update";
    while (!error && left) {
        int n = httpd_req_recv(r, buf, left < sizeof buf ? left : sizeof buf);
        if (n == HTTPD_SOCK_ERR_TIMEOUT && ++timeouts < 5) continue;
        if (n <= 0) error = "The upload was interrupted";
        else if (esp_ota_write(ota, buf, n) != ESP_OK) error = "Not a firmware file for this board";
        else {
            left -= n;
            timeouts = 0;
        }
    }
    if (error) {
        if (ota) esp_ota_abort(ota);
    } else {
        esp_app_desc_t desc;
        // esp_ota_end checks the image hash and that it was built for this chip.
        if (esp_ota_end(ota) != ESP_OK) error = "Damaged file, or built for a different chip";
        else if (esp_ota_get_partition_description(part, &desc) != ESP_OK ||
                 strcmp(desc.project_name, esp_app_get_description()->project_name))
            error = "This is not treadmill firmware";
        else if (esp_ota_set_boot_partition(part) != ESP_OK) error = "Could not activate the update";
    }
    if (error) {
        treadmill_end_update();
        ESP_LOGE(TAG, "update failed: %s", error);
        httpd_resp_set_hdr(r, "Connection", "close");
        fail(r, "400 Bad Request", error);
        return ESP_FAIL; // close the socket: part of the file may still be arriving
    }
    ESP_LOGI(TAG, "update installed, restarting");
    httpd_resp_sendstr(r, "Installed. Restarting.");
    restart_soon();
    return ESP_OK;
}

void web_start(void)
{
    httpd_config_t cfg = HTTPD_DEFAULT_CONFIG();
    cfg.stack_size = 8192;
    cfg.close_fn = on_close;
    cfg.send_wait_timeout = 1; // a vanished page must not hold up the one in control
    cfg.lru_purge_enable = true;
    ESP_ERROR_CHECK(httpd_start(&s_server, &cfg));
    const httpd_uri_t routes[] = {
        {.uri = "/", .method = HTTP_GET, .handler = page},
        {.uri = "/api/status", .method = HTTP_GET, .handler = status},
        {.uri = "/api/networks", .method = HTTP_GET, .handler = networks},
        {.uri = "/api/wifi", .method = HTTP_POST, .handler = save_wifi},
        {.uri = "/api/live", .method = HTTP_GET, .handler = live, .is_websocket = true, .handle_ws_control_frames = true,
         .ws_pre_handshake_cb = before_live},
        {.uri = "/api/update", .method = HTTP_POST, .handler = update},
    };
    for (size_t i = 0; i < sizeof routes / sizeof *routes; i++) ESP_ERROR_CHECK(httpd_register_uri_handler(s_server, &routes[i]));
    httpd_register_err_handler(s_server, HTTPD_404_NOT_FOUND, not_found);
    xTaskCreate(push_task, "web_push", 2560, NULL, 5, NULL);
}
