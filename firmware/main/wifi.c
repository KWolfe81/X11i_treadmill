// Joins the saved network. With none saved, or after a minute without a connection, it also
// opens the Treadmill-XXXX setup network, whose DNS sends phones to the setup page.
#include "app.h"
#include <stdio.h>
#include <string.h>
#include "esp_event.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "esp_netif.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "lwip/sockets.h"
#include "mdns.h"

static const char *TAG = "wifi";
static esp_netif_t *s_sta;
static volatile bool s_connected, s_setup, s_scanning;

static void on_event(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) {
        s_connected = false;
    } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        s_connected = true;
        ESP_LOGI(TAG, "connected, " IPSTR, IP2STR(&((ip_event_got_ip_t *)data)->ip_info.ip));
    }
}

static bool have_network(void)
{
    wifi_config_t c;
    return esp_wifi_get_config(WIFI_IF_STA, &c) == ESP_OK && c.sta.ssid[0];
}

static void set_setup_network(bool on)
{
    if (on == s_setup || esp_wifi_set_mode(on ? WIFI_MODE_APSTA : WIFI_MODE_STA) != ESP_OK) return;
    s_setup = on;
    if (!on) return;
    uint8_t mac[6];
    esp_read_mac(mac, ESP_MAC_WIFI_SOFTAP);
    wifi_config_t ap = {.ap = {.max_connection = 4, .authmode = WIFI_AUTH_WPA2_PSK}};
    ap.ap.ssid_len = snprintf((char *)ap.ap.ssid, sizeof ap.ap.ssid, "Treadmill-%02X%02X", mac[4], mac[5]);
    strlcpy((char *)ap.ap.password, CONFIG_TM_SETUP_AP_PASSWORD, sizeof ap.ap.password);
    ESP_ERROR_CHECK_WITHOUT_ABORT(esp_wifi_set_config(WIFI_IF_AP, &ap));
    ESP_LOGI(TAG, "setup network %s is up: http://192.168.4.1", ap.ap.ssid);
}

static void wifi_task(void *arg)
{
    int offline = 0, online = 0;
    while (true) {
        if (s_connected) {
            offline = 0;
            if (++online == 15) set_setup_network(false); // leave time to read the result on the phone
        } else {
            online = 0;
            bool have = have_network();
            if (!have || offline >= 60) set_setup_network(true);
            // Connecting hops channels and disturbs the setup network, so retry less often while it is up.
            if (have && !s_scanning && offline % (s_setup ? 30 : 10) == 0) esp_wifi_connect();
            offline++;
        }
        vTaskDelay(pdMS_TO_TICKS(1000));
    }
}

// Answers every lookup with our address so phones open the setup page by themselves.
static void dns_task(void *arg)
{
    struct sockaddr_in addr = {.sin_family = AF_INET, .sin_port = htons(53), .sin_addr.s_addr = htonl(INADDR_ANY)};
    int fd = socket(AF_INET, SOCK_DGRAM, 0);
    if (fd < 0 || bind(fd, (struct sockaddr *)&addr, sizeof addr)) {
        vTaskDelete(NULL);
        return;
    }
    uint8_t p[300];
    while (true) {
        struct sockaddr_in from;
        socklen_t from_len = sizeof from;
        int n = recvfrom(fd, p, 256, 0, (struct sockaddr *)&from, &from_len);
        if (n < 0) vTaskDelay(pdMS_TO_TICKS(100));
        if (n < 17 || !s_setup || (p[2] & 0x80)) continue;
        int q = 12;
        while (q < n && p[q]) q += p[q] + 1;
        q += 5; // end of name, type, class
        if (q > n) continue;
        bool is_a = p[q - 4] == 0 && p[q - 3] == 1;
        p[2] = 0x81;
        p[3] = 0x80;
        memcpy(p + 4, (uint8_t[]){0, 1, 0, is_a, 0, 0, 0, 0}, 8);
        if (is_a) {
            memcpy(p + q, (uint8_t[]){0xC0, 12, 0, 1, 0, 1, 0, 0, 0, 10, 0, 4, 192, 168, 4, 1}, 16);
            q += 16;
        }
        sendto(fd, p, q, 0, (struct sockaddr *)&from, from_len);
    }
}

void wifi_start(void)
{
    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    s_sta = esp_netif_create_default_wifi_sta();
    esp_netif_create_default_wifi_ap();
    esp_netif_set_hostname(s_sta, "treadmill");
    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&cfg));
    ESP_ERROR_CHECK(esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, on_event, NULL));
    ESP_ERROR_CHECK(esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, on_event, NULL));
    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
    ESP_ERROR_CHECK(esp_wifi_start());

    if (mdns_init() == ESP_OK) {
        mdns_hostname_set("treadmill");
        mdns_service_add("Treadmill", "_http", "_tcp", 80, NULL, 0);
    }
    xTaskCreate(wifi_task, "wifi", 4096, NULL, 5, NULL);
    xTaskCreate(dns_task, "dns", 3072, NULL, 4, NULL);
}

bool wifi_setup_active(void) { return s_setup; }

bool wifi_save(const char *ssid, const char *password)
{
    size_t sl = strlen(ssid), pl = strlen(password);
    if (!sl || sl > 32 || pl > 63 || (pl && pl < 8)) return false;
    wifi_config_t c = {0};
    memcpy(c.sta.ssid, ssid, sl);
    memcpy(c.sta.password, password, pl);
    esp_wifi_disconnect();
    if (esp_wifi_set_config(WIFI_IF_STA, &c) != ESP_OK) return false; // the driver stores it in flash
    esp_wifi_connect();
    return true;
}

int wifi_scan(char names[][33], int max)
{
    int count = 0;
    s_scanning = true;
    if (!s_connected) esp_wifi_disconnect(); // a scan is refused while a connection attempt is running
    if (esp_wifi_scan_start(NULL, true) == ESP_OK) {
        wifi_ap_record_t r;
        while (count < max && esp_wifi_scan_get_ap_record(&r) == ESP_OK) { // strongest first
            bool skip = !r.ssid[0];
            for (int i = 0; i < count && !skip; i++) skip = !strcmp(names[i], (char *)r.ssid);
            if (!skip) strlcpy(names[count++], (char *)r.ssid, 33);
        }
        esp_wifi_clear_ap_list();
    }
    s_scanning = false;
    return count;
}

void wifi_describe(char ssid[33], char ip[16])
{
    wifi_ap_record_t r;
    esp_netif_ip_info_t info;
    ssid[0] = ip[0] = 0;
    if (!s_connected) return;
    if (esp_wifi_sta_get_ap_info(&r) == ESP_OK) strlcpy(ssid, (char *)r.ssid, 33);
    if (esp_netif_get_ip_info(s_sta, &info) == ESP_OK) snprintf(ip, 16, IPSTR, IP2STR(&info.ip));
}
