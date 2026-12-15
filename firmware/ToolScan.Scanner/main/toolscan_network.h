#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"

#define NETWORK_AP_LIMIT 16
#define CATALOG_LIMIT 24
#define NETWORK_RETRY_MS 15000
#define REGISTRATION_ACK_MS 15000
#define CATALOG_RESPONSE_BYTES 12288
typedef struct { int32_t id; char name[80]; } catalog_item_t;
typedef struct {
    uint32_t version;
    unsigned count[3];
    int32_t parent[3];
    catalog_item_t items[3][CATALOG_LIMIT];
} toolscan_catalog_t;
typedef struct { char ssid[33]; int rssi; bool open; } toolscan_ap_t;
typedef struct {
    unsigned revision;
    unsigned catalog_revision;
    char wifi[96], mqtt[96], backend[128], registration[128];
    char host[64];
    uint16_t mqtt_port, api_port;
    char ssid[33];
    bool scanning, connected, catalog_busy;
    unsigned ap_count, pending, rejected;
    toolscan_ap_t aps[NETWORK_AP_LIMIT];
    toolscan_catalog_t catalog;
} toolscan_network_snapshot_t;

esp_err_t toolscan_network_start(void);
bool toolscan_network_snapshot(toolscan_network_snapshot_t *out);
bool toolscan_network_scan(void);
bool toolscan_network_connect(const char *ssid, const char *password);
bool toolscan_network_server(const char *host, uint16_t mqtt_port, uint16_t api_port);
bool toolscan_network_catalog(unsigned level, int32_t parent);
bool toolscan_network_register(int32_t model, const char *address, uint8_t address_type);
bool toolscan_network_retry(void);
