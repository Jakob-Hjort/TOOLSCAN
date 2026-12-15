#include <stdbool.h>
#include <stdatomic.h>
#include <inttypes.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include "esp_err.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_heap_caps.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "host/ble_gap.h"
#include "host/ble_hs.h"
#include "host/util/util.h"
#include "nimble/nimble_port.h"
#include "nimble/nimble_port_freertos.h"
#include "nvs_flash.h"
#include "scan_state.h"
#include "toolscan.h"
#include "display_test.h"
#include "touch_test.h"
#include "toolscan_ui.h"
#include "toolscan_network.h"

#define START_REQUEST_BIT (1UL << 0)

typedef struct {
    rssi_observation_t observation;
    unsigned generation;
} scan_report_t;

typedef struct {
    rssi_device_t device;
    rssi_result_t result;
} display_row_t;

typedef struct {
    scan_mode_t mode;
    bool ble_running;
    int ble_error;
    unsigned dropped_reports;
    uint32_t capacity_drops;
    uint32_t late_reports;
    uint64_t remaining_ms;
    size_t known_devices;
    size_t active_devices;
    size_t row_count;
    size_t heap_free;
    size_t heap_min;
    size_t heap_largest;
    bool heap_ok;
    display_row_t rows[MAX_DISPLAY_DEVICES];
} display_snapshot_t;

static const char *TAG = "TOOLSCAN";
static QueueHandle_t report_queue;
static QueueHandle_t display_queue;
static struct ble_npl_callout scan_retry;
static struct ble_npl_event radio_control_event;
static TaskHandle_t analysis_handle;
static atomic_uint dropped_reports;
static atomic_bool scanner_running;
static atomic_int scanner_error;
static atomic_uint scanner_generation;
static atomic_bool scanner_wanted;
static atomic_bool scanner_stopped;
static atomic_bool start_enabled;
static scan_state_t scan_state; /* Only analysis_task accesses mutable state. */
static toolscan_ui_snapshot_t gui_snapshot; /* Only analysis_task writes. */

static uint64_t monotonic_ms(void)
{
    return (uint64_t)esp_timer_get_time() / 1000;
}

static void start_scan(void);
static void apply_radio_request(void);

bool toolscan_request_scan(void)
{
    if (!atomic_exchange(&start_enabled, false)) {
        return false;
    }
    return xTaskNotify(analysis_handle, START_REQUEST_BIT, eSetBits) == pdPASS;
}

static void request_radio(bool wanted)
{
    atomic_store(&scanner_stopped, false);
    atomic_store(&scanner_wanted, wanted);
    ble_npl_eventq_put(nimble_port_get_dflt_eventq(), &radio_control_event);
}

static void radio_control(struct ble_npl_event *event)
{
    (void)event;
    apply_radio_request();
}

static void schedule_scan(void)
{
    int rc = ble_npl_callout_reset(&scan_retry,
                                 ble_npl_time_ms_to_ticks32(SCAN_RETRY_MS));
    if (rc != 0) {
        atomic_store(&scanner_error, rc);
    }
}

static int gap_event(struct ble_gap_event *event, void *arg)
{
    unsigned generation = (unsigned)(uintptr_t)arg;
    if (generation != atomic_load(&scanner_generation)) {
        return 0;
    }
    switch (event->type) {
    case BLE_GAP_EVENT_DISC: {
        /* Copy values: the event's storage expires when this callback returns. */
        if (!atomic_load(&scanner_wanted) || !atomic_load(&scanner_running)) {
            break;
        }
        scan_report_t report = {
            .generation = generation,
            .observation = {
                .address_type = event->disc.addr.type,
                .rssi = event->disc.rssi,
                .observed_ms = monotonic_ms(),
            },
        };
        memcpy(report.observation.address, event->disc.addr.val, sizeof(report.observation.address));
        report.observation.advertising_length = event->disc.length_data > 31 ? 31 : event->disc.length_data;
        memcpy(report.observation.advertising, event->disc.data, report.observation.advertising_length);
        report.observation.event_type = event->disc.event_type;
        if (xQueueSend(report_queue, &report, 0) != pdTRUE) {
            atomic_fetch_add(&dropped_reports, 1);
        }
        break;
    }
    case BLE_GAP_EVENT_DISC_COMPLETE:
        atomic_store(&scanner_running, false);
        if (atomic_load(&scanner_wanted)) {
            atomic_store(&scanner_error, event->disc_complete.reason);
            schedule_scan();
        }
        break;
    default:
        break;
    }
    return 0;
}

static void start_scan(void)
{
    if (!ble_hs_synced()) {
        return; /* on_sync will apply the outstanding request. */
    }
    if (ble_gap_disc_active()) {
        return;
    }
    unsigned generation = atomic_load(&scanner_generation) + 1;
    uint8_t own_addr_type;
    int rc = ble_hs_util_ensure_addr(0);
    if (rc == 0) {
        rc = ble_hs_id_infer_auto(0, &own_addr_type);
    }
    if (rc == 0) {
        const struct ble_gap_disc_params params = {
            .itvl = SCAN_INTERVAL_UNITS,
            .window = SCAN_WINDOW_UNITS,
            .passive = 1,
            /* Keep repeated advertisements for later RSSI analysis. */
            .filter_duplicates = 0,
        };
        rc = ble_gap_disc(own_addr_type, BLE_HS_FOREVER, &params, gap_event,
                          (void *)(uintptr_t)generation);
    }
    if (rc == 0) {
        atomic_store(&scanner_error, 0);
        atomic_store(&scanner_generation, generation);
        atomic_store(&scanner_running, true);
    } else if (rc != BLE_HS_EALREADY) {
        atomic_store(&scanner_running, false);
        atomic_store(&scanner_error, rc);
        schedule_scan();
    }
}

/* Only called from the NimBLE host event queue (including retry/on_sync). */
static void apply_radio_request(void)
{
    if (atomic_load(&scanner_wanted)) {
        start_scan();
        return;
    }
    ble_npl_callout_stop(&scan_retry);
    int rc = ble_gap_disc_cancel();
    bool stopped = rc == 0 || rc == BLE_HS_EALREADY;
    if (rc == BLE_HS_EDISABLED && !ble_gap_disc_active()) {
        stopped = true; /* Host reset/disabled with no discovery in progress. */
    }
    if (stopped) {
        atomic_store(&scanner_running, false);
        atomic_store(&scanner_error, 0);
        atomic_store(&scanner_stopped, true);
    } else {
        atomic_store(&scanner_error, rc);
        schedule_scan(); /* Retry cancellation, never restart an intentional stop. */
    }
}

static void retry_scan(struct ble_npl_event *event)
{
    (void)event;
    apply_radio_request();
}

static void on_sync(void)
{
    apply_radio_request();
}

static void on_reset(int reason)
{
    ble_npl_callout_stop(&scan_retry);
    atomic_store(&scanner_running, false);
    atomic_store(&scanner_error, reason);
}

static void host_task(void *arg)
{
    (void)arg;
    nimble_port_run();
    nimble_port_freertos_deinit();
}

static void publish_snapshot(uint64_t now_ms)
{
    display_snapshot_t snapshot = {
        .mode = scan_state.mode,
        .ble_running = atomic_load(&scanner_running),
        .ble_error = atomic_load(&scanner_error),
        .dropped_reports = atomic_load(&dropped_reports),
        .capacity_drops = scan_state.analyzer.capacity_drops,
        .late_reports = scan_state.late_reports,
        .heap_free = heap_caps_get_free_size(MALLOC_CAP_8BIT),
        .heap_min = heap_caps_get_minimum_free_size(MALLOC_CAP_8BIT),
        .heap_largest = heap_caps_get_largest_free_block(MALLOC_CAP_8BIT),
        .heap_ok = scan_state.mode != RESULTS || heap_caps_check_integrity_all(false),
    };
    bool final = scan_state.mode == RESULTS;
    uint64_t evaluation_ms = final ? scan_state.result_ms : now_ms;
    if ((scan_state.mode == BASELINE_SCANNING || scan_state.mode == NEAR_SCANNING) &&
        scan_state.deadline_ms > now_ms) {
        snapshot.remaining_ms = scan_state.deadline_ms - now_ms;
    }
    rssi_result_t live_results[MAX_BLE_DEVICES];
    const rssi_result_t *results = scan_state.results;
    size_t count = scan_state.result_count;
    if (!final) {
        count = rssi_analyzer_rank(&scan_state.analyzer, now_ms,
                                   scan_state.mode == NEAR_SCANNING, live_results);
        results = live_results;
    }
    snapshot.known_devices = count;
    for (size_t i = 0; i < count; ++i) {
        const rssi_device_t *device = &scan_state.analyzer.devices[results[i].device_index];
        bool active = rssi_device_active(device, evaluation_ms);
        if (active) {
            ++snapshot.active_devices;
        }
        if ((final || active) && snapshot.row_count < MAX_DISPLAY_DEVICES) {
            display_row_t *row = &snapshot.rows[snapshot.row_count++];
            row->device = *device;
            row->result = results[i];
        }
    }
    /* A slow UART receives the latest snapshot; analysis never waits for it. */
    xQueueOverwrite(display_queue, &snapshot);
    gui_snapshot.mode = scan_state.mode;
    gui_snapshot.remaining_ms = (unsigned)snapshot.remaining_ms;
    gui_snapshot.devices = (unsigned)snapshot.known_devices;
    gui_snapshot.count = final ? (unsigned)scan_state.result_count : 0;
    for (unsigned i = 0; i < gui_snapshot.count; ++i) {
        const rssi_result_t *result = &scan_state.results[i];
        const rssi_device_t *device = &scan_state.analyzer.devices[result->device_index];
        toolscan_ui_candidate_t *candidate = &gui_snapshot.candidates[i];
        const uint8_t *a = device->address;
        snprintf(candidate->address, sizeof(candidate->address), "%02X:%02X:%02X:%02X:%02X:%02X",
                 a[5], a[4], a[3], a[2], a[1], a[0]);
        candidate->address_type = device->address_type;
        candidate->latest = device->latest_rssi;
        candidate->median = device->median_rssi;
        candidate->delta = result->delta_db;
        candidate->baseline = device->baseline_rssi;
        candidate->baseline_valid = device->baseline_valid;
        candidate->near_valid = device->history_count > 0;
        candidate->baseline_samples = device->baseline_samples;
        candidate->near_samples = device->phase_samples;
        candidate->advertising[0] = 0;
        for (unsigned j = 0; j < device->advertising_length; ++j) {
            snprintf(candidate->advertising + j * 2, 3, "%02X", device->advertising[j]);
        }
        candidate->status = result->status;
    }
    toolscan_ui_publish(&gui_snapshot);
}

static void analysis_task(void *arg)
{
    (void)arg;
    scan_state_init(&scan_state);
    uint64_t next_output_ms = 0;
    uint64_t next_control_ms = 0;
    unsigned generation = 0;
    bool start_pending = false; /* Home screen waits for touch or UART s. */
    bool start_submitted = false;
    bool stop_submitted = false;
    int last_stop_error = 0;
    while (true) {
        uint64_t now_ms = monotonic_ms();
        uint32_t commands = 0;
        xTaskNotifyWait(0, UINT32_MAX, &commands, 0);
        if ((commands & START_REQUEST_BIT) != 0 &&
            (scan_state.mode == IDLE || (scan_state.mode == RESULTS &&
            scan_state.radio_stopped && scan_state.results_taken))) {
            start_pending = true;
            start_submitted = false;
        }
        if (start_pending && !start_submitted) {
            request_radio(true);
            start_submitted = true;
            next_control_ms = now_ms + SCAN_RETRY_MS;
        }
        bool running = atomic_load(&scanner_running);
        unsigned new_generation = atomic_load(&scanner_generation);
        scan_mode_t previous_mode = scan_state.mode;
        bool measuring = scan_state.mode == BASELINE_SCANNING || scan_state.mode == NEAR_SCANNING;
        if (measuring && (!running || generation != new_generation)) {
            scan_state_fail(&scan_state);
            request_radio(false);
            stop_submitted = true;
            next_control_ms = now_ms + SCAN_RETRY_MS;
        }
        if (!running && atomic_load(&scanner_error) != 0 && scan_state.mode == IDLE) {
            scan_state_fail(&scan_state);
        }
        if (start_pending && running) {
            xQueueReset(report_queue);
            if (scan_state_start(&scan_state, now_ms)) {
                start_pending = false;
                stop_submitted = false;
                last_stop_error = 0;
                atomic_store(&dropped_reports, 0);
                next_output_ms = now_ms;
            }
        }
        generation = new_generation;
        scan_report_t report;
        if (xQueueReceive(report_queue, &report, pdMS_TO_TICKS(ANALYSIS_POLL_MS)) == pdTRUE) {
            if (report.generation == generation) {
                scan_state_observe(&scan_state, &report.observation);
            }
        }
        /* Process queued timestamps before advancing a phase on wall-clock time. */
        now_ms = monotonic_ms();
        if (uxQueueMessagesWaiting(report_queue) == 0) {
            scan_state_tick(&scan_state, now_ms);
        }
        if (scan_state.mode == RESULTS && !start_pending) {
            if (!stop_submitted) {
                request_radio(false);
                stop_submitted = true;
                next_control_ms = now_ms + SCAN_RETRY_MS;
            }
            if (atomic_load(&scanner_stopped)) {
                scan_state_confirm_stopped(&scan_state);
                if (scan_state_take_results(&scan_state)) {
                    publish_snapshot(now_ms); /* Never overwritten until UART finishes. */
                }
            } else {
                int error = atomic_load(&scanner_error);
                if (error != 0 && error != last_stop_error) {
                    ESP_LOGW(TAG, "BLE stop failed: rc=%d; retrying, results preserved", error);
                    last_stop_error = error;
                }
            }
        } else if (scan_state.mode == ERROR && !start_pending && atomic_load(&scanner_stopped)) {
            /* Interrupted measurements still recover with an entirely fresh baseline. */
            scan_state_confirm_stopped(&scan_state);
            start_pending = true;
            start_submitted = false;
        }
        if (scan_state.mode != RESULTS &&
            (now_ms >= next_output_ms || previous_mode != scan_state.mode)) {
            publish_snapshot(now_ms);
            next_output_ms = now_ms + RESULT_INTERVAL_MS;
        }
        /* NPL eventq_put is nonblocking and may drop an event when full.
         * Repost the same preallocated event until the host acknowledges it. */
        if (now_ms >= next_control_ms &&
            ((start_pending && !atomic_load(&scanner_running)) ||
             (stop_submitted && !start_pending && !atomic_load(&scanner_stopped)))) {
            ble_npl_eventq_put(nimble_port_get_dflt_eventq(), &radio_control_event);
            next_control_ms = now_ms + SCAN_RETRY_MS;
        }
    }
}

static void display_task(void *arg)
{
    (void)arg;
    while (true) {
        display_snapshot_t snapshot;
        if (xQueueReceive(display_queue, &snapshot, portMAX_DELAY) != pdTRUE) {
            continue;
        }
        ESP_LOGI(TAG, "========== TOOLSCAN ========== Mode: %s (%" PRIu64 " ms remaining)",
                 scan_mode_name(snapshot.mode), snapshot.remaining_ms);
        ESP_LOGI(TAG, "BLE=%s error=%d Devices=%u active=%u dropped=%u table_full=%" PRIu32 " late=%" PRIu32,
                 snapshot.ble_running ? "SCANNING" : "STOPPED/WAITING", snapshot.ble_error,
                 (unsigned)snapshot.known_devices, (unsigned)snapshot.active_devices,
                 snapshot.dropped_reports, snapshot.capacity_drops, snapshot.late_reports);
        if (snapshot.mode == BASELINE_SCANNING) {
            ESP_LOGI(TAG, "BASELINE: hold scanneren stille i 10 sekunder.");
        } else if (snapshot.mode == NEAR_SCANNING) {
            ESP_LOGI(TAG, "NAERHED: flyt scanneren hen til det oenskede vaerktoej.");
        } else if (snapshot.mode == RESULTS) {
            ESP_LOGI(TAG, "Frosne resultater ved faseslut. RSSI kraever manuel bekraeftelse.");
        }
        ESP_LOGI(TAG, "MAC/type RSSI MEDIAN BASE NEAR DELTA samples(base/phase/total) status");
        for (size_t i = 0; i < snapshot.row_count; ++i) {
            const display_row_t *row = &snapshot.rows[i];
            const rssi_device_t *device = &row->device;
            const uint8_t *a = device->address;
            char baseline[16] = "--", median[16] = "--", delta[16] = "--";
            char latest[8] = "--";
            bool near = snapshot.mode == NEAR_SCANNING || snapshot.mode == RESULTS;
            if (device->history_count > 0) {
                snprintf(median, sizeof(median), "%.1f", (double)device->median_rssi);
                snprintf(latest, sizeof(latest), "%d", (int)device->latest_rssi);
            }
            if (near && device->baseline_valid) {
                snprintf(baseline, sizeof(baseline), "%.1f", (double)device->baseline_rssi);
                if (device->history_count > 0) {
                    snprintf(delta, sizeof(delta), "%+.1f", (double)row->result.delta_db);
                }
            }
            ESP_LOGI(TAG, "%02X:%02X:%02X:%02X:%02X:%02X/%u %s %s %s %s %s %" PRIu32 "/%" PRIu32 "/%" PRIu32 " %s",
                     a[5], a[4], a[3], a[2], a[1], a[0], (unsigned)device->address_type,
                     latest, median, baseline, near ? median : "--", delta,
                     device->baseline_samples, device->phase_samples, device->total_samples,
                     !near && device->history_count >= MIN_RSSI_SAMPLES ? "BASELINE: indsamler" :
                     rssi_status_name(row->result.status));
        }
        ESP_LOGI(TAG, "Heap free=%u minimum=%u largest=%u integrity=%s",
                 (unsigned)snapshot.heap_free, (unsigned)snapshot.heap_min,
                 (unsigned)snapshot.heap_largest, snapshot.mode != RESULTS ? "not_checked" :
                 (snapshot.heap_ok ? "OK" : "FAILED"));
        if (snapshot.mode == RESULTS) {
            ESP_LOGI(TAG, "BLE stoppet. Tryk s for en ny 10+10 sekunders maaling (uden Enter).");
            atomic_store(&start_enabled, true); /* Final snapshot has actually been printed. */
        }
    }
}

static void input_task(void *arg)
{
    (void)arg;
    while (true) {
        char input;
        /* Default UART VFS read is nonblocking. Bypass stdio line buffering. */
        while (read(STDIN_FILENO, &input, 1) == 1) {
            if (input == 's' || input == 'S') {
                if (!toolscan_request_scan()) {
                    ESP_LOGI(TAG, "Scan optaget; vent paa resultat og s-prompt.");
                }
            }
        }
        vTaskDelay(pdMS_TO_TICKS(UART_INPUT_POLL_MS));
    }
}

void app_main(void)
{
    ESP_LOGI(TAG, "TOOLSCAN startet");
    ESP_LOGI(TAG, "ESP32 initialiseret");
    esp_err_t display_status = toolscan_display_test();

    /* PHY calibration uses NVS. Never erase future pending registrations here. */
    esp_err_t err = nvs_flash_init();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "NVS init failed: %s; existing data preserved", esp_err_to_name(err));
        return;
    }

    err = toolscan_network_start();
    if (err != ESP_OK) { ESP_LOGE(TAG, "Network startup failed: %s; BLE continues", esp_err_to_name(err)); }

    report_queue = xQueueCreate(REPORT_QUEUE_LENGTH, sizeof(scan_report_t));
    display_queue = xQueueCreate(1, sizeof(display_snapshot_t));
    if (report_queue == NULL || display_queue == NULL) {
        ESP_LOGE(TAG, "Cannot allocate scanner queues");
        if (report_queue != NULL) { vQueueDelete(report_queue); }
        if (display_queue != NULL) { vQueueDelete(display_queue); }
        return;
    }
    ESP_ERROR_CHECK(nimble_port_init());
    ble_npl_callout_init(&scan_retry, nimble_port_get_dflt_eventq(), retry_scan, NULL);
    ble_npl_event_init(&radio_control_event, radio_control, NULL);
    ble_hs_cfg.reset_cb = on_reset;
    ble_hs_cfg.sync_cb = on_sync;
    if (display_status == ESP_OK) { toolscan_ui_start(); }

    TaskHandle_t display_handle;
    if (xTaskCreate(display_task, "ble_display", 6144, NULL, 2, &display_handle) != pdPASS) {
        ESP_LOGE(TAG, "Cannot create display task");
        vQueueDelete(report_queue);
        vQueueDelete(display_queue);
        return;
    }
    if (xTaskCreate(analysis_task, "ble_analysis", 6144, NULL, 4, &analysis_handle) != pdPASS) {
        ESP_LOGE(TAG, "Cannot create analysis task");
        vTaskDelete(display_handle);
        vQueueDelete(report_queue);
        vQueueDelete(display_queue);
        return;
    }

    if (xTaskCreate(input_task, "uart_input", 3072, NULL, 2, NULL) != pdPASS) {
        ESP_LOGE(TAG, "Cannot create UART input task");
        vTaskDelete(analysis_handle);
        vTaskDelete(display_handle);
        vQueueDelete(report_queue);
        vQueueDelete(display_queue);
        return;
    }
    nimble_port_freertos_init(host_task);
    atomic_store(&start_enabled, true);
    toolscan_touch_start();
}
