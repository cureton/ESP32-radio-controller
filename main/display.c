#include "display.h"

#include <ctype.h>
#include <stdio.h>
#include <string.h>

#include "display_map.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

#define RING 32

static SemaphoreHandle_t lock;
static struct display cur;
static bool have;
static struct display ring[RING];
static uint32_t seq;
static uint32_t last_change_ms;

#define N(a) (sizeof(a) / sizeof((a)[0]))

static int bit(const uint8_t *f, uint16_t i)
{
    return (f[i / 8] >> (i % 8)) & 1;
}

static uint16_t pattern(const uint8_t *f, const uint16_t *segs, int n)
{
    uint16_t p = 0;
    for (int j = 0; j < n; j++) {
        if (segs[j] != DM_UNUSED && bit(f, segs[j])) {
            p |= 1u << j;
        }
    }
    return p;
}

static char glyph14(uint16_t p)
{
    for (size_t i = 0; i < N(dm_font14); i++) {
        if (dm_font14[i].pattern == p) {
            return dm_font14[i].ch;
        }
    }
    return 0;
}

static char glyph7(uint8_t p)
{
    for (size_t i = 0; i < N(dm_font7); i++) {
        if (dm_font7[i].pattern == p) {
            return dm_font7[i].ch;
        }
    }
    return '?';
}

static void append(char *buf, size_t len, const char *s)
{
    size_t n = strlen(buf);
    if (n && n + 1 < len) {
        buf[n++] = ' ';
        buf[n] = 0;
    }
    strlcat(buf, s, len);
}

static void decode(const uint8_t *f, struct display *d)
{
    memset(d, 0, sizeof *d);
    memcpy(d->raw, f, DISPLAY_FRAME_LEN);
    d->glyphs_ok = true;

    size_t k = 0;
    for (int i = 0; i < DM_FREQ_DIGITS; i++) {
        char c = glyph14(pattern(f, dm_freq[i], DM_FREQ_SEGS));
        if (!c) {
            c = '?';
            d->glyphs_ok = false;
        }
        d->freq[k++] = c;
        for (size_t j = 0; j < N(dm_freq_dp); j++) {
            if (dm_freq_dp[j].after == i && bit(f, dm_freq_dp[j].bit)) {
                d->freq[k++] = '.';
            }
        }
    }
    d->freq[k] = 0;

    char c[DM_CHAN_DIGITS];
    for (int i = 0; i < DM_CHAN_DIGITS; i++) {
        c[i] = glyph7(pattern(f, dm_chan[i], DM_CHAN_SEGS) & 0x7f);
    }
    /* the first digit stands apart on the LCD ("8 88") */
    snprintf(d->chan, sizeof d->chan, "%c %c%c", c[0], c[1], c[2]);

    for (size_t i = 0; i < N(dm_flags); i++) {
        if (bit(f, dm_flags[i].bit)) {
            append(d->flags, sizeof d->flags, dm_flags[i].name);
        }
    }
    for (size_t i = 0; i < N(dm_unknown); i++) {
        if (bit(f, dm_unknown[i].bit)) {
            append(d->unknown, sizeof d->unknown, dm_unknown[i].name);
        }
    }
    for (size_t i = 0; i < N(dm_smeter); i++) {
        d->smeter += bit(f, dm_smeter[i]);
    }
    for (size_t i = 0; i < N(dm_backlight); i++) {
        d->backlight |= bit(f, dm_backlight[i]) << i;
    }
    d->set_mode = bit(f, DM_SET_MODE_BIT);
}

static bool same_content(const struct display *a, const struct display *b)
{
    return !strcmp(a->freq, b->freq) && !strcmp(a->chan, b->chan) &&
           !strcmp(a->flags, b->flags) && !strcmp(a->unknown, b->unknown);
}

void display_init(void)
{
    lock = xSemaphoreCreateMutex();
}

void display_feed(const uint8_t *frame)
{
    static struct display d;    /* only the body task calls this */
    uint32_t now = (uint32_t)(esp_timer_get_time() / 1000);

    decode(frame, &d);
    xSemaphoreTake(lock, portMAX_DELAY);
    if (!have || !same_content(&d, &cur)) {
        d.ms = now;
        seq++;
        ring[seq % RING] = d;
        last_change_ms = now;
    } else {
        d.ms = cur.ms;
    }
    cur = d;
    have = true;
    xSemaphoreGive(lock);
}

bool display_get(struct display *d)
{
    xSemaphoreTake(lock, portMAX_DELAY);
    bool ok = have;
    if (ok) {
        *d = cur;
    }
    xSemaphoreGive(lock);
    return ok;
}

uint32_t display_seq(void)
{
    xSemaphoreTake(lock, portMAX_DELAY);
    uint32_t s = seq;
    xSemaphoreGive(lock);
    return s;
}

uint32_t display_last_change_ms(void)
{
    xSemaphoreTake(lock, portMAX_DELAY);
    uint32_t t = last_change_ms;
    xSemaphoreGive(lock);
    return t;
}

bool display_change(uint32_t s, struct display *d)
{
    xSemaphoreTake(lock, portMAX_DELAY);
    bool ok = s >= 1 && s <= seq && seq - s < RING;
    if (ok) {
        *d = ring[s % RING];
    }
    xSemaphoreGive(lock);
    return ok;
}

void display_format(const struct display *d, char *buf, size_t len)
{
    int n = snprintf(buf, len, "[%7s] ch[%s]", d->freq, d->chan);
    if (d->flags[0] && n < (int)len) {
        n += snprintf(buf + n, len - n, " %s", d->flags);
    }
    if (d->smeter && n < (int)len) {
        n += snprintf(buf + n, len - n, " S%u", d->smeter);
    }
    if (n < (int)len) {
        n += snprintf(buf + n, len - n, " bl%u", d->backlight);
    }
    if (d->unknown[0] && n < (int)len) {
        snprintf(buf + n, len - n, " ?%s", d->unknown);
    }
}

void display_norm(const char *in, char *out, size_t len)
{
    size_t k = 0;
    for (; *in && k + 1 < len; in++) {
        if (*in != ' ' && *in != '.') {
            out[k++] = toupper((unsigned char)*in);
        }
    }
    out[k] = 0;
}
