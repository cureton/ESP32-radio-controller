#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "link.h"
#include "out.h"

/*
 * Things the controller does to the radio. Each returns NULL on success or
 * an error message; progress and display changes go to `o`. Only one may
 * run at a time: callers hold control_lock().
 */

bool control_lock(uint32_t wait_ms);
void control_unlock(void);

const char *ctl_press(const struct out *o, const char *key, int ms);
const char *ctl_frame(const struct out *o, const struct key_state *ks, int ms);
const char *ctl_dial(const struct out *o, int clicks);
const char *ctl_learn_key(const struct out *o, const char *name, int seconds);
const char *ctl_learn_dial(const struct out *o, bool cw, int seconds);
/* Set (menu) mode: show ITEM's value, or set it to VALUE. */
const char *ctl_menu(const struct out *o, const char *item, const char *value);
/* VFO: dial to the frequency, in Hz. */
const char *ctl_tune(const struct out *o, long hz);
