idf_component_register(
    SRCS
        "main.cpp"
        "c6_fw.cpp"
        "board/lcd_tools.cpp"
        "board/keyboard.cpp"
        "board/backlight.cpp"
        "board/temps.cpp"
        "board/m5_gps.cpp"
        "board/bmi270_config.c"
        "app/app_state.cpp"
        "app/settings.cpp"
        "app/msg_store.cpp"
        "app/route_cache.cpp"
        "app/gpx_writer.cpp"
        "app/fm_invite.cpp"
        "mesh/mc_proto.cpp"
        "ble/ble_transport.cpp"
        "ble/serial_link.cpp"
        "net/wifi_mgr.cpp"
        "net/tile_net.cpp"
        "ui/ui_shell.cpp"
        "ui/map_view.cpp"
        "ui/route_resolve.cpp"
        "ui/pkt_tracer.cpp"
        "ui/emoji.cpp"
        "ui/theme.cpp"
        "ui/emoji_data.c"
        "ui/mcp4_latin_14.c"
        "ui/mcp4_latin_16.c"
        "ui/mcp4_latin_20.c"
        "ui/mcp4_latin_24.c"
        "ui/mcp4_latin_28.c"
        "ui/mcp4_latin_32.c"
        "ui/mcp4_latin_40.c"
        "ui/mcp4_latin_48.c"
        "ui/lv_mem_psram.c"
        "ui/fm_icons_36.c"
    INCLUDE_DIRS
        "."
        "board"
        "app"
        "mesh"
        "ble"
        "net"
        "ui"
    REQUIRES
        nvs_flash
        esp_app_format
        wear_levelling
        bt
        esp_hosted
        esp_wifi_remote
        esp_wifi
        esp_netif
        esp_event
        esp_http_client
        esp_driver_sdmmc
        esp_timer
        esp_lcd
        esp_driver_i2c
        esp_driver_uart
        esp_driver_gpio
        esp_driver_ledc
        esp_hw_support
        esp_driver_tsens
        espressif__i2c_bus
        mbedtls
        fatfs
        esp_driver_jpeg
        sdmmc
        m5_tab5_component
        m5_tab5_keyboard_component
        meshcore_native
    EMBED_FILES
        "c6_network_adapter.bin"
)

# Layout self-test (idf.py -DUI_SELFTEST=1 build); release builds use -DUI_SELFTEST=0
if(UI_SELFTEST)
    target_compile_definitions(${COMPONENT_LIB} PRIVATE UI_SELFTEST=1)
endif()

# LVGL's allocator lives in main (ui/lv_mem_psram.c, CONFIG_LV_USE_CUSTOM_MALLOC);
# pull it in even though only the lvgl library references it.
target_link_libraries(${COMPONENT_LIB} INTERFACE "-u lv_malloc_core")

# Tab5 has Port A (Grove) and the M5-Bus, plus EXT5V_EN. Hidden on the JC build.
target_compile_definitions(${COMPONENT_LIB} PRIVATE UI_HAS_MBUS=1 UI_HAS_BMI270=1)
# Flicker trace (presents / drops / vsync gaps / rebuilds per second): add FLICKER_TRACE=1 above.

# Keep more dirty areas before LVGL folds them into a full-screen redraw
# (the map tile grid + pins exceeded the default LV_INV_BUF_SIZE of 32).
# Set on the lvgl component itself so the array in lv_display_t matches;
# do not edit managed_components (that tree is refreshed).
idf_component_get_property(lvgl_lib lvgl__lvgl COMPONENT_LIB)
if(NOT lvgl_lib)
    idf_component_get_property(lvgl_lib lvgl COMPONENT_LIB)
endif()
if(lvgl_lib)
    target_compile_definitions(${lvgl_lib} PUBLIC LV_INV_BUF_SIZE=128)
endif()

# Bench self-test without a radio: idf.py -B build_selftest_native -DNATIVE_SELFTEST_NO_RADIO=1 build
if(NATIVE_SELFTEST_NO_RADIO)
    target_compile_definitions(${COMPONENT_LIB} PRIVATE NATIVE_SELFTEST_NO_RADIO=1)
endif()
