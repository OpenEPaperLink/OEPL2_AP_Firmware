set(core ../../../core)
idf_component_register(SRCS "main.c" "hal_esp32.c" "ota_esp32.c"
                            "${core}/engine.c" "${core}/link.c" "${core}/ota.c" "${core}/oepl1.c" "${core}/crypto.c"
                            "${core}/claimcrypto.c" "${core}/scan.c"
                       INCLUDE_DIRS "." "${core}"
                       PRIV_REQUIRES ieee802154 esp_driver_usb_serial_jtag esp_driver_uart esp_timer nvs_flash mbedtls
                                     esp_hw_support app_update esp_partition bootloader_support)
