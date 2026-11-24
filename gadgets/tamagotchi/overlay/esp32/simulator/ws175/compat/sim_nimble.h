#pragma once
/*
 * The part of NimBLE's host API that main/ble_server.c uses, for the simulator
 * (sim_ble.m): its GATT table becomes a CoreBluetooth peripheral service, GAP
 * events and attribute access run on a host task as NimBLE runs them, and
 * notifications go out through CBPeripheralManager. Names, fields and values
 * follow NimBLE's; only what ble_server.c touches is here.
 */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"
#ifdef __cplusplus
extern "C" {
#endif

/* ---- UUIDs ---- */
#define BLE_UUID_TYPE_16 16
#define BLE_UUID_TYPE_32 32
#define BLE_UUID_TYPE_128 128
typedef struct { uint8_t type; } ble_uuid_t;
typedef struct { ble_uuid_t u; uint16_t value; } ble_uuid16_t;
typedef struct { ble_uuid_t u; uint8_t value[16]; } ble_uuid128_t;   /* little-endian */
#define BLE_UUID128_INIT(...) { .u = { .type = BLE_UUID_TYPE_128 }, .value = { __VA_ARGS__ } }
#define BLE_UUID16_INIT(v) { .u = { .type = BLE_UUID_TYPE_16 }, .value = (v) }

/* ---- mbufs: a flat buffer is enough here ---- */
struct os_mbuf {
    uint8_t *data;
    uint16_t len, cap;
};
#define OS_MBUF_PKTLEN(om) ((om)->len)
int os_mbuf_append(struct os_mbuf *om, const void *data, uint16_t len);
int os_mbuf_free_chain(struct os_mbuf *om);
struct os_mbuf *ble_hs_mbuf_from_flat(const void *buf, uint16_t len);
int ble_hs_mbuf_to_flat(const struct os_mbuf *om, void *flat, uint16_t max_len, uint16_t *out_copy_len);

/* ---- errors ---- */
#define BLE_HS_CONN_HANDLE_NONE 0xffff
#define BLE_HS_FOREVER INT32_MAX
#define BLE_HS_EALREADY 2
#define BLE_HS_EINVAL 3
#define BLE_HS_ENOENT 5
#define BLE_HS_ENOMEM 6
#define BLE_HS_ENOTCONN 7
#define BLE_HS_ENOTSUP 8
#define BLE_HS_EBUSY 15
#define BLE_HS_ETIMEOUT 13
#define BLE_HS_EUNKNOWN 17
#define BLE_ATT_ERR_UNLIKELY 0x0e
#define BLE_ATT_ERR_INSUFFICIENT_RES 0x11
#define BLE_ERR_REM_USER_CONN_TERM 0x13

/* ---- GATT server ---- */
#define BLE_GATT_SVC_TYPE_END 0
#define BLE_GATT_SVC_TYPE_PRIMARY 1
#define BLE_GATT_SVC_TYPE_SECONDARY 2
#define BLE_GATT_CHR_F_BROADCAST 0x0001
#define BLE_GATT_CHR_F_READ 0x0002
#define BLE_GATT_CHR_F_WRITE_NO_RSP 0x0004
#define BLE_GATT_CHR_F_WRITE 0x0008
#define BLE_GATT_CHR_F_NOTIFY 0x0010
#define BLE_GATT_CHR_F_INDICATE 0x0020
#define BLE_GATT_ACCESS_OP_READ_CHR 0
#define BLE_GATT_ACCESS_OP_WRITE_CHR 1
#define BLE_GATT_ACCESS_OP_READ_DSC 2
#define BLE_GATT_ACCESS_OP_WRITE_DSC 3

struct ble_gatt_chr_def;
struct ble_gatt_dsc_def;
struct ble_gatt_access_ctxt {
    uint8_t op;
    struct os_mbuf *om;
    union {
        const struct ble_gatt_chr_def *chr;
        const struct ble_gatt_dsc_def *dsc;
    };
};
typedef int ble_gatt_access_fn(uint16_t conn_handle, uint16_t attr_handle, struct ble_gatt_access_ctxt *ctxt,
                               void *arg);
struct ble_gatt_dsc_def {
    const ble_uuid_t *uuid;
    uint8_t att_flags;
    uint8_t min_key_size;
    ble_gatt_access_fn *access_cb;
    void *arg;
};
struct ble_gatt_chr_def {
    const ble_uuid_t *uuid;
    ble_gatt_access_fn *access_cb;
    void *arg;
    struct ble_gatt_dsc_def *descriptors;
    uint16_t flags;
    uint8_t min_key_size;
    uint16_t *val_handle;
};
struct ble_gatt_svc_def {
    uint8_t type;
    const ble_uuid_t *uuid;
    const struct ble_gatt_svc_def **includes;
    const struct ble_gatt_chr_def *characteristics;
};
int ble_gatts_count_cfg(const struct ble_gatt_svc_def *defs);
int ble_gatts_add_svcs(const struct ble_gatt_svc_def *svcs);
int ble_gatts_notify_custom(uint16_t conn_handle, uint16_t att_handle, struct os_mbuf *om);
void ble_svc_gap_init(void);
void ble_svc_gatt_init(void);
int ble_svc_gap_device_name_set(const char *name);

/* ---- GAP ---- */
#define BLE_OWN_ADDR_PUBLIC 0
#define BLE_ADDR_PUBLIC 0
#define BLE_GAP_CONN_MODE_NON 0
#define BLE_GAP_CONN_MODE_DIR 1
#define BLE_GAP_CONN_MODE_UND 2
#define BLE_GAP_DISC_MODE_NON 0
#define BLE_GAP_DISC_MODE_LTD 1
#define BLE_GAP_DISC_MODE_GEN 2
#define BLE_GAP_ADV_ITVL_MS(t) ((t) * 1000 / 625)
#define BLE_HS_ADV_F_DISC_LTD 0x01
#define BLE_HS_ADV_F_DISC_GEN 0x02
#define BLE_HS_ADV_F_BREDR_UNSUP 0x04

#define BLE_GAP_EVENT_CONNECT 0
#define BLE_GAP_EVENT_DISCONNECT 1
#define BLE_GAP_EVENT_ADV_COMPLETE 9
#define BLE_GAP_EVENT_SUBSCRIBE 14
#define BLE_GAP_EVENT_MTU 15

typedef struct { uint8_t type; uint8_t val[6]; } ble_addr_t;
struct ble_gap_conn_desc {
    uint16_t conn_handle;
    ble_addr_t peer_id_addr;
};
struct ble_gap_event {
    uint8_t type;
    union {
        struct { int status; uint16_t conn_handle; } connect;
        struct { int reason; struct ble_gap_conn_desc conn; } disconnect;
        struct { int reason; } adv_complete;
        struct {
            uint16_t conn_handle;
            uint16_t attr_handle;
            uint8_t reason;
            uint8_t prev_notify : 1, cur_notify : 1, prev_indicate : 1, cur_indicate : 1;
        } subscribe;
        struct { uint16_t conn_handle; uint16_t channel_id; uint16_t value; } mtu;
    };
};
typedef int ble_gap_event_fn(struct ble_gap_event *event, void *arg);
struct ble_gap_adv_params {
    uint8_t conn_mode, disc_mode;
    uint16_t itvl_min, itvl_max;
    uint8_t channel_map, filter_policy, high_duty_cycle;
};
struct ble_hs_adv_fields {
    uint8_t flags;
    const ble_uuid16_t *uuids16;
    uint8_t num_uuids16;
    unsigned uuids16_is_complete : 1;
    const ble_uuid128_t *uuids128;
    uint8_t num_uuids128;
    unsigned uuids128_is_complete : 1;
    const uint8_t *name;
    uint8_t name_len;
    unsigned name_is_complete : 1;
    const uint8_t *mfg_data;
    uint8_t mfg_data_len;
    int8_t tx_pwr_lvl;
    unsigned tx_pwr_lvl_is_present : 1;
};
int ble_gap_adv_set_fields(const struct ble_hs_adv_fields *adv_fields);
int ble_gap_adv_rsp_set_fields(const struct ble_hs_adv_fields *rsp_fields);
int ble_gap_adv_start(uint8_t own_addr_type, const ble_addr_t *direct_addr, int32_t duration_ms,
                      const struct ble_gap_adv_params *adv_params, ble_gap_event_fn *cb, void *cb_arg);
int ble_gap_adv_stop(void);
int ble_gap_adv_active(void);
int ble_gap_terminate(uint16_t conn_handle, uint8_t hci_reason);
int ble_hs_util_ensure_addr(int prefer_random);
int ble_hs_id_copy_addr(uint8_t id_addr_type, uint8_t *out_id_addr, int *out_is_nrpa);

/* ---- host config ---- */
typedef void ble_hs_sync_fn(void);
typedef void ble_hs_reset_fn(int reason);
struct ble_hs_cfg {
    ble_hs_sync_fn *sync_cb;
    ble_hs_reset_fn *reset_cb;
};
extern struct ble_hs_cfg ble_hs_cfg;

/* ---- the host task's event queue ---- */
struct ble_npl_event;
typedef void ble_npl_event_fn(struct ble_npl_event *ev);
struct ble_npl_event {
    ble_npl_event_fn *fn;
    void *arg;
    struct ble_npl_event *next;
    bool queued;
};
struct ble_npl_eventq;
void ble_npl_event_init(struct ble_npl_event *ev, ble_npl_event_fn *fn, void *arg);
void ble_npl_event_deinit(struct ble_npl_event *ev);
void *ble_npl_event_get_arg(struct ble_npl_event *ev);
void ble_npl_eventq_put(struct ble_npl_eventq *evq, struct ble_npl_event *ev);
struct ble_npl_eventq *nimble_port_get_dflt_eventq(void);

/* ---- port ---- */
esp_err_t nimble_port_init(void);
esp_err_t nimble_port_deinit(void);
void nimble_port_run(void);
int nimble_port_stop(void);
void nimble_port_freertos_init(void (*host_task_fn)(void *));
void nimble_port_freertos_deinit(void);

/* ---- controller (esp_bt.h) ---- */
typedef enum { ESP_BT_MODE_IDLE = 0, ESP_BT_MODE_BLE = 1, ESP_BT_MODE_CLASSIC_BT = 2, ESP_BT_MODE_BTDM = 3 } esp_bt_mode_t;
esp_err_t esp_bt_mem_release(esp_bt_mode_t mode);

/* ---- the simulator's side (sim_ble.m) ---- */
/* Whether the Mac's Bluetooth carries the GATT server (off: --no-ble, or
 * headless without --ble); the server then runs with nobody to connect. */
void sim_ble_set_enabled(bool on);
bool sim_ble_enabled(void);
/* "poweredOn", "unauthorized", "off", ... for the panel and sim.status. */
const char *sim_ble_radio_state(void);

#ifdef __cplusplus
}
#endif
