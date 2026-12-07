#pragma once

#include <stdint.h>

struct usb_cdc_stats {
    uint32_t out_bytes[2];      /* host -> device, per port */
    uint32_t in_bytes[2];       /* device -> host */
    uint32_t in_lost[2];        /* write refused although the EP looked free */
};

extern volatile struct usb_cdc_stats usb_cdc_stats;

void usb_cdc_setup(void);
void usb_cdc_poll(void);
