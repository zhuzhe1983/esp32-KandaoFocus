set(board_sources "")
if(CONFIG_KANDAO_BOARD_STAMP_S3BAT)
    list(APPEND board_sources "stamp_s3bat.c")
endif()
idf_component_register(SRCS "app_main.c" "firmware_identity.c" "camera.c" "camera_preferences.c" "network.c" "web.c" "onvif.c" "discovery.c" "rtsp.c" "rtp.c" "ota.c" "device.c" ${board_sources}
 INCLUDE_DIRS "." REQUIRES esp_http_server esp_wifi esp_netif nvs_flash esp_timer cjson usb_host_uvc usb esp_driver_gpio esp_hw_support mbedtls bootloader_support esp_driver_i2c app_update
 EMBED_TXTFILES "${CMAKE_CURRENT_SOURCE_DIR}/../web/index.html" "${CMAKE_CURRENT_SOURCE_DIR}/../web/onvif_client.js" "${CMAKE_CURRENT_SOURCE_DIR}/../web/focus_preview.js"
 EMBED_FILES "${CMAKE_CURRENT_SOURCE_DIR}/../web/onvif_client.wasm")
