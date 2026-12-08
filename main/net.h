#pragma once

#include <stdbool.h>
#include <stddef.h>

void net_start(void);
/* Save credentials to NVS and reconnect. */
bool net_set_wifi(const char *ssid, const char *pass);
/* "192.168.1.20", or "" while not connected. */
void net_ip(char *buf, size_t len);
/* The IP, or "Wi-Fi: not set" / "Wi-Fi: joining". */
void net_status(char *buf, size_t len);
