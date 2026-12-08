#include "oled.h"

#include <string.h>

#include "display.h"
#include "driver/gpio.h"
#include "driver/i2c_master.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_ops.h"
#include "esp_lcd_panel_ssd1306.h"
#include "esp_log.h"
#include "fonts.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "link.h"
#include "net.h"
#include "nvs.h"
#include "sdkconfig.h"

#define W 128
#define H 64
#define OLED_ADDR 0x3c
#define REFRESH_MS 100

static const char *TAG = "oled";
static uint8_t fb[H / 8][W];            /* SSD1306 pages: 8 rows per byte */
static esp_lcd_panel_handle_t panel;
static volatile bool flip = true;
static volatile bool flip_changed;

/* -------------------------------------------------------------- drawing */

static void pixel(int x, int y)
{
    if (x >= 0 && x < W && y >= 0 && y < H) {
        fb[y / 8][x] |= 1u << (y % 8);
    }
}

static void fill(int x, int y, int w, int h)
{
    for (int i = 0; i < w; i++) {
        for (int j = 0; j < h; j++) {
            pixel(x + i, y + j);
        }
    }
}

static const struct glyph *find(const struct font *f, char c)
{
    for (int i = 0; i < f->count; i++) {
        if (f->glyphs[i].ch == c) {
            return &f->glyphs[i];
        }
    }
    return NULL;
}

static int text_width(const struct font *f, const char *s)
{
    int w = 0;
    for (; *s; s++) {
        const struct glyph *g = find(f, *s);
        if (!g) {
            g = find(f, '?');
        }
        w += g ? g->width : 0;
    }
    return w;
}

static void text(const struct font *f, int x, int y, const char *s)
{
    int pages = (f->height + 7) / 8;
    for (; *s; s++) {
        const struct glyph *g = find(f, *s);
        if (!g) {
            g = find(f, '?');
        }
        if (!g) {
            continue;
        }
        const uint8_t *b = f->bits + g->offset;
        for (int cx = 0; cx < g->width; cx++) {
            for (int cy = 0; cy < f->height; cy++) {
                if (b[cx * pages + cy / 8] & (1u << (cy % 8))) {
                    pixel(x + cx, y + cy);
                }
            }
        }
        x += g->width;
    }
}

static void trim(const char *in, char *out, size_t len)
{
    while (*in == ' ') {
        in++;
    }
    strlcpy(out, in, len);
    for (size_t n = strlen(out); n && out[n - 1] == ' '; n--) {
        out[n - 1] = 0;
    }
}

/* Draw the screen into fb; returns a summary to skip unchanged redraws. */
static void draw(char *sig, size_t siglen)
{
    struct display d;
    char top[40], big[24], bottom[24] = "";
    bool have = display_get(&d);
    bool head = link_head_present();

    net_status(top, sizeof top);
    if (have) {
        trim(d.freq, big, sizeof big);
        bool chan = false;
        for (const char *p = d.chan; *p; p++) {
            chan |= *p >= '0' && *p <= '9';
        }
        if (d.set_mode) {
            strlcpy(bottom, "SET", sizeof bottom);
        } else if (chan) {
            char c[8];
            trim(d.chan, c, sizeof c);
            snprintf(bottom, sizeof bottom, "CH %s", c);
        }
    }
    snprintf(sig, siglen, "%s|%d|%s|%s|%d", top, head, have ? big : "-", bottom,
             have ? d.smeter : -1);

    memset(fb, 0, sizeof fb);
    text(&font_small, 0, 0, top);
    if (head) {
        text(&font_small, W - text_width(&font_small, "H"), 0, "H");
    }
    if (!have) {
        const char *m = "no radio";
        text(&font_medium, (W - text_width(&font_medium, m)) / 2, 24, m);
        return;
    }
    const struct font *f = &font_big;
    int y = 16;
    if (text_width(f, big) > W) {
        f = &font_medium;
        y = 21;
    }
    text(f, (W - text_width(f, big)) / 2, y, big);
    text(&font_small, 0, H - font_small.height, bottom);

    /* S-meter: 9 bars rising to the right */
    for (int i = 0; i < 9; i++) {
        int bh = 2 + i;
        int x = W - 9 * 5 + i * 5;
        if (i < d.smeter) {
            fill(x, H - bh, 4, bh);
        } else {
            fill(x, H - 1, 4, 1);
        }
    }
}

/* --------------------------------------------------------------- panel */

static bool panel_init(void)
{
    i2c_master_bus_handle_t bus;
    const i2c_master_bus_config_t bus_cfg = {
        .i2c_port = I2C_NUM_0,
        .sda_io_num = CONFIG_RC_OLED_SDA_GPIO,
        .scl_io_num = CONFIG_RC_OLED_SCL_GPIO,
        .clk_source = I2C_CLK_SRC_DEFAULT,
        .glitch_ignore_cnt = 7,
        .flags.enable_internal_pullup = true,
    };
    if (i2c_new_master_bus(&bus_cfg, &bus) != ESP_OK) {
        return false;
    }
    esp_lcd_panel_io_handle_t io;
    const esp_lcd_panel_io_i2c_config_t io_cfg = {
        .dev_addr = OLED_ADDR,
        .scl_speed_hz = 400000,
        .control_phase_bytes = 1,
        .dc_bit_offset = 6,
        .lcd_cmd_bits = 8,
        .lcd_param_bits = 8,
    };
    if (esp_lcd_new_panel_io_i2c(bus, &io_cfg, &io) != ESP_OK) {
        return false;
    }
    esp_lcd_panel_ssd1306_config_t ssd = { .height = H };
    const esp_lcd_panel_dev_config_t dev = {
        .bits_per_pixel = 1,
        .reset_gpio_num = CONFIG_RC_OLED_RST_GPIO,
        .vendor_config = &ssd,
    };
    return esp_lcd_new_panel_ssd1306(io, &dev, &panel) == ESP_OK &&
           esp_lcd_panel_reset(panel) == ESP_OK &&
           esp_lcd_panel_init(panel) == ESP_OK &&
           esp_lcd_panel_mirror(panel, flip, flip) == ESP_OK &&
           esp_lcd_panel_disp_on_off(panel, true) == ESP_OK;
}

static void oled_task(void *arg)
{
    char sig[128], last[128] = "";

#if CONFIG_RC_OLED_VEXT_GPIO >= 0
    /* Vext powers the OLED on Heltec V3 boards: low = on */
    gpio_reset_pin(CONFIG_RC_OLED_VEXT_GPIO);
    gpio_set_direction(CONFIG_RC_OLED_VEXT_GPIO, GPIO_MODE_OUTPUT);
    gpio_set_level(CONFIG_RC_OLED_VEXT_GPIO, 0);
    vTaskDelay(pdMS_TO_TICKS(100));
#endif
    if (!panel_init()) {
        ESP_LOGE(TAG, "no OLED");
        vTaskDelete(NULL);
    }
    for (;;) {
        if (flip_changed) {
            flip_changed = false;
            esp_lcd_panel_mirror(panel, flip, flip);
            last[0] = 0;
        }
        draw(sig, sizeof sig);
        if (strcmp(sig, last)) {
            esp_lcd_panel_draw_bitmap(panel, 0, 0, W, H, fb);
            strlcpy(last, sig, sizeof last);
        }
        vTaskDelay(pdMS_TO_TICKS(REFRESH_MS));
    }
}

void oled_set_flip(bool f)
{
    nvs_handle_t h;
    flip = f;
    flip_changed = true;
    if (nvs_open("oled", NVS_READWRITE, &h) == ESP_OK) {
        nvs_set_u8(h, "flip", f);
        nvs_commit(h);
        nvs_close(h);
    }
}

bool oled_get_flip(void)
{
    return flip;
}

void oled_start(void)
{
    nvs_handle_t h;
    uint8_t f;
    if (nvs_open("oled", NVS_READONLY, &h) == ESP_OK) {
        if (nvs_get_u8(h, "flip", &f) == ESP_OK) {
            flip = f;
        }
        nvs_close(h);
    }
    xTaskCreate(oled_task, "oled", 4096, NULL, 3, NULL);
}
