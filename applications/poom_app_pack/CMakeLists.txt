file(GLOB POOM_APP_PACK_SRCS
    "${COMPONENT_DIR}/src/*.c"
)

list(REMOVE_ITEM POOM_APP_PACK_SRCS
    "${COMPONENT_DIR}/src/menu_sony_tv.c"
    "${COMPONENT_DIR}/src/menu_wardrive.c"
    "${COMPONENT_DIR}/src/menu_netguard.c"
)

list(APPEND POOM_APP_PACK_SRCS
    "${COMPONENT_DIR}/src/menu_nfc_card_art.c"
    "${COMPONENT_DIR}/src/menu_tv_off.c"
    "${COMPONENT_DIR}/src/menu_ir_identify.c"
    "${COMPONENT_DIR}/src/menu_ir_list_view.c"
    "${COMPONENT_DIR}/src/menu_remote_suite.c"
    "${COMPONENT_DIR}/src/menu_zigbee_recon.c"
    "${COMPONENT_DIR}/src/menu_zigbee_isolation.c"
    "${COMPONENT_DIR}/src/menu_spectrum.c"
    "${COMPONENT_DIR}/src/menu_device_inspector.c"
    "${COMPONENT_DIR}/src/menu_wifi_observer.c"
    "${COMPONENT_DIR}/src/menu_wardrive_node.c"
    "${COMPONENT_DIR}/src/poom_wifi_save_where.c"
)

if(NOT CONFIG_ZB_ENABLED)
    list(REMOVE_ITEM POOM_APP_PACK_SRCS
        "${COMPONENT_DIR}/src/menu_cli_zigbee.c"
    )
endif()

if(NOT CONFIG_OPENTHREAD_ENABLED OR NOT CONFIG_OPENTHREAD_CLI)
    list(REMOVE_ITEM POOM_APP_PACK_SRCS
        "${COMPONENT_DIR}/src/menu_cli_ot.c"
    )
endif()

list(REMOVE_DUPLICATES POOM_APP_PACK_SRCS)

set(POOM_APP_PACK_REQUIRES
    app_update
    nvs_flash
    button_driver
    buzzer
    cjson
    poom_cli
    driver
    esp_app_format
    esp_event
    esp_http_client
    esp_http_server
    esp_netif
    esp_system
    esp_wifi
    i2c
    ir
    poom_ir_aircon
    mbedtls
    poom_nfc
    poom_picopass
    poom_motion_midi
    poom_ble_keyboard
    poom_ble_plot
    poom_ble_gatt_client
    poom_ble_scan
    poom_findmy_beep
    poom_ble_spam
    poom_ble_tracker
    poom_ble_detector
    poom_boot_policy
    poom_buz_theme
    poom_drone
    poom_drone_emul
    poom_ieee802154_sniffer
    poom_zigbee
    poom_web
    poom_edge_impulse
    poom_fw_update
    poom_game_store
    poom_http_load_test
	    poom_imu_stream
	    poom_lua
	    poom_led_rainbow
	    poom_midi
	    poom_arduboy_display
	    poom_ui_menu
	    poom_gfx
	    poom_sbus
	    poom_sd_browser
    poom_secrets_store
    poom_sniffer_device
    poom_scanner_core
    poom_pcap
    poom_security_audit
    poom_net_audit
    poom_ui_keyboard
    poom_wifi_attacks
    poom_wifi_arp
    poom_wifi_captive
    poom_wifi_ctrl
    poom_wifi_observer
    poom_wifi_csi
    poom_wifi_deauth
    poom_wifi_deauth_detector
    poom_wifi_detector
    poom_wifi_karma
    poom_wifi_scanner
    poom_wifi_spam
    poom_wii
    sd_card
    ws2812
    board
)

set(POOM_APP_PACK_PRIV_REQUIRES)
set(POOM_APP_PACK_PRIV_INCLUDE_DIRS)

if(CONFIG_OPENTHREAD_ENABLED AND CONFIG_OPENTHREAD_CLI)
    list(APPEND POOM_APP_PACK_PRIV_REQUIRES
        console
        esp_driver_gpio
        esp_driver_spi
        esp_driver_uart
        esp_driver_usb_serial_jtag
        esp_event
        esp_netif
        nvs_flash
        openthread
        vfs
    )

    idf_component_get_property(OPENTHREAD_INCLUDE_DIRS openthread INCLUDE_DIRS)
    list(APPEND POOM_APP_PACK_PRIV_INCLUDE_DIRS
        ${OPENTHREAD_INCLUDE_DIRS}
        "${IDF_PATH}/components/openthread/include"
        "${IDF_PATH}/components/openthread/openthread/include"
        "${IDF_PATH}/components/esp_driver_gpio/include"
        "${IDF_PATH}/components/esp_driver_spi/include"
        "${IDF_PATH}/components/esp_driver_uart/include"
        "${IDF_PATH}/components/esp_driver_usb_serial_jtag/include"
    )
endif()

idf_component_register(
    SRCS ${POOM_APP_PACK_SRCS}
    INCLUDE_DIRS "include"
    PRIV_INCLUDE_DIRS ${POOM_APP_PACK_PRIV_INCLUDE_DIRS}
    REQUIRES ${POOM_APP_PACK_REQUIRES}
    PRIV_REQUIRES ${POOM_APP_PACK_PRIV_REQUIRES}
)

# The WPA handshake cracker is a tight SHA-1/PBKDF2 hot loop (~16k block
# compressions per guess). Pin it to -O2 regardless of the project's global
# optimization level (Debug/-Og or Size/-Os would leave speed on the table).
# The last -O on the command line wins, so this overrides the component default.
# (The crack subsystem also includes src/poom_hs_crack_journal.c, picked up by
# the file(GLOB) above; editing this file forces a reconfigure so new sources
# are rescanned without a manual fullclean.)
set_source_files_properties(
    "${COMPONENT_DIR}/src/poom_handshake_crack.c"
    PROPERTIES COMPILE_OPTIONS "-O2"
)
