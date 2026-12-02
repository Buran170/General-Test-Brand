idf_component_register(SRCS "ui_analysis.c" "main.c"
                            "thrust_data.c"
                            "ui_thrust.c"
                            "ui_settings.c"
                            "ui_pins.c"
                            "ui_analysis.c"
                            "ui_selftest.c"
                            "cpu_monitor.c"
                            "hw_probe.c"
                            "net_link.c"
                            "wifi_mgr.c"
                            "recorder.c"
                            "sd_storage.c"
                       INCLUDE_DIRS "."
                       PRIV_REQUIRES esp_driver_uart
                                     esp_driver_sdmmc
                                     fatfs
                                     esp_timer
                                     esp_wifi
                                     esp_netif
                                     esp_event
                                     nvs_flash
                                     spi_flash
                                     esp_codec_dev
                                     esp_adc
                                     esp_tinyusb
                                     driver)
