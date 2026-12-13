#pragma once

/* Sunton ESP32-2432S028Rv3 profile. Verify against the physical board. */
#define TOOLSCAN_DISPLAY_ST7789 1
#define TOOLSCAN_DISPLAY_DRIVER TOOLSCAN_DISPLAY_ST7789
#define TOOLSCAN_LCD_HOST SPI2_HOST
#define TOOLSCAN_LCD_MOSI 13
#define TOOLSCAN_LCD_SCLK 14
#define TOOLSCAN_LCD_CS 15
#define TOOLSCAN_LCD_DC 2
#define TOOLSCAN_LCD_RESET (-1)
#define TOOLSCAN_LCD_BACKLIGHT 21
#define TOOLSCAN_LCD_BACKLIGHT_ON 1
#define TOOLSCAN_LCD_SPI_MODE 3
#define TOOLSCAN_LCD_CLOCK_HZ 24000000
#define TOOLSCAN_LCD_WIDTH 240
#define TOOLSCAN_LCD_HEIGHT 320
#define TOOLSCAN_LCD_SWAP_XY false
#define TOOLSCAN_LCD_MIRROR_X false
#define TOOLSCAN_LCD_MIRROR_Y false
#define TOOLSCAN_LCD_INVERT false
#define TOOLSCAN_LCD_COLOR_ORDER LCD_RGB_ELEMENT_ORDER_RGB

/* Replace only the factory macro/include here for a verified ILI9342 driver.
 * It must implement the esp_lcd panel API. No scanner changes are required. */
#if TOOLSCAN_DISPLAY_DRIVER == TOOLSCAN_DISPLAY_ST7789
#include "esp_lcd_panel_vendor.h"
#define TOOLSCAN_LCD_NEW_PANEL esp_lcd_new_panel_st7789
#else
#error "Select a verified esp_lcd ILI9342 factory here; do not reuse ST7789 init commands"
#endif
