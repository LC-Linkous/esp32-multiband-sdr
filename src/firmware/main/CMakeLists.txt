idf_component_register(SRCS antenna.c health.c lines.c main.c nets.c radio.c PRIV_REQUIRES bt esp_app_format esp_wifi esp_phy esp_event nvs_flash esp_timer esp_hal_usb esp_driver_gpio esp_driver_tsens esp_driver_usb_serial_jtag esp_hal_wdt)
target_compile_options(${COMPONENT_LIB} PRIVATE -O2)
target_link_libraries(${COMPONENT_LIB} INTERFACE "-T${CMAKE_CURRENT_LIST_DIR}/guard.ld")
