if(IDF_TARGET STREQUAL "esp32c3" OR IDF_TARGET STREQUAL "esp32s3")
    set(OLED_SRCS "oled_display.c")
    set(OLED_REQUIRES esp_driver_i2c esp_driver_gpio esp_driver_usb_serial_jtag freertos log cjson)
else()
    set(OLED_SRCS "")
    set(OLED_REQUIRES "")
endif()

idf_component_register(
    SRCS ${OLED_SRCS}
    INCLUDE_DIRS "include"
    REQUIRES ${OLED_REQUIRES}
)
if(OLED_SRCS)
    target_compile_options(${COMPONENT_LIB} PRIVATE -Os)
endif()
