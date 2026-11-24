/*
 * NimBLE's host API (the part main/ble_server.c uses, compat/sim_nimble.h) on
 * the Mac's own Bluetooth, so the Muse app on a phone finds the simulator and
 * pairs with it through Link's real GATT server, pairing and provisioning code.
 *
 *  - The GATT table ble_server.c registers becomes a CBPeripheralManager
 *    service, characteristic for characteristic (UUIDs, read / write /
 *    write-without-response / notify), and it advertises the name and service
 *    UUID ble_server.c asks for.
 *  - As in NimBLE, GAP events and attribute access run on the host task
 *    (nimble_port_run): reads answer with what the access callback appends,
 *    writes hand it the bytes, and ble_gatts_notify_custom sends a
 *    notification to the connected phone.
 *  - CoreBluetooth has no connection events for a peripheral, so the first
 *    request or subscription from a phone is its CONNECT (followed by its MTU,
 *    the notification size it allows plus the ATT header), and its
 *    unsubscribing (which it does as it disconnects) is its DISCONNECT. A Mac
 *    can't drop a central: ble_gap_terminate ends the session on this side and
 *    ignores that phone until it subscribes again.
 *  - What macOS doesn't let a peripheral advertise (manufacturer data, flags)
 *    is left out; the name and the 128-bit service UUID are what the app
 *    scans for.
 *
 * With Bluetooth off for the simulator (--no-ble, or headless without --ble)
 * the same host runs with a virtual phone instead, driven from the console:
 * sim.ble=connect|disconnect, sim.ble.mtu=N, sim.ble.sub=0|1,
 * sim.ble.write=HEX, sim.ble.read; notifications print as "@ble.notify HEX".
 * The bytes are the GATT values as sent (setup records are encrypted).
 */
#import <CoreBluetooth/CoreBluetooth.h>
#import <Foundation/Foundation.h>

#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_log.h"
#include "esp_mac.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "sim_nimble.h"

static const char *TAG = "sim_ble";

/* ======================= mbufs ======================= */

static struct os_mbuf *mbuf_new(uint16_t cap)
{
    struct os_mbuf *om = calloc(1, sizeof(*om));
    if (!om) return NULL;
    om->cap = cap ? cap : 16;
    om->data = malloc(om->cap);
    if (!om->data) {
        free(om);
        return NULL;
    }
    return om;
}

int os_mbuf_append(struct os_mbuf *om, const void *data, uint16_t len)
{
    if (!om) return BLE_HS_EINVAL;
    if ((size_t)om->len + len > 0xffff) return BLE_HS_ENOMEM;
    if (om->len + len > om->cap) {
        uint16_t cap = (uint16_t)((om->len + len) * 2 > 0xffff ? 0xffff : (om->len + len) * 2);
        uint8_t *p = realloc(om->data, cap);
        if (!p) return BLE_HS_ENOMEM;
        om->data = p;
        om->cap = cap;
    }
    memcpy(om->data + om->len, data, len);
    om->len += len;
    return 0;
}

int os_mbuf_free_chain(struct os_mbuf *om)
{
    if (om) {
        free(om->data);
        free(om);
    }
    return 0;
}

struct os_mbuf *ble_hs_mbuf_from_flat(const void *buf, uint16_t len)
{
    struct os_mbuf *om = mbuf_new(len);
    if (om && len) os_mbuf_append(om, buf, len);
    return om;
}

int ble_hs_mbuf_to_flat(const struct os_mbuf *om, void *flat, uint16_t max_len, uint16_t *out_copy_len)
{
    uint16_t n = om->len < max_len ? om->len : max_len;
    memcpy(flat, om->data, n);
    if (out_copy_len) *out_copy_len = n;
    return n < om->len ? BLE_HS_EINVAL : 0;
}

/* ======================= the host task's queue ======================= */

struct ble_npl_eventq {
    pthread_mutex_t lock;
    pthread_cond_t cond;
    struct ble_npl_event *head, *tail;
};

static struct ble_npl_eventq s_q = { PTHREAD_MUTEX_INITIALIZER, PTHREAD_COND_INITIALIZER, NULL, NULL };
static volatile bool s_stop;

void ble_npl_event_init(struct ble_npl_event *ev, ble_npl_event_fn *fn, void *arg)
{
    memset(ev, 0, sizeof(*ev));
    ev->fn = fn;
    ev->arg = arg;
}

void ble_npl_event_deinit(struct ble_npl_event *ev) { (void)ev; }
void *ble_npl_event_get_arg(struct ble_npl_event *ev) { return ev->arg; }
struct ble_npl_eventq *nimble_port_get_dflt_eventq(void) { return &s_q; }

void ble_npl_eventq_put(struct ble_npl_eventq *q, struct ble_npl_event *ev)
{
    pthread_mutex_lock(&q->lock);
    if (!ev->queued) {
        ev->queued = true;
        ev->next = NULL;
        if (q->tail) q->tail->next = ev;
        else q->head = ev;
        q->tail = ev;
        pthread_cond_signal(&q->cond);
    }
    pthread_mutex_unlock(&q->lock);
}

/* Work the simulator queues for the host task: an event that frees itself. */
typedef struct {
    struct ble_npl_event ev;
    void (*fn)(void *ctx);
    void *ctx;
} job_t;

static void job_run(struct ble_npl_event *ev)
{
    job_t *j = ev->arg;
    j->fn(j->ctx);
    free(j);
}

static void host_post(void (*fn)(void *ctx), void *ctx)
{
    job_t *j = calloc(1, sizeof(*j));
    if (!j) return;
    j->fn = fn;
    j->ctx = ctx;
    ble_npl_event_init(&j->ev, job_run, j);
    ble_npl_eventq_put(&s_q, &j->ev);
}

esp_err_t nimble_port_init(void)
{
    s_stop = false;
    return ESP_OK;
}

void nimble_port_run(void)
{
    for (;;) {
        pthread_mutex_lock(&s_q.lock);
        while (!s_q.head && !s_stop) pthread_cond_wait(&s_q.cond, &s_q.lock);
        if (s_stop) {
            pthread_mutex_unlock(&s_q.lock);
            return;
        }
        struct ble_npl_event *ev = s_q.head;
        s_q.head = ev->next;
        if (!s_q.head) s_q.tail = NULL;
        ev->queued = false;
        pthread_mutex_unlock(&s_q.lock);
        ev->fn(ev);
    }
}

static TaskHandle_t s_host;

void nimble_port_freertos_init(void (*host_task_fn)(void *))
{
    xTaskCreate(host_task_fn, "nimble_host", 8192, NULL, 5, &s_host);
    extern void sim_ble_host_started(void);
    sim_ble_host_started();
}

void nimble_port_freertos_deinit(void)
{
    vTaskDelete(NULL);
}

esp_err_t esp_bt_mem_release(esp_bt_mode_t mode)
{
    (void)mode;
    return ESP_OK;
}

/* ======================= GATT table ======================= */

#define MAX_SVCS 4
#define MAX_CHRS 16

typedef struct {
    const struct ble_gatt_chr_def *def;
    uint16_t handle;
    void *cb;   /* CBMutableCharacteristic, retained via s_cb_chrs */
} chr_t;

static const struct ble_gatt_svc_def *s_svcs[MAX_SVCS];
static int s_nsvcs;
static chr_t s_chrs[MAX_CHRS];
static int s_nchrs;
static uint16_t s_next_handle = 1;
struct ble_hs_cfg ble_hs_cfg;

int ble_gatts_count_cfg(const struct ble_gatt_svc_def *defs)
{
    return defs ? 0 : BLE_HS_EINVAL;
}

int ble_gatts_add_svcs(const struct ble_gatt_svc_def *svcs)
{
    for (const struct ble_gatt_svc_def *s = svcs; s && s->type != BLE_GATT_SVC_TYPE_END; s++) {
        if (s_nsvcs == MAX_SVCS) return BLE_HS_ENOMEM;
        bool known = false;
        for (int i = 0; i < s_nsvcs; i++) known |= s_svcs[i] == s;
        if (known) continue;
        s_svcs[s_nsvcs++] = s;
        s_next_handle++;   /* the service declaration */
        for (const struct ble_gatt_chr_def *c = s->characteristics; c && c->uuid; c++) {
            if (s_nchrs == MAX_CHRS) return BLE_HS_ENOMEM;
            s_next_handle++;   /* its declaration */
            chr_t *ch = &s_chrs[s_nchrs++];
            ch->def = c;
            ch->handle = s_next_handle++;
            if (c->val_handle) *c->val_handle = ch->handle;
            if (c->flags & (BLE_GATT_CHR_F_NOTIFY | BLE_GATT_CHR_F_INDICATE)) s_next_handle++;   /* CCCD */
        }
    }
    return 0;
}

void ble_svc_gap_init(void) {}
void ble_svc_gatt_init(void) {}

static char s_gap_name[32];
int ble_svc_gap_device_name_set(const char *name)
{
    snprintf(s_gap_name, sizeof(s_gap_name), "%s", name ? name : "");
    return 0;
}

static CBUUID *cb_uuid(const ble_uuid_t *u)
{
    if (u->type == BLE_UUID_TYPE_16) {
        uint16_t v = ((const ble_uuid16_t *)u)->value;
        uint8_t be[2] = { (uint8_t)(v >> 8), (uint8_t)v };
        return [CBUUID UUIDWithData:[NSData dataWithBytes:be length:2]];
    }
    const uint8_t *le = ((const ble_uuid128_t *)u)->value;
    uint8_t be[16];
    for (int i = 0; i < 16; i++) be[i] = le[15 - i];
    return [CBUUID UUIDWithData:[NSData dataWithBytes:be length:16]];
}

/* ======================= GAP ======================= */

static ble_gap_event_fn *s_gap_cb;
static void *s_gap_arg;
static volatile bool s_adv_on;      /* ble_server.c wants advertising */
static char s_adv_name[32];
static CBUUID *s_adv_uuid;
static volatile uint16_t s_conn = BLE_HS_CONN_HANDLE_NONE;
static uint16_t s_next_conn = 1;
static volatile uint16_t s_mtu = 23;
static volatile bool s_enabled = true;
static volatile bool s_synced;

static void gap_send(struct ble_gap_event *ev)
{
    if (s_gap_cb) s_gap_cb(ev, s_gap_arg);
}

int ble_gap_adv_set_fields(const struct ble_hs_adv_fields *f)
{
    if (f->num_uuids128) s_adv_uuid = cb_uuid(&f->uuids128[0].u);
    if (f->name_len) snprintf(s_adv_name, sizeof(s_adv_name), "%.*s", (int)f->name_len, (const char *)f->name);
    return 0;
}

int ble_gap_adv_rsp_set_fields(const struct ble_hs_adv_fields *f)
{
    return ble_gap_adv_set_fields(f);
}

static void cb_apply_advertising(void);

int ble_gap_adv_start(uint8_t own_addr_type, const ble_addr_t *direct_addr, int32_t duration_ms,
                      const struct ble_gap_adv_params *p, ble_gap_event_fn *cb, void *cb_arg)
{
    (void)own_addr_type; (void)direct_addr; (void)duration_ms; (void)p;
    if (s_adv_on) return BLE_HS_EALREADY;
    s_gap_cb = cb;
    s_gap_arg = cb_arg;
    s_adv_on = true;
    cb_apply_advertising();
    return 0;
}

int ble_gap_adv_stop(void)
{
    if (!s_adv_on) return BLE_HS_EALREADY;
    s_adv_on = false;
    cb_apply_advertising();
    return 0;
}

int ble_gap_adv_active(void) { return s_adv_on; }

int ble_hs_util_ensure_addr(int prefer_random)
{
    (void)prefer_random;
    return 0;
}

int ble_hs_id_copy_addr(uint8_t id_addr_type, uint8_t *out, int *out_is_nrpa)
{
    (void)id_addr_type;
    uint8_t mac[6];
    esp_read_mac(mac, ESP_MAC_BT);
    for (int i = 0; i < 6; i++) out[i] = mac[5 - i];   /* little-endian, as NimBLE */
    if (out_is_nrpa) *out_is_nrpa = 0;
    return 0;
}

/* ---- connection events, on the host task ---- */

typedef struct {
    int kind;           /* 0 connect, 1 disconnect, 2 subscribe, 3 mtu */
    uint16_t conn, value;
    bool on;
} gap_job_t;

static void gap_job(void *ctx)
{
    gap_job_t *g = ctx;
    struct ble_gap_event ev;
    memset(&ev, 0, sizeof(ev));
    switch (g->kind) {
    case 0:
        ev.type = BLE_GAP_EVENT_CONNECT;
        ev.connect.status = 0;
        ev.connect.conn_handle = g->conn;
        s_adv_on = false;   /* a connection ends NimBLE's advertising */
        cb_apply_advertising();
        break;
    case 1:
        ev.type = BLE_GAP_EVENT_DISCONNECT;
        ev.disconnect.reason = BLE_ERR_REM_USER_CONN_TERM;
        ev.disconnect.conn.conn_handle = g->conn;
        break;
    case 2:
        ev.type = BLE_GAP_EVENT_SUBSCRIBE;
        ev.subscribe.conn_handle = g->conn;
        ev.subscribe.attr_handle = g->value;
        ev.subscribe.cur_notify = g->on;
        ev.subscribe.prev_notify = !g->on;
        break;
    default:
        ev.type = BLE_GAP_EVENT_MTU;
        ev.mtu.conn_handle = g->conn;
        ev.mtu.value = g->value;
        break;
    }
    gap_send(&ev);
    free(g);
}

static void post_gap(int kind, uint16_t conn, uint16_t value, bool on)
{
    gap_job_t *g = calloc(1, sizeof(*g));
    if (!g) return;
    g->kind = kind;
    g->conn = conn;
    g->value = value;
    g->on = on;
    host_post(gap_job, g);
}

static uint16_t open_connection(uint16_t mtu)
{
    uint16_t c = s_next_conn++;
    if (s_next_conn == BLE_HS_CONN_HANDLE_NONE) s_next_conn = 1;
    s_conn = c;
    s_mtu = mtu;
    post_gap(0, c, 0, false);
    post_gap(3, c, mtu, false);
    return c;
}

static void close_connection(void)
{
    uint16_t c = s_conn;
    if (c == BLE_HS_CONN_HANDLE_NONE) return;
    s_conn = BLE_HS_CONN_HANDLE_NONE;
    post_gap(1, c, 0, false);
}

/* ---- attribute access, on the host task ---- */

static chr_t *chr_by_handle(uint16_t h)
{
    for (int i = 0; i < s_nchrs; i++) {
        if (s_chrs[i].handle == h) return &s_chrs[i];
    }
    return NULL;
}

static int chr_access(chr_t *ch, uint16_t conn, uint8_t op, struct os_mbuf *om)
{
    if (!ch->def->access_cb) return BLE_ATT_ERR_UNLIKELY;
    struct ble_gatt_access_ctxt ctxt;
    memset(&ctxt, 0, sizeof(ctxt));
    ctxt.op = op;
    ctxt.om = om;
    ctxt.chr = ch->def;
    return ch->def->access_cb(conn, ch->handle, &ctxt, ch->def->arg);
}

static void virtual_notify(const uint8_t *data, size_t len);
static int cb_notify(chr_t *ch, const uint8_t *data, size_t len);

int ble_gatts_notify_custom(uint16_t conn, uint16_t att_handle, struct os_mbuf *om)
{
    int rc = 0;
    chr_t *ch = chr_by_handle(att_handle);
    if (!ch) rc = BLE_HS_ENOENT;
    else if (conn == BLE_HS_CONN_HANDLE_NONE || conn != s_conn) rc = BLE_HS_ENOTCONN;
    else if (!s_enabled) virtual_notify(om->data, om->len);
    else rc = cb_notify(ch, om->data, om->len);
    os_mbuf_free_chain(om);
    return rc;
}

/* ======================= CoreBluetooth ======================= */

static void cb_terminate(void);

int ble_gap_terminate(uint16_t conn_handle, uint8_t hci_reason)
{
    (void)hci_reason;
    if (conn_handle == BLE_HS_CONN_HANDLE_NONE || conn_handle != s_conn) return BLE_HS_ENOTCONN;
    if (s_enabled) cb_terminate();
    close_connection();
    return 0;
}

@interface SimBle : NSObject <CBPeripheralManagerDelegate>
@property(nonatomic, strong) CBPeripheralManager *pm;
@property(nonatomic, strong) dispatch_queue_t q;
@property(nonatomic, strong) NSMutableArray<CBMutableService *> *services;
@property(nonatomic, strong) NSMutableDictionary<NSNumber *, CBMutableCharacteristic *> *chars;
@property(nonatomic, strong) CBCentral *central;          /* the phone holding the session */
@property(nonatomic, strong) NSMutableSet<NSUUID *> *dropped;   /* terminated, until they subscribe again */
@property(nonatomic, strong) dispatch_semaphore_t ready;
@property(nonatomic) int servicesPending;
@property(nonatomic) bool advertising;
@end

static SimBle *s_ble;
static char s_radio[24] = "off";

static void sync_job(void *ctx)
{
    (void)ctx;
    if (s_synced) return;
    s_synced = true;
    if (ble_hs_cfg.sync_cb) ble_hs_cfg.sync_cb();
}

static void reset_job(void *ctx)
{
    (void)ctx;
    if (!s_synced) return;
    s_synced = false;
    if (ble_hs_cfg.reset_cb) ble_hs_cfg.reset_cb(1);
}

@implementation SimBle

- (instancetype)init
{
    if ((self = [super init])) {
        _q = dispatch_queue_create("sim.ble", DISPATCH_QUEUE_SERIAL);
        _services = [NSMutableArray new];
        _chars = [NSMutableDictionary new];
        _dropped = [NSMutableSet new];
        _ready = dispatch_semaphore_create(0);
        _pm = [[CBPeripheralManager alloc] initWithDelegate:self queue:_q options:nil];
    }
    return self;
}

- (void)buildServices
{
    [self.pm removeAllServices];
    [self.services removeAllObjects];
    [self.chars removeAllObjects];
    for (int i = 0; i < s_nsvcs; i++) {
        const struct ble_gatt_svc_def *s = s_svcs[i];
        if (!s->characteristics || !s->characteristics[0].uuid) continue;   /* an empty table (factory test) */
        CBMutableService *svc = [[CBMutableService alloc] initWithType:cb_uuid(s->uuid)
                                                               primary:s->type == BLE_GATT_SVC_TYPE_PRIMARY];
        NSMutableArray *list = [NSMutableArray new];
        for (int k = 0; k < s_nchrs; k++) {
            const struct ble_gatt_chr_def *c = s_chrs[k].def;
            bool mine = false;
            for (const struct ble_gatt_chr_def *x = s->characteristics; x && x->uuid; x++) mine |= x == c;
            if (!mine) continue;
            CBCharacteristicProperties props = 0;
            CBAttributePermissions perms = 0;
            if (c->flags & BLE_GATT_CHR_F_READ) { props |= CBCharacteristicPropertyRead; perms |= CBAttributePermissionsReadable; }
            if (c->flags & BLE_GATT_CHR_F_WRITE) { props |= CBCharacteristicPropertyWrite; perms |= CBAttributePermissionsWriteable; }
            if (c->flags & BLE_GATT_CHR_F_WRITE_NO_RSP) {
                props |= CBCharacteristicPropertyWriteWithoutResponse;
                perms |= CBAttributePermissionsWriteable;
            }
            if (c->flags & BLE_GATT_CHR_F_NOTIFY) props |= CBCharacteristicPropertyNotify;
            if (c->flags & BLE_GATT_CHR_F_INDICATE) props |= CBCharacteristicPropertyIndicate;
            CBMutableCharacteristic *mc = [[CBMutableCharacteristic alloc] initWithType:cb_uuid(c->uuid)
                                                                             properties:props
                                                                                  value:nil
                                                                            permissions:perms];
            self.chars[@(s_chrs[k].handle)] = mc;
            [list addObject:mc];
        }
        svc.characteristics = list;
        [self.services addObject:svc];
    }
    self.servicesPending = (int)self.services.count;
    for (CBMutableService *svc in self.services) [self.pm addService:svc];
    if (!self.servicesPending) host_post(sync_job, NULL);
}

- (void)applyAdvertising
{
    bool want = s_adv_on && s_synced && self.pm.state == CBManagerStatePoweredOn;
    if (want && !self.advertising) {
        NSMutableDictionary *d = [NSMutableDictionary new];
        d[CBAdvertisementDataLocalNameKey] = [NSString stringWithUTF8String:s_adv_name[0] ? s_adv_name : s_gap_name];
        if (s_adv_uuid) d[CBAdvertisementDataServiceUUIDsKey] = @[ s_adv_uuid ];
        [self.pm startAdvertising:d];
        self.advertising = true;
    } else if (!want && self.advertising) {
        [self.pm stopAdvertising];
        self.advertising = false;
    }
}

- (void)peripheralManagerDidUpdateState:(CBPeripheralManager *)pm
{
    const char *st = "unknown";
    switch (pm.state) {
    case CBManagerStatePoweredOn: st = "poweredOn"; break;
    case CBManagerStatePoweredOff: st = "off"; break;
    case CBManagerStateUnauthorized: st = "unauthorized"; break;
    case CBManagerStateUnsupported: st = "unsupported"; break;
    case CBManagerStateResetting: st = "resetting"; break;
    default: break;
    }
    snprintf(s_radio, sizeof(s_radio), "%s", st);
    ESP_LOGI(TAG, "Mac Bluetooth: %s", st);
    if (pm.state == CBManagerStateUnauthorized) {
        ESP_LOGW(TAG, "Bluetooth isn't allowed for the simulator: System Settings > Privacy & Security > "
                      "Bluetooth (run it as Muse Simulator.app, or allow the terminal it runs in)");
    }
    if (pm.state == CBManagerStatePoweredOn) {
        [self buildServices];
    } else {
        self.advertising = false;
        if (self.central) {
            self.central = nil;
            close_connection();
        }
        host_post(reset_job, NULL);
    }
}

- (void)peripheralManager:(CBPeripheralManager *)pm didAddService:(CBService *)service error:(NSError *)error
{
    if (error) ESP_LOGE(TAG, "GATT service %s: %s", service.UUID.UUIDString.UTF8String, error.localizedDescription.UTF8String);
    if (--self.servicesPending == 0) host_post(sync_job, NULL);
}

- (void)peripheralManagerDidStartAdvertising:(CBPeripheralManager *)pm error:(NSError *)error
{
    if (error) {
        ESP_LOGE(TAG, "advertising: %s", error.localizedDescription.UTF8String);
        self.advertising = false;
    } else {
        ESP_LOGI(TAG, "advertising on the Mac's Bluetooth as %s", s_adv_name);
    }
}

- (uint16_t)handleOf:(CBCharacteristic *)c
{
    for (NSNumber *h in self.chars) {
        if (self.chars[h] == c) return h.unsignedShortValue;
    }
    return 0;
}

/* The phone holding the session, made so by its first request; false for another. */
- (bool)admit:(CBCentral *)central
{
    if (self.central && [self.central.identifier isEqual:central.identifier]) return true;
    if (self.central || [self.dropped containsObject:central.identifier]) return false;
    self.central = central;
    uint16_t mtu = (uint16_t)(central.maximumUpdateValueLength + 3);
    ESP_LOGI(TAG, "phone connected (notifications up to %d bytes)", (int)central.maximumUpdateValueLength);
    open_connection(mtu);
    return true;
}

- (void)peripheralManager:(CBPeripheralManager *)pm
                         central:(CBCentral *)central
    didSubscribeToCharacteristic:(CBCharacteristic *)characteristic
{
    [self.dropped removeObject:central.identifier];
    if (![self admit:central]) return;
    post_gap(2, s_conn, [self handleOf:characteristic], true);
}

- (void)peripheralManager:(CBPeripheralManager *)pm
                             central:(CBCentral *)central
    didUnsubscribeFromCharacteristic:(CBCharacteristic *)characteristic
{
    [self.dropped removeObject:central.identifier];
    if (!self.central || ![self.central.identifier isEqual:central.identifier]) return;
    post_gap(2, s_conn, [self handleOf:characteristic], false);
    ESP_LOGI(TAG, "phone disconnected");
    self.central = nil;
    close_connection();
}

typedef struct {
    uint16_t conn, handle;
    uint8_t *data;
    size_t len;
} write_job_t;

static void write_job(void *ctx)
{
    write_job_t *w = ctx;
    chr_t *ch = chr_by_handle(w->handle);
    if (ch && w->conn == s_conn) {
        struct os_mbuf *om = ble_hs_mbuf_from_flat(w->data, (uint16_t)w->len);
        if (om) {
            chr_access(ch, w->conn, BLE_GATT_ACCESS_OP_WRITE_CHR, om);
            os_mbuf_free_chain(om);
        }
    }
    free(w->data);
    free(w);
}

static void post_write(uint16_t handle, const void *data, size_t len)
{
    write_job_t *w = calloc(1, sizeof(*w));
    if (!w) return;
    w->conn = s_conn;
    w->handle = handle;
    w->len = len;
    w->data = malloc(len ? len : 1);
    if (len) memcpy(w->data, data, len);
    host_post(write_job, w);
}

- (void)peripheralManager:(CBPeripheralManager *)pm didReceiveWriteRequests:(NSArray<CBATTRequest *> *)requests
{
    CBATTRequest *first = requests.firstObject;
    if (!first || ![self admit:first.central]) {
        if (first) [pm respondToRequest:first withResult:CBATTErrorUnlikelyError];
        return;
    }
    /* One characteristic's value, maybe in pieces (a long write). */
    NSMutableData *value = [NSMutableData new];
    for (CBATTRequest *r in requests) {
        NSUInteger end = r.offset + r.value.length;
        if (end > value.length) value.length = end;
        [value replaceBytesInRange:NSMakeRange(r.offset, r.value.length) withBytes:r.value.bytes];
    }
    uint16_t h = [self handleOf:first.characteristic];
    if (h) post_write(h, value.bytes, value.length);
    [pm respondToRequest:first withResult:h ? CBATTErrorSuccess : CBATTErrorAttributeNotFound];
}

typedef struct {
    uint16_t conn, handle;
    void *keep;   /* the request, retained across the host task */
} read_job_t;

static void read_job(void *ctx)
{
    read_job_t *r = ctx;
    CBATTRequest *req = (__bridge_transfer CBATTRequest *)r->keep;
    chr_t *ch = chr_by_handle(r->handle);
    struct os_mbuf *om = mbuf_new(64);
    int rc = ch && om && r->conn == s_conn ? chr_access(ch, r->conn, BLE_GATT_ACCESS_OP_READ_CHR, om) : BLE_ATT_ERR_UNLIKELY;
    NSData *all = rc == 0 && om ? [NSData dataWithBytes:om->data length:om->len] : nil;
    os_mbuf_free_chain(om);
    SimBle *b = s_ble;
    dispatch_async(b.q, ^{
        if (!all) {
            [b.pm respondToRequest:req withResult:CBATTErrorUnlikelyError];
        } else if (req.offset > all.length) {
            [b.pm respondToRequest:req withResult:CBATTErrorInvalidOffset];
        } else {
            req.value = [all subdataWithRange:NSMakeRange(req.offset, all.length - req.offset)];
            [b.pm respondToRequest:req withResult:CBATTErrorSuccess];
        }
    });
    free(r);
}

- (void)peripheralManager:(CBPeripheralManager *)pm didReceiveReadRequest:(CBATTRequest *)request
{
    uint16_t h = [self handleOf:request.characteristic];
    if (!h || ![self admit:request.central]) {
        [pm respondToRequest:request withResult:h ? CBATTErrorUnlikelyError : CBATTErrorAttributeNotFound];
        return;
    }
    read_job_t *r = calloc(1, sizeof(*r));
    if (!r) {
        [pm respondToRequest:request withResult:CBATTErrorInsufficientResources];
        return;
    }
    r->conn = s_conn;
    r->handle = h;
    r->keep = (__bridge_retained void *)request;
    host_post(read_job, r);
}

- (void)peripheralManagerIsReadyToUpdateSubscribers:(CBPeripheralManager *)pm
{
    dispatch_semaphore_signal(self.ready);
}

@end

static int cb_notify(chr_t *ch, const uint8_t *data, size_t len)
{
    SimBle *b = s_ble;
    if (!b) return BLE_HS_ENOTCONN;
    NSData *value = [NSData dataWithBytes:data length:len];
    for (int attempt = 0; attempt < 20; attempt++) {
        __block int state = 0;   /* 0 sent, 1 queue full, 2 no phone */
        dispatch_sync(b.q, ^{
            CBMutableCharacteristic *mc = b.chars[@(ch->handle)];
            if (!b.central || !mc) {
                state = 2;
                return;
            }
            state = [b.pm updateValue:value forCharacteristic:mc onSubscribedCentrals:@[ b.central ]] ? 0 : 1;
        });
        if (state == 0) return 0;
        if (state == 2) return BLE_HS_ENOTCONN;
        dispatch_semaphore_wait(b.ready, dispatch_time(DISPATCH_TIME_NOW, 250 * NSEC_PER_MSEC));
    }
    ESP_LOGW(TAG, "notification not sent: the phone isn't taking them");
    return BLE_HS_ETIMEOUT;
}

static void cb_terminate(void)
{
    SimBle *b = s_ble;
    if (!b) return;
    dispatch_sync(b.q, ^{
        if (b.central) [b.dropped addObject:b.central.identifier];
        b.central = nil;
    });
}

static void cb_apply_advertising(void)
{
    SimBle *b = s_ble;
    if (!b) return;
    dispatch_async(b.q, ^{
        [b applyAdvertising];
    });
}

/* ======================= start / stop ======================= */

static void virtual_sync(void *ctx)
{
    (void)ctx;
    sync_job(NULL);
}

void sim_ble_host_started(void)
{
    if (!s_enabled) {
        snprintf(s_radio, sizeof(s_radio), "virtual");
        ESP_LOGI(TAG, "Bluetooth off for the simulator: a virtual phone on the console (sim.ble=...)");
        host_post(virtual_sync, NULL);
        return;
    }
    if (!s_ble) {
        dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{
            s_ble = [SimBle new];
        });
    } else {
        dispatch_async(s_ble.q, ^{
            if (s_ble.pm.state == CBManagerStatePoweredOn) [s_ble buildServices];
        });
    }
}

int nimble_port_stop(void)
{
    if (s_ble) {
        dispatch_sync(s_ble.q, ^{
            [s_ble.pm stopAdvertising];
            s_ble.advertising = false;
            [s_ble.pm removeAllServices];
            s_ble.central = nil;
        });
    }
    s_adv_on = false;
    s_synced = false;
    s_conn = BLE_HS_CONN_HANDLE_NONE;
    pthread_mutex_lock(&s_q.lock);
    s_stop = true;
    pthread_cond_broadcast(&s_q.cond);
    pthread_mutex_unlock(&s_q.lock);
    return 0;
}

esp_err_t nimble_port_deinit(void)
{
    pthread_mutex_lock(&s_q.lock);
    s_q.head = s_q.tail = NULL;   /* jobs still queued are dropped, as NimBLE's are */
    pthread_mutex_unlock(&s_q.lock);
    s_nsvcs = s_nchrs = 0;
    s_next_handle = 1;
    return ESP_OK;
}

void sim_ble_set_enabled(bool on) { s_enabled = on; }
bool sim_ble_enabled(void) { return s_enabled; }
const char *sim_ble_radio_state(void) { return s_radio; }

/* ======================= the virtual phone ======================= */

static void virtual_notify(const uint8_t *data, size_t len)
{
    char *hex = malloc(len * 2 + 1);
    if (!hex) return;
    for (size_t i = 0; i < len; i++) snprintf(hex + 2 * i, 3, "%02x", data[i]);
    printf("@ble.notify %s\n", hex);
    fflush(stdout);
    free(hex);
}

static chr_t *virtual_chr(uint16_t flag)
{
    for (int i = 0; i < s_nchrs; i++) {
        if (s_chrs[i].def->flags & flag) return &s_chrs[i];
    }
    return NULL;
}

static void virtual_read(void *ctx)
{
    (void)ctx;
    chr_t *ch = virtual_chr(BLE_GATT_CHR_F_READ);
    struct os_mbuf *om = mbuf_new(64);
    if (ch && om && chr_access(ch, s_conn, BLE_GATT_ACCESS_OP_READ_CHR, om) == 0) {
        printf("@ble.read %.*s\n", (int)om->len, (const char *)om->data);
        fflush(stdout);
    }
    os_mbuf_free_chain(om);
}

/* sim.ble=..., sim.ble.KEY=...: false if it isn't one of these. */
bool sim_ble_console(const char *key, const char *v, char *res, size_t cap)
{
    if (s_enabled) {
        if (strncmp(key, "sim.ble", 7)) return false;
        snprintf(res, cap, "the Mac's Bluetooth is on (%s); the virtual phone is for --no-ble", s_radio);
        return true;
    }
    if (!strcmp(key, "sim.ble")) {
        if (!strcmp(v, "connect")) {
            if (s_conn != BLE_HS_CONN_HANDLE_NONE) snprintf(res, cap, "already connected");
            else open_connection(185);
        } else if (!strcmp(v, "disconnect")) {
            close_connection();
        } else {
            snprintf(res, cap, "sim.ble=connect|disconnect");
        }
    } else if (!strcmp(key, "sim.ble.mtu")) {
        int m = atoi(v);
        if (s_conn == BLE_HS_CONN_HANDLE_NONE || m < 23 || m > 517) snprintf(res, cap, "connect first; 23..517");
        else {
            s_mtu = (uint16_t)m;
            post_gap(3, s_conn, (uint16_t)m, false);
        }
    } else if (!strcmp(key, "sim.ble.sub")) {
        chr_t *ch = virtual_chr(BLE_GATT_CHR_F_NOTIFY);
        if (s_conn == BLE_HS_CONN_HANDLE_NONE || !ch) snprintf(res, cap, "connect first");
        else post_gap(2, s_conn, ch->handle, atoi(v) != 0);
    } else if (!strcmp(key, "sim.ble.write")) {
        chr_t *ch = virtual_chr(BLE_GATT_CHR_F_WRITE);
        size_t n = strlen(v) / 2;
        uint8_t *buf = malloc(n ? n : 1);
        bool ok = buf && strlen(v) % 2 == 0;
        for (size_t i = 0; ok && i < n; i++) {
            unsigned x;
            ok = sscanf(v + 2 * i, "%2x", &x) == 1;
            buf[i] = (uint8_t)x;
        }
        if (s_conn == BLE_HS_CONN_HANDLE_NONE || !ch) snprintf(res, cap, "connect first");
        else if (!ok) snprintf(res, cap, "sim.ble.write=HEX");
        else post_write(ch->handle, buf, n);
        free(buf);
    } else if (!strcmp(key, "sim.ble.read")) {
        if (s_conn == BLE_HS_CONN_HANDLE_NONE) snprintf(res, cap, "connect first");
        else host_post(virtual_read, NULL);
    } else {
        return false;
    }
    return true;
}
