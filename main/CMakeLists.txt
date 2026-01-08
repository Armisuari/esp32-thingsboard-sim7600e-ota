# Main component CMakeLists.txt
idf_component_register(
    SRCS 
        "main.c"
    INCLUDE_DIRS 
        "."
    REQUIRES
        esp32-sim7600e
        nvs_flash
        esp_event
        app_update
        esp_http_client
        esp_https_ota
        json
        mqtt
)
