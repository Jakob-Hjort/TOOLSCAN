#ifndef TOOLSCAN_RSSI_CONFIG_H
#define TOOLSCAN_RSSI_CONFIG_H

/* Initial experimental parameters; not calibrated identification guarantees. */
#define MAX_BLE_DEVICES 50
#define RSSI_HISTORY_SIZE 10
#define RESULT_INTERVAL_MS 2000
#define DEVICE_TIMEOUT_MS 15000
#define MIN_RSSI_SAMPLES 5
#define BASELINE_DURATION_MS 10000
#define NEAR_DURATION_MS 10000
#define CANDIDATE_MAX_AGE_MS 4000
#define MIN_RSSI_GAIN_DB 3.0f
#define AMBIGUOUS_SCORE_MARGIN 3.0f
#define RSSI_MAX_SPREAD_DB 20 /* Reject a very unstable last-ten-sample window. */
#define MAX_DISPLAY_DEVICES 10
#define REPORT_QUEUE_LENGTH 32
#define ANALYSIS_POLL_MS 20
#define UART_INPUT_POLL_MS 20
#define SCAN_INTERVAL_UNITS 160 /* 100 ms; BLE units are 0.625 ms. */
#define SCAN_WINDOW_UNITS 80    /* 50 ms receive window. */
#define SCAN_RETRY_MS 1000

#endif
