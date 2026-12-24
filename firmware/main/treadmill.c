#include "app.h"
#include <string.h>
#include "driver/gpio.h"
#include "driver/uart.h"
#include "esp_attr.h"
#include "esp_check.h"
#include "esp_log.h"
#include "esp_rom_gpio.h"
#include "esp_rom_sys.h"
#include "esp_system.h"
#include "esp_task_wdt.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "soc/gpio_sig_map.h"
#include "soc/uart_periph.h"

#if CONFIG_IDF_TARGET_ESP32C5
#define UART_TABLET UART_NUM_0
#define UART_CONTROLLER UART_NUM_1
#define THROUGH_WHITE SIG_IN_FUNC97_IDX // GPIO matrix signals that join an input pin to an output pin
#define THROUGH_GREEN SIG_IN_FUNC98_IDX
#else
#define UART_TABLET UART_NUM_1
#define UART_CONTROLLER UART_NUM_2
#define THROUGH_WHITE SIG_IN_FUNC224_IDX
#define THROUGH_GREEN SIG_IN_FUNC225_IDX
#endif

#if CONFIG_TM_INLINE
#define INLINE true
#define PIN_TABLET_TX CONFIG_TM_PIN_TABLET_TX
#define PIN_CONTROLLER_TX CONFIG_TM_PIN_CONTROLLER_TX
#else
#define INLINE false
#define PIN_TABLET_TX UART_PIN_NO_CHANGE
#define PIN_CONTROLLER_TX UART_PIN_NO_CHANGE
#endif

typedef struct {
    const char *name; // wire color, used as the source label in the debug stream
    uart_port_t port;
    uart_port_t onward; // where this wire's bytes go in passthrough
    QueueHandle_t events;
    tm_parser_t parser;
    void (*on_frame)(tm_control_t *, const uint8_t *, int64_t);
    int in, out, through; // this wire's input pin, output pin, and the matrix signal that can join them
    bool direct;          // joined: bytes go straight through and the software only listens
    int64_t last_rx_us;
} wire_t;

static SemaphoreHandle_t s_lock;
static tm_control_t s_control;
static tm_session_t s_session;
static bool s_updating;
static tm_parser_t s_hello; // finds a restarting tablet's hello on the white wire
#define HELD 0x48454C44
static RTC_NOINIT_ATTR uint32_t s_held; // survives a crash: HELD while we keep the belt stopped
static wire_t s_white = {.name = "white", .port = UART_TABLET, .onward = UART_CONTROLLER, .on_frame = tm_control_on_tablet,
                         .in = CONFIG_TM_PIN_TABLET_RX, .out = PIN_CONTROLLER_TX, .through = THROUGH_WHITE};
static wire_t s_green = {.name = "green", .port = UART_CONTROLLER, .onward = UART_TABLET, .on_frame = tm_control_on_controller,
                         .in = CONFIG_TM_PIN_CONTROLLER_RX, .out = PIN_TABLET_TX, .through = THROUGH_GREEN};

static int64_t now_ms(void) { return esp_timer_get_time() / 1000; }

#if CONFIG_TM_INLINE
// Between frames: any byte would pull the line low within 200 us.
static bool line_idle(int pin)
{
    for (int i = 0; i < 40; i++) {
        if (!gpio_get_level(pin)) return false;
        esp_rom_delay_us(5);
    }
    return true;
}

// Joins a wire straight through, or puts our UART back on it. Only between frames, so that none is cut in two.
static void route(wire_t *w, bool direct)
{
    if (direct == w->direct) return;
    if (direct) {
        // Everything received so far must have been passed on by now. If not, rx_task does it and we try again.
        if (esp_timer_get_time() - w->last_rx_us < 3000 || uart_wait_tx_done(w->onward, 0) != ESP_OK || !line_idle(w->in))
            return;
        esp_rom_gpio_connect_in_signal(w->in, w->through, false);
        esp_rom_gpio_connect_out_signal(w->out, w->through, false, false);
    } else {
        for (int64_t start = esp_timer_get_time(); !line_idle(w->in) && esp_timer_get_time() - start < 4000;) {}
        esp_rom_gpio_connect_out_signal(w->out, UART_PERIPH_SIGNAL(w->onward, SOC_UART_TX_PIN_IDX), false, false);
    }
    w->direct = direct;
}
#endif

static void rx_task(void *arg)
{
    wire_t *w = arg;
    uart_event_t ev;
    uint8_t buf[64];
    ESP_ERROR_CHECK(esp_task_wdt_add(NULL)); // forwarding must never hang
    while (true) {
        esp_task_wdt_reset();
        if (xQueueReceive(w->events, &ev, pdMS_TO_TICKS(500)) != pdTRUE) continue;
        int64_t t = esp_timer_get_time();
        if (ev.type == UART_FRAME_ERR || ev.type == UART_PARITY_ERR || ev.type == UART_BREAK) {
            debug_tcp_push(w->name, t, NULL, 0, ev.type == UART_BREAK ? 16 : ev.type == UART_FRAME_ERR ? 8 : 4);
        } else if (ev.type == UART_FIFO_OVF || ev.type == UART_BUFFER_FULL) {
            uart_flush_input(w->port);
            xQueueReset(w->events);
            debug_tcp_push(w->name, t, NULL, 0, 2);
        } else if (ev.type == UART_DATA) {
            int n;
            while ((n = uart_read_bytes(w->port, buf, sizeof buf, 0)) > 0) {
                debug_tcp_push(w->name, t, buf, n, 0);
                xSemaphoreTake(s_lock, portMAX_DELAY);
                bool frame = false;
                w->last_rx_us = esp_timer_get_time();
                for (int i = 0; i < n; i++) {
                    if (w == &s_white && tm_parser_push(&s_hello, buf[i]))
                        tm_control_on_hello(&s_control, s_hello.buf, now_ms());
                    if (tm_parser_push(&w->parser, buf[i])) {
                        frame = true;
                        w->on_frame(&s_control, w->parser.buf, now_ms());
                    }
                }
                // Decided after parsing, so the frame that ends a mode is already handled by the new one.
                bool replace = w == &s_white ? tm_control_driving(&s_control) : tm_control_masking(&s_control);
                bool mute = w == &s_green && tm_control_muted(&s_control, now_ms());
                uint8_t status[TM_STS_LEN];
                if (replace && w == &s_green) tm_control_build_status(&s_control, status);
                bool direct = w->direct;
                xSemaphoreGive(s_lock);
#if CONFIG_TM_INLINE
                if (mute || direct) continue;
                if (!replace) uart_write_bytes(w->onward, buf, n);
                else if (frame && w == &s_green) uart_write_bytes(w->onward, status, sizeof status);
#endif
            }
        }
    }
}

static void control_task(void *arg)
{
    ESP_ERROR_CHECK(esp_task_wdt_add(NULL));
    TickType_t wake = xTaskGetTickCount();
    int64_t last = now_ms(), sent = 0;
    uint8_t previous[TM_CMD_LEN] = {0};
    static const char *const MODES[] = {"tablet in charge", "we are in control, belt stopped",
                                        "we are in control, belt on", "handed back, belt held at 0"};
    tm_mode_t logged = TM_PASSTHROUGH;
    uint32_t presses = 0;
    while (true) {
        vTaskDelayUntil(&wake, pdMS_TO_TICKS(20));
        esp_task_wdt_reset();
        int64_t now = now_ms();
        uint8_t cmd[TM_CMD_LEN];
        xSemaphoreTake(s_lock, portMAX_DELAY);
        tm_control_tick(&s_control, now);
        tm_session_add(&s_session, tm_control_speed(&s_control, now), s_control.status.incline, now - last);
        bool driving = tm_control_driving(&s_control);
#if CONFIG_TM_INLINE
        route(&s_white, tm_control_direct_white(&s_control));
        route(&s_green, tm_control_direct_green(&s_control, now));
#endif
        s_held = s_control.mode == TM_HOLD || s_control.mode == TM_RELEASING ? HELD : 0;
        tm_build_cmd(cmd, &s_control.target);
        tm_mode_t mode = s_control.mode;
        const char *reason = s_control.reason;
        uint32_t pressed = s_control.presses;
        uint16_t button = s_control.last_press;
        xSemaphoreGive(s_lock);
        last = now;
        // Every 100 ms like the tablet, but a change (above all a stop) goes out at once.
        if (driving && (now - sent >= 100 || memcmp(cmd, previous, sizeof cmd))) {
            sent = now;
            memcpy(previous, cmd, sizeof cmd);
            uart_write_bytes(UART_CONTROLLER, cmd, sizeof cmd);
        }
        if (pressed != presses) {
            ESP_LOGI("console", "button %u", button);
            presses = pressed;
        }
        if (mode != logged) { // after sending: logging takes a few milliseconds
            ESP_LOGI("control", "%s. %s", MODES[mode], reason);
            logged = mode;
        }
    }
}

static void wire_init(wire_t *w, int tx, int rx, uint8_t head, uint8_t len)
{
    const uart_config_t cfg = {.baud_rate = 115200, .data_bits = UART_DATA_8_BITS, .parity = UART_PARITY_DISABLE,
                               .stop_bits = UART_STOP_BITS_1, .flow_ctrl = UART_HW_FLOWCTRL_DISABLE,
                               .source_clk = UART_SCLK_DEFAULT};
    tm_parser_init(&w->parser, head, len);
    ESP_ERROR_CHECK(uart_driver_install(w->port, 1024, 0, 32, &w->events, 0));
    ESP_ERROR_CHECK(uart_param_config(w->port, &cfg));
    ESP_ERROR_CHECK(uart_set_pin(w->port, tx, rx, UART_PIN_NO_CHANGE, UART_PIN_NO_CHANGE));
    ESP_ERROR_CHECK(uart_set_rx_timeout(w->port, 3)); // deliver data after 3 idle characters
}

void treadmill_start(void)
{
    s_lock = xSemaphoreCreateMutex();
    esp_reset_reason_t why = esp_reset_reason();
    bool crashed = why != ESP_RST_POWERON && why != ESP_RST_EXT && why != ESP_RST_SW;
    tm_control_init(&s_control, INLINE, crashed, why != ESP_RST_POWERON && s_held == HELD, now_ms());
    tm_parser_init(&s_hello, TM_HELLO_HEAD, TM_HELLO_LEN);
    wire_init(&s_white, PIN_TABLET_TX, CONFIG_TM_PIN_TABLET_RX, TM_CMD_HEAD, TM_CMD_LEN);
    wire_init(&s_green, PIN_CONTROLLER_TX, CONFIG_TM_PIN_CONTROLLER_RX, TM_STS_HEAD, TM_STS_LEN);
    xTaskCreate(rx_task, "rx_white", 3072, &s_white, 15, NULL);
    xTaskCreate(rx_task, "rx_green", 3072, &s_green, 15, NULL);
    xTaskCreate(control_task, "control", 4096, NULL, 16, NULL);
}

void treadmill_snapshot(tm_snapshot_t *o)
{
    xSemaphoreTake(s_lock, portMAX_DELAY);
    int64_t now = now_ms();
    const tm_control_t *c = &s_control;
    bool driving = tm_control_driving(c);
    *o = (tm_snapshot_t){
        .mode = c->mode,
        .tablet_link = tm_control_tablet_link(c, now),
        .controller_link = tm_control_controller_link(c, now),
        .key_in = c->status.key_in,
        .need_zero = c->need_zero,
        .direct = s_white.direct && s_green.direct,
        .incline_moving = c->status.incline_moving,
        .speed = tm_control_speed(c, now),
        .incline = c->controller_seen ? c->status.incline : TM_INCLINE_FLAT,
        .target_incline = driving ? c->target.incline : c->tablet_seen ? c->tablet.incline : TM_INCLINE_FLAT,
        .fan = driving ? c->target.fan : c->tablet.fan,
        .tablet_speed = tm_control_tablet_link(c, now) ? c->tablet.speed : 0,
        .tablet_incline = c->tablet_seen ? c->tablet.incline : TM_INCLINE_FLAT,
        .reason = c->reason,
        .blocker = s_updating ? "The device is updating or restarting." : tm_control_blocker(c, now),
        .session = s_session,
        .tablet_frames = s_white.parser.good,
        .tablet_dropped = s_white.parser.dropped,
        .controller_frames = s_green.parser.good,
        .controller_dropped = s_green.parser.dropped,
    };
    xSemaphoreGive(s_lock);
}

tm_result_t treadmill_command(tm_cmd_t cmd, int value)
{
    tm_result_t r = TM_OK;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    int64_t now = now_ms();
    switch (cmd) {
    case CMD_TAKE: r = s_updating ? TM_ERR_NOT_READY : tm_control_take(&s_control, now); break;
    case CMD_TAKE_SPEED:
        r = s_updating && value ? TM_ERR_NOT_READY : tm_control_take_speed(&s_control, value, now); break;
    case CMD_TAKE_INCLINE:
        r = s_updating ? TM_ERR_NOT_READY : tm_control_take_incline(&s_control, value, now); break;
    case CMD_RENEW: tm_control_renew(&s_control, now); break;
    case CMD_RELEASE: tm_control_release(&s_control, "Control was returned to the tablet."); break;
    case CMD_APP_SPEED:
        r = s_updating && value ? TM_ERR_NOT_READY : tm_control_app_speed(&s_control, value, now); break;
    case CMD_APP_INCLINE:
        r = s_updating ? TM_ERR_NOT_READY : tm_control_app_incline(&s_control, value, now); break;
    case CMD_APP_START: r = s_updating ? TM_ERR_NOT_READY : tm_control_app_start(&s_control, now); break;
    case CMD_APP_STOP: tm_control_app_stop(&s_control, now); break;
    case CMD_RESET: memset(&s_session, 0, sizeof s_session); break;
    }
    xSemaphoreGive(s_lock);
    return r;
}

void treadmill_abandon(const char *reason)
{
    xSemaphoreTake(s_lock, portMAX_DELAY);
    tm_control_abandon(&s_control, reason);
    xSemaphoreGive(s_lock);
}

bool treadmill_begin_update(void)
{
    xSemaphoreTake(s_lock, portMAX_DELAY);
    // Never refused because of what the treadmill is doing: an update may be the way out of a bad state.
    bool ok = !s_updating;
    if (ok) {
        s_updating = s_control.no_start = true;
        tm_control_stop(&s_control, "The firmware is being updated."); // only if we are the ones driving
    }
    xSemaphoreGive(s_lock);
    return ok;
}

bool treadmill_begin_restart(void)
{
    xSemaphoreTake(s_lock, portMAX_DELAY);
    // Holding the belt at 0 is fine: s_held carries that across the restart.
    bool ok = !s_updating && s_control.mode != TM_RUNNING && tm_control_speed(&s_control, now_ms()) == 0;
    if (ok) s_updating = s_control.no_start = true;
    xSemaphoreGive(s_lock);
    return ok;
}

void treadmill_end_update(void)
{
    xSemaphoreTake(s_lock, portMAX_DELAY);
    s_updating = s_control.no_start = false;
    xSemaphoreGive(s_lock);
}
