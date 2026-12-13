#pragma once
#include "esp_err.h"

/* One-shot boot test. Failure is nonfatal to the scanner. */
esp_err_t toolscan_display_test(void);
/* UI task only. RGB565 native-endian pixels; transfer is complete on return. */
esp_err_t toolscan_display_write(int x, int y, int width, int height, const unsigned short *pixels);
