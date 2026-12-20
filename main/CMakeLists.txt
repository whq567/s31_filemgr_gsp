idf_component_register(SRCS "main.c" "filemgr.c" "settings.c" "home.c" "music_player.c" "music_meta.c" "music_cover.c" "music_bt.c" "bt_link.c" "perf_monitor.c" "music_ui.c" "music_icons.c" "avi_prefetch.c" "video_player.c" "video_ui.c" "appcfg.c" "cjk_font_24.c" "cjk_font_32.c" "theme.c" "theme_ui.c" "pet.c" "pet_care.c" "pet_gif.c" "pet_reply.c"
                    INCLUDE_DIRS "."
                    EMBED_TXTFILES "theme.json"
                    REQUIRES esp_lcd fatfs vfs esp_driver_sdmmc sdmmc esp_driver_gpio
                             esp_lcd_touch_cst820 esp_driver_jpeg esp_driver_ppa esp_driver_tsens
                             esp_wifi esp_netif esp_event nvs_flash bt esp_audio_codec
    PRIV_REQUIRES driver esp_driver_i2s esp_http_client esp_http_server esp-sr espressif__cjson esp_app_format mbedtls esp_pm esp_hw_support)
target_sources(${COMPONENT_LIB} PRIVATE gallery.c transfer.c photo.c)
target_add_binary_data(${COMPONENT_LIB} "transfer.html" TEXT)
target_sources(${COMPONENT_LIB} PRIVATE pet_cloud.c pet_stream.c)

target_sources(${COMPONENT_LIB} PRIVATE prompt_store.c sys_diag.c app_router.c apps.c app_resource.c)
target_sources(${COMPONENT_LIB} PRIVATE books.c book_core.c)
target_sources(${COMPONENT_LIB} PRIVATE symbol_font_24.c)
target_sources(${COMPONENT_LIB} PRIVATE sensors.c sensor_ui.c shake.c)
target_sources(${COMPONENT_LIB} PRIVATE clock_time.c desk_clock.c dial_face.c dial_math.c)
foreach(prompt feed pat rest)
    configure_file("pet_prompts/${prompt}.pcm"
                   "${CMAKE_BINARY_DIR}/tf-pack/config/pet_prompts/${prompt}.pcm" COPYONLY)
endforeach()

idf_component_get_property(sr_dir espressif__esp-sr COMPONENT_DIR)
esptool_py_flash_to_partition(flash "pet_tts" "${sr_dir}/esp-tts/esp_tts_chinese/esp_tts_voice_data_xiaole.dat")

# esp_h264's public factory only exposes the build-time worker policy.
# Use its bundled, version-matched tinyh264 config for per-playback core selection.
idf_component_get_property(h264_dir espressif__esp_h264 COMPONENT_DIR)
target_include_directories(${COMPONENT_LIB} PRIVATE "${h264_dir}/sw/libs/tinyh264_inc")
target_link_libraries(${COMPONENT_LIB} INTERFACE "-Wl,--wrap=h264bsdAlloc")
