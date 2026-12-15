#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#if defined(_MSC_VER) && defined(_DEBUG)
#include <crtdbg.h>
#endif

#include "rssi_analyzer.h"
#include "scan_state.h"

#define CHECK(condition) do { if (!(condition)) { \
    fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #condition); \
    exit(EXIT_FAILURE); } } while (0)

static rssi_observation_t observation(uint8_t id, uint8_t type, int8_t rssi, uint64_t time)
{
    rssi_observation_t sample = { .address_type = type, .rssi = rssi, .observed_ms = time };
    sample.address[0] = id;
    return sample;
}

static void add_samples(rssi_analyzer_t *analyzer, uint8_t id, int8_t value,
                        size_t count, uint64_t time)
{
    for (size_t i = 0; i < count; ++i) {
        rssi_observation_t sample = observation(id, 0, value, time + i);
        CHECK(rssi_analyzer_observe(analyzer, &sample));
    }
}

static const rssi_result_t *find_result(const rssi_analyzer_t *analyzer,
                                       const rssi_result_t *results, size_t count, uint8_t id)
{
    for (size_t i = 0; i < count; ++i) {
        if (analyzer->devices[results[i].device_index].address[0] == id) {
            return &results[i];
        }
    }
    CHECK(false);
    return NULL;
}

static void test_median_odd(void)
{
    const int8_t values[] = {-62, -60, -85, -61, -59};
    CHECK(rssi_median(values, 5) == -61.0f);
    CHECK(values[2] == -85);
}

static void test_median_even_and_empty(void)
{
    const int8_t values[] = {-60, -63, -61, -80};
    CHECK(rssi_median(values, 4) == -62.0f);
    CHECK(rssi_median(values, 2) == -61.5f);
    CHECK(rssi_median(values, 1) == -60.0f);
    CHECK(rssi_median(NULL, 0) == 0.0f);
    CHECK(rssi_median(values, RSSI_HISTORY_SIZE + 1) == 0.0f);
}

static void test_ring_wrap(void)
{
    rssi_analyzer_t analyzer;
    rssi_analyzer_init(&analyzer);
    for (int i = 0; i < 12; ++i) {
        rssi_observation_t sample = observation(1, 0, (int8_t)(-100 + i), (uint64_t)i);
        CHECK(rssi_analyzer_observe(&analyzer, &sample));
    }
    const rssi_device_t *device = &analyzer.devices[0];
    CHECK(device->history_count == 10);
    CHECK(device->history_next == 2);
    CHECK(device->total_samples == 12);
    CHECK(device->phase_samples == 12);
    CHECK(device->latest_rssi == -89);
    CHECK(device->history[0] == -90 && device->history[1] == -89);
    CHECK(device->median_rssi == -93.5f);
}

static void test_address_types_and_invalid_rssi(void)
{
    rssi_analyzer_t analyzer;
    rssi_analyzer_init(&analyzer);
    rssi_observation_t sample = observation(1, 0, -50, 0);
    CHECK(rssi_analyzer_observe(&analyzer, &sample));
    sample.address_type = 1;
    CHECK(rssi_analyzer_observe(&analyzer, &sample));
    CHECK(analyzer.devices[0].address_type != analyzer.devices[1].address_type);
    sample.rssi = 127;
    CHECK(!rssi_analyzer_observe(&analyzer, &sample));
    CHECK(analyzer.devices[1].total_samples == 1);
}

static void test_capacity_and_inactive_eviction(void)
{
    rssi_analyzer_t analyzer;
    rssi_analyzer_init(&analyzer);
    for (size_t i = 0; i < MAX_BLE_DEVICES; ++i) {
        add_samples(&analyzer, (uint8_t)i, -60, 1, i == 0 ? 0 : 1000);
    }
    rssi_observation_t extra = observation(99, 0, -40, 1001);
    CHECK(!rssi_analyzer_observe(&analyzer, &extra));
    CHECK(analyzer.capacity_drops == 1);
    for (size_t i = 0; i < MAX_BLE_DEVICES; ++i) {
        CHECK(analyzer.devices[i].address[0] == i);
        CHECK(analyzer.devices[i].total_samples == 1);
    }
    analyzer.devices[0].baseline_valid = true;
    extra.observed_ms = DEVICE_TIMEOUT_MS;
    CHECK(rssi_analyzer_observe(&analyzer, &extra));
    CHECK(analyzer.devices[0].address[0] == 99);
    CHECK(!analyzer.devices[0].baseline_valid);
    CHECK(analyzer.devices[0].history_count == 1);
    for (size_t i = 1; i < MAX_BLE_DEVICES; ++i) {
        CHECK(analyzer.devices[i].address[0] == i);
        CHECK(analyzer.devices[i].latest_rssi == -60);
    }
}

static void test_baseline_delta_and_phase_isolation(void)
{
    rssi_analyzer_t analyzer;
    rssi_result_t results[MAX_BLE_DEVICES];
    rssi_analyzer_init(&analyzer);
    add_samples(&analyzer, 1, -78, 5, 8000);
    rssi_analyzer_begin_near(&analyzer, 10000);
    CHECK(analyzer.devices[0].baseline_valid);
    CHECK(analyzer.devices[0].baseline_rssi == -78.0f);
    CHECK(analyzer.devices[0].baseline_samples == 5);
    CHECK(analyzer.devices[0].history_count == 0);
    CHECK(analyzer.devices[0].phase_samples == 0);
    add_samples(&analyzer, 1, -45, 5, 18000);
    CHECK(rssi_analyzer_rank(&analyzer, 20000, true, results) == 1);
    CHECK(results[0].delta_db == 33.0f);
    CHECK(results[0].score == -12.0f);
    CHECK(results[0].status == RSSI_CANDIDATE);
    CHECK(analyzer.devices[0].median_rssi == -45.0f);
    CHECK(analyzer.devices[0].total_samples == 10);
}

static void test_insufficient_baseline(void)
{
    rssi_analyzer_t analyzer;
    rssi_result_t results[MAX_BLE_DEVICES];
    rssi_analyzer_init(&analyzer);
    add_samples(&analyzer, 1, -70, 4, 8000);
    rssi_analyzer_begin_near(&analyzer, 10000);
    CHECK(!analyzer.devices[0].baseline_valid);
    add_samples(&analyzer, 1, -40, 5, 18000);
    CHECK(rssi_analyzer_rank(&analyzer, 20000, true, results) == 1);
    CHECK(!results[0].eligible);
    CHECK(results[0].status == RSSI_NO_BASELINE);
}

static void test_insufficient_near_samples(void)
{
    rssi_analyzer_t analyzer;
    rssi_result_t results[MAX_BLE_DEVICES];
    rssi_analyzer_init(&analyzer);
    add_samples(&analyzer, 1, -70, 5, 8000);
    rssi_analyzer_begin_near(&analyzer, 10000);
    add_samples(&analyzer, 1, -40, 4, 18000);
    CHECK(rssi_analyzer_rank(&analyzer, 20000, true, results) == 1);
    CHECK(!results[0].eligible);
    CHECK(results[0].status == RSSI_TOO_FEW_SAMPLES);
}

static void test_ambiguity_and_missing_baseline(void)
{
    rssi_analyzer_t analyzer;
    rssi_result_t results[MAX_BLE_DEVICES];
    rssi_analyzer_init(&analyzer);
    add_samples(&analyzer, 1, -78, 5, 8000);
    add_samples(&analyzer, 2, -77, 5, 8000);
    rssi_analyzer_begin_near(&analyzer, 10000);
    add_samples(&analyzer, 1, -45, 5, 18000);
    add_samples(&analyzer, 2, -45, 5, 18000);
    add_samples(&analyzer, 3, -20, 10, 18000);
    CHECK(rssi_analyzer_rank(&analyzer, 20000, true, results) == 3);
    CHECK(results[0].status == RSSI_AMBIGUOUS);
    CHECK(results[1].status == RSSI_AMBIGUOUS);
    CHECK(analyzer.devices[results[0].device_index].address[0] == 1);
    CHECK(results[2].status == RSSI_NO_BASELINE);
    CHECK(!results[2].eligible);
}

static void test_distinct_candidates_and_no_gain(void)
{
    rssi_analyzer_t analyzer;
    rssi_result_t results[MAX_BLE_DEVICES];
    rssi_analyzer_init(&analyzer);
    add_samples(&analyzer, 1, -78, 5, 8000);
    add_samples(&analyzer, 2, -70, 5, 8000);
    add_samples(&analyzer, 3, -50, 5, 8000);
    rssi_analyzer_begin_near(&analyzer, 10000);
    add_samples(&analyzer, 1, -45, 5, 18000);
    add_samples(&analyzer, 2, -60, 5, 18000);
    add_samples(&analyzer, 3, -51, 5, 18000);
    CHECK(rssi_analyzer_rank(&analyzer, 20000, true, results) == 3);
    CHECK(results[0].status == RSSI_CANDIDATE);
    CHECK(results[1].status == RSSI_CANDIDATE);
    CHECK(results[2].status == RSSI_NO_GAIN);
    CHECK(results[2].delta_db == -1.0f);
}

static void test_disappearing_devices_and_stale_baseline(void)
{
    rssi_analyzer_t analyzer;
    rssi_result_t results[MAX_BLE_DEVICES];
    rssi_analyzer_init(&analyzer);
    add_samples(&analyzer, 1, -80, 5, 8000);
    add_samples(&analyzer, 2, -80, 5, 8000);
    add_samples(&analyzer, 3, -80, 5, 0);
    rssi_analyzer_begin_near(&analyzer, 10000);
    CHECK(!analyzer.devices[2].baseline_valid);
    add_samples(&analyzer, 1, -40, 5, 11000);
    add_samples(&analyzer, 3, -40, 5, 18000);
    size_t count = rssi_analyzer_rank(&analyzer, 20000, true, results);
    CHECK(count == 3);
    CHECK(find_result(&analyzer, results, count, 1)->status == RSSI_STALE);
    CHECK(find_result(&analyzer, results, count, 2)->status == RSSI_NO_NEAR_SAMPLES);
    CHECK(find_result(&analyzer, results, count, 3)->status == RSSI_NO_BASELINE);
    CHECK(!rssi_device_active(&analyzer.devices[1], 23004));
    CHECK(rssi_device_active(&analyzer.devices[1], 23003));
}

static void test_state_deadlines_delays_and_restart(void)
{
    scan_state_t state;
    scan_state_init(&state);
    CHECK(state.mode == IDLE);
    CHECK(scan_state_start(&state, 0));
    CHECK(!scan_state_start(&state, 1));
    for (int i = 0; i < 5; ++i) {
        rssi_observation_t sample = observation(1, 0, -78, (uint64_t)(9995 + i));
        scan_state_observe(&state, &sample);
    }
    rssi_observation_t boundary = observation(1, 0, -45, 10000);
    scan_state_observe(&state, &boundary);
    CHECK(state.mode == NEAR_SCANNING);
    CHECK(state.analyzer.devices[0].phase_samples == 1);
    CHECK(state.analyzer.devices[0].baseline_samples == 5);
    boundary.observed_ms = 9999;
    scan_state_observe(&state, &boundary);
    CHECK(state.late_reports == 1);
    for (int i = 0; i < 5; ++i) {
        rssi_observation_t sample = observation(1, 0, -45, (uint64_t)(18000 + i));
        scan_state_observe(&state, &sample);
    }
    boundary.observed_ms = 20000;
    scan_state_observe(&state, &boundary);
    CHECK(state.mode == RESULTS);
    CHECK(state.result_ms == 20000);
    CHECK(state.result_count == 1);
    CHECK(state.results[0].delta_db == 33.0f);
    CHECK(state.analyzer.devices[0].phase_samples == 6);
    boundary.observed_ms = 30000;
    scan_state_observe(&state, &boundary);
    CHECK(state.analyzer.devices[0].phase_samples == 6);
    CHECK(!scan_state_start(&state, 31000));
    scan_state_confirm_stopped(&state);
    CHECK(scan_state_take_results(&state));
    CHECK(scan_state_start(&state, 31000));
    CHECK(!state.analyzer.devices[0].used);
    scan_state_fail(&state);
    CHECK(state.mode == ERROR);
    scan_state_confirm_stopped(&state);
    CHECK(scan_state_start(&state, 32000));
    CHECK(state.mode == BASELINE_SCANNING);
}

static void test_no_devices_and_long_uptime(void)
{
    scan_state_t state;
    uint64_t start = (uint64_t)UINT32_MAX + 100000;
    scan_state_init(&state);
    CHECK(scan_state_start(&state, start));
    scan_state_tick(&state, start + BASELINE_DURATION_MS - 1);
    CHECK(state.mode == BASELINE_SCANNING);
    scan_state_tick(&state, start + BASELINE_DURATION_MS);
    CHECK(state.mode == NEAR_SCANNING);
    scan_state_tick(&state, start + BASELINE_DURATION_MS + NEAR_DURATION_MS);
    CHECK(state.mode == RESULTS);
    CHECK(state.result_count == 0);
}

static void test_delayed_observation_and_saturated_counts(void)
{
    rssi_analyzer_t analyzer;
    rssi_analyzer_init(&analyzer);
    add_samples(&analyzer, 1, -60, 1, 1000);
    rssi_observation_t sample = observation(1, 0, -20, 999);
    CHECK(!rssi_analyzer_observe(&analyzer, &sample));
    CHECK(analyzer.devices[0].latest_rssi == -60);
    analyzer.devices[0].total_samples = UINT32_MAX;
    analyzer.devices[0].phase_samples = UINT32_MAX;
    sample.observed_ms = 1001;
    CHECK(rssi_analyzer_observe(&analyzer, &sample));
    CHECK(analyzer.devices[0].total_samples == UINT32_MAX);
    CHECK(analyzer.devices[0].phase_samples == UINT32_MAX);
}

static void test_stop_ack_and_results_once(void)
{
    scan_state_t state;
    scan_state_init(&state);
    CHECK(!scan_state_take_results(&state));
    CHECK(scan_state_start(&state, 0));
    scan_state_confirm_stopped(&state); /* An accidental ack during measurement is ignored. */
    CHECK(!state.radio_stopped);
    add_samples(&state.analyzer, 1, -78, 5, 8000);
    scan_state_tick(&state, BASELINE_DURATION_MS);
    add_samples(&state.analyzer, 1, -45, 5, 18000);
    scan_state_tick(&state, BASELINE_DURATION_MS + NEAR_DURATION_MS);
    CHECK(state.mode == RESULTS);
    CHECK(!scan_state_take_results(&state));
    CHECK(!scan_state_start(&state, 21000));
    scan_state_t frozen;
    memcpy(&frozen, &state, sizeof(state));
    rssi_observation_t late = observation(9, 1, -10, 30000);
    scan_state_observe(&state, &late);
    scan_state_fail(&state); /* Late completion/reset cannot change results. */
    scan_state_tick(&state, 40000);
    CHECK(memcmp(&state, &frozen, sizeof(state)) == 0);
    scan_state_confirm_stopped(&state);
    scan_state_confirm_stopped(&state); /* Already stopped is idempotent. */
    CHECK(!scan_state_start(&state, 41000)); /* Must publish first. */
    CHECK(scan_state_take_results(&state));
    CHECK(!scan_state_take_results(&state));
    CHECK(!scan_state_take_results(&state));
    CHECK(state.results[0].delta_db == 33.0f);
    CHECK(scan_state_start(&state, 41000));
    CHECK(!state.results_taken && !state.radio_stopped);
    CHECK(state.result_count == 0);
    CHECK(!state.analyzer.devices[0].used);
    CHECK(state.deadline_ms == 51000);
    scan_state_observe(&state, &late); /* A queued observation from the previous cycle. */
    CHECK(state.late_reports == 1);
    CHECK(!state.analyzer.devices[0].used);
    add_samples(&state.analyzer, 2, -66, 5, 49000);
    scan_state_tick(&state, 51000);
    add_samples(&state.analyzer, 2, -40, 5, 59000);
    scan_state_tick(&state, 61000);
    CHECK(state.result_count == 1);
    CHECK(state.results[0].delta_db == 26.0f);
    CHECK(state.analyzer.devices[0].address[0] == 2);
    CHECK(state.analyzer.devices[0].total_samples == 10);
}

static void test_repeated_cycles_without_allocations(void)
{
    struct {
        uint64_t before;
        scan_state_t state;
        uint64_t after;
    } guarded = {0};
    guarded.before = UINT64_C(0x123456789abcdef0);
    guarded.after = UINT64_C(0xfedcba9876543210);
    scan_state_init(&guarded.state);
#if defined(_MSC_VER) && defined(_DEBUG)
    _CrtMemState heap_before, heap_after, difference;
    _CrtMemCheckpoint(&heap_before);
#endif
    for (unsigned cycle = 0; cycle < 10000; ++cycle) {
        scan_state_t *state = &guarded.state;
        uint64_t time = (uint64_t)cycle * 30000;
        CHECK(scan_state_start(state, time));
        CHECK(state->result_count == 0 && state->analyzer.capacity_drops == 0);
        for (size_t id = 0; id < MAX_BLE_DEVICES; ++id) {
            add_samples(&state->analyzer, (uint8_t)id, -78, 5, time + 8000);
        }
        scan_state_tick(state, time + 10000);
        for (size_t id = 0; id < MAX_BLE_DEVICES; ++id) {
            add_samples(&state->analyzer, (uint8_t)id, -45, 5, time + 18000);
        }
        scan_state_tick(state, time + 20000);
        CHECK(state->result_count == MAX_BLE_DEVICES);
        CHECK(!scan_state_take_results(state));
        scan_state_confirm_stopped(state);
        CHECK(scan_state_take_results(state));
        CHECK(!scan_state_take_results(state));
        for (size_t i = 0; i < state->result_count; ++i) {
            CHECK(state->results[i].delta_db == 33.0f);
            CHECK(state->results[i].status == RSSI_AMBIGUOUS);
        }
        CHECK(guarded.before == UINT64_C(0x123456789abcdef0));
        CHECK(guarded.after == UINT64_C(0xfedcba9876543210));
    }
#if defined(_MSC_VER) && defined(_DEBUG)
    _CrtMemCheckpoint(&heap_after);
    CHECK(!_CrtMemDifference(&difference, &heap_before, &heap_after));
#endif
}

static void test_unstable_and_advertising(void)
{
    rssi_analyzer_t analyzer;
    rssi_analyzer_init(&analyzer);
    add_samples(&analyzer, 1, -70, 5, 8000);
    rssi_analyzer_begin_near(&analyzer, 10000);
    for (unsigned i = 0; i < 10; ++i) {
        rssi_observation_t sample = observation(1, 0, i % 2 ? -35 : -75, 18000 + i);
        sample.advertising_length = 3;
        sample.advertising[0] = 2; sample.advertising[1] = 1; sample.advertising[2] = 6;
        CHECK(rssi_analyzer_observe(&analyzer, &sample));
    }
    rssi_result_t results[MAX_BLE_DEVICES];
    CHECK(rssi_analyzer_rank(&analyzer, 20000, true, results) == 1);
    CHECK(results[0].status == RSSI_UNSTABLE && !results[0].eligible);
    CHECK(analyzer.devices[0].advertising_length == 3 && analyzer.devices[0].advertising[2] == 6);
    rssi_analyzer_init(&analyzer);
    for (unsigned i = 0; i < 10; ++i) {
        rssi_observation_t sample = observation(1, 0, i % 2 ? -30 : -80, 8000 + i);
        CHECK(rssi_analyzer_observe(&analyzer, &sample));
    }
    rssi_analyzer_begin_near(&analyzer, 10000);
    CHECK(!analyzer.devices[0].baseline_valid);
}

int main(void)
{
    test_median_odd();
    test_median_even_and_empty();
    test_ring_wrap();
    test_address_types_and_invalid_rssi();
    test_capacity_and_inactive_eviction();
    test_baseline_delta_and_phase_isolation();
    test_insufficient_baseline();
    test_insufficient_near_samples();
    test_ambiguity_and_missing_baseline();
    test_distinct_candidates_and_no_gain();
    test_disappearing_devices_and_stale_baseline();
    test_state_deadlines_delays_and_restart();
    test_no_devices_and_long_uptime();
    test_delayed_observation_and_saturated_counts();
    test_stop_ack_and_results_once();
    test_repeated_cycles_without_allocations();
    test_unstable_and_advertising();
    puts("PASS: 17 RSSI/state test groups (including 10000 full 50-device cycles)");
    return EXIT_SUCCESS;
}
