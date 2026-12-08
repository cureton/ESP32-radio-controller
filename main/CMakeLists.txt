idf_component_register(
    SRCS "main.c" "link.c" "display.c" "keys.c" "control.c" "cmd.c" "net.c" "oled.c"
    INCLUDE_DIRS "."
    PRIV_REQUIRES esp_driver_uart esp_driver_gpio esp_driver_i2c esp_lcd esp_wifi esp_netif
                  esp_event esp_timer nvs_flash lwip)
