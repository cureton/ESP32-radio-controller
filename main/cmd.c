#include "cmd.h"

#include <stdlib.h>
#include <string.h>

#include "control.h"
#include "display.h"
#include "esp_system.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "keys.h"
#include "link.h"
#include "net.h"
#include "nvs.h"
#include "oled.h"

#define ARGS_MAX 12
#define LOCK_WAIT_MS 200

static const char *HELP[] = {
    "show [raw]            current display",
    "watch on|off          print display changes as they happen",
    "press KEY [ms]        press a learnt key (default 150 ms)",
    "hold KEY [ms]         hold a learnt key (default 800 ms)",
    "dial N                turn the DIAL N clicks (+ cw, - ccw)",
    "frame B=V... [ms=N]   hold raw keypad bytes, e.g. frame 3=0x01",
    "menu ITEM [VALUE]     set mode: show ITEM, or set it to VALUE",
    "tune MHZ              VFO: dial to the frequency, e.g. tune 146.52",
    "keys                  list learnt keys",
    "key NAME B=V...       define a key by hand",
    "key NAME del          forget a key",
    "learn NAME [s]        learn a key: press it on the head",
    "learn dial cw|ccw [s] learn the DIAL: one click on the head",
    "pots VOL SQL          pot bytes used while no head is connected",
    "stats                 link counters, head, Wi-Fi",
    "oled flip             turn the OLED picture upside down (saved)",
    "wifi SSID [PASS]      (USB console) join a network",
    "password PASS         (USB console) TCP password",
    "reboot",
    "quit                  (TCP) close",
};

void cmd_init(void)
{
}

void cmd_password(char *buf, size_t len)
{
    nvs_handle_t h;
    buf[0] = 0;
    if (nvs_open("net", NVS_READONLY, &h) == ESP_OK) {
        nvs_get_str(h, "ctlpass", buf, &len);
        nvs_close(h);
    }
}

static bool parse_byte_val(const char *arg, int *idx, int *val)
{
    char *eq = strchr(arg, '=');
    if (!eq) {
        return false;
    }
    char *end;
    long i = strtol(arg, &end, 0);
    if (end != eq) {
        return false;
    }
    long v = strtol(eq + 1, &end, 0);
    if (*end || v < 0 || v > 0x7f) {
        return false;
    }
    *idx = i;
    *val = v;
    return true;
}

static void list_key(const struct key_def *k, void *ctx)
{
    const struct out *o = ctx;
    char bytes[80] = "";
    for (int i = 0; i < k->n; i++) {
        char b[12];
        snprintf(b, sizeof b, " %u=0x%02x", k->idx[i], k->val[i]);
        strlcat(bytes, b, sizeof bytes);
    }
    outf(o, "%-15s%s", k->name, bytes);
}

static void show(const struct out *o, bool raw)
{
    struct display d;
    char line[360];
    if (!display_get(&d)) {
        outf(o, "no display frames yet");
        return;
    }
    display_format(&d, line, sizeof line);
    outf(o, "%s", line);
    if (raw) {
        char hex[DISPLAY_FRAME_LEN * 3 + 1];
        for (int i = 0; i < DISPLAY_FRAME_LEN; i++) {
            snprintf(hex + i * 3, 4, "%02x ", d.raw[i]);
        }
        outf(o, "raw %s", hex);
    }
}

static void stats(const struct out *o)
{
    struct link_stats st;
    uint8_t fr[KEY_FRAME_LEN];
    link_get_stats(&st);
    outf(o, "head: %s; %lu bytes, %lu frames, %lu short, %lu stray",
         link_head_present() ? "present" : "absent",
         (unsigned long)st.head_bytes, (unsigned long)st.head_frames,
         (unsigned long)st.head_bad, (unsigned long)st.head_stray);
    outf(o, "keys merged into %lu head frames; %lu own frames",
         (unsigned long)st.merged, (unsigned long)st.own_frames);
    outf(o, "body: %lu bytes, %lu display frames, %lu short",
         (unsigned long)st.body_bytes, (unsigned long)st.display_frames,
         (unsigned long)st.display_bad);
    if (link_last_head_frame(fr)) {
        char hex[KEY_FRAME_LEN * 3 + 1];
        for (int i = 0; i < KEY_FRAME_LEN; i++) {
            snprintf(hex + i * 3, 4, "%02x ", fr[i]);
        }
        outf(o, "last head frame %s", hex);
    }
    char ip[20];
    net_ip(ip, sizeof ip);
    outf(o, "wifi: %s", ip[0] ? ip : "not connected");
}

static const char *run(struct session *s, int argc, char **argv)
{
    const struct out *o = &s->o;
    const char *c = argv[0];

    if (!strcmp(c, "help")) {
        for (size_t i = 0; i < sizeof HELP / sizeof *HELP; i++) {
            outf(o, "%s", HELP[i]);
        }
        return NULL;
    }
    if (!strcmp(c, "show")) {
        show(o, argc > 1 && !strcmp(argv[1], "raw"));
        return NULL;
    }
    if (!strcmp(c, "watch")) {
        s->watch = argc < 2 || strcmp(argv[1], "off");
        s->watch_seq = display_seq();
        return NULL;
    }
    if (!strcmp(c, "stats")) {
        stats(o);
        return NULL;
    }
    if (!strcmp(c, "keys")) {
        if (!keys_each(list_key, (void *)o)) {
            outf(o, "no keys learnt");
        }
        struct dial_def d;
        if (dial_get(&d)) {
            outf(o, "DIAL           cw %d values, ccw %d values, step %u ms",
                 d.n_cw, d.n_ccw, d.step_ms);
        }
        return NULL;
    }
    if (!strcmp(c, "key") && argc >= 3) {
        if (!strcmp(argv[2], "del")) {
            return keys_del(argv[1]) ? NULL : "no such key";
        }
        struct key_def k = { 0 };
        if (!keys_valid_name(argv[1])) {
            return "bad key name (A-Z 0-9 _, at most 15, no PTT)";
        }
        strlcpy(k.name, argv[1], sizeof k.name);
        for (int i = 2; i < argc; i++) {
            int idx, val;
            if (!parse_byte_val(argv[i], &idx, &val) || !key_byte_allowed(idx) ||
                k.n == KEY_BYTES_MAX) {
                return "bad byte (B=V, B 1..12 but not 2, V 0..0x7f)";
            }
            k.idx[k.n] = idx;
            k.val[k.n++] = val;
        }
        return keys_put(&k) ? NULL : "could not save";
    }
    if (!strcmp(c, "oled") && argc == 2 && !strcmp(argv[1], "flip")) {
        oled_set_flip(!oled_get_flip());
        return NULL;
    }
    if (!strcmp(c, "pots") && argc == 3) {
        link_set_pots(strtol(argv[1], NULL, 0), strtol(argv[2], NULL, 0));
        return NULL;
    }
    if (!strcmp(c, "wifi") && argc >= 2) {
        if (!s->console) {
            return "only on the USB console";
        }
        return net_set_wifi(argv[1], argc > 2 ? argv[2] : "") ? NULL
               : "could not save";
    }
    if (!strcmp(c, "password") && argc == 2) {
        if (!s->console) {
            return "only on the USB console";
        }
        nvs_handle_t h;
        if (strlen(argv[1]) < 8) {
            return "at least 8 characters";
        }
        if (nvs_open("net", NVS_READWRITE, &h) != ESP_OK) {
            return "could not save";
        }
        bool ok = nvs_set_str(h, "ctlpass", argv[1]) == ESP_OK &&
                  nvs_commit(h) == ESP_OK;
        nvs_close(h);
        return ok ? NULL : "could not save";
    }
    if (!strcmp(c, "reboot")) {
        outf(o, "ok");
        vTaskDelay(pdMS_TO_TICKS(100));
        esp_restart();
    }

    /* Everything below drives the radio: one at a time. */
    const char *err = "unknown command or wrong arguments; try help";
    bool act = !strcmp(c, "press") || !strcmp(c, "hold") || !strcmp(c, "dial") ||
               !strcmp(c, "frame") || !strcmp(c, "menu") || !strcmp(c, "tune") ||
               !strcmp(c, "learn");
    if (!act) {
        return err;
    }
    if (!control_lock(LOCK_WAIT_MS)) {
        return "busy: another session is driving the radio";
    }
    if ((!strcmp(c, "press") || !strcmp(c, "hold")) && argc >= 2) {
        int ms = argc > 2 ? atoi(argv[2]) : c[0] == 'p' ? 150 : 800;
        err = ms < 30 || ms > 10000 ? "ms: 30..10000"
              : ctl_press(o, argv[1], ms);
    } else if (!strcmp(c, "dial") && argc == 2) {
        int n = atoi(argv[1]);
        err = n == 0 || abs(n) > 500 ? "N: -500..500, not 0" : ctl_dial(o, n);
    } else if (!strcmp(c, "frame") && argc >= 2) {
        struct key_state ks = { 0 };
        int ms = 150;
        err = NULL;
        for (int i = 1; i < argc && !err; i++) {
            int idx, val;
            if (!strncmp(argv[i], "ms=", 3)) {
                ms = atoi(argv[i] + 3);
            } else if (parse_byte_val(argv[i], &idx, &val) && key_byte_allowed(idx)) {
                ks.mask |= 1u << idx;
                ks.val[idx] = val;
            } else {
                err = "bad byte (B=V, B 1..12 but not 2, V 0..0x7f)";
            }
        }
        if (!err) {
            err = ms < 30 || ms > 10000 ? "ms: 30..10000" : ctl_frame(o, &ks, ms);
        }
    } else if (!strcmp(c, "menu") && (argc == 2 || argc == 3)) {
        err = ctl_menu(o, argv[1], argc == 3 ? argv[2] : NULL);
    } else if (!strcmp(c, "tune") && argc == 2) {
        double mhz = strtod(argv[1], NULL);
        err = mhz < 100 || mhz > 1000 ? "MHz, e.g. 146.52"
              : ctl_tune(o, (long)(mhz * 1e6 + 0.5));
    } else if (!strcmp(c, "learn") && argc >= 3 && !strcmp(argv[1], "dial")) {
        int secs = argc > 3 ? atoi(argv[3]) : 10;
        err = strcmp(argv[2], "cw") && strcmp(argv[2], "ccw") ? "cw or ccw"
              : ctl_learn_dial(o, !strcmp(argv[2], "cw"), secs > 0 ? secs : 10);
    } else if (!strcmp(c, "learn") && argc >= 2) {
        int secs = argc > 2 ? atoi(argv[2]) : 10;
        err = ctl_learn_key(o, argv[1], secs > 0 ? secs : 10);
    }
    control_unlock();
    return err;
}

bool cmd_exec(struct session *s, char *line)
{
    char *argv[ARGS_MAX];
    int argc = 0;

    for (char *t = strtok(line, " \t\r\n"); t && argc < ARGS_MAX;
         t = strtok(NULL, " \t\r\n")) {
        argv[argc++] = t;
    }
    if (!argc) {
        return true;
    }
    if (!strcmp(argv[0], "quit") || !strcmp(argv[0], "exit")) {
        return s->console;
    }
    if (!s->authed) {
        char pass[65];
        cmd_password(pass, sizeof pass);
        if (!pass[0]) {
            outf(&s->o, "error: no TCP password set; set one on the USB "
                 "console with `password ...`");
            return false;
        }
        if (strcmp(argv[0], "auth") || argc != 2 || strcmp(argv[1], pass)) {
            outf(&s->o, "error: auth PASSWORD first");
            return false;
        }
        s->authed = true;
        outf(&s->o, "ok");
        return true;
    }
    const char *err = run(s, argc, argv);
    if (err) {
        outf(&s->o, "error: %s", err);
    } else {
        outf(&s->o, "ok");
    }
    return true;
}

void cmd_poll(struct session *s)
{
    if (!s->watch || !s->authed) {
        return;
    }
    uint32_t seq = display_seq();
    for (uint32_t i = s->watch_seq + 1; i <= seq; i++) {
        struct display d;
        char line[360];
        if (display_change(i, &d)) {
            display_format(&d, line, sizeof line);
            outf(&s->o, "display %s", line);
        }
    }
    s->watch_seq = seq;
}
