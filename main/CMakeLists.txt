set(srcs "app_main.c" "board.c" "display.c" "audio.c" "ptt.c" "sdcard.c"
         "lv_mem_psram.c" "net_wifi.c" "settings.c" "file_store.c" "xml_util.c" "yaml_util.c" "channel_list.c"
         "opus_codec.c" "jwt_util.c" "zello_client.c" "onboard.c" "web_config.c"
         "console_cmds.c" "crash_report.c" "ota.c" "ota_logic.c"
         "ui.c" "ui_wifi.c" "ui_account.c" "ui_channels.c" "ui_home.c" "ui_saver.c" "saver_logo.c" "ui_notes.c"
         "release_notes.c")

# The T-Deck's, Tanmatsu's and Cardputer-Adv's keyboards; the Wio Tracker
# L2's LCD driver.
set(board_requires "")
if(CONFIG_ZELLO_BOARD_TDECK)
    list(APPEND srcs "input_keys.c")
elseif(CONFIG_ZELLO_BOARD_CARDPUTER_ADV)
    list(APPEND srcs "input_keys.c" "adv_keys.c")
elseif(CONFIG_ZELLO_BOARD_TANMATSU)
    list(APPEND srcs "input_keys.c")
    list(APPEND board_requires badge-bsp esp-hosted-tanmatsu)
elseif(CONFIG_ZELLO_BOARD_WIO_TRACKER_L2)
    list(APPEND srcs "lcd_nv3031b.c")
elseif(CONFIG_ZELLO_BOARD_WAVESHARE_LR1121)
    # A 128x64 OLED and four buttons: its own UI instead of the touch UI.
    list(REMOVE_ITEM srcs "ui.c" "ui_wifi.c" "ui_account.c" "ui_channels.c" "ui_home.c" "ui_saver.c"
                          "saver_logo.c" "ui_notes.c")
    list(APPEND srcs "ui_oled.c" "oled_logic.c")
    list(APPEND board_requires waveshare__esp_oled_ssd1309)
endif()
# Upstream ESP-Hosted comes from components/hosted_upstream's manifest, so
# main names it rather than getting it through its own manifest.
if(CONFIG_ZELLO_HOSTED_UPSTREAM)
    list(APPEND board_requires esp_hosted)
endif()
# A USB audio adapter on the USB-A host port (Tanmatsu, Tab5).
if(CONFIG_ZELLO_USB_AUDIO)
    list(APPEND srcs "usb_audio.c")
    list(APPEND board_requires usb usb_host_uac)
endif()

idf_component_register(
    SRCS ${srcs}
    INCLUDE_DIRS "."
    EMBED_TXTFILES "web/index.html" "../RELEASE_NOTES.md"
    PRIV_REQUIRES opus esp_driver_i2c esp_driver_i2s esp_driver_gpio
                  esp_driver_sdmmc esp_driver_spi esp_driver_ledc esp_adc esp_netif esp_event esp_wifi nvs_flash console
                  lwip esp_timer esp_lcd esp_lvgl_port lvgl fatfs wear_levelling
                  esp_http_server esp_websocket_client esp-tls mbedtls json sdmmc
                  espcoredump esp_partition esp_app_format esp_timer
                  esp_http_client app_update ${board_requires})

# Without PSRAM (the Cardputer-Adv) LVGL can run out of internal RAM, and its
# default assert handler then spins in while(1). lvgl_assert/lv_assert_abort.h
# makes it abort instead; sdkconfig.pio.cardputer-adv.defaults names it as
# LV_ASSERT_HANDLER_INCLUDE, and LVGL and its users find it here.
if(CONFIG_ZELLO_LOW_MEMORY)
    idf_component_get_property(lvgl_lib lvgl__lvgl COMPONENT_LIB)
    target_include_directories(${lvgl_lib} PUBLIC "${CMAKE_CURRENT_LIST_DIR}/lvgl_assert")
endif()
