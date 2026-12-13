#ifndef TOOLSCAN_SCAN_STATE_H
#define TOOLSCAN_SCAN_STATE_H

#include "rssi_analyzer.h"

typedef enum {
    IDLE,
    BASELINE_SCANNING,
    NEAR_SCANNING,
    PROCESSING,
    RESULTS,
    ERROR
} scan_mode_t;

/* One owner task; future touch commands must be delivered to that task. */
typedef struct {
    scan_mode_t mode;
    uint64_t phase_start_ms;
    uint64_t deadline_ms;
    uint64_t result_ms;
    uint32_t late_reports;
    bool radio_stopped;
    bool results_taken;
    rssi_analyzer_t analyzer;
    size_t result_count;
    rssi_result_t results[MAX_BLE_DEVICES];
} scan_state_t;

void scan_state_init(scan_state_t *state);
bool scan_state_start(scan_state_t *state, uint64_t now_ms);
void scan_state_tick(scan_state_t *state, uint64_t now_ms);
void scan_state_observe(scan_state_t *state, const rssi_observation_t *observation);
void scan_state_fail(scan_state_t *state);
/* A stop acknowledgement is required before publishing or replacing results. */
void scan_state_confirm_stopped(scan_state_t *state);
bool scan_state_take_results(scan_state_t *state);
const char *scan_mode_name(scan_mode_t mode);

#endif
