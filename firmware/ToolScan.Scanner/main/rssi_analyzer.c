#include "rssi_analyzer.h"

#include <string.h>

_Static_assert(MIN_RSSI_SAMPLES <= RSSI_HISTORY_SIZE, "Minimum exceeds history capacity");
_Static_assert(RSSI_HISTORY_SIZE > 0, "History must not be empty");

static uint64_t age_ms(uint64_t now_ms, uint64_t seen_ms)
{
    return now_ms >= seen_ms ? now_ms - seen_ms : 0;
}

static void increment(uint32_t *value)
{
    if (*value != UINT32_MAX) {
        ++*value;
    }
}

static int sample_spread(const rssi_device_t *device)
{
    if (device->history_count == 0) { return 0; }
    int minimum = device->history[0], maximum = minimum;
    for (size_t i = 1; i < device->history_count; ++i) {
        if (device->history[i] < minimum) { minimum = device->history[i]; }
        if (device->history[i] > maximum) { maximum = device->history[i]; }
    }
    return maximum - minimum;
}

float rssi_median(const int8_t *samples, size_t count)
{
    if (samples == NULL || count == 0 || count > RSSI_HISTORY_SIZE) {
        return 0.0f; /* Callers use history_count to distinguish empty data. */
    }
    int8_t sorted[RSSI_HISTORY_SIZE];
    memcpy(sorted, samples, count * sizeof(*samples));
    for (size_t i = 1; i < count; ++i) {
        int8_t value = sorted[i];
        size_t j = i;
        while (j > 0 && sorted[j - 1] > value) {
            sorted[j] = sorted[j - 1];
            --j;
        }
        sorted[j] = value;
    }
    if (count % 2 != 0) {
        return sorted[count / 2];
    }
    return ((int)sorted[count / 2 - 1] + (int)sorted[count / 2]) / 2.0f;
}

void rssi_analyzer_init(rssi_analyzer_t *analyzer)
{
    memset(analyzer, 0, sizeof(*analyzer));
}

bool rssi_device_active(const rssi_device_t *device, uint64_t now_ms)
{
    return device->used && age_ms(now_ms, device->last_seen_ms) < DEVICE_TIMEOUT_MS;
}

bool rssi_analyzer_observe(rssi_analyzer_t *analyzer, const rssi_observation_t *observation)
{
    if (observation->rssi == 127) {
        return false;
    }
    rssi_device_t *device = NULL;
    rssi_device_t *free_slot = NULL;
    rssi_device_t *oldest_inactive = NULL;
    for (size_t i = 0; i < MAX_BLE_DEVICES; ++i) {
        rssi_device_t *entry = &analyzer->devices[i];
        if (entry->used && entry->address_type == observation->address_type &&
            memcmp(entry->address, observation->address, sizeof(entry->address)) == 0) {
            device = entry;
            break;
        }
        if (!entry->used && free_slot == NULL) {
            free_slot = entry;
        } else if (entry->used && !rssi_device_active(entry, observation->observed_ms) &&
                   (oldest_inactive == NULL || entry->last_seen_ms < oldest_inactive->last_seen_ms)) {
            oldest_inactive = entry;
        }
    }
    if (device != NULL && observation->observed_ms < device->last_seen_ms) {
        return false; /* Do not roll back time for a delayed observation. */
    }
    if (device == NULL) {
        device = free_slot != NULL ? free_slot : oldest_inactive;
        if (device == NULL) {
            increment(&analyzer->capacity_drops);
            return false; /* Never evict an active device to fit a new address. */
        }
        memset(device, 0, sizeof(*device));
        device->used = true;
        memcpy(device->address, observation->address, sizeof(device->address));
        device->address_type = observation->address_type;
    }
    device->latest_rssi = observation->rssi;
    if (observation->advertising_length > 0 && observation->advertising_length <= sizeof(device->advertising)) {
        device->advertising_length = observation->advertising_length;
        memcpy(device->advertising, observation->advertising, device->advertising_length);
        device->event_type = observation->event_type;
    }
    device->last_seen_ms = observation->observed_ms;
    increment(&device->total_samples);
    increment(&device->phase_samples);
    device->history[device->history_next] = observation->rssi;
    device->history_next = (device->history_next + 1) % RSSI_HISTORY_SIZE;
    if (device->history_count < RSSI_HISTORY_SIZE) {
        ++device->history_count;
    }
    device->median_rssi = rssi_median(device->history, device->history_count);
    return true;
}

void rssi_analyzer_begin_near(rssi_analyzer_t *analyzer, uint64_t now_ms)
{
    for (size_t i = 0; i < MAX_BLE_DEVICES; ++i) {
        rssi_device_t *device = &analyzer->devices[i];
        if (!device->used) {
            continue;
        }
        device->baseline_rssi = device->median_rssi;
        device->baseline_samples = device->phase_samples;
        device->baseline_seen_ms = device->last_seen_ms;
        device->baseline_valid = device->history_count >= MIN_RSSI_SAMPLES &&
            sample_spread(device) <= RSSI_MAX_SPREAD_DB &&
            age_ms(now_ms, device->last_seen_ms) <= CANDIDATE_MAX_AGE_MS;
        device->history_count = 0;
        device->history_next = 0;
        device->phase_samples = 0;
        device->median_rssi = 0.0f;
        memset(device->history, 0, sizeof(device->history));
    }
}

static rssi_result_t evaluate(const rssi_device_t *device, size_t index,
                              uint64_t now_ms, bool near_phase)
{
    rssi_result_t result = { .device_index = index };
    result.score = device->median_rssi;
    if (near_phase && device->baseline_valid && device->history_count > 0) {
        result.delta_db = device->median_rssi - device->baseline_rssi;
        result.score += result.delta_db;
    }
    if (near_phase && device->phase_samples == 0) {
        result.status = RSSI_NO_NEAR_SAMPLES;
    } else if (age_ms(now_ms, device->last_seen_ms) > CANDIDATE_MAX_AGE_MS) {
        result.status = RSSI_STALE;
    } else if (device->history_count < MIN_RSSI_SAMPLES) {
        result.status = RSSI_TOO_FEW_SAMPLES;
    } else if (sample_spread(device) > RSSI_MAX_SPREAD_DB) {
        result.status = RSSI_UNSTABLE;
    } else if (!near_phase || !device->baseline_valid) {
        result.status = RSSI_NO_BASELINE;
    } else if (result.delta_db < MIN_RSSI_GAIN_DB) {
        result.status = RSSI_NO_GAIN;
    } else {
        result.status = RSSI_CANDIDATE;
        result.eligible = true;
    }
    return result;
}

static bool before(const rssi_analyzer_t *analyzer, const rssi_result_t *a,
                   const rssi_result_t *b, bool near_phase)
{
    const rssi_device_t *da = &analyzer->devices[a->device_index];
    const rssi_device_t *db = &analyzer->devices[b->device_index];
    if (a->eligible != b->eligible) {
        return a->eligible;
    }
    if ((da->history_count > 0) != (db->history_count > 0)) {
        return da->history_count > 0;
    }
    /* Unsupported comparisons are listed by median, not by an invented delta. */
    float score_a = near_phase && a->eligible ? a->score : da->median_rssi;
    float score_b = near_phase && b->eligible ? b->score : db->median_rssi;
    if (score_a != score_b) {
        return score_a > score_b;
    }
    if (da->phase_samples != db->phase_samples) {
        return da->phase_samples > db->phase_samples;
    }
    if (da->last_seen_ms != db->last_seen_ms) {
        return da->last_seen_ms > db->last_seen_ms;
    }
    return a->device_index < b->device_index;
}

size_t rssi_analyzer_rank(const rssi_analyzer_t *analyzer, uint64_t now_ms,
                          bool near_phase, rssi_result_t results[MAX_BLE_DEVICES])
{
    size_t count = 0;
    for (size_t i = 0; i < MAX_BLE_DEVICES; ++i) {
        if (!analyzer->devices[i].used) {
            continue;
        }
        rssi_result_t result = evaluate(&analyzer->devices[i], i, now_ms, near_phase);
        size_t position = count;
        while (position > 0 && before(analyzer, &result, &results[position - 1], near_phase)) {
            results[position] = results[position - 1];
            --position;
        }
        results[position] = result;
        ++count;
    }
    if (near_phase && count > 1 && results[0].eligible && results[1].eligible &&
        results[0].score - results[1].score <= AMBIGUOUS_SCORE_MARGIN) {
        for (size_t i = 0; i < count && results[i].eligible &&
             results[0].score - results[i].score <= AMBIGUOUS_SCORE_MARGIN; ++i) {
            results[i].status = RSSI_AMBIGUOUS;
        }
    }
    return count;
}

const char *rssi_status_name(rssi_status_t status)
{
    switch (status) {
    case RSSI_CANDIDATE: return "KANDIDAT (bekraeft manuelt)";
    case RSSI_AMBIGUOUS: return "USIKKER: tvetydigt resultat";
    case RSSI_NO_BASELINE: return "USIKKER: ingen gyldig baseline";
    case RSSI_TOO_FEW_SAMPLES: return "USIKKER: for faa maalinger";
    case RSSI_STALE: return "USIKKER: ikke set for nylig";
    case RSSI_NO_NEAR_SAMPLES: return "USIKKER: ingen naerhedsmaalinger";
    case RSSI_NO_GAIN: return "USIKKER: utilstraekkelig signalstigning";
    case RSSI_UNSTABLE: return "USIKKER: ustabilt signal (>20 dB spaend)";
    default: return "USIKKER";
    }
}
