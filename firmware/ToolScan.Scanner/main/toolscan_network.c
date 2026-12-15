#include "toolscan_network.h"
#include "registration_queue.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <limits.h>
#include <stdatomic.h>
#include "cJSON.h"
#include "esp_event.h"
#include "esp_check.h"
#include "esp_http_client.h"
#include "esp_netif.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "mqtt_client.h"
#include "nvs.h"

#define REG_TOPIC "toolscan/registrations"
#define ACK_TOPIC "toolscan/registrations/ack"
#define WIFI_CONNECT_MS 20000
#define ACK_BYTES 512
#define CONFIG_VERSION 1

typedef struct {
    uint32_t version;
    char ssid[33], password[65], host[64];
    uint16_t mqtt_port, api_port;
} settings_t;
typedef enum { CMD_SCAN, CMD_CONNECT, CMD_SERVER, CMD_CATALOG, CMD_REGISTER, CMD_RETRY } command_kind_t;
typedef struct {
    command_kind_t kind;
    char ssid[33], password[65], host[64], address[18];
    uint16_t mqtt_port, api_port;
    unsigned level;
    int32_t parent;
    uint8_t address_type;
} command_t;
typedef struct { char id[37], status[48]; } ack_t;

/* All mutable business state belongs to network_task. Callbacks only copy events. */
static QueueHandle_t commands, acks;
static SemaphoreHandle_t snapshot_lock;
static toolscan_network_snapshot_t published, state;
static settings_t settings, desired;
static registration_queue_t pending;
static nvs_handle_t storage;
static bool storage_ok;
static atomic_bool network_ready;
static esp_mqtt_client_handle_t mqtt;
static atomic_bool has_ip, scan_done, broker_connected, ack_subscribed, broker_error;
static atomic_int subscribe_id;
static char ack_buffer[ACK_BYTES]; /* MQTT callback context only. */
static size_t ack_used;
static bool ack_collecting;
static uint64_t connect_started, next_connect, next_send;
static bool connecting;
static char inflight[37];

static uint64_t now_ms(void) { return (uint64_t)esp_timer_get_time() / 1000; }
static void copy(char *dst, size_t size, const char *src) { snprintf(dst, size, "%s", src); }
#define TEXT(field, value) copy(state.field, sizeof(state.field), value)

static void publish(void)
{
    state.connected = atomic_load(&has_ip);
    state.pending = pending.count;
    state.rejected = 0;
    for (unsigned i = 0; i < pending.count; ++i) { state.rejected += pending.items[i].rejected; }
    state.revision++;
    xSemaphoreTake(snapshot_lock, portMAX_DELAY);
    published = state;
    xSemaphoreGive(snapshot_lock);
}
bool toolscan_network_snapshot(toolscan_network_snapshot_t *out)
{
    if (snapshot_lock == NULL || xSemaphoreTake(snapshot_lock, 0) != pdTRUE) { return false; }
    *out = published; xSemaphoreGive(snapshot_lock); return true;
}
static esp_err_t read_blob(const char *key, void *out, size_t expected)
{
    size_t size = expected;
    esp_err_t err = nvs_get_blob(storage, key, out, &size);
    return err == ESP_OK && size != expected ? ESP_ERR_INVALID_SIZE : err;
}
static bool save_blob(const char *key, const void *value, size_t size)
{
    if (!storage_ok || nvs_set_blob(storage, key, value, size) != ESP_OK || nvs_commit(storage) != ESP_OK) {
        /* Fail closed after a write error; a restart reloads the committed data. */
        storage_ok = false;
        TEXT(registration, "Fejl: NVS-skrivning. Data bevares; genstart kraeves.");
        return false;
    }
    return true;
}
static bool valid_host(const char *host)
{
    size_t length = strlen(host);
    if (length == 0 || length >= sizeof(settings.host)) { return false; }
    for (size_t i = 0; i < length; ++i) {
        if (!isalnum((unsigned char)host[i]) && host[i] != '.' && host[i] != '-') { return false; }
    }
    return true;
}
static void wifi_event(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    (void)arg; (void)data;
    if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) { atomic_store(&has_ip, true); }
    if (base == IP_EVENT && id == IP_EVENT_STA_LOST_IP) { atomic_store(&has_ip, false); }
    if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) { atomic_store(&has_ip, false); }
    if (base == WIFI_EVENT && id == WIFI_EVENT_SCAN_DONE) { atomic_store(&scan_done, true); }
}
static bool json_integer(const cJSON *item, int32_t *value)
{
    if (!cJSON_IsNumber(item) || item->valuedouble < 1 || item->valuedouble > INT32_MAX ||
        item->valuedouble != (double)item->valueint) { return false; }
    *value = item->valueint; return true;
}
static void receive_ack(const char *data, size_t size)
{
    cJSON *json = cJSON_ParseWithLengthOpts(data, size, NULL, true);
    if (json == NULL) { return; }
    const cJSON *id = cJSON_GetObjectItemCaseSensitive(json, "registrationId");
    const cJSON *status = cJSON_GetObjectItemCaseSensitive(json, "status");
    int32_t tool_id;
    if (cJSON_IsString(id) && strlen(id->valuestring) == 36 && cJSON_IsString(status) &&
        strlen(status->valuestring) > 0 && strlen(status->valuestring) < sizeof(((ack_t *)0)->status)) {
        bool success = strcmp(status->valuestring, "created") == 0 || strcmp(status->valuestring, "already_registered") == 0;
        if (!success || json_integer(cJSON_GetObjectItemCaseSensitive(json, "toolId"), &tool_id)) {
            ack_t ack = {0};
            copy(ack.id, sizeof(ack.id), id->valuestring); copy(ack.status, sizeof(ack.status), status->valuestring);
            xQueueSend(acks, &ack, 0); /* If full, persistent items will be retried. */
        }
    }
    cJSON_Delete(json);
}
static void mqtt_event(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    (void)arg; (void)base;
    esp_mqtt_event_handle_t event = data;
    switch (id) {
    case MQTT_EVENT_CONNECTED:
        atomic_store(&broker_connected, true); atomic_store(&broker_error, false);
        atomic_store(&ack_subscribed, false);
        atomic_store(&subscribe_id, esp_mqtt_client_subscribe(event->client, ACK_TOPIC, 1));
        break;
    case MQTT_EVENT_SUBSCRIBED:
        if (event->msg_id == atomic_load(&subscribe_id)) {
            bool accepted = event->data_len == 1 && event->data != NULL && (uint8_t)event->data[0] <= 1;
            atomic_store(&ack_subscribed, accepted);
            if (!accepted) { atomic_store(&broker_error, true); }
        }
        break;
    case MQTT_EVENT_DISCONNECTED:
        atomic_store(&broker_connected, false); atomic_store(&ack_subscribed, false); ack_collecting = false;
        break;
    case MQTT_EVENT_ERROR: atomic_store(&broker_error, true); break;
    case MQTT_EVENT_DATA:
        if (event->current_data_offset == 0) {
            ack_used = 0;
            ack_collecting = !event->retain && event->topic_len == strlen(ACK_TOPIC) &&
                memcmp(event->topic, ACK_TOPIC, event->topic_len) == 0 &&
                event->total_data_len > 0 && event->total_data_len < ACK_BYTES;
        }
        if (!ack_collecting || event->current_data_offset != ack_used ||
            event->data_len < 0 || ack_used + event->data_len >= ACK_BYTES) { ack_collecting = false; break; }
        memcpy(ack_buffer + ack_used, event->data, event->data_len); ack_used += event->data_len;
        if (ack_used == event->total_data_len) {
            ack_buffer[ack_used] = 0; receive_ack(ack_buffer, ack_used + 1); ack_collecting = false;
        }
        break;
    default: break;
    }
}
static void stop_mqtt(void)
{
    if (mqtt != NULL) { esp_mqtt_client_stop(mqtt); esp_mqtt_client_destroy(mqtt); mqtt = NULL; }
    atomic_store(&broker_connected, false); atomic_store(&ack_subscribed, false); atomic_store(&broker_error, false);
    inflight[0] = 0; next_send = 0;
}
static void start_mqtt(void)
{
    const esp_mqtt_client_config_t config = {
        .broker.address.hostname = settings.host,
        .broker.address.port = settings.mqtt_port,
        .broker.address.transport = MQTT_TRANSPORT_OVER_TCP,
        .network.timeout_ms = 3000,
        .network.reconnect_timeout_ms = NETWORK_RETRY_MS,
        .buffer.size = 1024,
        .outbox.limit = 4096,
    };
    mqtt = esp_mqtt_client_init(&config);
    if (mqtt == NULL || esp_mqtt_client_register_event(mqtt, ESP_EVENT_ANY_ID, mqtt_event, NULL) != ESP_OK ||
        esp_mqtt_client_start(mqtt) != ESP_OK) {
        stop_mqtt(); TEXT(mqtt, "Fejl: MQTT kunne ikke startes"); return;
    }
    TEXT(mqtt, "Forbinder til broker ...");
}
static void begin_connect(void)
{
    wifi_config_t config = {0};
    memcpy(config.sta.ssid, desired.ssid, strlen(desired.ssid));
    memcpy(config.sta.password, desired.password, strlen(desired.password));
    config.sta.scan_method = WIFI_ALL_CHANNEL_SCAN;
    atomic_store(&has_ip, false);
    stop_mqtt(); esp_wifi_disconnect();
    esp_err_t err = esp_wifi_set_config(WIFI_IF_STA, &config);
    if (err == ESP_OK) { err = esp_wifi_connect(); }
    memset(&config, 0, sizeof(config));
    connecting = err == ESP_OK; connect_started = now_ms(); next_connect = now_ms() + NETWORK_RETRY_MS;
    TEXT(wifi, connecting ? "Forbinder ..." : "Fejl: Wi-Fi kunne ikke startes");
    TEXT(backend, "Ikke testet paa dette netvaerk");
}
static void scan_results(void)
{
    wifi_ap_record_t records[NETWORK_AP_LIMIT];
    uint16_t count = NETWORK_AP_LIMIT;
    if (esp_wifi_scan_get_ap_records(&count, records) != ESP_OK) { TEXT(wifi, "Fejl: netvaerksscan mislykkedes"); }
    else {
        state.ap_count = 0;
        for (unsigned i = 0; i < count; ++i) {
            if (records[i].ssid[0] == 0) { continue; }
            toolscan_ap_t *ap = &state.aps[state.ap_count++];
            memcpy(ap->ssid, records[i].ssid, 32); ap->ssid[32] = 0;
            ap->rssi = records[i].rssi; ap->open = records[i].authmode == WIFI_AUTH_OPEN;
        }
    }
    state.scanning = false;
}
static bool valid_catalog(const toolscan_catalog_t *catalog)
{
    if (catalog->version != 1) { return false; }
    for (unsigned level = 0; level < 3; ++level) {
        if (catalog->count[level] > CATALOG_LIMIT) { return false; }
        for (unsigned i = 0; i < catalog->count[level]; ++i) {
            if (catalog->items[level][i].id <= 0 ||
                memchr(catalog->items[level][i].name, 0, sizeof(catalog->items[level][i].name)) == NULL) { return false; }
        }
    }
    return true;
}
static bool catalog_contains(unsigned level, int32_t id)
{
    for (unsigned i = 0; i < state.catalog.count[level]; ++i) {
        if (state.catalog.items[level][i].id == id) { return true; }
    }
    return false;
}
static void fetch_catalog(unsigned level, int32_t parent)
{
    if (level > 2 || (level > 0 && !catalog_contains(level - 1, parent))) {
        TEXT(backend, "Fejl: vaelg producent/serie fra kataloget"); return;
    }
    if (!atomic_load(&has_ip)) { TEXT(backend, "Offline: kun sidst hentede katalog kan bruges"); return; }
    state.catalog_busy = true; TEXT(backend, "Henter katalog ..."); publish();
    char url[192], path[80];
    if (level == 0) { copy(path, sizeof(path), "/api/manufacturers"); }
    else { snprintf(path, sizeof(path), level == 1 ? "/api/manufacturers/%ld/series" : "/api/series/%ld/models", (long)parent); }
    snprintf(url, sizeof(url), "http://%s:%u%s", settings.host, settings.api_port, path);
    /* Allocate only the bytes actually needed, keeping the hard upper bound.
     * Small catalogs must not reserve 12 KiB while BLE, MQTT and LVGL run. */
    size_t capacity = 1024;
    char *response = malloc(capacity + 1);
    esp_http_client_config_t config = { .url = url, .timeout_ms = 3000, .disable_auto_redirect = true, .buffer_size = 512 };
    esp_http_client_handle_t client = response != NULL ? esp_http_client_init(&config) : NULL;
    cJSON *json = NULL;
    bool ok = false;
    if (client != NULL && esp_http_client_open(client, 0) == ESP_OK) {
        int64_t length = esp_http_client_fetch_headers(client);
        if (length >= 0 && length <= CATALOG_RESPONSE_BYTES && esp_http_client_get_status_code(client) == 200) {
            size_t used = 0;
            while (true) {
                if (used == capacity) {
                    if (capacity == CATALOG_RESPONSE_BYTES) { break; }
                    size_t expanded_size = capacity + 1024;
                    char *expanded = realloc(response, expanded_size + 1);
                    if (expanded == NULL) { break; }
                    response = expanded; capacity = expanded_size;
                }
                int amount = esp_http_client_read(client, response + used, capacity - used);
                if (amount > 0) { used += (size_t)amount; }
                if (esp_http_client_is_complete_data_received(client)) {
                    response[used] = 0;
                    if (used < CATALOG_RESPONSE_BYTES) { json = cJSON_ParseWithOpts(response, NULL, true); }
                    break;
                }
                if (amount <= 0) { break; }
            }
        }
    }
    if (cJSON_IsArray(json) && cJSON_GetArraySize(json) <= CATALOG_LIMIT) {
        toolscan_catalog_t *updated = malloc(sizeof(*updated));
        if (updated != NULL) {
            *updated = state.catalog; updated->version = 1;
            updated->count[level] = 0; updated->parent[level] = parent;
            for (unsigned j = level + 1; j < 3; ++j) { updated->count[j] = 0; updated->parent[j] = 0; }
            ok = true;
            cJSON *item;
            cJSON_ArrayForEach(item, json) {
                catalog_item_t *entry = &updated->items[level][updated->count[level]];
                cJSON *name = cJSON_GetObjectItemCaseSensitive(item, "name");
                if (!json_integer(cJSON_GetObjectItemCaseSensitive(item, "id"), &entry->id) ||
                    !cJSON_IsString(name) || name->valuestring[0] == 0 || strlen(name->valuestring) >= sizeof(entry->name) ||
                    strchr(name->valuestring, '\n') != NULL || strchr(name->valuestring, '\r') != NULL) { ok = false; break; }
                for (unsigned i = 0; i < updated->count[level]; ++i) { if (updated->items[level][i].id == entry->id) { ok = false; } }
                copy(entry->name, sizeof(entry->name), name->valuestring); updated->count[level]++;
            }
            if (ok) {
                if (memcmp(updated, &state.catalog, sizeof(*updated)) != 0 && !save_blob("catalog", updated, sizeof(*updated))) { ok = false; }
                if (ok) { state.catalog = *updated; state.catalog_revision++; }
            }
            free(updated);
        }
    }
    TEXT(backend, ok ? "API: katalog hentet (HTTP 200)" : "Fejl: API/DNS/HTTP/katalog. Kontroller server og netvaerk.");
    cJSON_Delete(json); free(response);
    if (client != NULL) { esp_http_client_close(client); esp_http_client_cleanup(client); }
    state.catalog_busy = false;
}
static void make_uuid(char out[37])
{
    uint8_t bytes[16]; esp_fill_random(bytes, sizeof(bytes));
    bytes[6] = (bytes[6] & 15) | 0x40; bytes[8] = (bytes[8] & 63) | 0x80;
    snprintf(out, 37, "%02x%02x%02x%02x-%02x%02x-%02x%02x-%02x%02x-%02x%02x%02x%02x%02x%02x",
        bytes[0],bytes[1],bytes[2],bytes[3],bytes[4],bytes[5],bytes[6],bytes[7],bytes[8],bytes[9],bytes[10],bytes[11],bytes[12],bytes[13],bytes[14],bytes[15]);
}
static void add_registration(const command_t *cmd)
{
    if (!storage_ok) { TEXT(registration, "Fejl: NVS utilgaengelig. Intet nyt gemt."); return; }
    if (!catalog_contains(2, cmd->parent) || cmd->address_type > 1) { TEXT(registration, "Fejl: model eller adressetype ugyldig"); return; }
    const char *type = cmd->address_type == 0 ? "public" : "random";
    if (registration_find_device(&pending, cmd->parent, cmd->address, type) >= 0) { TEXT(registration, "Findes allerede i koe; samme ID genbruges"); return; }
    if (pending.count == REGISTRATION_CAPACITY) { TEXT(registration, "Fejl: koe fuld. Synkroniser foer flere registreringer."); return; }
    registration_t item = { .model_id = cmd->parent };
    make_uuid(item.id); copy(item.address, sizeof(item.address), cmd->address); copy(item.address_type, sizeof(item.address_type), type);
    registration_queue_t updated = pending;
    if (!registration_push(&updated, &item)) { TEXT(registration, "Fejl: ugyldig registrering"); return; }
    if (save_blob("pending", &updated, sizeof(updated))) {
        pending = updated; TEXT(registration, "Afventer synkronisering (gemt i NVS)"); next_send = 0;
    }
}
static void apply_ack(const ack_t *ack)
{
    int index = registration_find_id(&pending, ack->id);
    if (index < 0 || !storage_ok) { return; }
    registration_queue_t updated = pending;
    bool success = registration_remove_ack(&updated, ack->id, ack->status);
    if (!success) {
        if (updated.items[index].rejected) { return; }
        updated.items[index].rejected = true;
    }
    if (save_blob("pending", &updated, sizeof(updated))) {
        pending = updated;
        if (success) { TEXT(registration, "Registreret: gyldig succes-ACK modtaget"); }
        else { TEXT(registration, "Fejl: server afviste registrering. Gemt i koe."); }
        if (strcmp(inflight, ack->id) == 0) { inflight[0] = 0; next_send = 0; }
    }
}
static void send_pending(uint64_t now)
{
    if (!storage_ok || !atomic_load(&has_ip) || !atomic_load(&ack_subscribed) || now < next_send) { return; }
    if (inflight[0] != 0) {
        TEXT(registration, "Fejl: ACK-timeout. Bevares; genforsoeg med samme ID.");
        inflight[0] = 0; next_send = now + NETWORK_RETRY_MS; return;
    }
    const registration_t *item = NULL;
    for (unsigned i = 0; i < pending.count; ++i) { if (!pending.items[i].rejected) { item = &pending.items[i]; break; } }
    if (item == NULL) { return; }
    char json[240];
    snprintf(json, sizeof(json), "{\"registrationId\":\"%s\",\"toolModelId\":%ld,\"bluetoothAddress\":\"%s\",\"addressType\":\"%s\"}",
        item->id, (long)item->model_id, item->address, item->address_type);
    if (esp_mqtt_client_enqueue(mqtt, REG_TOPIC, json, 0, 1, 0, true) >= 0) {
        copy(inflight, sizeof(inflight), item->id); next_send = now + REGISTRATION_ACK_MS;
        TEXT(registration, "Sendt, afventer kvittering");
    } else { TEXT(registration, "Fejl: MQTT-koe fuld/utilgaengelig. Data bevaret."); next_send = now + NETWORK_RETRY_MS; }
}
static void handle_command(const command_t *cmd)
{
    switch (cmd->kind) {
    case CMD_SCAN:
        if (!state.scanning) {
            wifi_scan_config_t config = { .show_hidden = false };
            if (esp_wifi_scan_start(&config, false) == ESP_OK) { state.scanning = true; }
            else { TEXT(wifi, "Fejl: scan optaget. Proev igen efter forbindelsesforsoeg."); }
        }
        break;
    case CMD_CONNECT:
        copy(desired.ssid, sizeof(desired.ssid), cmd->ssid); copy(desired.password, sizeof(desired.password), cmd->password);
        TEXT(ssid, desired.ssid); begin_connect(); break;
    case CMD_SERVER: {
        if (strcmp(settings.host, cmd->host) == 0 && settings.mqtt_port == cmd->mqtt_port && settings.api_port == cmd->api_port) {
            break; /* Preserve cached catalog and avoid a redundant flash write. */
        }
        settings_t updated = settings;
        copy(updated.host, sizeof(updated.host), cmd->host); updated.mqtt_port = cmd->mqtt_port; updated.api_port = cmd->api_port;
        /* Clear cached IDs before changing server: IDs belong to one backend. */
        toolscan_catalog_t *empty = calloc(1, sizeof(*empty));
        if (empty == NULL) { TEXT(backend, "Fejl: mangler RAM"); break; }
        empty->version = 1;
        if (save_blob("catalog", empty, sizeof(*empty))) {
            state.catalog = *empty;
            state.catalog_revision++;
            if (save_blob("settings", &updated, sizeof(updated))) {
                settings = updated; copy(desired.host, sizeof(desired.host), updated.host);
                desired.mqtt_port = updated.mqtt_port; desired.api_port = updated.api_port;
                TEXT(host, settings.host); state.mqtt_port = settings.mqtt_port; state.api_port = settings.api_port;
                stop_mqtt(); TEXT(backend, "Server gemt; API endnu ikke testet");
            }
        }
        free(empty); break;
    }
    case CMD_CATALOG: fetch_catalog(cmd->level, cmd->parent); break;
    case CMD_REGISTER: add_registration(cmd); break;
    case CMD_RETRY: {
        if (!storage_ok) { TEXT(registration, "Fejl: NVS utilgaengelig. Genstart kraeves."); break; }
        registration_queue_t updated = pending;
        bool changed = false;
        for (unsigned i = 0; i < updated.count; ++i) { changed |= updated.items[i].rejected; updated.items[i].rejected = false; }
        if (!changed || save_blob("pending", &updated, sizeof(updated))) {
            pending = updated; next_send = 0; inflight[0] = 0;
            TEXT(registration, "Afventer synkronisering; samme ID genbruges");
        }
        break;
    }
    }
}
static void network_task(void *arg)
{
    (void)arg;
    bool previous_ip = false;
    unsigned last_flags = UINT_MAX;
    if (desired.ssid[0]) { begin_connect(); }
    publish();
    while (true) {
        command_t cmd;
        if (xQueueReceive(commands, &cmd, pdMS_TO_TICKS(100)) == pdTRUE) {
            handle_command(&cmd); memset(&cmd, 0, sizeof(cmd)); publish();
        }
        ack_t ack;
        while (xQueueReceive(acks, &ack, 0) == pdTRUE) { apply_ack(&ack); publish(); }
        if (atomic_exchange(&scan_done, false)) { scan_results(); publish(); }
        uint64_t now = now_ms();
        bool ip = atomic_load(&has_ip);
        if (ip && !previous_ip) {
            next_connect = 0;
            connecting = false; TEXT(wifi, "Forbundet");
            wifi_ap_record_t ap;
            if (esp_wifi_sta_get_ap_info(&ap) == ESP_OK && strcmp((const char *)ap.ssid, desired.ssid) == 0 &&
                (strcmp(settings.ssid, desired.ssid) != 0 || strcmp(settings.password, desired.password) != 0)) {
                settings_t updated = settings;
                copy(updated.ssid, sizeof(updated.ssid), desired.ssid); copy(updated.password, sizeof(updated.password), desired.password);
                if (save_blob("settings", &updated, sizeof(updated))) { settings = updated; }
            }
            publish();
        }
        if (!ip && previous_ip) {
            stop_mqtt(); next_connect = now + NETWORK_RETRY_MS; connecting = false;
            TEXT(wifi, "Fejl: forbindelse mistet; genforbinder"); TEXT(backend, "Utilgaengelig: Wi-Fi afbrudt");
            if (pending.count) { TEXT(registration, "Afventer synkronisering (gemt i NVS)"); }
            publish();
        }
        previous_ip = ip;
        if (connecting && !ip && now - connect_started >= WIFI_CONNECT_MS) {
            esp_wifi_disconnect(); connecting = false; next_connect = now + NETWORK_RETRY_MS;
            TEXT(wifi, "Fejl: Wi-Fi-timeout/adgang. Proever igen."); publish();
        }
        if (!ip && !connecting && !state.scanning && desired.ssid[0] && now >= next_connect) { begin_connect(); publish(); }
        if (ip && mqtt == NULL && now >= next_connect) { start_mqtt(); next_connect = now + NETWORK_RETRY_MS; publish(); }
        unsigned flags = (ip ? 1 : 0) | (atomic_load(&broker_connected) ? 2 : 0) |
            (atomic_load(&ack_subscribed) ? 4 : 0) | (atomic_load(&broker_error) ? 8 : 0);
        if (flags != last_flags) {
            if (!ip) { TEXT(mqtt, "Ikke forbundet: Wi-Fi mangler"); }
            else if (atomic_load(&broker_error)) { TEXT(mqtt, "Fejl: broker/DNS/adgang. Kontroller netvaerk."); }
            else if (atomic_load(&ack_subscribed)) { TEXT(mqtt, "Forbundet; ACK-abonnement bekraeftet"); }
            else if (atomic_load(&broker_connected)) { TEXT(mqtt, "Forbundet; afventer ACK-abonnement"); }
            else { TEXT(mqtt, "Ikke forbundet; genforsoeger"); }
            if (!(flags & 4) && inflight[0]) {
                inflight[0] = 0; next_send = 0; TEXT(registration, "Afventer synkronisering (gemt i NVS)");
            }
            last_flags = flags; publish();
        }
        char before[sizeof(state.registration)]; memcpy(before, state.registration, sizeof(before));
        send_pending(now);
        if (memcmp(before, state.registration, sizeof(before)) != 0) { publish(); }
    }
}
static esp_err_t network_init(void)
{
    commands = xQueueCreate(4, sizeof(command_t)); acks = xQueueCreate(8, sizeof(ack_t));
    snapshot_lock = xSemaphoreCreateMutex();
    if (commands == NULL || acks == NULL || snapshot_lock == NULL) { return ESP_ERR_NO_MEM; }
    settings.version = CONFIG_VERSION; copy(settings.host, sizeof(settings.host), "raspberrypi.local");
    settings.mqtt_port = 1883; settings.api_port = 5000;
    state.catalog.version = 1; registration_queue_init(&pending);
    esp_err_t err = nvs_open("toolscan", NVS_READWRITE, &storage);
    if (err != ESP_OK) { return err; }
    storage_ok = true;
    settings_t saved;
    err = read_blob("settings", &saved, sizeof(saved));
    if (err == ESP_OK && saved.version == CONFIG_VERSION && memchr(saved.host, 0, sizeof(saved.host)) &&
        memchr(saved.ssid, 0, sizeof(saved.ssid)) && memchr(saved.password, 0, sizeof(saved.password)) &&
        valid_host(saved.host) && saved.mqtt_port && saved.api_port) { settings = saved; }
    else if (err != ESP_ERR_NVS_NOT_FOUND) { storage_ok = false; }
    err = read_blob("pending", &pending, sizeof(pending));
    if (err != ESP_ERR_NVS_NOT_FOUND && (err != ESP_OK || !registration_queue_valid(&pending))) {
        registration_queue_init(&pending); storage_ok = false; /* Do not overwrite unknown/corrupt flash data. */
    }
    err = read_blob("catalog", &state.catalog, sizeof(state.catalog));
    if (err != ESP_OK || !valid_catalog(&state.catalog)) { memset(&state.catalog, 0, sizeof(state.catalog)); state.catalog.version = 1; }
    desired = settings;
    TEXT(host, settings.host); TEXT(ssid, settings.ssid); state.mqtt_port = settings.mqtt_port; state.api_port = settings.api_port;
    TEXT(wifi, "Ikke konfigureret"); TEXT(mqtt, "Ikke forbundet"); TEXT(backend, "API endnu ikke testet");
    TEXT(registration, storage_ok ? (pending.count ? "Afventer synkronisering (NVS)" : "Ingen afventende registreringer") : "Fejl: NVS utilgaengelig/ukendt format. Data bevares.");
    publish();
    ESP_RETURN_ON_ERROR(esp_netif_init(), "NET", "netif init");
    ESP_RETURN_ON_ERROR(esp_event_loop_create_default(), "NET", "event loop");
    if (esp_netif_create_default_wifi_sta() == NULL) { return ESP_ERR_NO_MEM; }
    wifi_init_config_t config = WIFI_INIT_CONFIG_DEFAULT();
    ESP_RETURN_ON_ERROR(esp_wifi_init(&config), "NET", "wifi init");
    ESP_RETURN_ON_ERROR(esp_wifi_set_storage(WIFI_STORAGE_RAM), "NET", "wifi storage");
    ESP_RETURN_ON_ERROR(esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, wifi_event, NULL), "NET", "wifi events");
    ESP_RETURN_ON_ERROR(esp_event_handler_register(IP_EVENT, ESP_EVENT_ANY_ID, wifi_event, NULL), "NET", "IP events");
    ESP_RETURN_ON_ERROR(esp_wifi_set_mode(WIFI_MODE_STA), "NET", "wifi mode");
    ESP_RETURN_ON_ERROR(esp_wifi_start(), "NET", "wifi start");
    return xTaskCreate(network_task, "toolscan_net", 8192, NULL, 3, NULL) == pdPASS ? ESP_OK : ESP_ERR_NO_MEM;
}
esp_err_t toolscan_network_start(void)
{
    esp_err_t err = network_init();
    atomic_store(&network_ready, err == ESP_OK);
    if (err != ESP_OK && snapshot_lock != NULL) {
        TEXT(wifi, "Fejl: netvaerk kunne ikke initialiseres"); publish();
    }
    return err;
}
static bool submit(const command_t *cmd) { return atomic_load(&network_ready) && xQueueSend(commands, cmd, 0) == pdTRUE; }
bool toolscan_network_scan(void) { command_t cmd = { .kind = CMD_SCAN }; return submit(&cmd); }
bool toolscan_network_connect(const char *ssid, const char *password)
{
    size_t n = strlen(password);
    if (!ssid[0] || strlen(ssid) > 32 || (n && n < 8) || n > 63) { return false; }
    command_t cmd = { .kind = CMD_CONNECT };
    copy(cmd.ssid, sizeof(cmd.ssid), ssid); copy(cmd.password, sizeof(cmd.password), password);
    bool ok = submit(&cmd); memset(&cmd, 0, sizeof(cmd)); return ok;
}
bool toolscan_network_server(const char *host, uint16_t mqtt_port, uint16_t api_port)
{
    if (!valid_host(host) || !mqtt_port || !api_port) { return false; }
    command_t cmd = { .kind = CMD_SERVER, .mqtt_port = mqtt_port, .api_port = api_port };
    copy(cmd.host, sizeof(cmd.host), host); return submit(&cmd);
}
bool toolscan_network_catalog(unsigned level, int32_t parent)
{
    command_t cmd = { .kind = CMD_CATALOG, .level = level, .parent = parent }; return submit(&cmd);
}
bool toolscan_network_register(int32_t model, const char *address, uint8_t address_type)
{
    if (strlen(address) != 17 || address_type > 1) { return false; }
    command_t cmd = { .kind = CMD_REGISTER, .parent = model, .address_type = address_type };
    copy(cmd.address, sizeof(cmd.address), address); return submit(&cmd);
}
bool toolscan_network_retry(void) { command_t cmd = { .kind = CMD_RETRY }; return submit(&cmd); }
