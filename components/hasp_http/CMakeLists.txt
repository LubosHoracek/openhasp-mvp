idf_component_register(
    SRCS "src/hasp_http.cpp"
    INCLUDE_DIRS "include"
    EMBED_FILES "webui/index.html"
    REQUIRES hasp_service
             hasp_wifi
             esp_http_server
             mbedtls
             nvs_flash
    PRIV_REQUIRES
            bblanchon__arduinojson
            esp_hw_support
            esp_timer
            hasp_fs
)