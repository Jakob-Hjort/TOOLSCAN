#pragma once
#include "esp_err.h"

/* Initialize the retained GUI display. Failure is nonfatal to the scanner.
 * Historical function name retained to avoid unnecessary interface changes. */
esp_err_t toolscan_display_test(void);
/* UI task only. RGB565 native-endian pixels; transfer is complete on return. */
esp_err_t toolscan_display_write(int x, int y, int width, int height, const unsigned short *pixels);
