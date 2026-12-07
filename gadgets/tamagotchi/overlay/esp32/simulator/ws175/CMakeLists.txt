# Waveshare ESP32-S3-Touch-AMOLED-1.75 simulator (macOS).
#
# Compiles the gadget's whole LVGL UI (every muse_*.c the board build compiles
# for its UI, input, settings, media and voice loop) and the pure-logic parts
# of Buddy core against the board's own sdkconfig, with LVGL 9.5.0 configured
# from that same sdkconfig. Hardware is emulated underneath: AXP2101 and
# QMI8658 register models on a fake I2C bus, a GPS module on UART1, the
# microSD card as a folder, the codec, Wi-Fi, the panel and its touch.
#
#   cmake -S esp32/simulator/ws175 -B esp32/simulator/build-sim -G Ninja
#   cmake --build esp32/simulator/build-sim
#   esp32/simulator/build-sim/muse_sim_175
#
# The build directory must be called build-* (scripts/assemble.sh and
# scripts/save.py skip those).

cmake_minimum_required(VERSION 3.24)
project(muse_sim_175 VERSION 0.1.0 LANGUAGES C CXX OBJC)

if(NOT APPLE)
    message(FATAL_ERROR "The Waveshare 1.75 simulator is macOS only (AppKit window and control panel)")
endif()

include(FetchContent)
find_package(Threads REQUIRED)
find_package(CURL REQUIRED)
find_package(ZLIB REQUIRED)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS ON)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
if(NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE RelWithDebInfo)
endif()

option(MUSE_SIM_SANITIZERS "Build with AddressSanitizer and UndefinedBehaviorSanitizer" OFF)

set(SIM_DIR "${CMAKE_CURRENT_SOURCE_DIR}")
get_filename_component(ESP32_DIR "${SIM_DIR}/../.." ABSOLUTE)
set(MUSE_DIR "${ESP32_DIR}/components/muse")
# Buddy core lives outside .work (scripts/env.sh exports BUDDY_CORE for IDF).
if(DEFINED ENV{BUDDY_CORE})
    set(_core_default "$ENV{BUDDY_CORE}")
else()
    get_filename_component(_core_default "${ESP32_DIR}/../../../core" ABSOLUTE)
endif()
set(BUDDY_CORE "${_core_default}" CACHE PATH "Buddy core components")
if(NOT EXISTS "${BUDDY_CORE}/buddy_ui/buddy_ui.c")
    message(FATAL_ERROR "Buddy core not found at ${BUDDY_CORE}; pass -DBUDDY_CORE=/path/to/Buddy/core")
endif()

# ---- the board's sdkconfig ------------------------------------------------
set(_cfg_candidates
    "${ESP32_DIR}/build-muse-waveshare-s3-175-bench/config/sdkconfig.h"
    "${ESP32_DIR}/build-muse-waveshare-s3-175/config/sdkconfig.h")
set(_cfg "")
foreach(c IN LISTS _cfg_candidates)
    if(NOT _cfg AND EXISTS "${c}")
        set(_cfg "${c}")
    endif()
endforeach()
if(NOT _cfg)
    set(_cfg "${SIM_DIR}/config/sdkconfig_board.h")
endif()
set(MUSE_SIM_BOARD_SDKCONFIG "${_cfg}" CACHE FILEPATH "The board build's generated sdkconfig.h")
message(STATUS "Board sdkconfig: ${MUSE_SIM_BOARD_SDKCONFIG}")

# ---- LVGL 9.5.0, configured from the sdkconfig ----------------------------
set(MUSE_SIM_LVGL_VERSION "9.5.0")
file(GLOB _lvgl_cache "$ENV{HOME}/Library/Caches/Espressif/ComponentManager/*/lvgl__lvgl_${MUSE_SIM_LVGL_VERSION}_*")
set(MUSE_SIM_LVGL_DIR "" CACHE PATH "LVGL ${MUSE_SIM_LVGL_VERSION} source (default: ESP-IDF component cache, else download)")
if(NOT MUSE_SIM_LVGL_DIR)
    if(EXISTS "${ESP32_DIR}/managed_components/lvgl__lvgl/lvgl.h")
        set(MUSE_SIM_LVGL_DIR "${ESP32_DIR}/managed_components/lvgl__lvgl")
    elseif(_lvgl_cache)
        list(GET _lvgl_cache 0 MUSE_SIM_LVGL_DIR)
    else()
        FetchContent_Declare(lvgl_src
            URL "https://github.com/lvgl/lvgl/archive/refs/tags/v${MUSE_SIM_LVGL_VERSION}.tar.gz"
            URL_HASH "SHA256=34a955cdf3a2d005507b704e87357af669a114523b6d3f77b5344fdc68717bc6"
            DOWNLOAD_EXTRACT_TIMESTAMP TRUE)
        FetchContent_Populate(lvgl_src)
        set(MUSE_SIM_LVGL_DIR "${lvgl_src_SOURCE_DIR}")
    endif()
endif()
# Copy it into the build tree once: the IDF cache and managed_components come
# and go with board builds.
set(LVGL_DIR "${CMAKE_BINARY_DIR}/lvgl")
if(NOT EXISTS "${LVGL_DIR}/lvgl.h")
    message(STATUS "LVGL: copying ${MUSE_SIM_LVGL_DIR}")
    file(COPY "${MUSE_SIM_LVGL_DIR}/src" "${MUSE_SIM_LVGL_DIR}/lvgl.h" "${MUSE_SIM_LVGL_DIR}/lvgl_private.h"
              "${MUSE_SIM_LVGL_DIR}/lv_version.h" DESTINATION "${LVGL_DIR}")
endif()

# ---- cJSON (ESP-IDF's managed copy) ---------------------------------------
file(GLOB _cjson_cache "$ENV{HOME}/Library/Caches/Espressif/ComponentManager/*/espressif__cjson_*/cJSON")
set(CJSON_DIR "${CMAKE_BINARY_DIR}/cjson")
if(NOT EXISTS "${CJSON_DIR}/cJSON.c")
    if(_cjson_cache)
        list(GET _cjson_cache 0 _cj)
        file(COPY "${_cj}/cJSON.c" "${_cj}/cJSON.h" DESTINATION "${CJSON_DIR}")
    else()
        FetchContent_Declare(cjson_src
            URL "https://github.com/DaveGamble/cJSON/archive/refs/tags/v1.7.19.tar.gz"
            DOWNLOAD_EXTRACT_TIMESTAMP TRUE)
        FetchContent_Populate(cjson_src)
        file(COPY "${cjson_src_SOURCE_DIR}/cJSON.c" "${cjson_src_SOURCE_DIR}/cJSON.h" DESTINATION "${CJSON_DIR}")
    endif()
endif()

# ---- TF-PSA-Crypto (the IDF's mbedTLS 4 crypto, unmodified) ----------------
# The real chat client's Noise session (components/noise_core) runs on PSA
# crypto as on the board. Built from ESP-IDF's own copy: $IDF_PATH, else
# ~/esp/esp-idf-v6. compat_mbedtls/ supplies the two legacy header names the
# IDF's port directory normally provides.
if(DEFINED ENV{IDF_PATH} AND EXISTS "$ENV{IDF_PATH}/components/mbedtls/mbedtls/tf-psa-crypto/CMakeLists.txt")
    set(_tfpsa_default "$ENV{IDF_PATH}/components/mbedtls/mbedtls/tf-psa-crypto")
else()
    set(_tfpsa_default "$ENV{HOME}/esp/esp-idf-v6/components/mbedtls/mbedtls/tf-psa-crypto")
endif()
set(MUSE_SIM_TFPSA_DIR "${_tfpsa_default}" CACHE PATH "TF-PSA-Crypto source (ESP-IDF v6's components/mbedtls/mbedtls/tf-psa-crypto)")
if(NOT EXISTS "${MUSE_SIM_TFPSA_DIR}/CMakeLists.txt")
    message(FATAL_ERROR "TF-PSA-Crypto not found at ${MUSE_SIM_TFPSA_DIR}; pass -DMUSE_SIM_TFPSA_DIR=")
endif()
set(ENABLE_PROGRAMS OFF CACHE BOOL "" FORCE)
set(ENABLE_TESTING OFF CACHE BOOL "" FORCE)
set(GEN_FILES OFF CACHE BOOL "" FORCE)
set(TF_PSA_CRYPTO_FATAL_WARNINGS OFF CACHE BOOL "" FORCE)
set(TF_PSA_CRYPTO_USER_CONFIG_FILE "${SIM_DIR}/config/tfpsa_user_config.h" CACHE FILEPATH "" FORCE)
set(_c_flags_saved "${CMAKE_C_FLAGS}")
set(CMAKE_C_FLAGS "${CMAKE_C_FLAGS} -w -I${SIM_DIR}/compat_mbedtls")
add_subdirectory("${MUSE_SIM_TFPSA_DIR}" "${CMAKE_BINARY_DIR}/tfpsa" EXCLUDE_FROM_ALL)
set(CMAKE_C_FLAGS "${_c_flags_saved}")

set(SIM_CONFIG_DEFS
    "MUSE_SIM_BOARD_SDKCONFIG=\"${MUSE_SIM_BOARD_SDKCONFIG}\""
    "LV_CONF_KCONFIG_EXTERNAL_INCLUDE=\"sdkconfig.h\""
    "LV_CONF_SKIP=1"
    "LV_LVGL_H_INCLUDE_SIMPLE=1"
    "_DARWIN_C_SOURCE=1")

file(GLOB_RECURSE LVGL_SRCS "${LVGL_DIR}/src/*.c")
add_library(lvgl_175 STATIC ${LVGL_SRCS})
target_include_directories(lvgl_175 PUBLIC "${LVGL_DIR}" "${SIM_DIR}/config")
target_compile_definitions(lvgl_175 PUBLIC ${SIM_CONFIG_DEFS})
target_compile_options(lvgl_175 PRIVATE -w -O2)
target_link_libraries(lvgl_175 PRIVATE Threads::Threads)

# ---- firmware sources -----------------------------------------------------
set(MUSE_SRCS
    muse_app.c muse_board.c muse_state.c muse_battery.c muse_audio.c muse_pmu.c muse_input.c
    muse_voice.c muse_adpcm.c muse_settings.c muse_text.c muse_lang.c muse_chat_text.c
    muse_pixel_buddy.c muse_media.c muse_buttons.c muse_power_menu.c muse_guide.c muse_drawer.c muse_face_edit.c muse_weather.c
    muse_apps.c muse_ui.c muse_menu.c muse_settings_ui.c muse_keypad.c muse_qwerty.c muse_words.c
    muse_swipe.c muse_quick.c muse_reply.c muse_map.c muse_nav.c muse_say.c muse_aod.c muse_charge.c muse_charge_view.c muse_battcal.c muse_retro.c muse_redline.c muse_pet.c muse_care.c muse_standby.c muse_callbar.c muse_spotify.c
    muse_scroll.c muse_np.c muse_tjpgd.c muse_gallery.c muse_tts.c muse_boot.c muse_sdrecv.c muse_locate.c muse_clock.c muse_lv_mem.c)
list(TRANSFORM MUSE_SRCS PREPEND "${MUSE_DIR}/")
# The classic avatar, renamed as the firmware's CMake does (muse_pixel_buddy.c wraps it).
if(EXISTS "${MUSE_DIR}/avatar/muse_pixel.c")
    set(CLASSIC_PIXEL "${MUSE_DIR}/avatar/muse_pixel.c")
else()
    set(CLASSIC_PIXEL "${ESP32_DIR}/avatar/muse_pixel.c")
endif()
set_source_files_properties("${CLASSIC_PIXEL}" PROPERTIES COMPILE_DEFINITIONS
    "muse_pixel_render=classic_pixel_render;muse_pixel_set_size=classic_pixel_set_size;muse_pixel_scale=classic_pixel_scale;muse_pixel_accent=classic_pixel_accent;muse_pixel_working_accent=classic_pixel_working_accent")

# LVGL's allocator, so the simulator can book LVGL's pointer-heavy blocks at
# their 32-bit size (sim_heap.c). The source is unchanged.
set_source_files_properties("${MUSE_DIR}/muse_lv_mem.c" PROPERTIES COMPILE_DEFINITIONS
    "heap_caps_malloc=sim_lv_malloc;heap_caps_realloc=sim_lv_realloc;heap_caps_free=sim_lv_free")

# ---- the real Muse chat client ---------------------------------------------
# muse_chat.c / muse_chat_session.cpp / muse_account_api.c as the board builds
# them (CONFIG_MUSE_HATCH), on the Noise core, over sim_tls.c. Their public
# muse_hatch_* / muse_chat_* entry points are renamed real_* here, so
# sim_services.c can choose per turn between them and its offline stand-in
# (see the header comment there). Link's pairing status reaches them as
# sim_real_link_* (sim_services.c), so the stand-in's "always paired" doesn't.
set(REAL_CHAT_SRCS
    "${MUSE_DIR}/muse_chat.c" "${MUSE_DIR}/muse_chat_session.cpp" "${MUSE_DIR}/muse_account_api.c")
set(REAL_CHAT_RENAMES
    muse_hatch_start muse_hatch_status muse_hatch_test muse_hatch_config_changed muse_hatch_state_name
    muse_hatch_set_resting muse_hatch_ready muse_hatch_turn_begin muse_hatch_turn_audio muse_hatch_turn_audio_wait
    muse_hatch_turn_end muse_hatch_turn_cancel muse_hatch_turn_event muse_hatch_turn_caption muse_chat_turn_busy
    muse_chat_turn_progress muse_hatch_turn_read muse_hatch_mp3_selftest muse_hatch_text_turn muse_hatch_say
    muse_hatch_last_reply muse_hatch_text_cancel)
set(REAL_CHAT_DEFS
    "muse_link_hatch_linked=sim_real_link_linked" "muse_link_hatch_vm=sim_real_link_vm")
foreach(f IN LISTS REAL_CHAT_RENAMES)
    list(APPEND REAL_CHAT_DEFS "${f}=real_${f}")
endforeach()
# The bench MP3 (muse_hatch_mp3_selftest), embedded as the IDF's EMBED_FILES would.
set(EMBED_MP3_C "${CMAKE_BINARY_DIR}/embed_test_reply_mp3.c")
file(WRITE "${EMBED_MP3_C}.tmp"
    "/* Generated by CMakeLists.txt: components/muse/test_reply.mp3 as the IDF embeds it. */\n"
    "__asm__(\".const_data\\n.globl _binary_test_reply_mp3_start\\n_binary_test_reply_mp3_start:\\n\"\n"
    "        \".incbin \\\"${MUSE_DIR}/test_reply.mp3\\\"\\n\"\n"
    "        \".globl _binary_test_reply_mp3_end\\n_binary_test_reply_mp3_end:\\n.byte 0\\n\");\n")
configure_file("${EMBED_MP3_C}.tmp" "${EMBED_MP3_C}" COPYONLY)
set_source_files_properties("${EMBED_MP3_C}" PROPERTIES OBJECT_DEPENDS "${MUSE_DIR}/test_reply.mp3")
set(NOISE_DIR "${ESP32_DIR}/components/noise_core")
set(NOISE_SRCS
    "${NOISE_DIR}/src/ClientSession.cpp" "${NOISE_DIR}/src/InitiatorHandshake.cpp"
    "${NOISE_DIR}/src/PsaCryptoBackend.cpp" "${NOISE_DIR}/src/ServiceCodec.cpp" "${NOISE_DIR}/src/Status.cpp"
    "${NOISE_DIR}/src/Transport.cpp" "${NOISE_DIR}/src/TransportFrameCodec.cpp")

# ---- Home Link's setup (main/), for pairing from the Muse app ---------------
# The board's own BLE GATT server, pairing, identity, config store and account
# client, unchanged, on sim_ble.m (NimBLE on CoreBluetooth), sim_nvs.c and
# sim_net.c; sim_link_app.c is app.c's setup part. Only these sources see main/.
set(MAIN_DIR "${ESP32_DIR}/main")
set(LINK_SRCS
    "${MAIN_DIR}/ble_server.c" "${MAIN_DIR}/link_pairing.c" "${MAIN_DIR}/pairing_transcript.c"
    "${MAIN_DIR}/pairing_signer_policy.c" "${MAIN_DIR}/identity.c" "${MAIN_DIR}/config_store.c"
    "${MAIN_DIR}/vm_api.c")

file(GLOB BUDDY_FONTS "${BUDDY_CORE}/buddy_ui/fonts/custom/*.c")
set(CORE_SRCS
    "${BUDDY_CORE}/buddy_avatar/buddy_avatar.c"
    "${BUDDY_CORE}/buddy_gps/buddy_geo.c"
    "${BUDDY_CORE}/buddy_gps/buddy_gps.c"
    "${BUDDY_CORE}/buddy_gps/buddy_nmea.c"
    "${BUDDY_CORE}/buddy_gps/buddy_track.c"
    "${BUDDY_CORE}/buddy_gps/buddy_perf.c"
    "${BUDDY_CORE}/buddy_imu/buddy_imu.c"
    "${BUDDY_CORE}/buddy_power/buddy_power.c"
    "${BUDDY_CORE}/buddy_route/buddy_route.c"
    "${BUDDY_CORE}/buddy_sd/buddy_sd.c"
    "${BUDDY_CORE}/buddy_ui/buddy_ui.c"
    "${BUDDY_CORE}/buddy_ui/bui_glow.c"
    "${BUDDY_CORE}/buddy_ui/icons/bui_glyphs.c"
    ${BUDDY_FONTS}
    "${BUDDY_CORE}/buddy_weather/buddy_weather.c"
    "${BUDDY_CORE}/buddy_weather/buddy_weather_parse.c")
if(BUDDY_FONTS)
    message(STATUS "Custom fonts (SF / New York): ${BUDDY_CORE}/buddy_ui/fonts/custom")
else()
    message(STATUS "No custom fonts: the themes fall back to Montserrat (run scripts/gen_fonts.py)")
endif()

set(SIM_SRCS
    src/sim_main.m
    src/sim_panel.m
    src/sim_rtos.c
    src/sim_heap.c
    src/sim_esp.c
    src/sim_nvs.c
    src/sim_fs.c
    src/sim_hw.c
    src/sim_gps.c
    src/sim_audio.c
    src/sim_net.c
    src/sim_display.c
    src/sim_board175.c
    src/sim_services.c
    src/sim_console.c
    src/sim_png.c
    src/sim_tls.c
    src/sim_ble.m
    src/sim_link_app.c)

add_executable(muse_sim_175
    ${SIM_SRCS} ${MUSE_SRCS} "${CLASSIC_PIXEL}" ${CORE_SRCS} ${REAL_CHAT_SRCS} ${NOISE_SRCS} "${EMBED_MP3_C}" ${LINK_SRCS}
    "${ESP32_DIR}/components/minimp3/src/minimp3.c"
    "${CJSON_DIR}/cJSON.c")

target_include_directories(muse_sim_175 PRIVATE
    "${SIM_DIR}/compat"
    "${SIM_DIR}/src"
    "${MUSE_DIR}"
    "${NOISE_DIR}/include"
    "${SIM_DIR}/compat_mbedtls"
    "${ESP32_DIR}/components/minimp3/include"
    "${CJSON_DIR}"
    "${BUDDY_CORE}/buddy_avatar/include"
    "${BUDDY_CORE}/buddy_board/include"
    "${BUDDY_CORE}/buddy_gps/include"
    "${BUDDY_CORE}/buddy_imu/include"
    "${BUDDY_CORE}/buddy_power/include"
    "${BUDDY_CORE}/buddy_route/include"
    "${BUDDY_CORE}/buddy_sd/include"
    "${BUDDY_CORE}/buddy_ui/include"
    "${BUDDY_CORE}/buddy_ui/fonts"
    "${BUDDY_CORE}/buddy_weather/include")

# Firmware sources get the prefix (metered heap, RTC, SD paths); the
# simulator's own sources and the Objective-C front end don't.
set(_fw_srcs ${MUSE_SRCS} "${CLASSIC_PIXEL}" ${CORE_SRCS} ${REAL_CHAT_SRCS} ${LINK_SRCS}
    "${ESP32_DIR}/components/minimp3/src/minimp3.c" "${CJSON_DIR}/cJSON.c")
set_source_files_properties(${_fw_srcs} PROPERTIES COMPILE_OPTIONS
    "-include;${SIM_DIR}/compat/sim_prefix.h;-Wno-unused-parameter;-Wno-unused-function;-Wno-unused-variable;-Wno-sign-compare;-Wno-missing-field-initializers;-Wno-format-truncation;-Wno-deprecated-declarations")
set_source_files_properties(${REAL_CHAT_SRCS} PROPERTIES COMPILE_DEFINITIONS "${REAL_CHAT_DEFS}")
set_property(SOURCE "${MUSE_DIR}/muse_chat_session.cpp" PROPERTY COMPILE_OPTIONS
    "-include;${SIM_DIR}/compat/sim_prefix_cxx.h;-Wno-unused-parameter;-Wno-unused-function;-Wno-unused-variable;-Wno-sign-compare;-Wno-missing-field-initializers")
# Replies spoken by Fish Audio when a key is set, as the board's CMake has it.
set_property(SOURCE "${MUSE_DIR}/muse_chat_session.cpp" APPEND PROPERTY COMPILE_DEFINITIONS MUSE_FISH_TTS=1)
set_source_files_properties(${NOISE_SRCS} PROPERTIES COMPILE_OPTIONS "-fno-exceptions;-fno-rtti")
set_source_files_properties(${LINK_SRCS} src/sim_link_app.c PROPERTIES INCLUDE_DIRECTORIES "${MAIN_DIR}")
# The IDF's headers bring sdkconfig.h in on the way; the simulator's don't all.
set_property(SOURCE ${LINK_SRCS} APPEND PROPERTY COMPILE_OPTIONS "-include;sdkconfig.h")
set_source_files_properties(src/sim_main.m src/sim_panel.m src/sim_ble.m PROPERTIES COMPILE_OPTIONS "-fobjc-arc")

target_link_libraries(muse_sim_175 PRIVATE lvgl_175 tfpsacrypto Threads::Threads CURL::libcurl ZLIB::ZLIB m
    "-framework AppKit" "-framework MapKit" "-framework CoreLocation" "-framework QuartzCore"
    "-framework AudioToolbox" "-framework CoreBluetooth")
# Bluetooth needs a usage description: embedded in the binary (for runs from a
# terminal) and in "Muse Simulator.app" (run.sh opens that with a window, so
# macOS asks for Bluetooth for the simulator itself).
configure_file("${SIM_DIR}/config/Info.plist.in" "${CMAKE_BINARY_DIR}/Info.plist" @ONLY)
target_link_options(muse_sim_175 PRIVATE "LINKER:-sectcreate,__TEXT,__info_plist,${CMAKE_BINARY_DIR}/Info.plist")
set_property(TARGET muse_sim_175 APPEND PROPERTY LINK_DEPENDS "${CMAKE_BINARY_DIR}/Info.plist")
set(SIM_APP "${CMAKE_BINARY_DIR}/Muse Simulator.app")
add_custom_command(TARGET muse_sim_175 POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E make_directory "${SIM_APP}/Contents/MacOS"
    COMMAND ${CMAKE_COMMAND} -E copy "${CMAKE_BINARY_DIR}/Info.plist" "${SIM_APP}/Contents/Info.plist"
    COMMAND ${CMAKE_COMMAND} -E copy "$<TARGET_FILE:muse_sim_175>" "${SIM_APP}/Contents/MacOS/muse_sim_175"
    COMMAND codesign --force --sign - "${SIM_APP}"
    VERBATIM)
get_filename_component(SIMULATOR_DIR "${SIM_DIR}/.." ABSOLUTE)
target_compile_definitions(muse_sim_175 PRIVATE
    "MUSE_SIM_SIMULATOR_DIR=\"${SIMULATOR_DIR}\""
    "MUSE_SIM_VERSION_FILE=\"${ESP32_DIR}/version.txt\"")
target_compile_options(muse_sim_175 PRIVATE -Wall)

if(MUSE_SIM_SANITIZERS)
    foreach(t muse_sim_175 lvgl_175)
        target_compile_options(${t} PRIVATE -fsanitize=address,undefined -fno-omit-frame-pointer)
        target_link_options(${t} PRIVATE -fsanitize=address,undefined)
    endforeach()
endif()
