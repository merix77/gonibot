file(READ "${CMAKE_CURRENT_LIST_DIR}/../VERSION" GONIBOT_VERSION_RAW)
string(STRIP "${GONIBOT_VERSION_RAW}" GONIBOT_VERSION)

idf_component_register(
    SRCS
        "main.c"
        "ui.c"
        "power.c"
        "wifi_mgr.c"
        "web_server.c"
        "ota_github.c"
        "deskclock.c"
        "analog_clock.c"
        "clock_render.c"
        "clock_hud.c"
        "timesync.c"
        "weather.c"
        "status_client.c"
        "screen_rot.c"
        "qmi8658.c"
        "autorot.c"
        "sd_store.c"
        "csi_motion.c"
        "brief_player.c"
        "sleep_rec.c"
        "ntfy_rx.c"
        "away_alert.c"
        "fonts/gonibot_font_clock184.c"
        "fonts/gonibot_font_date24.c"
        "fonts/gonibot_font_weather22.c"
        "fonts/gonibot_font_hint16.c"
        "fonts/gonibot_font_alert22.c"
        "fonts/gonibot_font_date29.c"
        "fonts/gonibot_font_temp26.c"
        "fonts/gonibot_font_bat12.c"
    INCLUDE_DIRS "."
    EMBED_FILES "web/index.html" "web/index.html.gz"
    REQUIRES
        nvs_flash
        esp_wifi
        esp_event
        esp_netif
        esp_http_server
        esp_http_client
        esp_https_ota
        app_update
        json
        mbedtls
        lwip
        esp_timer
        esp_driver_i2c
        esp_driver_gpio
        esp_lcd
        esp_mm
        spiffs
        fatfs
        mdns
)

target_compile_definitions(${COMPONENT_LIB} PRIVATE FW_VERSION="${GONIBOT_VERSION}")
message(STATUS "고니봇 펌웨어 버전: ${GONIBOT_VERSION}")
