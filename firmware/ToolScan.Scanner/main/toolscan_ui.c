#include <stdio.h>
#include <string.h>
#include "lvgl.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/queue.h"
#include "display_test.h"
#include "toolscan.h"
#include "scan_state.h"
#include "toolscan_ui.h"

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
    lv_obj_set_size(object, 202, 42);
    lv_obj_add_event_cb(object, callback, LV_EVENT_CLICKED, (void *)context);
    lv_obj_t *caption = lv_label_create(object);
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
    show_page(3);
}
static void show_page(int next)
{
    page = next;
    status_label = NULL; progress = NULL;
    lv_obj_clean(body);
    if (page == 0) {
        label("TOOLSCAN"); label("Bluetooth Scanner");
        button("START SCAN", begin_scan, 0);
        label("Wi-Fi: ikke konfigureret\nServer: ikke forbundet\nSynkronisering: utilgaengelig");
        button("INDSTILLINGER", navigate, 5);
    } else if (page == 1) {
        label("SCANNING");
        status_label = label("Starter BLE ...");
        progress = lv_bar_create(body); lv_obj_set_size(progress, 200, 16);
        lv_bar_set_range(progress, 0, 100);
        label("Vent paa de to maalefaser.");
    } else if (page == 2) {
        label("RESULTATER");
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
            snprintf(text, sizeof(text), "RSSI %d | median %.1f\nDelta %+.1f dB\n%s",
                current.candidates[i].latest, (double)current.candidates[i].median,
                (double)current.candidates[i].delta, current.candidates[i].quality);
            label(text);
        }
        if (end < current.count) { button("FLERE RESULTATER", result_page, end); }
        if (result_offset != 0) { button("FOERSTE RESULTATER", result_page, 0); }
    } else if (page == 3) {
        label("REGISTRER VAERKTOEJ");
        if (selected < current.count) { label(current.candidates[selected].address); }
        label("Bekraeft at dette er den rigtige fysiske enhed.");
        const char *names[] = {"Manufacturer", "Serie", "Model"};
        for (unsigned i = 0; i < 3; ++i) {
            label(names[i]);
            lv_obj_t *dropdown = lv_dropdown_create(body);
            lv_obj_set_width(dropdown, 202);
            lv_dropdown_set_options(dropdown, "Afventer databasekatalog");
            lv_obj_add_state(dropdown, LV_STATE_DISABLED);
        }
        label("Katalog mangler. Ingen registrering kan gemmes endnu.");
        button("GEM", navigate, 4);
        lv_obj_add_state(lv_obj_get_child(body, -1), LV_STATE_DISABLED);
        button("REGISTRERINGSSTATUS", navigate, 4);
        button("TILBAGE", navigate, 2);
    } else if (page == 4) {
        label("REGISTRERINGSSTATUS");
        label("Ingen registrering gemt. Produktkatalog og serverforbindelse mangler.");
        button("TILBAGE", navigate, 3);
    } else {
        label("INDSTILLINGER");
        label("TOOLSCAN GUI prototype\nST7789 / XPT2046\nESP-IDF 5.5.6\nFlash: 4 MB");
        label("Wi-Fi: ikke konfigureret\nMQTT: ikke implementeret\nKatalog: ikke hentet\nLokal registreringskoe: ikke implementeret");
        button("SYNKRONISER", navigate, 4);
        lv_obj_add_state(lv_obj_get_child(body, -1), LV_STATE_DISABLED);
        button("FORSIDE", navigate, 0);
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
        lv_timer_handler();
        vTaskDelay(pdMS_TO_TICKS(10)); lv_tick_inc(10);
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
