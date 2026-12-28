set(srcs "chameleon_link.c")
idf_component_register( SRCS "${srcs}"
                INCLUDE_DIRS "include"
                PRIV_REQUIRES bt
                              poom_ble_detector
                              poom_ble_gatt_client
                              poom_ble_scan
                              poom_ble_spam
                              poom_ble_tracker
                              poom_nfc
                              sd_card )
