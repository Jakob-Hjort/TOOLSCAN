#include <stdbool.h>
#include "driver/gpio.h"
#include "driver/spi_master.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "touch_config.h"
#include "touch_test.h"
#include "toolscan_ui.h"

_Static_assert(TOUCH_RAW_X_MAX > TOUCH_RAW_X_MIN, "Invalid X calibration");
_Static_assert(TOUCH_RAW_Y_MAX > TOUCH_RAW_Y_MIN, "Invalid Y calibration");

/* Differential 12-bit conversions, PD=00 restores PENIRQ after each read. */
static esp_err_t read_channel(spi_device_handle_t device, uint8_t command, int *value)
{
    spi_transaction_t t = {
        .flags = SPI_TRANS_USE_TXDATA | SPI_TRANS_USE_RXDATA,
        .length = 24,
        .tx_data = {command, 0, 0},
    };
    esp_err_t err = spi_device_polling_transmit(device, &t);
    if (err == ESP_OK) {
        *value = (((unsigned)t.rx_data[1] << 8) | t.rx_data[2]) >> 3;
        *value &= 4095;
    }
    return err;
}

static int median3(int a, int b, int c)
{
    if (a > b) { int t = a; a = b; b = t; }
    if (b > c) { int t = b; b = c; c = t; }
    return a > b ? a : b;
}

static int map_axis(int value, int minimum, int maximum, int pixels, bool mirror)
{
    int mapped = (value - minimum) * (pixels - 1) / (maximum - minimum);
    if (mapped < 0) { mapped = 0; }
    if (mapped >= pixels) { mapped = pixels - 1; }
    return mirror ? pixels - 1 - mapped : mapped;
}

static void touch_task(void *arg)
{
    (void)arg;
    spi_device_handle_t device = NULL;
    bool bus_ready = false;
    const spi_bus_config_t bus = {
        .mosi_io_num = TOUCH_MOSI, .miso_io_num = TOUCH_MISO,
        .sclk_io_num = TOUCH_SCLK, .quadwp_io_num = -1, .quadhd_io_num = -1,
        .max_transfer_sz = 3,
    };
    esp_err_t err = spi_bus_initialize(TOUCH_HOST, &bus, SPI_DMA_DISABLED);
    if (err != ESP_OK) { goto cleanup; }
    bus_ready = true;
    const spi_device_interface_config_t config = {
        .clock_speed_hz = TOUCH_CLOCK_HZ, .mode = 0,
        .spics_io_num = TOUCH_CS, .queue_size = 1,
    };
    err = spi_bus_add_device(TOUCH_HOST, &config, &device);
    if (err != ESP_OK) { goto cleanup; }
    const gpio_config_t irq = {
        .pin_bit_mask = 1ULL << TOUCH_IRQ, .mode = GPIO_MODE_INPUT,
        /* GPIO36 has no internal pull-up; use the board's existing circuit. */
        .intr_type = GPIO_INTR_DISABLE,
    };
    err = gpio_config(&irq);
    if (err != ESP_OK) { goto cleanup; }
    int discard;
    err = read_channel(device, 0x90, &discard);
    if (err != ESP_OK) { goto cleanup; }
    unsigned stable = 0;
    TickType_t last_log = 0;
    ESP_LOGI("TOUCH", "XPT2046 ready; provisional calibration, portrait 240x320");
    while (true) {
        if (gpio_get_level(TOUCH_IRQ) == 0) {
            int x[3], y[3], z1, z2;
            err = read_channel(device, 0xB0, &z1);
            if (err == ESP_OK) { err = read_channel(device, 0xC0, &z2); }
            if (err != ESP_OK) { goto cleanup; }
            for (int i = 0; i < 3; ++i) {
                err = read_channel(device, 0xD0, &x[i]);
                if (err == ESP_OK) { err = read_channel(device, 0x90, &y[i]); }
                if (err != ESP_OK) { goto cleanup; }
            }
            int pressure = z1 + 4095 - z2;
            if (gpio_get_level(TOUCH_IRQ) == 0 && z1 > 0 && z1 < 4095 &&
                z2 > 0 && z2 < 4095 && pressure >= TOUCH_PRESSURE_MIN) {
                if (stable < 2) { ++stable; }
                TickType_t now = xTaskGetTickCount();
                if (stable >= 2) {
                    int raw_x = median3(x[0], x[1], x[2]);
                    int raw_y = median3(y[0], y[1], y[2]);
                    int mx = map_axis(raw_x, TOUCH_RAW_X_MIN, TOUCH_RAW_X_MAX, 240, TOUCH_MIRROR_X);
                    int my = map_axis(raw_y, TOUCH_RAW_Y_MIN, TOUCH_RAW_Y_MAX, 320, TOUCH_MIRROR_Y);
                    if (TOUCH_SWAP_XY) {
                        mx = map_axis(raw_y, TOUCH_RAW_Y_MIN, TOUCH_RAW_Y_MAX, 240, TOUCH_MIRROR_X);
                        my = map_axis(raw_x, TOUCH_RAW_X_MIN, TOUCH_RAW_X_MAX, 320, TOUCH_MIRROR_Y);
                    }
                    toolscan_ui_touch(mx, my, true);
                    if (now - last_log >= pdMS_TO_TICKS(150)) {
                        ESP_LOGD("TOUCH", "raw X=%d Y=%d Z=%d -> screen X=%d Y=%d", raw_x, raw_y, pressure, mx, my);
                        last_log = now;
                    }
                }
            } else { stable = 0; toolscan_ui_touch(0, 0, false); }
        } else { stable = 0; toolscan_ui_touch(0, 0, false); }
        vTaskDelay(pdMS_TO_TICKS(20));
    }
cleanup:
    toolscan_ui_touch(0, 0, false);
    ESP_LOGE("TOUCH", "Touch test stopped: %s; BLE/UART unaffected", esp_err_to_name(err));
    if (device != NULL) { spi_bus_remove_device(device); }
    if (bus_ready) { spi_bus_free(TOUCH_HOST); }
    vTaskDelete(NULL);
}

void toolscan_touch_start(void)
{
    if (xTaskCreate(touch_task, "touch_test", 3072, NULL, 2, NULL) != pdPASS) {
        ESP_LOGE("TOUCH", "Cannot allocate touch task; BLE/UART continue");
    }
}
