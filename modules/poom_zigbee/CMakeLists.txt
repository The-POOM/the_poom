idf_component_register(
    SRCS
        "src/poom_zigbee.c"
        "src/poom_zigbee_ack.c"
        "src/poom_zigbee_descriptor_cache.c"
        "src/poom_zigbee_find_lock.c"
        "src/poom_zigbee_join.c"
        "src/poom_zigbee_keys.c"
        "src/poom_zigbee_nodes.c"
        "src/poom_zigbee_parent.c"
        "src/poom_zigbee_passive_join.c"
        "src/poom_zigbee_parser.c"
        "src/poom_zigbee_ping.c"
        "src/poom_zigbee_ping_sweep.c"
        "src/poom_zigbee_rejoin.c"
        "src/poom_zigbee_rejoin_tx.c"
        "src/poom_zigbee_security.c"
        "src/poom_zigbee_sniffer.c"
        "src/poom_zigbee_storage.c"
        "src/poom_zigbee_zcl.c"
        "src/poom_zigbee_zdo.c"
    INCLUDE_DIRS "include"
    REQUIRES esp_timer heap poom_scanner_core mbedtls poom_pcap nvs_flash
)
