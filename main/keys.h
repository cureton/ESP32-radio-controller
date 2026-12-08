#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "link.h"

/*
 * Named keys, learnt from the head (or typed in), kept in NVS.
 * A key is the set of keypad-frame bytes that differ from idle while it is
 * held. The DIAL is a sequence of byte-1 values per click, each way.
 */

#define KEY_NAME_MAX  15        /* NVS key length limit */
#define KEY_BYTES_MAX 8
#define DIAL_SEQ_MAX  8

struct key_def {
    char name[KEY_NAME_MAX + 1];
    uint8_t n;
    uint8_t idx[KEY_BYTES_MAX];
    uint8_t val[KEY_BYTES_MAX];
};

struct dial_def {
    uint8_t n_cw, cw[DIAL_SEQ_MAX];
    uint8_t n_ccw, ccw[DIAL_SEQ_MAX];
    uint16_t step_ms;
};

void keys_init(void);
bool keys_valid_name(const char *name);
bool keys_get(const char *name, struct key_def *k);
bool keys_put(const struct key_def *k);
bool keys_del(const char *name);
/* Calls fn for every key; returns the count. */
int keys_each(void (*fn)(const struct key_def *k, void *ctx), void *ctx);
/* What is stored (either way may still be empty); false if nothing. */
bool dial_get(struct dial_def *d);
static inline bool dial_ready(const struct dial_def *d)
{
    return d->n_cw && d->n_ccw;
}
bool dial_put(const struct dial_def *d);
void key_to_state(const struct key_def *k, struct key_state *ks);
