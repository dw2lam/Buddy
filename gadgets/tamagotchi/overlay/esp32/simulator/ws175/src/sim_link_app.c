/*
 * Home Link's setup, as main/app.c runs it on a board with the full UI
 * (CONFIG_MUSE_ENABLED), for the simulator. The protocol isn't redone here:
 * Link's own GATT server (main/ble_server.c, on the Mac's Bluetooth through
 * sim_ble.m), its pairing (link_pairing.c, pairing_transcript.c,
 * pairing_signer_policy.c: community pairing, as an unfused board), identity
 * (identity.c), config store (config_store.c) and account client (vm_api.c,
 * over sim_net.c) are compiled as they are. This file is the part of app.c
 * that wires them together, ported line for line where it matters to the
 * phone (statuses, their order, timeouts, what's stored when) and without
 * what a simulator has no use for (LED, OTA, tunnel, Link's own Noise session):
 *
 *   - BLE setup callbacks: client connected/disconnected, pairing_client_finished
 *     -> confirm_required, the talk press -> pairing_confirmed, the confirm
 *     and idle timeouts, wifi_scan, get_device_info, unpair, provision_v2.
 *   - provision_v2 (on_provision with PAIR_THEN_RESTART): wifi_connecting, join
 *     (any network the phone names: the simulator's traffic goes through the
 *     Mac, so it's added to the simulated ones if it isn't one), wifi_connected,
 *     endpoints and device credentials stored, auth_ok, setup complete. The
 *     board restarts there; the simulator carries on, as it would after.
 *   - Muse's Link hooks: hatch_linked, hatch_vm (fetch_vms with the device
 *     credentials, refreshed when refused, as app_hatch_vm_credentials),
 *     talk_press, reset_setup, the Link state the UI shows.
 *
 * Link's credentials persist in state/link_secrets.txt (0600, sim_nvs.c) and
 * are never logged. The simulator's identity is its own (sim_mac.txt).
 */
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cJSON.h"
#include "esp_app_desc.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "sim_nimble.h"

#include "ble_server.h"
#include "config_store.h"
#include "helper_task.h"
#include "identity.h"
#include "link_pairing.h"
#include "vm_api.h"
#include "vm_connect.h"

#include "muse_link.h"
#include "muse_wifi.h"
#include "sim.h"

static const char *TAG = "link.app";

#define WIFI_CONNECT_TIMEOUT_MS 60000
#define CRED_BUF_BYTES 2048
#define MAX_SCAN_RESULTS 25
#define PAIRING_CONFIRM_WINDOW_MS (60 * 1000)
#define PAIRING_CONFIRMED_IDLE_TIMEOUT_MS (120 * 1000)
#define VM_AUTH_RETRY_US (60LL * 1000000LL)
#define VM_AUTH_RETRY_MAX_US (30LL * 60LL * 1000000LL)

/* sim_services.c: the simulated Wi-Fi, and the UI's view of Link. */
bool sim_wifi_provision(const char *ssid, const char *pass, int timeout_ms);
void sim_link_state_changed(void);

static SemaphoreHandle_t s_operation_gate, s_auth_lock, s_setup_window_lock;
static const char *s_setup_stage = "idle";
static uint32_t s_confirm_generation, s_confirm_session_generation;
static TaskHandle_t s_confirm_timeout_task;
static bool s_ble_started;
static volatile bool s_started;
static int64_t s_last_refusal_us, s_retry_us = VM_AUTH_RETRY_US;

static void link_state(muse_link_state_t st)
{
    muse_link_set_state(st);
    sim_link_state_changed();
}

static void setup_stage_set(const char *stage)
{
    if (s_setup_stage != stage) ESP_LOGI(TAG, "setup stage: %s -> %s", s_setup_stage, stage);
    s_setup_stage = stage;
}

static void setup_window_lock_take(void) { xSemaphoreTake(s_setup_window_lock, portMAX_DELAY); }
static void setup_window_lock_give(void) { xSemaphoreGive(s_setup_window_lock); }
static void auth_lock_take(void) { xSemaphoreTake(s_auth_lock, portMAX_DELAY); }
static void auth_lock_give(void) { xSemaphoreGive(s_auth_lock); }

static bool operation_gate_take(TickType_t wait, const char *operation)
{
    if (xSemaphoreTake(s_operation_gate, wait) == pdTRUE) return true;
    ESP_LOGW(TAG, "%s skipped: another setup operation is running", operation);
    return false;
}

static void operation_gate_give(void) { xSemaphoreGive(s_operation_gate); }

static uint32_t advance_confirm_generation_locked(void)
{
    if (s_confirm_timeout_task) {
        helper_task_delete(s_confirm_timeout_task);
        s_confirm_timeout_task = NULL;
    }
    return ++s_confirm_generation;
}

static BaseType_t start_confirm_timeout(TaskFunction_t task, const char *name, uint32_t generation,
                                        uint32_t session_generation)
{
    setup_window_lock_take();
    BaseType_t rc = pdPASS;
    if (s_confirm_generation == generation && link_pairing_session_is_current(session_generation)) {
        s_confirm_session_generation = session_generation;
        rc = helper_task_create(task, name, 4096, (void *)(uintptr_t)generation, 4, &s_confirm_timeout_task);
    }
    setup_window_lock_give();
    return rc;
}

/* ---- device credentials (app.c's, minus the legacy migration) ---- */

static char *load_cred_unlocked(const char *key)
{
    char *buf = calloc(1, CRED_BUF_BYTES);
    if (!buf) return NULL;
    if (!config_get_str(key, buf, CRED_BUF_BYTES)) {
        free(buf);
        return NULL;
    }
    return buf;
}

static char *load_cred(const char *key)
{
    auth_lock_take();
    char *t = load_cred_unlocked(key);
    auth_lock_give();
    return t;
}

static bool store_pair_unlocked(const char *access, const char *refresh)
{
    if (!access || !*access || !refresh || !*refresh) return false;
    bool ok = config_set_str("refresh_token", refresh);
    ok = config_set_str("access_token", access) && ok;
    config_erase_key("auth_token");
    if (!ok) {
        config_erase_key("access_token");
        config_erase_key("refresh_token");
    }
    return ok;
}

static void store_username_unlocked(const char *username)
{
    if (username && *username) config_set_str("username", username);
    else config_erase_key("username");
}

static bool mint_and_store_unlocked(const char *source, const char *username)
{
    vm_device_tokens_t pair = { 0 };
    int rc = vm_api_mint_device_token(source, identity_node_id(), &pair);
    bool ok = false;
    if (rc == 0) {
        ok = store_pair_unlocked(pair.access_token, pair.refresh_token);
        if (ok) identity_note_paired_sdk_token();
        if (ok && username) store_username_unlocked(username);
    } else if (rc == VM_API_ERR_REVOKED) {
        ESP_LOGW(TAG, "device credential mint: revoked");
        config_unpair();
    } else {
        ESP_LOGW(TAG, "device credential mint failed (%d)", rc);
    }
    vm_device_tokens_free(&pair);
    return ok;
}

static bool accept_pairing_credentials(const char *access, const char *refresh, const char *username)
{
    if (!access || !*access) return false;
    auth_lock_take();
    bool ok = false;
    if (refresh && *refresh) {
        ok = store_pair_unlocked(access, refresh);
        if (ok) {
            identity_note_paired_sdk_token();
            store_username_unlocked(username);
        }
    } else if (!muse_wifi_connected()) {
        ESP_LOGW(TAG, "cannot mint device credentials before Wi-Fi is connected");
    } else {
        ok = mint_and_store_unlocked(access, username);
    }
    auth_lock_give();
    return ok;
}

static bool backoff_active_unlocked(void)
{
    return s_last_refusal_us && esp_timer_get_time() - s_last_refusal_us < s_retry_us;
}

static void note_refused(void)
{
    s_last_refusal_us = esp_timer_get_time();
    s_retry_us = s_retry_us * 2 > VM_AUTH_RETRY_MAX_US ? VM_AUTH_RETRY_MAX_US : s_retry_us * 2;
}

static void note_accepted(void)
{
    s_last_refusal_us = 0;
    s_retry_us = VM_AUTH_RETRY_US;
}

static void unpair_after_revocation(void);

/* app.c's ensure_access_token_ready_with_gate_held, without the legacy
 * migration and the 30-day proactive refresh. */
static bool ensure_cred_ready(bool rejected, bool allow_stale)
{
    auth_lock_take();
    bool ok = false, revoked = false;
    char *access = load_cred_unlocked("access_token");
    char *refresh = access ? load_cred_unlocked("refresh_token") : NULL;
    vm_device_tokens_t pair = { 0 };
    if (!access) goto done;
    if (!refresh) {
        if (!backoff_active_unlocked()) ok = mint_and_store_unlocked(access, NULL);
        goto done;
    }
    if (!rejected) {
        ok = true;
        goto done;
    }
    if (backoff_active_unlocked()) goto done;
    vm_token_refresh_method_t method = VM_TOKEN_REFRESH_NONE;
    int rc = vm_api_refresh_device_token(NULL, refresh, identity_node_id(), &pair, &method);
    if (rc == 0) {
        ok = store_pair_unlocked(pair.access_token, pair.refresh_token);
        ESP_LOGI(TAG, "device credential refresh stored (method=%d)", (int)method);
    } else if (rc == VM_API_ERR_AUTH || rc == VM_API_ERR_REVOKED) {
        if (allow_stale) {
            ESP_LOGW(TAG, "device credential refresh rejected; keeping the stored one");
            ok = true;
        } else if (rc == VM_API_ERR_REVOKED) {
            ESP_LOGW(TAG, "device credentials revoked; unpairing (Wi-Fi kept)");
            config_unpair();
            revoked = true;
        } else {
            ESP_LOGW(TAG, "device credentials refused; keeping them");
            note_refused();
        }
    } else {
        ESP_LOGW(TAG, "device credential refresh failed");
        ok = allow_stale;
    }
done:
    vm_device_tokens_free(&pair);
    free(access);
    free(refresh);
    auth_lock_give();
    if (revoked) unpair_after_revocation();
    return ok;
}

static int fetch_vms_with_refresh(vm_info_t *vms, int max)
{
    if (!ensure_cred_ready(false, true)) return VM_API_ERR_FAILED;
    char *access = load_cred("access_token");
    if (!access) return VM_API_ERR_FAILED;
    int count = vm_api_fetch_vms(access, vms, max);
    free(access);
    if (count >= 0) note_accepted();
    if (count != VM_API_ERR_AUTH) return count;
    ESP_LOGW(TAG, "VM fetch refused the device credentials; refreshing them");
    if (!ensure_cred_ready(true, false)) return VM_API_ERR_AUTH;
    access = load_cred("access_token");
    if (!access) return VM_API_ERR_FAILED;
    count = vm_api_fetch_vms(access, vms, max);
    free(access);
    if (count == VM_API_ERR_AUTH) {
        ESP_LOGW(TAG, "VM fetch still refused after refresh; pairing kept, retrying later");
        note_refused();
    } else if (count >= 0) {
        note_accepted();
    }
    return count;
}

/* ---- setup state ---- */

static bool setup_wipe_to_clean(void)
{
    vm_api_set_base_url(NULL);
    auth_lock_take();
    note_accepted();
    bool cleared = config_unpair();   /* SETUP_RESET_KEEP_WIFI */
    auth_lock_give();
    if (!cleared) ESP_LOGE(TAG, "setup credential deletion could not be verified");
    return cleared;
}

static void confirmed_idle_timeout_task(void *arg);

static void setup_fail_for_session(const char *stage, const char *status, uint32_t session_generation)
{
    ESP_LOGW(TAG, "pairing failed at stage '%s' (%s); wiping partial state for clean re-pair", stage, status);
    bool cleared = setup_wipe_to_clean();
    const char *reported = cleared ? status : "error_storage";
    setup_window_lock_take();
    if (session_generation != 0 && !link_pairing_session_is_current(session_generation)) {
        setup_window_lock_give();
        return;
    }
    setup_stage_set("failed");
    link_state(MUSE_LINK_ERROR);
    setup_window_lock_give();
    if (session_generation != 0) ble_server_send_pairing_status(reported, session_generation);
    else ble_server_send_status(reported);
    if (!strcmp(stage, "wifi")) {
        setup_window_lock_take();
        if (!link_pairing_extend_provisioning_deadline(session_generation)) {
            setup_window_lock_give();
            return;
        }
        uint32_t generation = advance_confirm_generation_locked();
        setup_window_lock_give();
        start_confirm_timeout(confirmed_idle_timeout_task, "pair_idle_to", generation,
                              session_generation ? session_generation : link_pairing_session_generation());
    } else if (session_generation != 0) {
        ble_server_disconnect_pairing_session(session_generation);
    } else {
        link_pairing_reset();
        ble_server_delayed_disconnect(500);
    }
}

static bool require_provisioning_pairing_session(uint32_t session_generation)
{
    if (link_pairing_provisioning_session_valid(session_generation)) return true;
    setup_fail_for_session("pairing", "auth_failed", session_generation);
    return false;
}

static void shutdown_ble_task(void *arg)
{
    (void)arg;
    vTaskDelay(pdMS_TO_TICKS(1000));
    ble_server_stop_advertising(false);   /* Muse boards keep BLE up; setup advertising stops */
    vTaskDelete(NULL);
}

static bool complete_setup_and_stop_ble(const char *reason, uint32_t session_generation)
{
    if (session_generation != 0) {
        if (!link_pairing_commit_provisioning(session_generation, config_mark_setup_complete)) return false;
    } else if (!config_mark_setup_complete()) {
        ESP_LOGW(TAG, "failed to mark setup complete");
    }
    setup_window_lock_take();
    advance_confirm_generation_locked();
    setup_window_lock_give();
    if (!s_ble_started) return true;
    ESP_LOGI(TAG, "setup complete via %s; stopping BLE", reason);
    xTaskCreate(shutdown_ble_task, "ble_stop", 4096, NULL, 4, NULL);
    return true;
}

static void enter_advertising_state(const char *reason)
{
    if (config_setup_complete()) return;
    ESP_LOGI(TAG, "%s - advertising (always on while unpaired)", reason);
    setup_stage_set("advertising");
    link_state(MUSE_LINK_UNPAIRED);
    ble_server_begin_advertising();
}

/* ---- BLE callbacks ---- */

static void on_provision(const char *ssid, const char *password, const char *access, const char *refresh,
                         const char *username, const char *ota_url, bool ota_force, const char *api_url,
                         const char *api_url_v2, const char *noise_host, uint32_t session_generation)
{
    (void)ota_url;
    (void)ota_force;
    if (session_generation == 0) return;
    if (!operation_gate_take(0, "BLE provision")) {
        ble_server_send_pairing_status("error_operation_in_progress", session_generation);
        return;
    }
    if (!link_pairing_provisioning_session_valid(session_generation)) goto done;

    setup_stage_set("wifi");
    ble_server_send_pairing_status("wifi_connecting", session_generation);
    if (!require_provisioning_pairing_session(session_generation)) goto done;
    link_state(MUSE_LINK_CONNECTING);
    if (!sim_wifi_provision(ssid, password, WIFI_CONNECT_TIMEOUT_MS)) {
        setup_fail_for_session("wifi", "wifi_failed", session_generation);
        goto done;
    }
    if (!require_provisioning_pairing_session(session_generation)) goto done;
    ble_server_send_pairing_status("wifi_connected", session_generation);
    if (!require_provisioning_pairing_session(session_generation)) goto done;
    /* remember_joined_wifi: Link's first saved network, which its boot checks read. */
    config_set_str("ssid", ssid);
    config_set_str("password", password);
    config_erase_key("vm_url");

    bool api_saved = api_url && *api_url ? config_set_str("api_url", api_url) : config_erase_key("api_url");
    bool api_v2_saved = api_url_v2 && *api_url_v2 ? config_set_str("api_url_v2", api_url_v2)
                                                   : config_erase_key("api_url_v2");
    bool noise_saved = noise_host && *noise_host ? config_set_str("noise_host", noise_host)
                                                  : config_erase_key("noise_host");
    if (!api_saved || !api_v2_saved || !noise_saved) {
        setup_fail_for_session("storage", "error_storage", session_generation);
        goto done;
    }
    vm_api_set_base_url(api_url_v2);

    if (!require_provisioning_pairing_session(session_generation)) goto done;
    setup_stage_set("auth");
    if (!accept_pairing_credentials(access, refresh, username)) {
        setup_fail_for_session("auth", "auth_failed", session_generation);
        goto done;
    }
    if (!require_provisioning_pairing_session(session_generation)) goto done;
    setup_stage_set("done");
    ble_server_send_pairing_status("auth_ok", session_generation);
    if (!require_provisioning_pairing_session(session_generation)) goto done;
    if (!complete_setup_and_stop_ble("provision", session_generation)) {
        setup_fail_for_session("storage", "error_storage", session_generation);
        goto done;
    }
    ESP_LOGI(TAG, "paired (the board restarts here to reach its VM; the simulator carries on)");
    link_state(muse_wifi_connected() ? MUSE_LINK_ONLINE : MUSE_LINK_OFFLINE);
done:
    operation_gate_give();
}

static bool send_scan_to_client(void)
{
    uint32_t session_generation = link_pairing_session_generation();
    if (!link_pairing_session_confirmed()) return false;
    muse_wifi_ap_t aps[MAX_SCAN_RESULTS];
    int n = muse_wifi_scan_results(aps, MAX_SCAN_RESULTS, NULL);
    cJSON *root = cJSON_CreateObject();
    cJSON_AddStringToObject(root, "type", "wifi_scan_result");
    cJSON *arr = cJSON_CreateArray();
    for (int i = 0; i < n; i++) {
        cJSON *e = cJSON_CreateObject();
        cJSON_AddStringToObject(e, "ssid", aps[i].ssid);
        cJSON_AddNumberToObject(e, "rssi", aps[i].rssi);
        cJSON_AddBoolToObject(e, "secure", aps[i].secure);
        cJSON_AddItemToArray(arr, e);
    }
    cJSON_AddItemToObject(root, "networks", arr);
    char *json = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    if (!json) return false;
    bool sent = ble_server_send_encrypted_json(json, session_generation);
    free(json);
    return sent;
}

static void on_wifi_scan(void)
{
    if (link_pairing_session_confirmed()) {
        ESP_LOGI(TAG, "scan command received");
        muse_wifi_scan();
        vTaskDelay(pdMS_TO_TICKS(100));
        for (int i = 0; i < 40 && muse_wifi_scanning(); i++) vTaskDelay(pdMS_TO_TICKS(100));
    }
    if (!send_scan_to_client()) ble_server_send_status("error_encryption_required");
}

static bool reset_setup(const char *source)
{
    ESP_LOGI(TAG, "%s - reset setup", source);
    setup_stage_set("reset");
    if (!setup_wipe_to_clean()) {
        ESP_LOGE(TAG, "%s - setup deletion failed; reset aborted", source);
        link_state(MUSE_LINK_ERROR);
        ble_server_send_status("error_storage");
        return false;
    }
    setup_window_lock_take();
    advance_confirm_generation_locked();
    setup_window_lock_give();
    link_state(MUSE_LINK_UNPAIRED);
    ble_server_send_status("unpaired");
    link_pairing_reset();
    return true;
}

static void open_setup_window(const char *reason);

static void on_unpair(void)
{
    if (!operation_gate_take(0, "BLE unpair")) {
        ble_server_send_status("error_operation_in_progress");
        return;
    }
    if (reset_setup("BLE unpair")) {
        if (ble_server_has_connection()) ble_server_disconnect_client();
        else open_setup_window("BLE unpair");
    }
    operation_gate_give();
}

static void on_get_device_info(void)
{
    const esp_app_desc_t *desc = esp_app_get_description();
    cJSON *root = cJSON_CreateObject();
    cJSON_AddStringToObject(root, "type", "device_info");
    cJSON_AddStringToObject(root, "node_id", identity_node_id());
    cJSON_AddStringToObject(root, "version", desc ? desc->version : "unknown");
    link_pairing_add_device_info(root);
    char build_sha[17] = { 0 };
    if (desc) {
        for (int i = 0; i < 8; i++) snprintf(build_sha + i * 2, 3, "%02x", desc->app_elf_sha256[i]);
    }
    cJSON_AddStringToObject(root, "build_sha", build_sha);
    char *json = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    if (json) {
        ble_server_send_chunked(json);
        free(json);
    }
}

static void on_ble_ota(const char *url, bool force)
{
    (void)url;
    (void)force;
    ESP_LOGW(TAG, "OTA over BLE isn't simulated");
    ble_server_send_status("ota_failed");
}

static void confirm_timeout_task(void *arg)
{
    uint32_t generation = (uint32_t)(uintptr_t)arg;
    vTaskDelay(pdMS_TO_TICKS(PAIRING_CONFIRM_WINDOW_MS));
    setup_window_lock_take();
    bool current = s_confirm_generation == generation;
    uint32_t session_generation = current ? s_confirm_session_generation : 0;
    if (current) s_confirm_timeout_task = NULL;
    current = current && link_pairing_session_is_current(session_generation);
    setup_window_lock_give();
    if (current) {
        ESP_LOGW(TAG, "pairing confirmation timed out");
        ble_server_send_pairing_status("pairing_confirm_timeout", session_generation);
        vTaskDelay(pdMS_TO_TICKS(100));
        ble_server_disconnect_pairing_session(session_generation);
    }
    helper_task_delete(NULL);
}

static void confirmed_idle_timeout_task(void *arg)
{
    uint32_t generation = (uint32_t)(uintptr_t)arg;
    vTaskDelay(pdMS_TO_TICKS(PAIRING_CONFIRMED_IDLE_TIMEOUT_MS));
    setup_window_lock_take();
    bool current = s_confirm_generation == generation;
    uint32_t session_generation = current ? s_confirm_session_generation : 0;
    if (current) s_confirm_timeout_task = NULL;
    current = current && link_pairing_session_is_current(session_generation) &&
              !link_pairing_provisioning_session_valid(0);
    setup_window_lock_give();
    if (current) {
        ESP_LOGW(TAG, "confirmed pairing session timed out before provisioning");
        ble_server_send_pairing_status("pairing_confirm_timeout", session_generation);
        vTaskDelay(pdMS_TO_TICKS(100));
        ble_server_disconnect_pairing_session(session_generation);
    }
    helper_task_delete(NULL);
}

static void notify_pairing_confirmed(uint32_t session_generation)
{
    setup_window_lock_take();
    if (!link_pairing_session_is_current(session_generation) || !ble_server_has_connection() ||
        !link_pairing_session_confirmed() || link_pairing_provisioning_session_valid(0)) {
        setup_window_lock_give();
        return;
    }
    uint32_t generation = advance_confirm_generation_locked();
    setup_stage_set("confirmed");
    link_state(MUSE_LINK_CONNECTING);
    setup_window_lock_give();
    if (start_confirm_timeout(confirmed_idle_timeout_task, "pair_idle_to", generation, session_generation) != pdPASS) {
        ESP_LOGE(TAG, "failed to start confirmed-session idle timer");
        ble_server_send_pairing_status("error_pairing_unavailable", session_generation);
        ble_server_disconnect_pairing_session(session_generation);
        return;
    }
    if (!ble_server_send_pairing_status("pairing_confirmed", session_generation)) {
        ble_server_disconnect_pairing_session(session_generation);
    }
}

static void on_pairing_client_finished(uint32_t session_generation)
{
    if (!link_pairing_session_is_current(session_generation)) return;
    if (!ble_server_has_connection() || !link_pairing_confirmation_required()) return;
    if (!ble_server_send_pairing_status("confirm_required", session_generation)) {
        ble_server_disconnect_pairing_session(session_generation);
        return;
    }
    setup_window_lock_take();
    if (!link_pairing_arm_confirmation(session_generation)) {
        setup_window_lock_give();
        return;
    }
    uint32_t generation = advance_confirm_generation_locked();
    setup_stage_set("confirm");
    link_state(MUSE_LINK_CONFIRM);
    ESP_LOGI(TAG, "pairing needs a press: the BOOT (talk) key, sim.boot=click");
    setup_window_lock_give();
    if (start_confirm_timeout(confirm_timeout_task, "pair_confirm_to", generation, session_generation) != pdPASS) {
        ESP_LOGE(TAG, "failed to start pairing confirmation timer");
        ble_server_send_pairing_status("error_pairing_unavailable", session_generation);
        ble_server_disconnect_pairing_session(session_generation);
    }
}

static void on_client_connected(void)
{
    if (!config_setup_complete()) link_state(MUSE_LINK_PAIRING);
}

static void on_client_disconnected(void)
{
    if (config_setup_complete()) return;
    setup_window_lock_take();
    advance_confirm_generation_locked();
    setup_stage_set("advertising");
    link_state(MUSE_LINK_UNPAIRED);
    setup_window_lock_give();
    ble_server_begin_advertising();
}

static void start_ble_setup_server_if_needed(void)
{
    if (s_ble_started) return;
    ble_callbacks_t cb = {
        .on_provision = on_provision,
        .on_wifi_scan = on_wifi_scan,
        .on_ota = on_ble_ota,
        .on_unpair = on_unpair,
        .on_get_device_info = on_get_device_info,
        .on_client_connected = on_client_connected,
        .on_client_disconnected = on_client_disconnected,
        .on_pairing_client_finished = on_pairing_client_finished,
    };
    ble_server_start(identity_ble_name(), &cb);
    s_ble_started = true;
}

static void open_setup_window(const char *reason)
{
    if (config_setup_complete()) {
        ESP_LOGI(TAG, "%s ignored; setup already complete", reason);
        return;
    }
    start_ble_setup_server_if_needed();
    enter_advertising_state(reason);
}

static void unpair_task(void *arg)
{
    (void)arg;
    if (operation_gate_take(pdMS_TO_TICKS(15000), "revocation unpair")) {
        reset_setup("device credentials revoked");
        open_setup_window("credentials revoked");
        operation_gate_give();
    }
    vTaskDelete(NULL);
}

static void unpair_after_revocation(void)
{
    if (strcmp(s_setup_stage, "done")) return;   /* setup's own failure path cleans up */
    xTaskCreate(unpair_task, "unpair", 4096, NULL, 4, NULL);
}

/* ---- Muse's hooks (muse_link_*, from sim_services.c) ---- */

bool sim_link_hatch_linked(void)
{
    return s_started && config_setup_complete() && config_is_provisioned();
}

bool sim_link_hatch_vm(const char *want_vm, char *vm_id, size_t id_cap, char *vm_name, size_t name_cap,
                       char **vm_cred)
{
    *vm_cred = NULL;
    if (!sim_link_hatch_linked() || !operation_gate_take(pdMS_TO_TICKS(15000), "Muse VM lookup")) return false;
    bool ok = false;
    vm_info_t vms[VM_API_MAX_VMS];
    int count = fetch_vms_with_refresh(vms, VM_API_MAX_VMS);
    if (count > 0) {
        const vm_info_t *target = NULL;
        for (int i = 0; want_vm && want_vm[0] && !target && i < count; i++) {
            char id[128];
            if (vms[i].vm_id && !strcmp(vms[i].vm_id, want_vm)) target = &vms[i];
            else if (vm_derive_id(vms[i].vm_url, id, sizeof(id)) && !strcmp(id, want_vm)) target = &vms[i];
        }
        char preferred[256] = { 0 };
        if (!target && config_get_str("vm_url", preferred, sizeof(preferred)) && preferred[0]) {
            target = vm_find_by_url(vms, count, preferred);
        }
        if (!target) target = vm_find_default(vms, count);
        const char *cred = NULL;
        if (target && vm_connect_params(target, vm_id, id_cap, &cred)) {
            *vm_cred = strdup(cred);
            snprintf(vm_name, name_cap, "%s", target->vm_name ? target->vm_name : "");
            ok = *vm_cred != NULL;
        }
        vm_list_free(vms, count);
    }
    operation_gate_give();
    ESP_LOGI(TAG, "muse_vm lookup: ok=%d provisioned=%d", ok, config_is_provisioned());
    if (ok) link_state(MUSE_LINK_ONLINE);
    return ok;
}

bool sim_link_talk_press(void)
{
    if (!s_started || !link_pairing_confirmation_required() || !ble_server_has_connection()) return false;
    uint32_t session_generation = link_pairing_confirm_active_session();
    if (session_generation) {
        notify_pairing_confirmed(session_generation);
        ESP_LOGI(TAG, "talk button confirmed active pairing session");
    }
    return true;
}

static void reset_setup_task(void *arg)
{
    (void)arg;
    if (operation_gate_take(pdMS_TO_TICKS(15000), "Muse menu reset")) {
        if (reset_setup("Muse menu reset")) {
            if (ble_server_has_connection()) ble_server_disconnect_client();
            open_setup_window("Muse menu reset");
        }
        operation_gate_give();
    }
    vTaskDelete(NULL);
}

void sim_link_reset_setup(void)
{
    if (!s_started) return;
    ESP_LOGW(TAG, "setup reset from Muse (the board restarts after; the simulator advertises again)");
    xTaskCreate(reset_setup_task, "muse_reset", 4096, NULL, 4, NULL);
}

bool sim_link_ble_started(void) { return s_ble_started && ble_server_is_started(); }
bool sim_link_ble_connected(void) { return s_ble_started && ble_server_has_connection(); }
bool sim_link_ble_advertising(void) { return s_ble_started && ble_server_is_advertising(); }

/* Stores the maker's SDK token for pairing (identity.c); used from the next pairing. */
bool sim_link_sdk_token_set(const char *value)
{
    if (!identity_set_sdk_token(value)) return false;
    const esp_app_desc_t *desc = esp_app_get_description();
    link_pairing_init(identity_node_id(), identity_device_id(), identity_mac(), desc ? desc->version : "unknown",
                      identity_sdk_token());
    vm_api_set_sdk_token(identity_sdk_token());
    ESP_LOGI(TAG, "SDK token stored with Link's credentials; the next pairing uses it");
    return true;
}

const char *sim_link_sdk_token(void) { return s_started ? identity_sdk_token() : NULL; }
bool sim_link_sdk_token_changed(void) { return s_started && identity_sdk_token_changed_since_pairing(NULL, 0); }
const char *sim_link_ble_name(void) { return s_started ? identity_ble_name() : ""; }

/* ---- what the board has and a simulator doesn't ---- */

/* factory_test.c: the factory's BLE test service (none here). */
static const struct ble_gatt_svc_def s_no_svcs[] = { { 0 } };
const struct ble_gatt_svc_def *factory_test_svcs(void) { return s_no_svcs; }
void factory_test_on_button_press(void) {}
void factory_test_on_disconnect(void) {}

/* stack_monitor.c: stacks here are the Mac's. */
#include "stack_monitor.h"
void stack_monitor_record(stack_monitor_t *state) { (void)state; }

/* ---- start ---- */

static void link_task(void *arg)
{
    (void)arg;
    config_store_init();
    identity_init();
    const esp_app_desc_t *desc = esp_app_get_description();
    ESP_LOGI(TAG, "====== " CONFIG_GADGET_PRODUCT_NAME " (simulator) ======");
    ESP_LOGI(TAG, "  Node:     %s", identity_node_id());
    ESP_LOGI(TAG, "  BLE name: %s", identity_ble_name());
    ESP_LOGI(TAG, "  Version:  %s", desc ? desc->version : "?");
    ESP_LOGI(TAG, "  Verify:   %s", link_pairing_sign_factory_test());
    /* MUSE_SDK_TOKEN in the environment wins, in memory only. */
    const char *env_sdk = getenv("MUSE_SDK_TOKEN");
    const char *sdk = env_sdk && identity_sdk_token_valid(env_sdk) ? env_sdk : identity_sdk_token();
    ESP_LOGI(TAG, "  SDK token: %s", sdk ? (sdk == env_sdk ? "from MUSE_SDK_TOKEN" : "set")
                                         : "none (>sdk_token=... to set one)");
    link_pairing_init(identity_node_id(), identity_device_id(), identity_mac(), desc ? desc->version : "unknown", sdk);
    vm_api_set_sdk_token(sdk);

    bool setup_complete = config_setup_complete();
    bool provisioned = config_is_provisioned();
    char probe[33] = { 0 };
    bool have_wifi = config_get_str("ssid", probe, sizeof(probe)) && probe[0];
    if (!setup_complete && provisioned && have_wifi) {
        setup_complete = config_mark_setup_complete();
    } else if (!setup_complete && provisioned) {
        ESP_LOGW(TAG, "partial setup at boot (credentials without wifi); clearing for clean pair");
        config_clear_pairing();
        provisioned = false;
    } else if (setup_complete && !provisioned) {
        ESP_LOGW(TAG, "setup done but no device credentials; finishing the unpair");
        config_unpair();
        setup_complete = false;
    }
    if (setup_complete && provisioned) {
        char url[256] = { 0 };
        if (config_get_str("api_url_v2", url, sizeof(url)) && url[0]) vm_api_set_base_url(url);
    } else {
        config_erase_key("api_url");
        config_erase_key("api_url_v2");
        config_erase_key("noise_host");
    }
    s_setup_stage = setup_complete ? "done" : "idle";
    s_started = true;
    if (setup_complete) {
        ESP_LOGI(TAG, "paired with the Muse app: Muse reaches its VM with Link's credentials");
        link_state(muse_wifi_connected() ? MUSE_LINK_ONLINE : MUSE_LINK_OFFLINE);
        start_ble_setup_server_if_needed();   /* BLE stays up on Muse boards; setup advertising doesn't */
    } else {
        open_setup_window("boot");
    }
    vTaskDelete(NULL);
}

void sim_link_app_start(void)
{
    s_operation_gate = xSemaphoreCreateBinary();
    xSemaphoreGive(s_operation_gate);
    s_auth_lock = xSemaphoreCreateMutex();
    s_setup_window_lock = xSemaphoreCreateMutex();
    xTaskCreate(link_task, "link", 8192, NULL, 5, NULL);
}

bool sim_link_started(void) { return s_started; }
const char *sim_link_setup_stage(void) { return s_setup_stage; }
