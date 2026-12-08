#include "control.h"

#include <stdlib.h>
#include <string.h>

#include "display.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "keys.h"

#define SETTLE_QUIET_MS 600     /* display unchanged this long = settled */
#define SETTLE_MAX_MS   4000
#define PRESS_MS        150
#define HOLD_MS         800     /* "hold 1/2 s" functions */
#define CLICK_WAIT_MS   350     /* after a dial click, before looking */
#define MENU_ITEMS_MAX  56      /* 48 items, with margin */
#define MENU_VALUES_MAX 140     /* DCS codes: 104 */
#define TUNE_ROUNDS     8
#define TUNE_CLICKS_MAX 200

static SemaphoreHandle_t lock;

static uint32_t now_ms(void)
{
    return (uint32_t)(esp_timer_get_time() / 1000);
}

static void sleep_ms(uint32_t ms)
{
    vTaskDelay(pdMS_TO_TICKS(ms ? ms : 1));
}

bool control_lock(uint32_t wait_ms)
{
    if (!lock) {
        lock = xSemaphoreCreateMutex();      /* first call is at start-up */
    }
    return xSemaphoreTake(lock, pdMS_TO_TICKS(wait_ms)) == pdTRUE;
}

void control_unlock(void)
{
    xSemaphoreGive(lock);
}

/* ------------------------------------------------------------ display */

static void print_display(const struct out *o, const char *prefix,
                          const struct display *d)
{
    char line[360];
    display_format(d, line, sizeof line);
    outf(o, "%s%s", prefix, line);
}

/*
 * Wait until the display has been still for SETTLE_QUIET_MS (at most
 * SETTLE_MAX_MS after `since_ms`); print every change after `since_seq`.
 */
static void settle(const struct out *o, uint32_t since_seq, uint32_t since_ms)
{
    uint32_t end = since_ms + SETTLE_MAX_MS;
    for (;;) {
        uint32_t now = now_ms();
        uint32_t last = display_last_change_ms();
        uint32_t ref = (int32_t)(last - since_ms) > 0 ? last : since_ms;
        if (now - ref >= SETTLE_QUIET_MS || (int32_t)(now - end) >= 0) {
            break;
        }
        sleep_ms(20);
    }
    if (!o) {
        return;
    }
    uint32_t s = display_seq();
    if (s == since_seq) {
        outf(o, "  (no display change)");
    }
    for (uint32_t i = since_seq + 1; i <= s; i++) {
        struct display d;
        if (display_change(i, &d)) {
            print_display(o, "  ", &d);
        }
    }
}

/* Does the display show `want` now, or did it at any change after seq? */
static bool shows(const char *want, uint32_t since_seq)
{
    char w[24], got[24];
    struct display d;

    display_norm(want, w, sizeof w);
    if (display_get(&d)) {
        display_norm(d.freq, got, sizeof got);
        if (!strcmp(w, got)) {
            return true;
        }
    }
    for (uint32_t i = since_seq + 1; i <= display_seq(); i++) {
        if (display_change(i, &d)) {
            display_norm(d.freq, got, sizeof got);
            if (!strcmp(w, got)) {
                return true;
            }
        }
    }
    return false;
}

/* --------------------------------------------------------- primitives */

static void hold_state(const struct key_state *ks, int ms)
{
    link_set_keys(ks);
    sleep_ms(ms);
    link_set_keys(NULL);
}

static const char *press_quiet(const char *key, int ms)
{
    struct key_def k;
    struct key_state ks;
    if (!keys_get(key, &k)) {
        return "key not learnt (see `keys`, `learn`)";
    }
    key_to_state(&k, &ks);
    hold_state(&ks, ms);
    return NULL;
}

const char *ctl_press(const struct out *o, const char *key, int ms)
{
    uint32_t s0 = display_seq(), t0 = now_ms();
    const char *err = press_quiet(key, ms);
    if (!err) {
        settle(o, s0, t0);
    }
    return err;
}

const char *ctl_frame(const struct out *o, const struct key_state *ks, int ms)
{
    uint32_t s0 = display_seq(), t0 = now_ms();
    hold_state(ks, ms);
    settle(o, s0, t0);
    return NULL;
}

static const char *dial_quiet(int clicks)
{
    struct dial_def d;
    if (!dial_get(&d) || !dial_ready(&d)) {
        return "DIAL not learnt (learn dial cw / learn dial ccw)";
    }
    const uint8_t *seq = clicks > 0 ? d.cw : d.ccw;
    int n = clicks > 0 ? d.n_cw : d.n_ccw;
    struct key_state ks = { .mask = 1u << KEY_BYTE_DIAL };

    for (int c = 0; c < abs(clicks); c++) {
        for (int i = 0; i < n; i++) {
            ks.val[KEY_BYTE_DIAL] = seq[i];
            link_set_keys(&ks);
            sleep_ms(d.step_ms);
        }
    }
    link_set_keys(NULL);
    return NULL;
}

const char *ctl_dial(const struct out *o, int clicks)
{
    uint32_t s0 = display_seq(), t0 = now_ms();
    const char *err = dial_quiet(clicks);
    if (!err) {
        settle(o, s0, t0);
    }
    return err;
}

/* ------------------------------------------------------------ learning */

#define CANDS 8

struct cand {
    uint8_t n, idx[KEY_BYTES_MAX], val[KEY_BYTES_MAX];
    int count;
};

static bool is_key_byte(int i)
{
    return i >= 3 && i < KEY_FRAME_LEN && i != KEY_BYTE_VOL && i != KEY_BYTE_SQL;
}

const char *ctl_learn_key(const struct out *o, const char *name, int seconds)
{
    uint8_t base[KEY_FRAME_LEN], fr[KEY_FRAME_LEN];
    struct cand c[CANDS] = { 0 };
    int nc = 0, idle_run = 0, held = 0;
    bool pressed = false;

    if (!keys_valid_name(name)) {
        return "bad key name (A-Z 0-9 _, at most 15, no PTT)";
    }
    if (!link_head_present()) {
        return "no head: learning watches the real head's keys";
    }
    link_learn_enable(true);
    if (!link_learn_next(base, 200)) {
        link_learn_enable(false);
        return "no frames from the head";
    }
    outf(o, "press %s on the head now (%d s)", name, seconds);
    uint32_t deadline = now_ms() + seconds * 1000;
    uint32_t hard_end = deadline + 10000;

    while ((int32_t)(now_ms() - (pressed ? hard_end : deadline)) < 0) {
        if (!link_learn_next(fr, 100)) {
            continue;
        }
        struct cand d = { 0 };
        for (int i = 0; i < KEY_FRAME_LEN; i++) {
            if (is_key_byte(i) && fr[i] != base[i] && d.n < KEY_BYTES_MAX) {
                d.idx[d.n] = i;
                d.val[d.n++] = fr[i];
            }
        }
        if (!d.n) {
            if (pressed && ++idle_run >= 10) {
                break;
            }
            continue;
        }
        idle_run = 0;
        pressed = true;
        held++;
        int j;
        for (j = 0; j < nc; j++) {
            if (c[j].n == d.n && !memcmp(c[j].idx, d.idx, d.n) &&
                !memcmp(c[j].val, d.val, d.n)) {
                break;
            }
        }
        if (j == nc && nc < CANDS) {
            c[nc++] = d;
        }
        if (j < nc) {
            c[j].count++;
        }
    }
    link_learn_enable(false);
    if (!pressed) {
        return "no key press seen";
    }

    int best = 0;
    for (int j = 1; j < nc; j++) {
        if (c[j].count > c[best].count) {
            best = j;
        }
    }
    struct key_def k = { .n = c[best].n };
    strlcpy(k.name, name, sizeof k.name);
    memcpy(k.idx, c[best].idx, k.n);
    memcpy(k.val, c[best].val, k.n);
    char bytes[80] = "";
    for (int i = 0; i < k.n; i++) {
        char b[12];
        snprintf(b, sizeof b, " %u=0x%02x", k.idx[i], k.val[i]);
        strlcat(bytes, b, sizeof bytes);
    }
    outf(o, "%s:%s  (held %d frames, %d pattern%s)", name, bytes, held, nc,
         nc == 1 ? "" : "s");
    return keys_put(&k) ? NULL : "could not save";
}

const char *ctl_learn_dial(const struct out *o, bool cw, int seconds)
{
    uint8_t fr[KEY_FRAME_LEN], seq[DIAL_SEQ_MAX];
    int n = 0;
    uint32_t first = 0, last = 0;

    if (!link_head_present()) {
        return "no head: learning watches the real head's DIAL";
    }
    link_learn_enable(true);
    if (!link_learn_next(fr, 200)) {
        link_learn_enable(false);
        return "no frames from the head";
    }
    uint8_t v0 = fr[KEY_BYTE_DIAL], prev = v0;
    outf(o, "turn the DIAL one click %s, slowly (%d s)",
         cw ? "clockwise" : "anticlockwise", seconds);
    uint32_t deadline = now_ms() + seconds * 1000;
    while ((int32_t)(now_ms() - deadline) < 0) {
        if (!link_learn_next(fr, 50)) {
            if (n && now_ms() - last > 300) {
                break;
            }
            continue;
        }
        uint8_t v = fr[KEY_BYTE_DIAL];
        if (v != prev) {
            if (!n) {
                first = now_ms();
            }
            last = now_ms();
            seq[n++] = v;
            prev = v;
            if (v == v0 || n == DIAL_SEQ_MAX) {
                break;          /* back at rest: one click */
            }
        } else if (n && now_ms() - last > 300) {
            break;
        }
    }
    link_learn_enable(false);
    if (!n) {
        return "no DIAL movement seen";
    }

    struct dial_def d = { 0 };
    dial_get(&d);
    if (cw) {
        d.n_cw = n;
        memcpy(d.cw, seq, n);
    } else {
        d.n_ccw = n;
        memcpy(d.ccw, seq, n);
    }
    uint32_t step = n > 1 ? (last - first) / (n - 1) : 30;
    d.step_ms = step < 20 ? 20 : step > 60 ? 60 : step;

    char vals[60] = "";
    for (int i = 0; i < n; i++) {
        char b[8];
        snprintf(b, sizeof b, " %02x", seq[i]);
        strlcat(vals, b, sizeof vals);
    }
    outf(o, "dial %s from %02x:%s  (step %u ms)", cw ? "cw" : "ccw", v0, vals,
         d.step_ms);
    if (seq[n - 1] != v0) {
        outf(o, "warning: the DIAL did not come back to %02x; if it is a "
             "counter, not a quadrature state, releasing it to the head "
             "would undo the turn", v0);
    }
    return dial_put(&d) ? NULL : "could not save";
}

/* ---------------------------------------------------------- set (menu) */

static const char *const write_items[] = { "CWWRT", "DTWRT", "NMWRT" };

static bool in_set_mode(void)
{
    struct display d;
    return display_get(&d) && d.set_mode;
}

/* Dial one click at a time until the display shows `want`. */
static bool dial_to_text(const char *want, int max_clicks, const char **err)
{
    for (int i = 0; i <= max_clicks; i++) {
        uint32_t s0 = display_seq();
        if (i && (*err = dial_quiet(1))) {
            return false;
        }
        if (i) {
            sleep_ms(CLICK_WAIT_MS);
        }
        if (shows(want, s0)) {
            return true;
        }
    }
    return false;
}

static const char *exit_set_mode(const struct out *o)
{
    uint32_t s0 = display_seq(), t0 = now_ms();
    const char *err = press_quiet("BAND_SET", HOLD_MS);
    settle(NULL, s0, t0);
    if (!err && in_set_mode()) {
        err = "still in set mode";
    }
    struct display d;
    if (display_get(&d)) {
        print_display(o, "now ", &d);
    }
    return err;
}

const char *ctl_menu(const struct out *o, const char *item, const char *value)
{
    struct key_def k;
    struct dial_def dd;
    struct display d;
    const char *err = NULL;
    char norm[24];

    display_norm(item, norm, sizeof norm);
    for (size_t i = 0; value && i < sizeof write_items / sizeof *write_items; i++) {
        if (!strcmp(norm, write_items[i])) {
            return "refused: that item writes memories";
        }
    }
    if (!keys_get("BAND_SET", &k)) {
        return "BAND_SET not learnt";
    }
    if (!dial_get(&dd) || !dial_ready(&dd)) {
        return "DIAL not learnt";
    }
    if (!display_get(&d)) {
        return "no display frames from the body";
    }

    if (!d.set_mode) {
        uint32_t s0 = display_seq(), t0 = now_ms();
        press_quiet("BAND_SET", HOLD_MS);
        settle(NULL, s0, t0);
        if (!in_set_mode()) {
            display_get(&d);
            print_display(o, "now ", &d);
            return "did not enter set mode (no SET annunciator)";
        }
    }
    if (!dial_to_text(item, MENU_ITEMS_MAX, &err)) {
        exit_set_mode(o);
        return err ? err : "menu item not found";
    }
    display_get(&d);
    print_display(o, "item ", &d);

    /* Edit: shows the value (it may blink). */
    uint32_t s0 = display_seq(), t0 = now_ms();
    press_quiet("BAND_SET", PRESS_MS);
    settle(NULL, s0, t0);
    if (value) {
        if (!dial_to_text(value, MENU_VALUES_MAX, &err)) {
            display_get(&d);
            print_display(o, "now ", &d);
            return err ? err : "value not found; left in set mode, editing";
        }
    }
    display_get(&d);
    print_display(o, value ? "set " : "value ", &d);
    s0 = display_seq();
    t0 = now_ms();
    press_quiet("BAND_SET", PRESS_MS);          /* store */
    settle(NULL, s0, t0);
    return exit_set_mode(o);
}

/* ---------------------------------------------------------------- tune */

/* "146.520" (+500 Hz annunciator) -> Hz; false if not a frequency. */
static bool display_hz(const struct display *d, long *hz)
{
    const char *f = d->freq;
    while (*f == ' ') {
        f++;
    }
    const char *dot = strchr(f, '.');
    if (!dot || dot == f) {
        return false;
    }
    long mhz = 0, khz = 0;
    for (const char *p = f; p < dot; p++) {
        if (*p < '0' || *p > '9') {
            return false;
        }
        mhz = mhz * 10 + (*p - '0');
    }
    int nk = 0;
    for (const char *p = dot + 1; *p; p++) {
        if (*p < '0' || *p > '9') {
            return false;
        }
        khz = khz * 10 + (*p - '0');
        nk++;
    }
    if (nk != 3) {
        return false;
    }
    *hz = mhz * 1000000 + khz * 1000;
    if (strstr(d->flags, "PLUS_500_HERTZ")) {
        *hz += 500;
    }
    return true;
}

static bool read_hz(long *hz)
{
    struct display d;
    return display_get(&d) && display_hz(&d, hz);
}

static bool chan_shown(const struct display *d)
{
    for (const char *p = d->chan; *p; p++) {
        if (*p >= '0' && *p <= '9') {
            return true;
        }
    }
    return false;
}

static const char *dial_settle(int clicks)
{
    uint32_t s0 = display_seq(), t0 = now_ms();
    const char *err = dial_quiet(clicks);
    settle(NULL, s0, t0);
    return err;
}

const char *ctl_tune(const struct out *o, long target)
{
    struct display d;
    struct key_def mhz_key;
    const char *err;
    long cur, step = 0;
    bool mhz_done = false;

    if (!display_get(&d)) {
        return "no display frames from the body";
    }
    if (d.set_mode) {
        return "in set mode";
    }
    if (chan_shown(&d) && !strstr(d.flags, "MEMORY_TUNE_MODE")) {
        return "not in VFO mode (a channel is shown); press VM_MW";
    }
    bool have_mhz = keys_get("MHZ_PRI", &mhz_key);

    for (int round = 0; round < TUNE_ROUNDS; round++) {
        if (!read_hz(&cur)) {
            display_get(&d);
            print_display(o, "now ", &d);
            return "display does not show a frequency";
        }
        long diff = target - cur;
        if (diff == 0) {
            display_get(&d);
            print_display(o, "now ", &d);
            return NULL;
        }
        if (labs(diff) >= 1000000 && have_mhz && !mhz_done) {
            /* MHz(PRI): the DIAL steps 1 MHz until pressed again */
            mhz_done = true;
            uint32_t s0 = display_seq(), t0 = now_ms();
            press_quiet("MHZ_PRI", PRESS_MS);
            settle(NULL, s0, t0);
            if ((err = dial_settle(diff / 1000000))) {
                return err;
            }
            s0 = display_seq();
            t0 = now_ms();
            press_quiet("MHZ_PRI", PRESS_MS);
            settle(NULL, s0, t0);
            continue;
        }
        if (!step) {
            if ((err = dial_settle(diff > 0 ? 1 : -1))) {
                return err;
            }
            long after;
            if (!read_hz(&after) || after == cur) {
                return "the DIAL did not change the frequency";
            }
            step = labs(after - cur);
            outf(o, "step %ld Hz", step);
            continue;
        }
        long clicks = (diff + (diff > 0 ? step / 2 : -step / 2)) / step;
        if (!clicks) {
            display_get(&d);
            print_display(o, "now ", &d);
            return "cannot land exactly on that with this step";
        }
        if (clicks > TUNE_CLICKS_MAX) {
            clicks = TUNE_CLICKS_MAX;
        } else if (clicks < -TUNE_CLICKS_MAX) {
            clicks = -TUNE_CLICKS_MAX;
        }
        if ((err = dial_settle(clicks))) {
            return err;
        }
    }
    display_get(&d);
    print_display(o, "now ", &d);
    return "did not reach the frequency";
}
