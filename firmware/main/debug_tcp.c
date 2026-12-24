// Read-only stream of both wires, one JSON object per line: {"t":12.345678,"src":"white","hex":"7113..."}
// Record it with: python sniff.py capture tcp:treadmill.local
#include "app.h"
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "lwip/sockets.h"

typedef struct {
    int64_t t;
    const char *src;
    uint8_t err, len, data[64];
} chunk_t;

static QueueHandle_t s_queue;
static volatile bool s_client;
static volatile uint32_t s_lost;

void debug_tcp_push(const char *src, int64_t t, const uint8_t *data, size_t len, int err)
{
    if (!s_client) return;
    chunk_t c = {.t = t, .src = src, .err = err, .len = len};
    if (len) memcpy(c.data, data, len);
    if (xQueueSend(s_queue, &c, 0) != pdTRUE) s_lost = s_lost + 1; // never delay the treadmill side
}

static bool send_all(int fd, const char *p, size_t n)
{
    while (n) {
        int k = send(fd, p, n, 0);
        if (k <= 0) return false;
        p += k;
        n -= k;
    }
    return true;
}

static void serve(int fd)
{
    char line[256], scratch[16];
    uint32_t lost = s_lost;
    while (true) {
        chunk_t c;
        if (xQueueReceive(s_queue, &c, pdMS_TO_TICKS(500)) == pdTRUE) {
            int n = snprintf(line, sizeof line, "{\"t\":%lld.%06lld,\"src\":\"%s\",\"hex\":\"",
                             (long long)(c.t / 1000000), (long long)(c.t % 1000000), c.src);
            for (int i = 0; i < c.len; i++) n += snprintf(line + n, sizeof line - n, "%02x", c.data[i]);
            n += snprintf(line + n, sizeof line - n, "\"");
            if (c.err) n += snprintf(line + n, sizeof line - n, ",\"err\":%d", c.err);
            n += snprintf(line + n, sizeof line - n, "}\n");
            if (!send_all(fd, line, n)) return;
        }
        uint32_t total = s_lost;
        if (total != lost) {
            int n = snprintf(line, sizeof line, "{\"lost_chunks\":%lu}\n", (unsigned long)(total - lost));
            lost = total;
            if (!send_all(fd, line, n)) return;
        }
        int k = recv(fd, scratch, sizeof scratch, MSG_DONTWAIT); // input is ignored; this detects a close
        if (k == 0 || (k < 0 && errno != EAGAIN && errno != EWOULDBLOCK)) return;
    }
}

static void debug_task(void *arg)
{
    struct sockaddr_in addr = {.sin_family = AF_INET, .sin_port = htons(CONFIG_TM_DEBUG_PORT),
                               .sin_addr.s_addr = htonl(INADDR_ANY)};
    int one = 1, srv = socket(AF_INET, SOCK_STREAM, 0);
    if (srv < 0 || bind(srv, (struct sockaddr *)&addr, sizeof addr) || listen(srv, 1)) {
        ESP_LOGE("debug_tcp", "cannot listen on port %d", CONFIG_TM_DEBUG_PORT);
        vTaskDelete(NULL);
        return;
    }
    while (true) {
        int fd = accept(srv, NULL, NULL);
        if (fd < 0) {
            vTaskDelay(pdMS_TO_TICKS(1000));
            continue;
        }
        struct timeval tv = {.tv_sec = 5};
        setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);
        setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one);
        xQueueReset(s_queue);
        s_client = true;
        serve(fd);
        s_client = false;
        close(fd);
    }
}

void debug_tcp_init(void)
{
    s_queue = xQueueCreate(64, sizeof(chunk_t));
}

void debug_tcp_listen(void)
{
    xTaskCreate(debug_task, "debug_tcp", 4096, NULL, 4, NULL);
}
