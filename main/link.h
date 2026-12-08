#pragma once

#include <stdbool.h>
#include <stdint.h>

/*
 * The controller sits in the cable between the FT-7900 head and body:
 *
 *   head TX -> RC_HEAD_RX   [frame by frame, keys merged in]  RC_BODY_TX -> body RX
 *   head RX <- RC_HEAD_TX   [byte by byte, untouched]         RC_BODY_RX <- body TX
 *
 * Body -> head (display frames, 42 bytes) is always passed straight through
 * and decoded on the side (display.c).
 *
 * Head -> body (keypad frames, 13 bytes, start byte 0x80, ~100/s) is passed
 * a whole frame at a time. While the controller presses something, each head
 * frame is sent with the controller's bytes merged in; everything else in
 * the frame (PTT, the VOL/SQL pots) stays the head's. If the head goes quiet
 * for LINK_HEAD_LOST_MS (unplugged, or no head fitted) the controller sends
 * its own frames every LINK_FRAME_MS so the body still sees a head.
 *
 * The controller never sets byte 2 (PTT); in its own frames PTT is released.
 */

#define LINK_BAUD          19200
#define KEY_FRAME_LEN      13
#define DISPLAY_FRAME_LEN  42
#define KEY_SYNC           0x80
#define KEY_BYTE_DIAL      1
#define KEY_BYTE_PTT       2
#define KEY_BYTE_VOL       6
#define KEY_BYTE_SQL       7
#define PTT_RELEASED       0x7f
#define LINK_FRAME_MS      10
#define LINK_HEAD_LOST_MS  50

/* Keypad frame with nothing pressed, as captured from the head. */
extern const uint8_t link_idle_frame[KEY_FRAME_LEN];

/* Bytes the controller overrides: bit i of mask -> byte i = val[i]. */
struct key_state {
    uint16_t mask;
    uint8_t val[KEY_FRAME_LEN];
};

struct link_stats {
    uint32_t head_bytes, head_frames, head_bad, head_stray;
    uint32_t body_bytes, display_frames, display_bad;
    uint32_t merged;            /* head frames sent with controller bytes */
    uint32_t own_frames;        /* frames sent while the head was quiet */
};

void link_start(void);
void link_set_keys(const struct key_state *ks);   /* NULL: release all */
bool link_head_present(void);
bool link_last_head_frame(uint8_t out[KEY_FRAME_LEN]);
void link_get_stats(struct link_stats *st);
/* Pot values used in the controller's own frames until a head is seen. */
void link_set_pots(uint8_t vol, uint8_t sql);

/* Learning: copies of head frames, while enabled. */
void link_learn_enable(bool on);
bool link_learn_next(uint8_t out[KEY_FRAME_LEN], uint32_t timeout_ms);

static inline bool key_byte_allowed(int i)
{
    return i >= 1 && i < KEY_FRAME_LEN && i != KEY_BYTE_PTT;
}
