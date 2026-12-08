#pragma once

#include <stdbool.h>

/*
 * Status screen on the board's 128x64 SSD1306 OLED:
 *   top     IP address (or Wi-Fi state), "H" while the head is connected
 *   middle  the radio's frequency display, large
 *   bottom  memory channel / SET, S-meter bars
 */
void oled_start(void);
/* Rotate 180 degrees (saved in NVS). */
void oled_set_flip(bool flip);
bool oled_get_flip(void);
