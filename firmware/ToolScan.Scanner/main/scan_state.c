#include "scan_state.h"

#include <string.h>

void scan_state_init(scan_state_t *state)
{
    memset(state, 0, sizeof(*state));
    state->mode = IDLE;
    state->radio_stopped = true;
}

bool scan_state_start(scan_state_t *state, uint64_t now_ms)
{
    if (state->mode != IDLE && state->mode != RESULTS && state->mode != ERROR) {
        return false;
    }
    if (!state->radio_stopped || (state->mode == RESULTS && !state->results_taken)) {
        return false;
    }
    scan_state_init(state);
    state->mode = BASELINE_SCANNING;
    state->radio_stopped = false;
    state->phase_start_ms = now_ms;
    state->deadline_ms = now_ms + BASELINE_DURATION_MS;
    return true;
}

void scan_state_tick(scan_state_t *state, uint64_t now_ms)
{
    if (state->mode == BASELINE_SCANNING && now_ms >= state->deadline_ms) {
        rssi_analyzer_begin_near(&state->analyzer, state->deadline_ms);
        state->phase_start_ms = state->deadline_ms;
        state->deadline_ms += NEAR_DURATION_MS;
        state->mode = NEAR_SCANNING;
    }
    if (state->mode == NEAR_SCANNING && now_ms >= state->deadline_ms) {
        state->mode = PROCESSING;
        state->result_ms = state->deadline_ms;
        state->result_count = rssi_analyzer_rank(&state->analyzer, state->result_ms,
                                                true, state->results);
        state->mode = RESULTS;
    }
}

void scan_state_observe(scan_state_t *state, const rssi_observation_t *observation)
{
    scan_state_tick(state, observation->observed_ms);
    if (state->mode != BASELINE_SCANNING && state->mode != NEAR_SCANNING) {
        return;
    }
    if (observation->observed_ms < state->phase_start_ms) {
        if (state->late_reports != UINT32_MAX) {
            ++state->late_reports;
        }
        return;
    }
    rssi_analyzer_observe(&state->analyzer, observation);
}

void scan_state_fail(scan_state_t *state)
{
    if (state->mode == RESULTS) {
        return; /* A late transport error must not invalidate frozen results. */
    }
    state->mode = ERROR;
}

void scan_state_confirm_stopped(scan_state_t *state)
{
    if (state->mode == IDLE || state->mode == RESULTS || state->mode == ERROR) {
        state->radio_stopped = true;
    }
}

bool scan_state_take_results(scan_state_t *state)
{
    if (state->mode != RESULTS || !state->radio_stopped || state->results_taken) {
        return false;
    }
    state->results_taken = true;
    return true;
}

const char *scan_mode_name(scan_mode_t mode)
{
    switch (mode) {
    case IDLE: return "IDLE";
    case BASELINE_SCANNING: return "BASELINE_SCANNING";
    case NEAR_SCANNING: return "NEAR_SCANNING";
    case PROCESSING: return "PROCESSING";
    case RESULTS: return "RESULTS";
    case ERROR: return "ERROR";
    default: return "ERROR";
    }
}
