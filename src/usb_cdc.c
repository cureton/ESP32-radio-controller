#include <stddef.h>
#include <libopencm3/stm32/rcc.h>
#include <libopencm3/usb/usbd.h>
#include <libopencm3/usb/usbstd.h>
#include <libopencm3/usb/cdc.h>

#include "link.h"
#include "usb_cdc.h"
#include "usb_descriptors.h"
#include "usb_in_ep.h"

#define PKT 64
#define IN_MAX (PKT - 1)    /* always a short packet: no zero-length packets */

static usbd_device *usbdev;
static uint8_t usbd_control_buffer[256];   /* holds the whole config descriptor */

static const uint8_t ep_out[PORT_COUNT] = { EP_CDC0_OUT, EP_CDC1_OUT };
static const uint8_t ep_in[PORT_COUNT] = { EP_CDC0_IN, EP_CDC1_IN };
static bool out_naked[PORT_COUNT];
static bool configured;

volatile struct usb_cdc_stats usb_cdc_stats;

static int iface_port(uint16_t iface)
{
    return iface >= IFACE_CDC1_COMM ? PORT_BODY_TO_HEAD : PORT_HEAD_TO_BODY;
}

static enum usbd_request_return_codes
cdc_control_request(usbd_device *dev, struct usb_setup_data *req, uint8_t **buf,
                    uint16_t *len, usbd_control_complete_callback *complete)
{
    (void)dev;
    (void)complete;

    switch (req->bRequest) {
    case USB_CDC_REQ_SET_CONTROL_LINE_STATE:
        /* bit 0 DTR (port open), bit 1 RTS (dropped = takeover) */
        link_set_lines(iface_port(req->wIndex), req->wValue & 1,
                       req->wValue & 2);
        return USBD_REQ_HANDLED;

    case USB_CDC_REQ_SET_LINE_CODING:
        /* Accepted and ignored: the link always runs at LINK_BAUD 8N1. */
        return *len == 7 ? USBD_REQ_HANDLED : USBD_REQ_NOTSUPP;

    case USB_CDC_REQ_GET_LINE_CODING:
        if (*len < 7) {
            return USBD_REQ_NOTSUPP;
        }
        (*buf)[0] = LINK_BAUD & 0xff;
        (*buf)[1] = (LINK_BAUD >> 8) & 0xff;
        (*buf)[2] = (LINK_BAUD >> 16) & 0xff;
        (*buf)[3] = 0;
        (*buf)[4] = 0;      /* 1 stop bit */
        (*buf)[5] = 0;      /* no parity */
        (*buf)[6] = 8;
        *len = 7;
        return USBD_REQ_HANDLED;

    default:
        return USBD_REQ_NEXT_CALLBACK;
    }
}

/*
 * Always read the packet: libopencm3 discards an unread one. Instead NAK
 * the endpoint while the buffer can't take another full packet; the main
 * loop clears the NAK when there is room again.
 */
static void data_rx(usbd_device *dev, int port)
{
    uint8_t buf[PKT];
    uint16_t len = usbd_ep_read_packet(dev, ep_out[port], buf, sizeof(buf));

    link_host_write(port, buf, len);
    usb_cdc_stats.out_bytes[port] += len;
    if (link_host_room(port) < PKT) {
        usbd_ep_nak_set(dev, ep_out[port], 1);
        out_naked[port] = true;
    }
}

static void cdc0_rx(usbd_device *dev, uint8_t ep) { (void)ep; data_rx(dev, 0); }
static void cdc1_rx(usbd_device *dev, uint8_t ep) { (void)ep; data_rx(dev, 1); }

static void usb_set_config(usbd_device *dev, uint16_t wValue)
{
    (void)wValue;

    usbd_ep_setup(dev, EP_CDC0_OUT, USB_ENDPOINT_ATTR_BULK, PKT, cdc0_rx);
    usbd_ep_setup(dev, EP_CDC0_IN, USB_ENDPOINT_ATTR_BULK, PKT, NULL);
    usbd_ep_setup(dev, EP_CDC0_NOTIFY, USB_ENDPOINT_ATTR_INTERRUPT, 16, NULL);
    usbd_ep_setup(dev, EP_CDC1_OUT, USB_ENDPOINT_ATTR_BULK, PKT, cdc1_rx);
    usbd_ep_setup(dev, EP_CDC1_IN, USB_ENDPOINT_ATTR_BULK, PKT, NULL);
    usbd_ep_setup(dev, EP_CDC1_NOTIFY, USB_ENDPOINT_ATTR_INTERRUPT, 16, NULL);

    usbd_register_control_callback(dev,
        USB_REQ_TYPE_CLASS | USB_REQ_TYPE_INTERFACE,
        USB_REQ_TYPE_TYPE | USB_REQ_TYPE_RECIPIENT,
        cdc_control_request);

    out_naked[0] = out_naked[1] = false;
    configured = true;
    link_reset_all();
}

static void usb_reset(void)
{
    configured = false;
    link_reset_all();
}

void usb_cdc_setup(void)
{
    rcc_periph_clock_enable(RCC_OTGFS);
    rcc_periph_reset_pulse(RST_OTGFS);

    usb_set_unique_serial();
    usbdev = usbd_init(&otgfs_usb_driver, &dev_descriptor, &config_descriptor,
                       usb_strings, USB_STRING_COUNT,
                       usbd_control_buffer, sizeof(usbd_control_buffer));
    usbd_register_set_config_callback(usbdev, usb_set_config);
    usbd_register_reset_callback(usbdev, usb_reset);
    usbd_register_suspend_callback(usbdev, usb_reset);
}

void usb_cdc_poll(void)
{
    usbd_poll(usbdev);
    if (!configured) {
        return;
    }

    for (int p = 0; p < PORT_COUNT; p++) {
        if (out_naked[p] && link_host_room(p) >= PKT) {
            out_naked[p] = false;
            usbd_ep_nak_set(usbdev, ep_out[p], 0);
        }
        if (usb_in_ep_free(ep_in[p])) {
            uint8_t buf[IN_MAX];
            uint16_t n = link_host_read(p, buf, sizeof(buf));
            if (n) {
                if (usbd_ep_write_packet(usbdev, ep_in[p], buf, n) == n) {
                    usb_cdc_stats.in_bytes[p] += n;
                } else {
                    usb_cdc_stats.in_lost[p] += n;
                }
            }
        }
    }
}
