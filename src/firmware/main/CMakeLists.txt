idf_component_register(SRCS main.c nets.c radio.c PRIV_REQUIRES bt esp_app_format esp_wifi esp_phy esp_event nvs_flash esp_timer esp_hal_usb esp_driver_gpio)
target_compile_options(${COMPONENT_LIB} PRIVATE -O2)
target_link_libraries(${COMPONENT_LIB} INTERFACE "-T${CMAKE_CURRENT_LIST_DIR}/guard.ld")

# idf.py -DSDR_BOARD=xiao (ceramic antenna) or xiao-external (connector): switch
# on the antenna of the Seeed XIAO ESP32-C6. Empty: boards without a switch.
if(SDR_BOARD STREQUAL "xiao" OR SDR_BOARD STREQUAL "xiao-external")
    target_sources(${COMPONENT_LIB} PRIVATE antenna.c)
    if(SDR_BOARD STREQUAL "xiao-external")
        target_compile_definitions(${COMPONENT_LIB} PRIVATE ANTENNA_EXTERNAL=1)
    else()
        target_compile_definitions(${COMPONENT_LIB} PRIVATE ANTENNA_EXTERNAL=0)
    endif()
elseif(SDR_BOARD)
    message(FATAL_ERROR "SDR_BOARD is ${SDR_BOARD}, not xiao or xiao-external")
endif()
