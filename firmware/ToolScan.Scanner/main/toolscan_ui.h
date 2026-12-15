#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "rssi_analyzer.h"
#define UI_MAX_CANDIDATES 50
typedef struct {
    char address[18];
    uint8_t address_type;
    int latest;
    float median;
    float delta;
    float baseline;
    bool baseline_valid, near_valid;
    unsigned baseline_samples, near_samples;
    char advertising[63];
    rssi_status_t status; /* Store the code once; GUI looks up the shared text. */
} toolscan_ui_candidate_t;
typedef struct {
    int mode;
    unsigned remaining_ms;
    unsigned devices;
    unsigned count;
    toolscan_ui_candidate_t candidates[UI_MAX_CANDIDATES];
} toolscan_ui_snapshot_t;
void toolscan_ui_start(void);
void toolscan_ui_publish(const toolscan_ui_snapshot_t *snapshot);
void toolscan_ui_touch(int x, int y, bool pressed);
