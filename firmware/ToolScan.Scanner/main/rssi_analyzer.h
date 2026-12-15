#ifndef TOOLSCAN_RSSI_ANALYZER_H
#define TOOLSCAN_RSSI_ANALYZER_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "rssi_config.h"

typedef struct {
    uint8_t address[6]; /* NimBLE byte order; print bytes 5 through 0. */
    uint8_t address_type;
    int8_t rssi;
    uint64_t observed_ms; /* Monotonic time, not UTC. */
    uint8_t advertising_length;
    uint8_t advertising[31]; /* Last legacy advertising payload, not a permanent identity. */
    uint8_t event_type;
} rssi_observation_t;

typedef struct {
    bool used;
    uint8_t address[6];
    uint8_t address_type;
    int8_t latest_rssi;
    float median_rssi;
    uint32_t total_samples;
    uint32_t phase_samples;
    uint64_t last_seen_ms;
    int8_t history[RSSI_HISTORY_SIZE];
    size_t history_count;
    size_t history_next;
    bool baseline_valid;
    float baseline_rssi;
    uint32_t baseline_samples;
    uint64_t baseline_seen_ms;
    uint8_t advertising_length;
    uint8_t advertising[31];
    uint8_t event_type;
} rssi_device_t;

typedef struct {
    rssi_device_t devices[MAX_BLE_DEVICES];
    uint32_t capacity_drops;
} rssi_analyzer_t;

typedef enum {
    RSSI_CANDIDATE,
    RSSI_AMBIGUOUS,
    RSSI_NO_BASELINE,
    RSSI_TOO_FEW_SAMPLES,
    RSSI_STALE,
    RSSI_NO_NEAR_SAMPLES,
    RSSI_NO_GAIN,
    RSSI_UNSTABLE
} rssi_status_t;

typedef struct {
    size_t device_index;
    rssi_status_t status;
    float delta_db;
    float score; /* median + delta, only meaningful with a valid baseline. */
    bool eligible;
} rssi_result_t;

float rssi_median(const int8_t *samples, size_t count);
void rssi_analyzer_init(rssi_analyzer_t *analyzer);
bool rssi_analyzer_observe(rssi_analyzer_t *analyzer, const rssi_observation_t *observation);
void rssi_analyzer_begin_near(rssi_analyzer_t *analyzer, uint64_t now_ms);
size_t rssi_analyzer_rank(const rssi_analyzer_t *analyzer, uint64_t now_ms,
                          bool near_phase, rssi_result_t results[MAX_BLE_DEVICES]);
bool rssi_device_active(const rssi_device_t *device, uint64_t now_ms);
const char *rssi_status_name(rssi_status_t status);

#endif
