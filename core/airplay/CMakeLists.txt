# AirPlay 2 receiver: rbouteiller/airplay-esp32 at 811d5f8 (non-commercial
# licence, LICENSE), trimmed to the receiver and ported to ESP-IDF v6 /
# Mbed TLS 4. Buddy's changes: port/ (sink output, glue, stubs, PSRAM task
# stacks) and settings.c, rtsp_rsa.c, mdns_airplay.c, the AES includes.
set(up src)
idf_component_register(
    SRCS
        port/airplay_buddy.c port/audio_output_buddy.c
        ${up}/alac_magic_cookie.c ${up}/settings.c ${up}/dacp_client.c ${up}/playback_control.c
        ${up}/audio/audio_receiver.c ${up}/audio/audio_stream.c ${up}/audio/audio_stream_realtime.c
        ${up}/audio/audio_stream_buffered.c ${up}/audio/audio_decoder.c ${up}/audio/audio_buffer.c
        ${up}/audio/audio_timing.c ${up}/audio/audio_crypto.c ${up}/audio/audio_resample.c
        ${up}/rtsp/rtsp_server.c ${up}/rtsp/rtsp_conn.c ${up}/rtsp/rtsp_message.c ${up}/rtsp/rtsp_handlers.c
        ${up}/rtsp/rtsp_fairplay.c ${up}/rtsp/rtsp_crypto.c ${up}/rtsp/rtsp_rsa.c ${up}/rtsp/rtsp_events.c
        ${up}/plist/plist_xml.c ${up}/plist/bplist_parser.c ${up}/plist/bplist_builder.c ${up}/plist/base64.c
        ${up}/hap/hap.c ${up}/hap/hap_pair_verify.c ${up}/hap/hap_pair_setup.c ${up}/hap/hap_crypto.c
        ${up}/hap/srp.c ${up}/hap/tlv8.c
        ${up}/network/mdns_airplay.c ${up}/network/ptp_clock.c ${up}/network/ntp_clock.c
        ${up}/network/socket_utils.c
        audio-resampler/resampler.c
    INCLUDE_DIRS include
    LDFRAGMENTS linker.lf
    PRIV_INCLUDE_DIRS port ${up} ${up}/audio ${up}/rtsp ${up}/plist ${up}/hap ${up}/network audio-resampler
    PRIV_REQUIRES nvs_flash esp_netif esp_timer esp_http_client mbedtls lwip esp_ringbuf
)
target_compile_options(${COMPONENT_LIB} PRIVATE
    -include "${CMAKE_CURRENT_LIST_DIR}/port/airplay_port.h"
    -Wno-unused-function -Wno-unused-variable -Wno-format)
set_source_files_properties(audio-resampler/resampler.c PROPERTIES COMPILE_OPTIONS
    "-Wno-calloc-transposed-args;-O3;-ffast-math;-fsingle-precision-constant;-fno-math-errno")
