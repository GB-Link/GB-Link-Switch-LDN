# VC-Adapter's 3DS side: a Game Boy cartridge on the link port trading with a 3DS's Virtual Console Pokemon games. The sources
# are copied from VC-Adapter (README.md), GB-Link's changes marked "GB-Link merge"; uds_host.c, the board hosting a room of its
# own, board_cable.c, two boards' cartridges linked, battle_clock.c and uds_battle.c, the clock in a Gen 2 battle, player1.c, a
# cartridge that clocks the link itself, and gblink_port.c, the link port behind a GB-Link on the UART, are GB-Link's. The board's
# start-up that runs them is common/vc_mode.c.
# Built only where the link port is wired (UDS_LINK_PORT, on by default on the ESP32-C6), so the other chips' images are unchanged.
set(vc_sources)
if(CONFIG_UDS_LINK_PORT)
    set(vc_sources "gbwrap.c" "linkport.c" "radio.c" "keys.c" "diag.c"
        "gbwrap/uds-wire.c" "gbwrap/uds-cable.c" "gbwrap/uds-session.c" "gbwrap/uds-pia.c" "gbwrap/uds-room.c"
        "gbwrap/uds-ccmp.c" "gbwrap/uds-clock.c" "uds_host.c" "board_cable.c" "battle_clock.c" "uds_battle.c" "gen2_trade.c"
        "player1.c" "ccm_hw.c" "gblink_port.c"
        "latency.c") # diagnostic (to be removed)
endif()

idf_component_register(
    SRCS ${vc_sources}
    INCLUDE_DIRS "." "gbwrap/include"
    PRIV_REQUIRES esp_wifi esp_event esp_netif esp_timer nvs_flash esp_ringbuf esp_driver_gpio esp_driver_uart esp_driver_pcnt esp_hw_support esp_system
                  esp_rom esp_adc mbedtls
)

if(CONFIG_UDS_LINK_PORT)
    # The copied wrapper keeps a helper it does not call; the file stays as upstream has it.
    set_source_files_properties("gbwrap/uds-session.c" PROPERTIES COMPILE_OPTIONS "-Wno-unused-function")
    # radio.c overrides ieee80211_raw_frame_sanity_check (defined in the Wi-Fi driver library) so that authentication,
    # association and beacon frames can be injected. Allow the duplicate definition.
    target_link_libraries(${COMPONENT_LIB} INTERFACE "-Wl,-zmuldefs")
endif()
