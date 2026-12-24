#include "ble_manager.h"
#include <string.h>
#include <stdio.h>
#include "esp_log.h"
#include "esp_mac.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "nimble/nimble_port.h"
#include "nimble/nimble_port_freertos.h"
#include "host/ble_hs.h"
#include "host/ble_gap.h"
#include "host/ble_gattc.h"
#include "services/gap/ble_svc_gap.h"
#include "services/gatt/ble_svc_gatt.h"
#include "config_store.h"

static const char *TAG = "ble_manager";

#define MAX_DEVICES 32
#define MAX_SERVICES 16
#define MAX_CHARS_PER_SVC 16

typedef struct {
    bool valid;
    uint8_t addr[6];
    uint8_t addr_type;
    int8_t rssi;
    char name[32];
    uint32_t last_seen_ms;
    bool connectable;
} ble_device_t;

typedef struct {
    char uuid[40];
    uint16_t start_hdl;
    uint16_t end_hdl;
    struct {
        char uuid[40];
        uint16_t val_hdl;
        uint8_t props;
    } chars[MAX_CHARS_PER_SVC];
    int char_count;
    bool chr_discovered;
} ble_service_t;

static SemaphoreHandle_t s_mutex;
static bool s_enabled = true;
static ble_state_t s_state = BLE_STATE_DISABLED;
static uint8_t s_own_addr_type = BLE_OWN_ADDR_PUBLIC;
static uint8_t s_own_addr[6] = {0};
static ble_device_t s_devices[MAX_DEVICES];
static int s_device_count = 0;
static uint16_t s_conn_handle = BLE_HS_CONN_HANDLE_NONE;
static char s_connected_addr[18] = {0};
static char s_connected_name[32] = {0};
static ble_service_t s_services[MAX_SERVICES];
static int s_service_count = 0;
static bool s_host_ready = false;
static bool s_advertising = false;

static void ble_addr_to_str(const uint8_t *addr, char *out, size_t len) {
    snprintf(out, len, "%02X:%02X:%02X:%02X:%02X:%02X",
             addr[5], addr[4], addr[3], addr[2], addr[1], addr[0]);
}

static bool addr_equal(const uint8_t *a, const uint8_t *b) {
    return memcmp(a, b, 6) == 0;
}

static void json_escape(const char *in, char *out, size_t len) {
    size_t o = 0;
    for (size_t i = 0; in[i] && o + 2 < len; i++) {
        if (in[i] == '"' || in[i] == '\\') { out[o++] = '\\'; out[o++] = in[i]; }
        else if ((unsigned char)in[i] < 0x20) { /* skip control chars */ }
        else out[o++] = in[i];
    }
    out[o] = '\0';
}

static void parse_adv_name(const struct ble_gap_event_disc *disc, ble_device_t *dev) {
    const uint8_t *data = disc->data;
    size_t len = disc->length;
    size_t i = 0;
    while (i + 1 < len) {
        uint8_t field_len = data[i];
        if (field_len == 0 || i + 1 + field_len > len) break;
        uint8_t type = data[i + 1];
        if (type == 0x09 || type == 0x08) { /* complete / shortened local name */
            size_t copy = field_len - 1;
            if (copy >= sizeof(dev->name)) copy = sizeof(dev->name) - 1;
            memcpy(dev->name, &data[i + 2], copy);
            dev->name[copy] = '\0';
            break;
        }
        i += 1 + field_len;
    }
}

static void upsert_device(const struct ble_gap_event_disc *disc) {
    xSemaphoreTake(s_mutex, pdMS_TO_TICKS(100));
    for (int i = 0; i < s_device_count; i++) {
        if (addr_equal(s_devices[i].addr, disc->addr.val)) {
            s_devices[i].rssi = disc->rssi;
            s_devices[i].addr_type = disc->addr_type;
            s_devices[i].connectable = disc->disc_evt_props & BLE_GAP_DISC_EVT_PROP_CONNECTABLE;
            if (s_devices[i].name[0] == '\0') parse_adv_name(disc, &s_devices[i]);
            s_devices[i].last_seen_ms = xTaskGetTickCount() * portTICK_PERIOD_MS;
            xSemaphoreGive(s_mutex);
            return;
        }
    }
    if (s_device_count < MAX_DEVICES) {
        ble_device_t *d = &s_devices[s_device_count++];
        memset(d, 0, sizeof(*d));
        memcpy(d->addr, disc->addr.val, 6);
        d->addr_type = disc->addr_type;
        d->rssi = disc->rssi;
        d->valid = true;
        d->connectable = disc->disc_evt_props & BLE_GAP_DISC_EVT_PROP_CONNECTABLE;
        d->last_seen_ms = xTaskGetTickCount() * portTICK_PERIOD_MS;
        parse_adv_name(disc, d);
        char addr_str[18];
        ble_addr_to_str(d->addr, addr_str, sizeof(addr_str));
        ESP_LOGI(TAG, "BLE trobat: %s rssi=%d name='%s'", addr_str, d->rssi, d->name);
    }
    xSemaphoreGive(s_mutex);
}

static void start_advertising(void) {
    if (!s_host_ready || !s_enabled || !s_advertising) return;
    struct ble_gap_adv_params params = {0};
    params.conn_mode = BLE_GAP_CONN_MODE_UND;
    params.disc_mode = BLE_GAP_DISC_MODE_GEN;
    params.itvl_min = 0x0800;
    params.itvl_max = 0x0800;
    int rc = ble_gap_adv_start(s_own_addr_type, NULL, BLE_HS_FOREVER, &params, NULL, NULL);
    if (rc == 0) ESP_LOGI(TAG, "Publicitat BLE iniciada com a ElBola");
    else ESP_LOGW(TAG, "No s'ha pogut iniciar la publicitat: %d", rc);
}

static void stop_advertising(void) {
    if (s_advertising) {
        ble_gap_adv_stop();
        s_advertising = false;
    }
}

static void discover_services(uint16_t conn_handle) {
    int rc = ble_gattc_disc_all_svcs(conn_handle, ble_gattc_event, NULL);
    if (rc != 0) ESP_LOGW(TAG, "Descobriment de serveis fallit: %d", rc);
}

static int ble_gattc_event(struct ble_gattc_event *event, void *arg) {
    switch (event->type) {
    case BLE_GATTC_EVENT_DISC_SVC_COMPLETE: {
        xSemaphoreTake(s_mutex, pdMS_TO_TICKS(100));
        s_service_count = 0;
        for (int i = 0; i < event->disc_svc_complete.n_disc_svcs && s_service_count < MAX_SERVICES; i++) {
            const struct ble_gatt_service_disc *svc = &event->disc_svc_complete.services[i];
            ble_service_t *s = &s_services[s_service_count++];
            memset(s, 0, sizeof(*s));
            ble_uuid_to_str(&svc->uuid, s->uuid, sizeof(s->uuid));
            s->start_hdl = svc->start_hdl;
            s->end_hdl = svc->end_hdl;
            ESP_LOGI(TAG, "Servei: %s (hdl %d-%d)", s->uuid, s->start_hdl, s->end_hdl);
        }
        xSemaphoreGive(s_mutex);
        /* Discover characteristics for each service, one at a time. */
        if (s_service_count > 0) {
            xSemaphoreTake(s_mutex, pdMS_TO_TICKS(100));
            ble_service_t first = s_services[0];
            xSemaphoreGive(s_mutex);
            ble_gattc_disc_all_chrs(event->conn_handle, first.start_hdl, first.end_hdl,
                                    ble_gattc_event, NULL);
        }
        break;
    }
    case BLE_GATTC_EVENT_DISC_CHR_COMPLETE: {
        xSemaphoreTake(s_mutex, pdMS_TO_TICKS(100));
        /* Attach characteristics to the service whose range was requested. */
        for (int si = 0; si < s_service_count; si++) {
            if (event->disc_chr_complete.start_hdl == s_services[si].start_hdl &&
                event->disc_chr_complete.end_hdl == s_services[si].end_hdl) {
                s_services[si].chr_discovered = true;
                for (int ci = 0; ci < event->disc_chr_complete.n_disc_chrs &&
                     s_services[si].char_count < MAX_CHARS_PER_SVC; ci++) {
                    const struct ble_gatt_chr_disc *chr = &event->disc_chr_complete.chrs[ci];
                    ble_uuid_to_str(&chr->uuid, s_services[si].chars[s_services[si].char_count].uuid,
                                    sizeof(s_services[si].chars[0].uuid));
                    s_services[si].chars[s_services[si].char_count].val_hdl = chr->val_handle;
                    s_services[si].chars[s_services[si].char_count].props = chr->properties;
                    s_services[si].char_count++;
                }
                break;
            }
        }
        xSemaphoreGive(s_mutex);
        /* Next service, if any. */
        int next = -1;
        xSemaphoreTake(s_mutex, pdMS_TO_TICKS(100));
        for (int si = 0; si < s_service_count; si++) {
            if (!s_services[si].chr_discovered) { next = si; break; }
        }
        ble_service_t svc = (next >= 0) ? s_services[next] : (ble_service_t){0};
        xSemaphoreGive(s_mutex);
        if (next >= 0) {
            ble_gattc_disc_all_chrs(event->conn_handle, svc.start_hdl, svc.end_hdl,
                                    ble_gattc_event, NULL);
        }
        break;
    }
    case BLE_GATTC_EVENT_DISC_COMPLETE:
        ESP_LOGI(TAG, "Descobriment GATT completat");
        break;
    default:
        break;
    }
    return 0;
}

static int ble_gap_event(struct ble_gap_event *event, void *arg) {
    switch (event->type) {
    case BLE_GAP_EVENT_DISC:
        upsert_device(&event->disc);
        break;
    case BLE_GAP_EVENT_DISC_COMPLETE:
        if (s_state == BLE_STATE_SCANNING) s_state = BLE_STATE_READY;
        ESP_LOGI(TAG, "Escaneig BLE finalitzat (%d dispositius)", s_device_count);
        break;
    case BLE_GAP_EVENT_CONNECT:
        if (event->connect.status == 0) {
            s_conn_handle = event->connect.conn_handle;
            ble_addr_to_str(event->connect.peer_addr.val, s_connected_addr, sizeof(s_connected_addr));
            s_state = BLE_STATE_CONNECTED;
            ESP_LOGI(TAG, "BLE connectat: %s (handle %d)", s_connected_addr, s_conn_handle);
            discover_services(s_conn_handle);
        } else {
            ESP_LOGW(TAG, "Connexió BLE fallida: %d", event->connect.status);
            s_state = BLE_STATE_READY;
        }
        break;
    case BLE_GAP_EVENT_DISCONNECT:
        ESP_LOGI(TAG, "BLE desconnectat (motiu %d)", event->disconnect.reason);
        s_conn_handle = BLE_HS_CONN_HANDLE_NONE;
        s_connected_addr[0] = '\0';
        s_connected_name[0] = '\0';
        xSemaphoreTake(s_mutex, pdMS_TO_TICKS(100));
        s_service_count = 0;
        xSemaphoreGive(s_mutex);
        s_state = BLE_STATE_READY;
        break;
    case BLE_GAP_EVENT_ADV_COMPLETE:
        s_advertising = false;
        break;
    default:
        break;
    }
    return 0;
}

static void ble_app_on_sync(void) {
    int rc = ble_hs_id_init(0, &s_own_addr_type, &s_own_addr);
    if (rc != 0) { ESP_LOGW(TAG, "ble_hs_id_init fallit: %d", rc); return; }
    ble_svc_gap_init();
    ble_svc_gatt_init();
    ble_svc_gap_device_name_set("ElBola");
    s_host_ready = true;
    s_state = BLE_STATE_READY;
    ESP_LOGI(TAG, "Host BLE llest, adreça pròpia: %02X:%02X:%02X:%02X:%02X:%02X",
             s_own_addr[5], s_own_addr[4], s_own_addr[3], s_own_addr[2], s_own_addr[1], s_own_addr[0]);
    elbola_config_t cfg;
    if (config_store_get(&cfg) == ESP_OK && cfg.ble_advertise) {
        s_advertising = true;
        start_advertising();
    }
}

static void ble_app_on_reset(int reason) {
    ESP_LOGW(TAG, "Host BLE reiniciat (motiu %d)", reason);
    s_host_ready = false;
    s_state = BLE_STATE_DISABLED;
}

esp_err_t ble_manager_init(void) {
    s_mutex = xSemaphoreCreateMutex();
    if (!s_mutex) return ESP_ERR_NO_MEM;
    elbola_config_t cfg;
    config_store_get(&cfg);
    s_enabled = cfg.ble_enabled;
    if (!s_enabled) {
        s_state = BLE_STATE_DISABLED;
        ESP_LOGI(TAG, "BLE desactivat per configuració");
        return ESP_OK;
    }
    s_state = BLE_STATE_INIT;
    ble_hs_cfg.reset_cb = ble_app_on_reset;
    esp_err_t err = nimble_port_init();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "nimble_port_init fallit: %s", esp_err_to_name(err));
        s_state = BLE_STATE_DISABLED;
        return err;
    }
    nimble_port_freertos_init(ble_app_on_sync);
    return ESP_OK;
}

void ble_manager_set_enabled(bool enabled) {
    s_enabled = enabled;
    if (!enabled) {
        if (s_conn_handle != BLE_HS_CONN_HANDLE_NONE) ble_gap_disconnect(s_conn_handle, 0x13);
        ble_gap_disc_cancel();
        stop_advertising();
        s_state = BLE_STATE_DISABLED;
    } else if (s_host_ready) {
        s_state = BLE_STATE_READY;
        elbola_config_t cfg;
        if (config_store_get(&cfg) == ESP_OK && cfg.ble_advertise) {
            s_advertising = true;
            start_advertising();
        }
    }
}

bool ble_manager_is_enabled(void) { return s_enabled; }
ble_state_t ble_manager_get_state(void) { return s_state; }

esp_err_t ble_manager_start_scan(uint32_t duration_ms) {
    if (!s_enabled || !s_host_ready) return ESP_ERR_INVALID_STATE;
    if (duration_ms < 1000) duration_ms = 1000;
    if (duration_ms > 60000) duration_ms = 60000;
    struct ble_gap_disc_params params = {0};
    params.active_scan = 1;
    params.itvl = 0x0010;
    params.window = 0x0010;
    params.filter_policy = 0;
    params.passive = 0;
    xSemaphoreTake(s_mutex, pdMS_TO_TICKS(100));
    s_device_count = 0;
    xSemaphoreGive(s_mutex);
    int rc = ble_gap_disc_start(duration_ms, &params, BLE_OWN_ADDR_PUBLIC, ble_gap_event, NULL);
    if (rc != 0) return ESP_FAIL;
    s_state = BLE_STATE_SCANNING;
    ESP_LOGI(TAG, "Escaneig BLE iniciat (%lu ms)", (unsigned long)duration_ms);
    return ESP_OK;
}

esp_err_t ble_manager_stop_scan(void) {
    if (!s_host_ready) return ESP_ERR_INVALID_STATE;
    int rc = ble_gap_disc_cancel();
    if (rc == 0 && s_state == BLE_STATE_SCANNING) s_state = BLE_STATE_READY;
    return rc == 0 ? ESP_OK : ESP_FAIL;
}

static bool parse_addr(const char *str, uint8_t *addr, uint8_t *addr_type) {
    if (!str || strlen(str) != 17) return false;
    unsigned int v[6];
    if (sscanf(str, "%02X:%02X:%02X:%02X:%02X:%02X",
               &v[0], &v[1], &v[2], &v[3], &v[4], &v[5]) != 6) return false;
    for (int i = 0; i < 6; i++) addr[5 - i] = (uint8_t)v[i]; /* NimBLE little-endian */
    *addr_type = BLE_ADDR_PUBLIC;
    return true;
}

esp_err_t ble_manager_connect(const char *addr_str) {
    if (!s_enabled || !s_host_ready) return ESP_ERR_INVALID_STATE;
    if (s_conn_handle != BLE_HS_CONN_HANDLE_NONE) return ESP_ERR_INVALID_STATE;
    uint8_t addr[6];
    uint8_t addr_type;
    if (!parse_addr(addr_str, addr, &addr_type)) return ESP_ERR_INVALID_ARG;
    struct ble_gap_conn_params conn_params = {0};
    conn_params.scan_interval = 0x24;
    conn_params.scan_window = 0x24;
    conn_params.itvl_min = 24;
    conn_params.itvl_max = 40;
    conn_params.latency = 0;
    conn_params.supervision_timeout = 400;
    int rc = ble_gap_connect(addr_type, &addr, 30000, &conn_params, ble_gap_event, NULL);
    if (rc != 0) return ESP_FAIL;
    s_state = BLE_STATE_CONNECTING;
    return ESP_OK;
}

esp_err_t ble_manager_disconnect(void) {
    if (s_conn_handle == BLE_HS_CONN_HANDLE_NONE) return ESP_ERR_INVALID_STATE;
    int rc = ble_gap_disconnect(s_conn_handle, 0x13);
    return rc == 0 ? ESP_OK : ESP_FAIL;
}

esp_err_t ble_manager_status_json(char *buf, size_t len) {
    if (!buf || len < 256) return ESP_ERR_INVALID_ARG;
    char own[18];
    ble_addr_to_str(s_own_addr, own, sizeof(own));
    const char *state_str[] = {"disabled", "init", "ready", "scanning", "connecting", "connected"};
    int st = (int)s_state;
    if (st < 0 || st > 5) st = 0;
    snprintf(buf, len,
        "{\"enabled\":%s,\"state\":\"%s\",\"own_address\":\"%s\",\"advertising\":%s,"
        "\"connected\":%s,\"connected_address\":\"%s\",\"connected_name\":\"%s\","
        "\"device_count\":%d,"
        "\"le_audio_supported\":false,\"le_audio_note\":\"LE Audio no disponible a ESP-IDF 5.3/NimBLE; pendent de validacio\","
        "\"classic_supported\":false,\"classic_note\":\"L'ESP32-S3 no te Bluetooth Classic (BR/EDR): els auriculars A2DP/HFP requereixen un modul extern\"}",
        s_enabled ? "true" : "false", state_str[st], own,
        s_advertising ? "true" : "false",
        s_conn_handle != BLE_HS_CONN_HANDLE_NONE ? "true" : "false",
        s_connected_addr, s_connected_name, s_device_count);
    return ESP_OK;
}

esp_err_t ble_manager_devices_json(char *buf, size_t len) {
    if (!buf || len < 256) return ESP_ERR_INVALID_ARG;
    xSemaphoreTake(s_mutex, pdMS_TO_TICKS(100));
    size_t off = snprintf(buf, len, "{\"devices\":[");
    for (int i = 0; i < s_device_count && off < len - 64; i++) {
        char addr[18], name[40];
        ble_addr_to_str(s_devices[i].addr, addr, sizeof(addr));
        json_escape(s_devices[i].name, name, sizeof(name));
        off += snprintf(buf + off, len - off,
            "%s{\"address\":\"%s\",\"name\":\"%s\",\"rssi\":%d,\"connectable\":%s,\"addr_type\":%d}",
            i ? "," : "", addr, name, s_devices[i].rssi,
            s_devices[i].connectable ? "true" : "false", s_devices[i].addr_type);
    }
    if (off < len) snprintf(buf + off, len - off, "]}");
    xSemaphoreGive(s_mutex);
    return ESP_OK;
}

esp_err_t ble_manager_services_json(char *buf, size_t len) {
    if (!buf || len < 256) return ESP_ERR_INVALID_ARG;
    xSemaphoreTake(s_mutex, pdMS_TO_TICKS(100));
    size_t off = snprintf(buf, len, "{\"services\":[");
    for (int i = 0; i < s_service_count && off < len - 64; i++) {
        off += snprintf(buf + off, len - off,
            "%s{\"uuid\":\"%s\",\"start_hdl\":%d,\"end_hdl\":%d,\"characteristics\":[",
            i ? "," : "", s_services[i].uuid, s_services[i].start_hdl, s_services[i].end_hdl);
        for (int c = 0; c < s_services[i].char_count && off < len - 64; c++) {
            off += snprintf(buf + off, len - off,
                "%s{\"uuid\":\"%s\",\"val_handle\":%d,\"props\":%d}",
                c ? "," : "", s_services[i].chars[c].uuid,
                s_services[i].chars[c].val_hdl, s_services[i].chars[c].props);
        }
        if (off < len) snprintf(buf + off, len - off, "]}");
    }
    if (off < len) snprintf(buf + off, len - off, "]}");
    xSemaphoreGive(s_mutex);
    return ESP_OK;
}
