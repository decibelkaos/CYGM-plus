# Every .c under main/ is compiled, so a track adds files in its own directory without
# touching this file: ui/ and fonts/ (UI track), core/ and net/ (data track), model/ (contract).
# The glob is evaluated at configure time (CONFIGURE_DEPENDS is rejected in ESP-IDF's requirement
# scan), so after adding or removing a .c file run `idf.py reconfigure`.
file(GLOB_RECURSE CYGM_SRCS "${CMAKE_CURRENT_LIST_DIR}/*.c")

idf_component_register(
    SRCS ${CYGM_SRCS}
    INCLUDE_DIRS "." "model" "ui" "ui/kit" "ui/screens" "fonts" "core" "net" "audio"
    REQUIRES
        esp_driver_spi
        esp_driver_gpio
        esp_driver_ledc
        esp_driver_i2c
        esp_driver_usb_serial_jtag
        esp_lcd
        esp_timer
        esp_psram
        spi_flash
        esp_rom
        esp_system
        espcoredump
        esp_hw_support
        heap
        freertos
        log
        hal
        soc
        vfs
        esp_driver_i2s   # track A
        esp_app_format   # About shows the app descriptor's build date
        # Data track: append the components it needs below, one per line, marked "track D".
        esp_wifi            # track D
        esp_netif           # track D
        esp_event           # track D
        nvs_flash           # track D
        esp_http_client     # track D
        esp-tls             # track D
        mbedtls             # track D
        json                # track D
        lwip                # track D
        esp_partition       # track D
        esp_adc             # track D: the battery sampler (core/core_battery.c)
        app_update          # W8 UPDATE: esp_ota_ops.h (core/core_update.c, net/ota_client.c)
        fatfs               # W11 SD: the memory card (core/core_sd.c); brings sdmmc and esp_driver_sdmmc
        # UI track: append below, marked "track U".
)

if(CONFIG_CYGM_MODEL_FAKE AND NOT EXISTS "${CMAKE_CURRENT_LIST_DIR}/model/model_fake.c")
    message(FATAL_ERROR "CONFIG_CYGM_MODEL_FAKE is a bench option and its files are not in this source tree.")
endif()

# track D: cJSON recurses once per nesting level, so an adversarial document can run a task's
# stack out long before cJSON's default limit of 1000. 16 is above the deepest document any
# provider, the weather service or the geocoder sends. Carried over from the shipped firmware.
idf_component_get_property(cygm_json_lib json COMPONENT_LIB)   # track D
if(TARGET ${cygm_json_lib})                                     # track D
    target_compile_definitions(${cygm_json_lib} PRIVATE CJSON_NESTING_LIMIT=16)   # track D
else()                                                          # track D
    message(FATAL_ERROR "json component not in the build; cJSON nesting limit not applied")   # track D
endif()                                                         # track D

# track A: core/alarm_output_log.c's weak alarm_output_play/silence would satisfy the alarm
# engine on their own; this anchor loads audio/audio.c so its strong definitions replace them.
target_link_libraries(${COMPONENT_LIB} INTERFACE "-Wl,-u,cygm_audio_link_anchor")   # track A

# W0 for ALARMOUT: the same for the strong alarm_output_visual() that goes in backlight_policy.c.
target_link_libraries(${COMPONENT_LIB} INTERFACE "-Wl,-u,cygm_alarmout_link_anchor")

# Release hardening (security review, 2026-11-05). A bench build may trust a private test root, drive the
# console freely and dump task stacks to the port; a product build never may.
get_filename_component(cygm_bin_name "${CMAKE_BINARY_DIR}" NAME)
if(CONFIG_MBEDTLS_CUSTOM_CERTIFICATE_BUNDLE AND NOT cygm_bin_name STREQUAL "build_bench")
    message(FATAL_ERROR "A custom certificate bundle (tools/bench_tls.defaults) is only for the build_bench directory: "
                        "this build directory is '${cygm_bin_name}'. A generated sdkconfig keeps the symbol once it is set; "
                        "delete this directory's sdkconfig.")
endif()
idf_build_get_property(cygm_ver PROJECT_VER)
if(cygm_ver MATCHES "[.]Release$")
    if(CONFIG_CYGM_MODEL_FAKE)
        message(FATAL_ERROR "A Release build must never show invented readings: CONFIG_CYGM_MODEL_FAKE must be off.")
    endif()
    if(CONFIG_CYGM_BENCH_CONSOLE)
        message(FATAL_ERROR "A Release build must have CONFIG_CYGM_BENCH_CONSOLE off.")
    endif()
    if(CONFIG_MBEDTLS_CUSTOM_CERTIFICATE_BUNDLE)
        message(FATAL_ERROR "A Release build must not trust the bench root.")
    endif()
    if(CONFIG_ESP_COREDUMP_ENABLE_TO_UART)
        message(FATAL_ERROR "A Release build must not dump task stacks to the console (they can hold credentials).")
    endif()
endif()
