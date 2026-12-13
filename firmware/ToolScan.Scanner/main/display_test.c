#include <stdbool.h>
#include <stdint.h>
#include "driver/gpio.h"
#include "driver/spi_master.h"
#include "esp_heap_caps.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_ops.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "display_config.h"
#include "display_test.h"

static esp_lcd_panel_handle_t persistent_panel;
static SemaphoreHandle_t persistent_done;
static uint16_t *persistent_line;

esp_err_t toolscan_display_write(int x, int y, int width, int height, const unsigned short *pixels)
{
    if (persistent_panel == NULL || width > TOOLSCAN_LCD_WIDTH) { return ESP_ERR_INVALID_STATE; }
    for (int row = 0; row < height; ++row) {
        for (int col = 0; col < width; ++col) {
            uint16_t color = pixels[row * width + col];
            persistent_line[col] = (uint16_t)((color >> 8) | (color << 8));
        }
        esp_err_t err = esp_lcd_panel_draw_bitmap(persistent_panel, x, y + row, x + width, y + row + 1, persistent_line);
        if (err != ESP_OK) { return err; }
        xSemaphoreTake(persistent_done, portMAX_DELAY);
    }
    return ESP_OK;
}

static bool transfer_done(esp_lcd_panel_io_handle_t io,
                          esp_lcd_panel_io_event_data_t *event, void *context)
{
    (void)io;
    (void)event;
    BaseType_t wake = pdFALSE;
    xSemaphoreGiveFromISR((SemaphoreHandle_t)context, &wake);
    return wake == pdTRUE;
}

esp_err_t toolscan_display_test(void)
{
    esp_err_t err;
    esp_lcd_panel_io_handle_t io = NULL;
    esp_lcd_panel_handle_t panel = NULL;
    SemaphoreHandle_t done = NULL;
    uint16_t *line = NULL;
    bool bus_ready = false;
    gpio_config_t backlight = {
        .pin_bit_mask = 1ULL << TOOLSCAN_LCD_BACKLIGHT,
        .mode = GPIO_MODE_OUTPUT,
    };
#define CHECK(call) do { err = (call); if (err != ESP_OK) { goto cleanup; } } while (0)
    CHECK(gpio_config(&backlight));
    CHECK(gpio_set_level(TOOLSCAN_LCD_BACKLIGHT, TOOLSCAN_LCD_BACKLIGHT_ON));
    done = xSemaphoreCreateBinary();
    line = heap_caps_malloc(TOOLSCAN_LCD_WIDTH * sizeof(*line), MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
    if (done == NULL || line == NULL) {
        err = ESP_ERR_NO_MEM;
        goto cleanup;
    }
    const spi_bus_config_t bus = {
        .mosi_io_num = TOOLSCAN_LCD_MOSI, .miso_io_num = -1,
        .sclk_io_num = TOOLSCAN_LCD_SCLK, .quadwp_io_num = -1, .quadhd_io_num = -1,
        .max_transfer_sz = TOOLSCAN_LCD_WIDTH * sizeof(*line),
    };
    CHECK(spi_bus_initialize(TOOLSCAN_LCD_HOST, &bus, SPI_DMA_CH_AUTO));
    bus_ready = true;
    const esp_lcd_panel_io_spi_config_t io_config = {
        .cs_gpio_num = TOOLSCAN_LCD_CS, .dc_gpio_num = TOOLSCAN_LCD_DC,
        .spi_mode = TOOLSCAN_LCD_SPI_MODE, .pclk_hz = TOOLSCAN_LCD_CLOCK_HZ,
        .trans_queue_depth = 1, .lcd_cmd_bits = 8, .lcd_param_bits = 8,
        .on_color_trans_done = transfer_done, .user_ctx = done,
    };
    CHECK(esp_lcd_new_panel_io_spi((esp_lcd_spi_bus_handle_t)TOOLSCAN_LCD_HOST, &io_config, &io));
    const esp_lcd_panel_dev_config_t panel_config = {
        .reset_gpio_num = TOOLSCAN_LCD_RESET,
        .rgb_ele_order = TOOLSCAN_LCD_COLOR_ORDER, .bits_per_pixel = 16,
    };
    CHECK(TOOLSCAN_LCD_NEW_PANEL(io, &panel_config, &panel));
    CHECK(esp_lcd_panel_reset(panel));
    CHECK(esp_lcd_panel_init(panel));
    CHECK(esp_lcd_panel_swap_xy(panel, TOOLSCAN_LCD_SWAP_XY));
    CHECK(esp_lcd_panel_mirror(panel, TOOLSCAN_LCD_MIRROR_X, TOOLSCAN_LCD_MIRROR_Y));
    CHECK(esp_lcd_panel_invert_color(panel, TOOLSCAN_LCD_INVERT));
    CHECK(esp_lcd_panel_disp_on_off(panel, true));
    for (int y = 0; y < TOOLSCAN_LCD_HEIGHT; ++y) {
        for (int x = 0; x < TOOLSCAN_LCD_WIDTH; ++x) {
            uint16_t color = 0;
            if (y >= 120 && y < 200) {
                if (x >= 12 && x < 76) { color = 0xF800; }
                if (x >= 88 && x < 152) { color = 0x07E0; }
                if (x >= 164 && x < 228) { color = 0x001F; }
            }
            /* RGB565 wire order is MSB first; ESP32 RAM is little endian. */
            line[x] = (uint16_t)((color >> 8) | (color << 8));
        }
        CHECK(esp_lcd_panel_draw_bitmap(panel, 0, y, TOOLSCAN_LCD_WIDTH, y + 1, line));
        /* Never reuse/free DMA memory until the queued color transfer completes. */
        xSemaphoreTake(done, portMAX_DELAY);
    }
    ESP_LOGI("DISPLAY", "ST7789 test drawn: black background, red/green/blue left to right, 240x320");
    persistent_panel = panel;
    persistent_done = done;
    persistent_line = line;
    /* Retain panel, SPI and completion semaphore throughout the application. */
    return ESP_OK;
cleanup:
    /* IO deletion drains pending SPI transfers before releasing the callback context. */
    if (panel != NULL) { esp_lcd_panel_del(panel); }
    if (io != NULL) { esp_lcd_panel_io_del(io); }
    if (bus_ready) { spi_bus_free(TOOLSCAN_LCD_HOST); }
    if (done != NULL) { vSemaphoreDelete(done); }
    heap_caps_free(line);
    if (err != ESP_OK) {
        ESP_LOGE("DISPLAY", "Display test failed: %s; UART/BLE continue", esp_err_to_name(err));
    }
    return err;
#undef CHECK
}
