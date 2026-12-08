#include "link.h"

#include <string.h>

#include "display.h"
#include "driver/gpio.h"
#include "driver/uart.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "sdkconfig.h"

#define HEAD_UART UART_NUM_1
#define BODY_UART UART_NUM_2

static const char *TAG = "link";

const uint8_t link_idle_frame[KEY_FRAME_LEN] = {
    0x80, 0x00, 0x7f, 0x00, 0x7f, 0x7f, 0x21, 0x00, 0x7f, 0x7f, 0x7f, 0x08, 0x00,
};

static portMUX_TYPE mux = portMUX_INITIALIZER_UNLOCKED;
static struct key_state keys;            /* under mux */
static uint8_t last_head[KEY_FRAME_LEN]; /* under mux */
static bool have_head;                   /* under mux */
static uint8_t pot_vol = 0x21, pot_sql = 0x00;
static volatile uint32_t last_head_ms;
static struct link_stats stats;          /* under mux for reads */
static QueueHandle_t learn_q;
static volatile bool learning;

static uint32_t now_ms(void)
{
    return (uint32_t)(esp_timer_get_time() / 1000);
}

static void merge(uint8_t *fr, const struct key_state *ks)
{
    for (int i = 1; i < KEY_FRAME_LEN; i++) {
        if ((ks->mask & (1u << i)) && key_byte_allowed(i)) {
            fr[i] = ks->val[i] & 0x7f;
        }
    }
}

void link_set_keys(const struct key_state *ks)
{
    taskENTER_CRITICAL(&mux);
    if (ks) {
        keys = *ks;
    } else {
        keys.mask = 0;
    }
    taskEXIT_CRITICAL(&mux);
}

bool link_head_present(void)
{
    return now_ms() - last_head_ms < LINK_HEAD_LOST_MS && have_head;
}

bool link_last_head_frame(uint8_t out[KEY_FRAME_LEN])
{
    taskENTER_CRITICAL(&mux);
    memcpy(out, last_head, KEY_FRAME_LEN);
    bool ok = have_head;
    taskEXIT_CRITICAL(&mux);
    return ok;
}

void link_get_stats(struct link_stats *st)
{
    taskENTER_CRITICAL(&mux);
    *st = stats;
    taskEXIT_CRITICAL(&mux);
}

void link_set_pots(uint8_t vol, uint8_t sql)
{
    pot_vol = vol & 0x7f;
    pot_sql = sql & 0x7f;
}

void link_learn_enable(bool on)
{
    if (on) {
        xQueueReset(learn_q);
    }
    learning = on;
}

bool link_learn_next(uint8_t out[KEY_FRAME_LEN], uint32_t timeout_ms)
{
    return xQueueReceive(learn_q, out, pdMS_TO_TICKS(timeout_ms)) == pdTRUE;
}

/* A complete frame from the head: send it on, with our keys merged in. */
static void head_frame(uint8_t *fr)
{
    taskENTER_CRITICAL(&mux);
    memcpy(last_head, fr, KEY_FRAME_LEN);
    have_head = true;
    stats.head_frames++;
    if (keys.mask) {
        merge(fr, &keys);
        stats.merged++;
    }
    taskEXIT_CRITICAL(&mux);
    uart_write_bytes(BODY_UART, fr, KEY_FRAME_LEN);
    if (learning) {
        xQueueSend(learn_q, last_head, 0);
    }
}

/* The head is quiet: be the head. Nothing pressed, PTT released. */
static void own_frame(void)
{
    uint8_t fr[KEY_FRAME_LEN];

    memcpy(fr, link_idle_frame, KEY_FRAME_LEN);
    taskENTER_CRITICAL(&mux);
    if (have_head) {
        /* keep the pots and the dial where the head left them */
        fr[KEY_BYTE_DIAL] = last_head[KEY_BYTE_DIAL];
        fr[KEY_BYTE_VOL] = last_head[KEY_BYTE_VOL];
        fr[KEY_BYTE_SQL] = last_head[KEY_BYTE_SQL];
    } else {
        fr[KEY_BYTE_VOL] = pot_vol;
        fr[KEY_BYTE_SQL] = pot_sql;
    }
    merge(fr, &keys);
    stats.own_frames++;
    taskEXIT_CRITICAL(&mux);
    fr[KEY_BYTE_PTT] = PTT_RELEASED;
    uart_write_bytes(BODY_UART, fr, KEY_FRAME_LEN);
}

static void head_task(void *arg)
{
    uint8_t buf[64], fr[KEY_FRAME_LEN];
    int n = 0;                  /* bytes of fr so far; 0 = between frames */
    uint32_t last_own = 0;

    for (;;) {
        int r = uart_read_bytes(HEAD_UART, buf, sizeof buf, pdMS_TO_TICKS(2));
        uint32_t now = now_ms();
        if (r > 0) {
            last_head_ms = now;
            taskENTER_CRITICAL(&mux);
            stats.head_bytes += r;
            taskEXIT_CRITICAL(&mux);
        }
        for (int i = 0; i < r; i++) {
            uint8_t c = buf[i];
            if (c & 0x80) {
                if (n > 0) {
                    /* short frame: pass it on as it was, unless we are
                     * pressing something (then the next frame carries it) */
                    taskENTER_CRITICAL(&mux);
                    stats.head_bad++;
                    bool ours = keys.mask != 0;
                    taskEXIT_CRITICAL(&mux);
                    if (!ours) {
                        uart_write_bytes(BODY_UART, fr, n);
                    }
                }
                fr[0] = c;
                n = 1;
            } else if (n > 0) {
                fr[n++] = c;
                if (n == KEY_FRAME_LEN) {
                    head_frame(fr);
                    n = 0;
                }
            } else {
                uart_write_bytes(BODY_UART, &c, 1);
                taskENTER_CRITICAL(&mux);
                stats.head_stray++;
                taskEXIT_CRITICAL(&mux);
            }
        }
#if CONFIG_RC_HEADLESS_FRAMES
        if (now - last_head_ms >= LINK_HEAD_LOST_MS &&
            now - last_own >= LINK_FRAME_MS) {
            own_frame();
            last_own = now;
        }
#endif
    }
}

static void body_task(void *arg)
{
    uint8_t buf[64], fr[DISPLAY_FRAME_LEN];
    int n = 0;

    for (;;) {
        int r = uart_read_bytes(BODY_UART, buf, sizeof buf, pdMS_TO_TICKS(2));
        if (r <= 0) {
            continue;
        }
        uart_write_bytes(HEAD_UART, buf, r);       /* display: untouched */
        taskENTER_CRITICAL(&mux);
        stats.body_bytes += r;
        taskEXIT_CRITICAL(&mux);
        for (int i = 0; i < r; i++) {
            uint8_t c = buf[i];
            if (c & 0x80) {
                if (n > 0) {
                    taskENTER_CRITICAL(&mux);
                    stats.display_bad++;
                    taskEXIT_CRITICAL(&mux);
                }
                fr[0] = c;
                n = 1;
            } else if (n > 0) {
                fr[n++] = c;
                if (n == DISPLAY_FRAME_LEN) {
                    taskENTER_CRITICAL(&mux);
                    stats.display_frames++;
                    taskEXIT_CRITICAL(&mux);
                    display_feed(fr);
                    n = 0;
                }
            }
        }
    }
}

static void uart_init(uart_port_t port, int tx, int rx)
{
    const uart_config_t cfg = {
        .baud_rate = LINK_BAUD,
        .data_bits = UART_DATA_8_BITS,
        .parity = UART_PARITY_DISABLE,
        .stop_bits = UART_STOP_BITS_1,
        .flow_ctrl = UART_HW_FLOWCTRL_DISABLE,
        .source_clk = UART_SCLK_DEFAULT,
    };
    ESP_ERROR_CHECK(uart_driver_install(port, 1024, 512, 0, NULL, 0));
    ESP_ERROR_CHECK(uart_param_config(port, &cfg));
    ESP_ERROR_CHECK(uart_set_pin(port, tx, rx, UART_PIN_NO_CHANGE,
                                 UART_PIN_NO_CHANGE));
    gpio_pullup_en(rx);
    /* hand bytes to the task promptly, not after a long idle gap */
    uart_set_rx_full_threshold(port, 8);
    uart_set_rx_timeout(port, 2);
}

void link_start(void)
{
    learn_q = xQueueCreate(64, KEY_FRAME_LEN);
    uart_init(HEAD_UART, CONFIG_RC_HEAD_TX_GPIO, CONFIG_RC_HEAD_RX_GPIO);
    uart_init(BODY_UART, CONFIG_RC_BODY_TX_GPIO, CONFIG_RC_BODY_RX_GPIO);
    last_head_ms = now_ms() - LINK_HEAD_LOST_MS;
    xTaskCreatePinnedToCore(head_task, "head", 4096, NULL, 20, NULL, 1);
    xTaskCreatePinnedToCore(body_task, "body", 4096, NULL, 19, NULL, 1);

#if CONFIG_RC_BYPASS_GPIO >= 0
    /* Route the cable through us only once we are forwarding. On reset the
     * pin floats low and the bypass switch joins head and body directly. */
    gpio_reset_pin(CONFIG_RC_BYPASS_GPIO);
    gpio_set_direction(CONFIG_RC_BYPASS_GPIO, GPIO_MODE_OUTPUT);
    gpio_set_level(CONFIG_RC_BYPASS_GPIO, 1);
#endif
    ESP_LOGI(TAG, "head UART%d tx %d rx %d, body UART%d tx %d rx %d",
             HEAD_UART, CONFIG_RC_HEAD_TX_GPIO, CONFIG_RC_HEAD_RX_GPIO,
             BODY_UART, CONFIG_RC_BODY_TX_GPIO, CONFIG_RC_BODY_RX_GPIO);
}
