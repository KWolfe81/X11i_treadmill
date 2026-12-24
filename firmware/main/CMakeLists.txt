idf_component_register(
    SRCS main.c log.c tm_core.c treadmill.c debug_tcp.c wifi.c web.c ftms.c
    INCLUDE_DIRS .
    PRIV_REQUIRES esp_driver_uart esp_driver_gpio esp_timer nvs_flash esp_wifi esp_netif
                  esp_event esp_http_server app_update json bt lwip esp_app_format
    EMBED_TXTFILES index.html)

# Regenerated on every build: ESP-IDF's own build date goes stale on incremental builds.
set(stamp ${CMAKE_CURRENT_BINARY_DIR}/build_time.h)
add_custom_target(build_time BYPRODUCTS ${stamp}
    COMMAND ${CMAKE_COMMAND} -DOUT=${stamp} -P ${CMAKE_CURRENT_SOURCE_DIR}/build_time.cmake)
add_dependencies(${COMPONENT_LIB} build_time)
target_include_directories(${COMPONENT_LIB} PRIVATE ${CMAKE_CURRENT_BINARY_DIR})
