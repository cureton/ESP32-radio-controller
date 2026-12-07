#pragma once

#include <stdbool.h>
#include <stdint.h>

/*
 * Two directions, one USB serial port each:
 *   port 0: head -> body   (head TX on USART2 RX PA3, body RX on USART1 TX PB6)
 *   port 1: body -> head   (body TX on USART1 RX PB7, head RX on USART2 TX PA2)
 *
 * Mode of a direction, from its port's control lines:
 *   port closed (DTR low)          PASS:     bytes go straight through
 *   open, RTS high (the default)   MONITOR:  still passes through, copied to
 *                                            the host; each frame the host
 *                                            writes replaces the next
 *                                            original frame whole
 *   open, RTS dropped              TAKEOVER: copied to the host, not
 *                                            forwarded; host bytes go out
 * A frame starts with a byte that has bit 7 set (true both ways on the
 * FT-7900 link). Mode changes take effect at the next frame from the source,
 * or at once if the source has been idle for LINK_IDLE_MS.
 */

enum { PORT_HEAD_TO_BODY = 0, PORT_BODY_TO_HEAD = 1, PORT_COUNT = 2 };

enum link_mode { LINK_PASS = 0, LINK_MONITOR = 1, LINK_TAKEOVER = 2 };

#define LINK_BAUD 19200
#define LINK_IDLE_MS 50
#define LINK_OPEN_QUIET_MS 50     /* see rx_byte() */

struct link_stats {
    uint32_t rx_bytes;          /* from the source UART */
    uint32_t rx_frames;         /* frame starts seen */
    uint32_t rx_errors;         /* overrun / framing / noise */
    uint32_t forwarded;         /* original bytes sent on */
    uint32_t to_host;           /* bytes copied to the host */
    uint32_t to_host_dropped;   /* host not reading fast enough */
    uint32_t replaced;          /* original frames replaced (MONITOR) */
    uint32_t injected;          /* host bytes sent on */
    uint32_t inject_junk;       /* MONITOR host bytes not starting a frame */
    uint32_t tx_dropped;        /* send buffer full */
    uint8_t mode;               /* active enum link_mode */
    uint8_t requested;
};

extern volatile struct link_stats link_stats[PORT_COUNT];

extern volatile uint32_t link_ms;   /* 1 ms tick, kept by main.c */

void link_setup(void);
void link_poll(void);           /* main loop */
void link_set_lines(int port, bool dtr, bool rts);
void link_reset_all(void);      /* USB reset / suspend: back to PASS */
bool link_any_host(void);

/* Main loop side (USB). */
uint16_t link_host_room(int port);
void link_host_write(int port, const uint8_t *data, uint16_t len);
uint16_t link_host_read(int port, uint8_t *data, uint16_t max);
