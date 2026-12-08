#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "link.h"

/* A decoded display frame: what a person reading the LCD would see. */
struct display {
    char freq[16];      /* 6 characters plus decimal points, e.g. "146.520" */
    char chan[8];       /* "1 23"; spaces where a digit is blank */
    char flags[200];    /* space separated annunciator names */
    char unknown[120];  /* lit bits not yet named in DisplayState.h */
    uint8_t smeter;     /* bars, 0-9 */
    uint8_t backlight;
    bool set_mode;      /* SET annunciator: in the menu */
    bool glyphs_ok;     /* every frequency digit decoded */
    uint32_t ms;        /* when this content first appeared */
    uint8_t raw[DISPLAY_FRAME_LEN];
};

void display_init(void);
void display_feed(const uint8_t *frame);          /* from link.c */

/* Latest frame; false if none yet. */
bool display_get(struct display *d);
/* Changes (freq, chan, flags) are numbered 1, 2, ... */
uint32_t display_seq(void);
uint32_t display_last_change_ms(void);
/* Change number `seq`, if still held (the last 32 are). */
bool display_change(uint32_t seq, struct display *d);
/* One line: "[146.520] ch[  1] BUSY_CHANNEL S3 bl5" */
void display_format(const struct display *d, char *buf, size_t len);
/* freq with spaces and dots removed, upper case: menu text matching */
void display_norm(const char *in, char *out, size_t len);
