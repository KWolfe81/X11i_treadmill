#include "app.h"
#include "build_time.h"
#include "esp_log.h"
#include "esp_ota_ops.h"
#include "esp_system.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "nvs_flash.h"

void app_main(void)
{
    log_init();
    // Reset reasons: 1 power on, 3 restart or update, 4 crash, 5 to 7 watchdog, 9 brownout
    ESP_LOGI("main", "started, built %s, reset reason %d", BUILD_TIME, esp_reset_reason());
    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        err = nvs_flash_init();
    }
    ESP_ERROR_CHECK(err);

    debug_tcp_init();
    treadmill_start(); // before the network, so telemetry works even if Wi-Fi does not
    wifi_start();
    debug_tcp_listen();
    web_start();
    ftms_start();

    // A new image that crashes before this point is rolled back by the bootloader.
    vTaskDelay(pdMS_TO_TICKS(20000));
    esp_ota_mark_app_valid_cancel_rollback();
    ESP_LOGI("main", "up, free heap %lu", (unsigned long)esp_get_free_heap_size());
}
