idf_build_get_property(target IDF_TARGET)

if(CONFIG_SOC_USB_OTG_SUPPORTED)
    # esp_tinyusb must stay in the build so its Kconfig (TINYUSB_CDC_ENABLED)
    # is available; the objects are dropped by the linker when the log is off.
    idf_component_register(SRCS "usb_cdc_log.c"
                           INCLUDE_DIRS "."
                           PRIV_REQUIRES esp_tinyusb
                           WHOLE_ARCHIVE)
else()
    idf_component_register()
endif()
