idf_component_register(
    SRCS
        "main.cpp"
        "c6_fw.cpp"
        "board/lcd_tools.cpp"
        "board/backlight.cpp"
        "board/keyboard.cpp"
        "board/temps.cpp"
        "board/esp_lcd_jd9165.c"
        "board/batt.cpp"
        "app/app_state.cpp"
        "app/settings.cpp"
        "app/msg_store.cpp"
        "app/route_cache.cpp"
        "app/gpx_writer.cpp"
        "app/fm_invite.cpp"
        "mesh/mc_proto.cpp"
        "ble/ble_transport.cpp"
        "net/wifi_mgr.cpp"
        "net/tile_net.cpp"
        "ui/ui_shell.cpp"
        "ui/map_view.cpp"
        "ui/route_resolve.cpp"
        "ui/pkt_tracer.cpp"
        "ui/emoji.cpp"
        "ui/emoji_data.c"
        "ui/mcp4_latin_14.c"
        "ui/mcp4_latin_16.c"
        "ui/mcp4_latin_20.c"
        "ui/mcp4_latin_24.c"
        "ui/mcp4_latin_28.c"
        "ui/theme.cpp"
        "ui/lv_mem_psram.c"
        "ui/fm_icons_28.c"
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
        esp_adc
        esp_lcd
        esp_driver_i2c
        esp_driver_ledc
        esp_hw_support
        esp_driver_tsens
        mbedtls
        fatfs
        esp_driver_jpeg
        sdmmc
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
