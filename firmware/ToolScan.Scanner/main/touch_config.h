#pragma once
/* Rv3 XPT2046, independent of the verified LCD SPI2 settings. */
#define TOUCH_HOST SPI3_HOST
#define TOUCH_MOSI 32
#define TOUCH_MISO 39
#define TOUCH_SCLK 25
#define TOUCH_CS 33
#define TOUCH_IRQ 36
#define TOUCH_CLOCK_HZ 1000000
#define TOUCH_PRESSURE_MIN 600
#define TOUCH_RAW_X_MIN 200
#define TOUCH_RAW_X_MAX 3900
#define TOUCH_RAW_Y_MIN 200
#define TOUCH_RAW_Y_MAX 3900
#define TOUCH_SWAP_XY false
#define TOUCH_MIRROR_X true
#define TOUCH_MIRROR_Y false
