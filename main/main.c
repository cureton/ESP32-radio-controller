/*
 * FT-7900 radio controller (Heltec WiFi Kit 32 V3, ESP32-S3).
 *
 * Sits in the head <-> body cable, passes everything through, decodes the
 * display, and presses keys / turns the DIAL for commands from the console
 * (UART0, the board's USB port) or TCP clients over Wi-Fi.
 */
#include <string.h>

#include "cmd.h"
#include "control.h"
#include "display.h"
#include "driver/uart.h"
#include "driver/uart_vfs.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "keys.h"
#include "link.h"
#include "net.h"
#include "nvs_flash.h"
#include "oled.h"

#define CONSOLE_UART UART_NUM_0

static void console_write(void *ctx, const char *s, size_t n)
{
    uart_write_bytes(CONSOLE_UART, s, n);
}

static void console_task(void *arg)
{
    struct session s = {
        .o = { console_write, NULL },
        .console = true,
        .authed = true,
    };
    char line[200];
    size_t n = 0;

    for (;;) {
        char c;
        if (uart_read_bytes(CONSOLE_UART, &c, 1, pdMS_TO_TICKS(50)) == 1) {
            if (c == '\r' || c == '\n') {
                uart_write_bytes(CONSOLE_UART, "\r\n", 2);
                line[n] = 0;
                if (n) {
                    cmd_exec(&s, line);
                }
                n = 0;
            } else if ((c == 0x7f || c == '\b') && n) {
                n--;
                uart_write_bytes(CONSOLE_UART, "\b \b", 3);
            } else if (c >= ' ' && n + 1 < sizeof line) {
                line[n++] = c;
                uart_write_bytes(CONSOLE_UART, &c, 1);     /* echo */
            }
        }
        cmd_poll(&s);
    }
}

void app_main(void)
{
    esp_err_t e = nvs_flash_init();
    if (e == ESP_ERR_NVS_NO_FREE_PAGES || e == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        e = nvs_flash_init();
    }
    ESP_ERROR_CHECK(e);

    control_lock(0);            /* creates the lock */
    control_unlock();
    display_init();
    keys_init();
    cmd_init();
    link_start();               /* forwarding first: the radio must work */

    ESP_ERROR_CHECK(uart_driver_install(CONSOLE_UART, 512, 1024, 0, NULL, 0));
    uart_vfs_dev_use_driver(CONSOLE_UART);
    xTaskCreate(console_task, "console", 6144, NULL, 5, NULL);

    net_start();
    oled_start();
}
