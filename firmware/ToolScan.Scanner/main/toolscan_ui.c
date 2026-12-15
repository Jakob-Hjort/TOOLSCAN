#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include "esp_timer.h"
#include "lvgl.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/queue.h"
#include "display_test.h"
#include "toolscan.h"
#include "scan_state.h"
#include "toolscan_ui.h"
#include "toolscan_network.h"

static QueueHandle_t snapshots;
static portMUX_TYPE touch_lock = portMUX_INITIALIZER_UNLOCKED;
static int touch_x, touch_y;
static bool touch_down;
static toolscan_ui_snapshot_t current;
static int page, previous_mode = -1;
static unsigned selected;
static unsigned result_offset;
static lv_obj_t *body, *status_label, *progress;
static lv_color_t draw_pixels[240 * 8];
static toolscan_network_snapshot_t network;
static lv_obj_t *network_label, *keyboard, *ssid_input, *password_input;
static lv_obj_t *host_input, *mqtt_input, *api_input, *catalog_dropdown[3];
static int32_t choice[3];
static char chosen_ssid[33];
static bool registration_submitted;

void toolscan_ui_publish(const toolscan_ui_snapshot_t *snapshot)
{
    if (snapshots != NULL) { xQueueOverwrite(snapshots, snapshot); }
}
void toolscan_ui_touch(int x, int y, bool pressed)
{
    portENTER_CRITICAL(&touch_lock);
    if (pressed) { touch_x = x; touch_y = y; }
    touch_down = pressed;
    portEXIT_CRITICAL(&touch_lock);
}
static void touch_read(lv_indev_drv_t *driver, lv_indev_data_t *data)
{
    (void)driver;
    portENTER_CRITICAL(&touch_lock);
    data->point.x = touch_x; data->point.y = touch_y;
    data->state = touch_down ? LV_INDEV_STATE_PR : LV_INDEV_STATE_REL;
    portEXIT_CRITICAL(&touch_lock);
}
static void flush(lv_disp_drv_t *driver, const lv_area_t *area, lv_color_t *colors)
{
    esp_err_t err = toolscan_display_write(area->x1, area->y1,
        area->x2-area->x1+1, area->y2-area->y1+1, (const unsigned short *)colors);
    if (err != ESP_OK) { ESP_LOGE("GUI", "LCD flush failed: %s", esp_err_to_name(err)); }
    lv_disp_flush_ready(driver);
}
static lv_obj_t *label(const char *text)
{
    lv_obj_t *object = lv_label_create(body);
    lv_obj_set_width(object, 204);
    lv_label_set_long_mode(object, LV_LABEL_LONG_WRAP);
    lv_label_set_text(object, text);
    return object;
}
static void show_page(int next);
static void keyboard_event(lv_event_t *event)
{
    lv_event_code_t code = lv_event_get_code(event);
    if (code == LV_EVENT_READY || code == LV_EVENT_CANCEL) {
        lv_obj_del(keyboard); keyboard = NULL;
        lv_obj_set_height(body, 320);
    }
}
static void focus_input(lv_event_t *event)
{
    if (keyboard == NULL) {
        keyboard = lv_keyboard_create(lv_scr_act());
        lv_obj_set_size(keyboard, 240, 145); lv_obj_align(keyboard, LV_ALIGN_BOTTOM_MID, 0, 0);
        lv_obj_add_event_cb(keyboard, keyboard_event, LV_EVENT_ALL, NULL);
    }
    lv_keyboard_set_textarea(keyboard, lv_event_get_target(event));
    lv_obj_set_height(body, 175);
    lv_obj_scroll_to_view(lv_event_get_target(event), LV_ANIM_OFF);
}
static lv_obj_t *text_input(const char *text, unsigned limit, bool password)
{
    lv_obj_t *input = lv_textarea_create(body);
    lv_obj_set_width(input, 202); lv_textarea_set_one_line(input, true);
    lv_textarea_set_max_length(input, limit); lv_textarea_set_password_mode(input, password);
    lv_textarea_set_text(input, text);
    lv_obj_add_event_cb(input, focus_input, LV_EVENT_FOCUSED, NULL);
    lv_obj_add_event_cb(input, focus_input, LV_EVENT_CLICKED, NULL);
    return input;
}
static void refresh_network_label(void)
{
    if (page == 6 && status_label != NULL) { lv_label_set_text(status_label, network.wifi); }
    if (network_label == NULL) { return; }
    char text[650];
    snprintf(text, sizeof(text), "Wi-Fi: %s\nMQTT: %s\nBackend: %s\nRegistrering: %s\nKoe: %u/%u (afvist: %u)",
        network.wifi, network.mqtt, network.backend, network.registration, network.pending, 12U, network.rejected);
    lv_label_set_text(network_label, text);
}
static void scan_wifi(lv_event_t *event)
{
    (void)event;
    if (!toolscan_network_scan()) { label("Fejl: netvaerkskommando kunne ikke afleveres."); }
}
static void select_wifi(lv_event_t *event)
{
    unsigned index = (unsigned)(uintptr_t)lv_event_get_user_data(event);
    if (index >= network.ap_count) { return; }
    snprintf(chosen_ssid, sizeof(chosen_ssid), "%s", network.aps[index].ssid); show_page(7);
}
static void connect_wifi(lv_event_t *event)
{
    (void)event;
    if (toolscan_network_connect(lv_textarea_get_text(ssid_input), lv_textarea_get_text(password_input))) {
        lv_textarea_set_text(password_input, ""); show_page(6);
    } else { label("Fejl: SSID 1-32 bytes, kode tom (aabent) eller 8-63 bytes. Kommando kan vaere optaget."); }
}
static unsigned parse_port(lv_obj_t *input)
{
    const char *text = lv_textarea_get_text(input);
    if (text[0] == 0) { return 0; }
    for (const char *p = text; *p; ++p) { if (*p < '0' || *p > '9') { return 0; } }
    unsigned long port = strtoul(text, NULL, 10); return port > 0 && port <= 65535 ? (unsigned)port : 0;
}
static void save_server(lv_event_t *event)
{
    (void)event;
    unsigned mqtt_port = parse_port(mqtt_input), api_port = parse_port(api_input);
    if (mqtt_port && api_port && toolscan_network_server(lv_textarea_get_text(host_input), mqtt_port, api_port)) { show_page(5); }
    else { label("Fejl: brug hostname/IP uden http:// og porte 1-65535."); }
}
static void sync_pending(lv_event_t *event)
{
    (void)event;
    if (!toolscan_network_retry()) { label("Fejl: kommando optaget."); }
}
static void reload_catalog(lv_event_t *event)
{
    (void)event;
    if (!toolscan_network_catalog(0, 0)) { label("Fejl: katalogkommando optaget."); }
}
static void catalog_selected(lv_event_t *event)
{
    unsigned level = (unsigned)(uintptr_t)lv_event_get_user_data(event);
    unsigned index = lv_dropdown_get_selected(lv_event_get_target(event));
    if (index >= network.catalog.count[level]) { return; }
    choice[level] = network.catalog.items[level][index].id;
    for (unsigned j = level + 1; j < 3; ++j) { choice[j] = 0; }
    if (level < 2 && !toolscan_network_catalog(level + 1, choice[level])) { label("Fejl: katalogkommando optaget."); }
    show_page(3);
}
static void save_registration(lv_event_t *event)
{
    (void)event;
    if (registration_submitted || selected >= current.count || choice[2] <= 0) { return; }
    const toolscan_ui_candidate_t *candidate = &current.candidates[selected];
    if (toolscan_network_register(choice[2], candidate->address, candidate->address_type)) {
        snprintf(network.registration, sizeof(network.registration), "Afventer lokal lagring; behandles af netvaerkstask");
        registration_submitted = true; show_page(4);
    } else { label("Fejl: registrering ikke afleveret. Kontroller adressetype/model."); }
}
static void draw_catalog(void)
{
    const char *names[] = {"Producent", "Serie", "Model"};
    /* Restore the single cached path using backend IDs, never dropdown positions. */
    if (!choice[0] && network.catalog.count[1]) { choice[0] = network.catalog.parent[1]; }
    if (!choice[1] && network.catalog.count[2] && network.catalog.parent[1] == choice[0]) { choice[1] = network.catalog.parent[2]; }
    for (unsigned level = 0; level < 3; ++level) {
        label(names[level]);
        bool usable = level == 0 || (choice[level - 1] > 0 && network.catalog.parent[level] == choice[level - 1]);
        lv_obj_t *dropdown = lv_dropdown_create(body); catalog_dropdown[level] = dropdown;
        lv_obj_set_width(dropdown, 202);
        lv_dropdown_clear_options(dropdown);
        unsigned count = usable ? network.catalog.count[level] : 0;
        if (count == 0) {
            lv_dropdown_set_options(dropdown, "Vaelg/hent fra backend"); lv_obj_add_state(dropdown, LV_STATE_DISABLED); choice[level] = 0;
        } else {
            unsigned index = 0;
            for (unsigned i = 0; i < count; ++i) {
                lv_dropdown_add_option(dropdown, network.catalog.items[level][i].name, LV_DROPDOWN_POS_LAST);
                if (network.catalog.items[level][i].id == choice[level]) { index = i; }
            }
            /* Selecting the displayed first item is possible via the explicit next button. */
            choice[level] = network.catalog.items[level][index].id;
            lv_dropdown_set_selected(dropdown, index);
            lv_obj_add_event_cb(dropdown, catalog_selected, LV_EVENT_VALUE_CHANGED, (void *)(uintptr_t)level);
        }
    }
}
static void fetch_series(lv_event_t *event)
{
    (void)event;
    if (choice[0] > 0 && !toolscan_network_catalog(1, choice[0])) { label("Fejl: kommando optaget."); }
}
static void fetch_models(lv_event_t *event)
{
    (void)event;
    if (choice[1] > 0 && !toolscan_network_catalog(2, choice[1])) { label("Fejl: kommando optaget."); }
}
static void result_page(lv_event_t *event)
{
    result_offset = (unsigned)(uintptr_t)lv_event_get_user_data(event);
    show_page(2);
}
static void navigate(lv_event_t *event)
{
    show_page((int)(uintptr_t)lv_event_get_user_data(event));
}
static void button(const char *text, lv_event_cb_t callback, uintptr_t context)
{
    lv_obj_t *object = lv_btn_create(body);
    lv_obj_set_size(object, 202, strchr(text, '\n') != NULL ? 68 : 42);
    lv_obj_add_event_cb(object, callback, LV_EVENT_CLICKED, (void *)context);
    lv_obj_t *caption = lv_label_create(object);
    lv_obj_set_width(caption, 184); lv_label_set_long_mode(caption, LV_LABEL_LONG_WRAP);
    lv_obj_set_style_text_align(caption, LV_TEXT_ALIGN_CENTER, 0);
    lv_label_set_text(caption, text); lv_obj_center(caption);
}
static void begin_scan(lv_event_t *event)
{
    (void)event;
    if (toolscan_request_scan()) { show_page(1); }
    else { label("Scanneren er optaget. Vent paa resultatet."); }
}
static void select_candidate(lv_event_t *event)
{
    selected = (unsigned)(uintptr_t)lv_event_get_user_data(event);
    registration_submitted = false;
    if (network.catalog.count[0] == 0) { toolscan_network_catalog(0, 0); }
    show_page(3);
}
static void show_page(int next)
{
    page = next;
    status_label = NULL; progress = NULL;
    network_label = NULL;
    if (keyboard != NULL) { lv_obj_del(keyboard); keyboard = NULL; }
    lv_obj_set_height(body, 320);
    lv_obj_clean(body);
    if (page == 0) {
        label("TOOLSCAN"); label("Bluetooth Scanner");
        button("Identificér værktøj", begin_scan, 0);
        button("WI-FI", navigate, 6);
        button("INDSTILLINGER", navigate, 5);
        network_label = label(""); refresh_network_label();
    } else if (page == 1) {
        label("SCANNING");
        status_label = label("Starter BLE ...");
        progress = lv_bar_create(body); lv_obj_set_size(progress, 200, 16);
        lv_bar_set_range(progress, 0, 100);
        label("Vent paa de to maalefaser.");
    } else if (page == 2) {
        label("RESULTATER");
        label("Mest sandsynlige enhed");
        label("RSSI er vejledende. Bekraeft altid den fysiske enhed.");
        button("NY SCANNING", begin_scan, 0);
        button("FORSIDE", navigate, 0);
        if (current.count == 0) { label("Ingen BLE-enheder fundet."); }
        /* Bound LVGL object count even when the scanner finds all 50 devices. */
        unsigned end = result_offset + 8;
        if (end > current.count) { end = current.count; }
        for (unsigned i = result_offset; i < end; ++i) {
            char text[100];
            snprintf(text, sizeof(text), "%s / %u", current.candidates[i].address, current.candidates[i].address_type);
            button(text, select_candidate, i);
            const toolscan_ui_candidate_t *c = &current.candidates[i];
            char base[16] = "--", near[16] = "--", delta[16] = "--";
            if (c->baseline_valid) { snprintf(base, sizeof(base), "%.1f", (double)c->baseline); }
            if (c->near_valid) { snprintf(near, sizeof(near), "%.1f", (double)c->median); }
            if (c->baseline_valid && c->near_valid) { snprintf(delta, sizeof(delta), "%+.1f", (double)c->delta); }
            snprintf(text, sizeof(text), "Base %s / Naer %s dBm\nAendring %s dB", base, near, delta);
            label(text);
            label(rssi_status_name(c->status));
        }
        if (end < current.count) { button("FLERE RESULTATER", result_page, end); }
        if (result_offset != 0) { button("FOERSTE RESULTATER", result_page, 0); }
    } else if (page == 3) {
        label("REGISTRER VAERKTOEJ");
        if (selected < current.count) {
            const toolscan_ui_candidate_t *c = &current.candidates[selected];
            label(c->address);
            label(c->address_type == 0 ? "public adresse" : "random/privat adresse: kan rotere; ingen permanent identitet garanteres");
            if (c->advertising[0]) { label("Annonce (hex):"); label(c->advertising); }
        }
        label("Bekraeft at dette er den rigtige fysiske enhed.");
        draw_catalog();
        button("HENT PRODUCENTER", reload_catalog, 0);
        button("HENT SERIER", fetch_series, 0);
        button("HENT MODELLER", fetch_models, 0);
        label("Offline: kun sidst hentede katalogsti er gemt.");
        button("BEKRAEFT OG GEM", save_registration, 0);
        if (choice[2] <= 0 || registration_submitted || network.catalog_busy) { lv_obj_add_state(lv_obj_get_child(body, -1), LV_STATE_DISABLED); }
        network_label = label(""); refresh_network_label();
        button("REGISTRERINGSSTATUS", navigate, 4);
        button("TILBAGE", navigate, 2);
    } else if (page == 4) {
        label("REGISTRERINGSSTATUS");
        network_label = label(""); refresh_network_label();
        button("GENFORSOEG / SYNK", sync_pending, 0);
        button("TILBAGE", navigate, 3);
        button("FORSIDE", navigate, 0);
    } else if (page == 5) {
        label("INDSTILLINGER");
        label("TOOLSCAN GUI prototype\nST7789 / XPT2046\nESP-IDF 5.5.6\nFlash: 4 MB");
        button("WI-FI", navigate, 6);
        button("SERVER HOST/IP", navigate, 8);
        network_label = label(""); refresh_network_label();
        button("REGISTRERINGSSTATUS", navigate, 4);
        button("FORSIDE", navigate, 0);
    } else if (page == 6) {
        label("WI-FI (2,4 GHz)");
        label(network.ssid);
        status_label = label(network.wifi);
        button(network.scanning ? "SOEGER ..." : "SOEG NETVAERK", scan_wifi, 0);
        button("MANUELT SSID", navigate, 7);
        for (unsigned i = 0; i < network.ap_count; ++i) {
            char text[80]; snprintf(text, sizeof(text), "%s\n%d dBm%s", network.aps[i].ssid, network.aps[i].rssi, network.aps[i].open ? " (aabent)" : "");
            button(text, select_wifi, i);
        }
        button("SERVER HOST/IP", navigate, 8);
        button("FORSIDE", navigate, 0);
    } else if (page == 7) {
        label("SSID"); ssid_input = text_input(chosen_ssid, 32, false);
        label("Adgangskode (tom for aabent net)"); password_input = text_input("", 63, true);
        button("CONNECT", connect_wifi, 0);
        button("TILBAGE", navigate, 6);
    } else if (page == 8) {
        label("SERVER HOSTNAME / IPv4"); host_input = text_input(network.host, 63, false);
        char text[8];
        label("MQTT-port"); snprintf(text, sizeof(text), "%u", network.mqtt_port); mqtt_input = text_input(text, 5, false);
        label("API HTTP-port"); snprintf(text, sizeof(text), "%u", network.api_port); api_input = text_input(text, 5, false);
        label("Fx raspberrypi.local eller 10.0.0.215. API-port skal passe til Pi. Gem rydder katalogcache.");
        button("GEM SERVER", save_server, 0);
        button("TILBAGE", navigate, 5);
    }
    lv_obj_scroll_to_y(body, 0, LV_ANIM_OFF);
}
static void ui_task(void *arg)
{
    (void)arg;
    lv_init();
    static lv_disp_draw_buf_t buffer;
    lv_disp_draw_buf_init(&buffer, draw_pixels, NULL, 240 * 8);
    static lv_disp_drv_t display;
    lv_disp_drv_init(&display); display.hor_res = 240; display.ver_res = 320;
    display.draw_buf = &buffer; display.flush_cb = flush;
    lv_disp_drv_register(&display);
    static lv_indev_drv_t input;
    lv_indev_drv_init(&input); input.type = LV_INDEV_TYPE_POINTER; input.read_cb = touch_read;
    lv_indev_drv_register(&input);
    lv_obj_set_style_bg_color(lv_scr_act(), lv_color_hex(0x101923), 0);
    lv_obj_set_style_text_color(lv_scr_act(), lv_color_white(), 0);
    body = lv_obj_create(lv_scr_act()); lv_obj_set_size(body, 240, 320);
    lv_obj_set_style_bg_color(body, lv_color_hex(0x101923), 0);
    lv_obj_set_style_text_color(body, lv_color_white(), 0);
    lv_obj_set_style_border_width(body, 0, 0);
    lv_obj_set_flex_flow(body, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_scroll_dir(body, LV_DIR_VER);
    show_page(0);
    ESP_LOGI("GUI", "Home screen active, retained LCD resources, user-initiated scanning");
    uint64_t next_network_ms = 0;
    while (true) {
        if (xQueueReceive(snapshots, &current, 0) == pdTRUE) {
            if (current.mode == BASELINE_SCANNING || current.mode == NEAR_SCANNING) {
                if (page != 1) { show_page(1); }
                char text[130];
                snprintf(text, sizeof(text), "%s\n%u sek. | %u enheder\n%s",
                    scan_mode_name((scan_mode_t)current.mode), (current.remaining_ms+999)/1000,
                    current.devices, current.mode == BASELINE_SCANNING ?
                    "Hold scanneren stille" : "Flyt scanneren taettere paa vaerktoejet");
                lv_label_set_text(status_label, text);
                lv_bar_set_value(progress, 100-(int)(current.remaining_ms/100), LV_ANIM_OFF);
            } else if (current.mode == RESULTS && previous_mode != RESULTS) { result_offset = 0; show_page(2); }
            else if (current.mode == ERROR && previous_mode != ERROR) { show_page(0); label("BLE-fejl. Scanneren genforbinder."); }
            previous_mode = current.mode;
        }
        uint64_t now = (uint64_t)esp_timer_get_time() / 1000;
        if (now >= next_network_ms) {
            unsigned revision = network.revision;
            unsigned ap_count = network.ap_count;
            bool scanning = network.scanning;
            bool catalog_busy = network.catalog_busy;
            /* Avoid a large snapshot on the GUI task stack. */
            unsigned catalog_revision = network.catalog_revision;
            if (toolscan_network_snapshot(&network) && revision != network.revision) {
                if ((page == 6 && (ap_count != network.ap_count || scanning != network.scanning)) ||
                    (page == 3 && (catalog_revision != network.catalog_revision || catalog_busy != network.catalog_busy))) { show_page(page); }
                refresh_network_label();
            }
            next_network_ms = now + 250;
        }
        lv_timer_handler();
        static uint64_t last_tick;
        uint64_t tick = (uint64_t)esp_timer_get_time() / 1000;
        if (last_tick) { lv_tick_inc((uint32_t)(tick - last_tick)); }
        last_tick = tick;
        vTaskDelay(pdMS_TO_TICKS(10));
    }
}
void toolscan_ui_start(void)
{
    snapshots = xQueueCreate(1, sizeof(toolscan_ui_snapshot_t));
    if (snapshots == NULL || xTaskCreate(ui_task, "toolscan_gui", 8192, NULL, 2, NULL) != pdPASS) {
        ESP_LOGE("GUI", "GUI startup failed; UART remains available");
        if (snapshots != NULL) { vQueueDelete(snapshots); snapshots = NULL; }
    }
}
