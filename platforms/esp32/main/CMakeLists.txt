idf_component_register(SRCS "main.c" "crypto.c" "link.c" "engine.c" "apota.c" "oepl1.c"
                       INCLUDE_DIRS "."
                       PRIV_REQUIRES ieee802154 esp_driver_usb_serial_jtag esp_driver_uart esp_timer nvs_flash mbedtls
                                     esp_hw_support app_update esp_partition bootloader_support)
