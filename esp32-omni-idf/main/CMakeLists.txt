idf_component_register(
    SRCS "main.cpp"
    INCLUDE_DIRS "."
    REQUIRES
        driver
        esp_adc
        esp_wifi
        esp_coex
        esp_event
        esp_netif
        esp_http_server
        esp_http_client
        esp-tls
        mbedtls
        nvs_flash
        app_update
        json
        bt
        esp_hid
        esp_timer
        spiffs
        spi_flash
        esp_partition
        lwip
        espressif__esp-sr
        espressif__led_strip
        espressif__mdns
)

idf_component_get_property(espsr_dir espressif__esp-sr COMPONENT_DIR)
if(espsr_dir AND EXISTS "${espsr_dir}/esp-tts/esp_tts_chinese/esp_tts_voice_data_xiaole.dat")
    esptool_py_flash_to_partition(flash "voice_data" "${espsr_dir}/esp-tts/esp_tts_chinese/esp_tts_voice_data_xiaole.dat")
endif()
