#include "keys.h"

#include <ctype.h>
#include <string.h>

#include "esp_log.h"
#include "nvs.h"

#define NS_KEYS "keys"
#define NS_DIAL "dial"

static const char *TAG = "keys";

void keys_init(void)
{
    int n = keys_each(NULL, NULL);
    struct dial_def d;
    ESP_LOGI(TAG, "%d key(s) learnt, dial %s", n,
             dial_get(&d) && dial_ready(&d) ? "learnt" : "not learnt");
}

bool keys_valid_name(const char *name)
{
    size_t n = strlen(name);
    if (n == 0 || n > KEY_NAME_MAX || strstr(name, "PTT")) {
        return false;
    }
    for (; *name; name++) {
        if (!isupper((unsigned char)*name) && !isdigit((unsigned char)*name) &&
            *name != '_') {
            return false;
        }
    }
    return true;
}

static bool open_ns(const char *ns, nvs_open_mode_t mode, nvs_handle_t *h)
{
    return nvs_open(ns, mode, h) == ESP_OK;
}

static bool valid(const struct key_def *k)
{
    if (k->n == 0 || k->n > KEY_BYTES_MAX) {
        return false;
    }
    for (int i = 0; i < k->n; i++) {
        if (!key_byte_allowed(k->idx[i]) || k->val[i] > 0x7f) {
            return false;
        }
    }
    return true;
}

bool keys_get(const char *name, struct key_def *k)
{
    nvs_handle_t h;
    if (!keys_valid_name(name) || !open_ns(NS_KEYS, NVS_READONLY, &h)) {
        return false;
    }
    size_t len = sizeof *k;
    bool ok = nvs_get_blob(h, name, k, &len) == ESP_OK && len == sizeof *k &&
              valid(k);
    nvs_close(h);
    if (ok) {
        strlcpy(k->name, name, sizeof k->name);
    }
    return ok;
}

bool keys_put(const struct key_def *k)
{
    nvs_handle_t h;
    if (!keys_valid_name(k->name) || !valid(k) ||
        !open_ns(NS_KEYS, NVS_READWRITE, &h)) {
        return false;
    }
    bool ok = nvs_set_blob(h, k->name, k, sizeof *k) == ESP_OK &&
              nvs_commit(h) == ESP_OK;
    nvs_close(h);
    return ok;
}

bool keys_del(const char *name)
{
    nvs_handle_t h;
    if (!open_ns(NS_KEYS, NVS_READWRITE, &h)) {
        return false;
    }
    bool ok = nvs_erase_key(h, name) == ESP_OK && nvs_commit(h) == ESP_OK;
    nvs_close(h);
    return ok;
}

int keys_each(void (*fn)(const struct key_def *k, void *ctx), void *ctx)
{
    nvs_iterator_t it = NULL;
    int n = 0;
    esp_err_t e = nvs_entry_find(NVS_DEFAULT_PART_NAME, NS_KEYS, NVS_TYPE_BLOB, &it);
    while (e == ESP_OK) {
        nvs_entry_info_t info;
        nvs_entry_info(it, &info);
        struct key_def k;
        if (keys_get(info.key, &k)) {
            n++;
            if (fn) {
                fn(&k, ctx);
            }
        }
        e = nvs_entry_next(&it);
    }
    nvs_release_iterator(it);
    return n;
}

bool dial_get(struct dial_def *d)
{
    nvs_handle_t h;
    if (!open_ns(NS_DIAL, NVS_READONLY, &h)) {
        return false;
    }
    size_t len = sizeof *d;
    bool ok = nvs_get_blob(h, "def", d, &len) == ESP_OK && len == sizeof *d &&
              d->n_cw <= DIAL_SEQ_MAX && d->n_ccw <= DIAL_SEQ_MAX;
    nvs_close(h);
    return ok;
}

bool dial_put(const struct dial_def *d)
{
    nvs_handle_t h;
    if (!open_ns(NS_DIAL, NVS_READWRITE, &h)) {
        return false;
    }
    bool ok = nvs_set_blob(h, "def", d, sizeof *d) == ESP_OK &&
              nvs_commit(h) == ESP_OK;
    nvs_close(h);
    return ok;
}

void key_to_state(const struct key_def *k, struct key_state *ks)
{
    memset(ks, 0, sizeof *ks);
    for (int i = 0; i < k->n; i++) {
        ks->mask |= 1u << k->idx[i];
        ks->val[k->idx[i]] = k->val[i];
    }
}
