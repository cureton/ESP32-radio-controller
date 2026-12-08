#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "out.h"

/* One command session: the USB console or a TCP client. */
struct session {
    struct out o;
    bool console;       /* console only: wifi, password */
    bool authed;        /* TCP: after `auth` */
    bool watch;
    uint32_t watch_seq;
};

void cmd_init(void);
/* Run one line. Ends with "ok" or "error: ..."; false: close the session. */
bool cmd_exec(struct session *s, char *line);
/* Call every few tens of ms: prints display changes when watching. */
void cmd_poll(struct session *s);
/* TCP password from NVS; "" if none set. */
void cmd_password(char *buf, size_t len);
