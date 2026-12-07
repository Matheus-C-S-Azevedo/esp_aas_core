idf_component_register(SRCS "main.c"
                       INCLUDE_DIRS "."
                       REQUIRES esp_aas_core esp_wifi esp_netif esp_event nvs_flash esp_driver_gpio esp_app_format esp_timer led_strip
                       EMBED_TXTFILES "sinaleiro_aas.json")
