#include "link.h"

#include <libopencm3/cm3/cortex.h>
#include <libopencm3/cm3/nvic.h>
#include <libopencm3/stm32/gpio.h>
#include <libopencm3/stm32/rcc.h>
#include <libopencm3/stm32/usart.h>

/*
 * Concurrency: both USART interrupts run at the same priority, so they never
 * preempt each other; everything in struct dir except the host rings is only
 * touched from them. The host rings are single producer / single consumer:
 *   to_host: producer = source RX interrupt, consumer = main loop
 *   inject:  producer = main loop (USB OUT), consumer = the interrupts
 * Indices are free-running uint16_t; sizes are powers of two.
 */

#define TO_HOST_LEN 1024
#define INJECT_LEN  512
#define TX_LEN      256

struct ring_host { volatile uint16_t head, tail; uint8_t buf[TO_HOST_LEN]; };
struct ring_inj  { volatile uint16_t head, tail; uint8_t buf[INJECT_LEN]; };
struct ring_tx   { volatile uint16_t head, tail; uint8_t buf[TX_LEN]; };

struct uart {
    uint32_t base;
    int rx_port;                /* direction this UART's RX feeds */
    int tx_port;                /* direction this UART's TX sends */
};

struct dir {
    struct uart *dst;
    volatile uint8_t requested; /* written by USB, applied at a frame start */
    uint8_t mode;
    bool replacing;             /* MONITOR: dropping the current original */
    volatile bool host_open;
    volatile uint32_t last_rx_ms;
    volatile uint32_t open_ms;  /* when DTR rose */
    struct ring_host to_host;
    struct ring_inj inject;
    struct ring_tx tx;          /* to the destination UART */
};

volatile struct link_stats link_stats[PORT_COUNT];
volatile uint32_t link_ms;

static struct uart head_uart = { USART2, PORT_HEAD_TO_BODY, PORT_BODY_TO_HEAD };
static struct uart body_uart = { USART1, PORT_BODY_TO_HEAD, PORT_HEAD_TO_BODY };
static struct dir dirs[PORT_COUNT] = {
    [PORT_HEAD_TO_BODY] = { .dst = &body_uart },
    [PORT_BODY_TO_HEAD] = { .dst = &head_uart },
};

/* ------------------------------------------------------------ helpers */

static void tx_put(int port, uint8_t b)
{
    struct dir *d = &dirs[port];
    if ((uint16_t)(d->tx.head - d->tx.tail) >= TX_LEN) {
        link_stats[port].tx_dropped++;
        return;
    }
    d->tx.buf[d->tx.head & (TX_LEN - 1)] = b;
    d->tx.head++;
    usart_enable_tx_interrupt(d->dst->base);
}

static bool inject_empty(struct dir *d)
{
    return d->inject.head == d->inject.tail;
}

static uint8_t inject_peek(struct dir *d)
{
    return d->inject.buf[d->inject.tail & (INJECT_LEN - 1)];
}

/*
 * MONITOR: if the host has a frame queued, move it (its start byte and the
 * bytes up to the next start byte) into the send buffer. Bytes before a
 * start byte are junk and are dropped.
 */
static bool take_injected_frame(int port)
{
    struct dir *d = &dirs[port];

    while (!inject_empty(d) && !(inject_peek(d) & 0x80)) {
        d->inject.tail++;
        link_stats[port].inject_junk++;
    }
    if (inject_empty(d)) {
        return false;
    }
    do {
        tx_put(port, inject_peek(d));
        d->inject.tail++;
        link_stats[port].injected++;
    } while (!inject_empty(d) && !(inject_peek(d) & 0x80));
    return true;
}

/* Apply a requested mode change (interrupt context or interrupts off). */
static void apply_mode(int port)
{
    struct dir *d = &dirs[port];

    if (d->mode == d->requested) {
        return;
    }
    if (d->mode == LINK_TAKEOVER) {
        /*
         * Leaving takeover: a host frame may be half sent. Queue the rest of
         * it (up to the next frame start) ahead of whatever comes next, so
         * the destination never sees a frame cut short.
         */
        while (!inject_empty(d) && !(inject_peek(d) & 0x80)) {
            tx_put(port, inject_peek(d));
            d->inject.tail++;
            link_stats[port].injected++;
        }
    }
    d->mode = d->requested;
    link_stats[port].mode = d->mode;
    d->replacing = false;
    if (d->mode == LINK_PASS) {
        d->inject.tail = d->inject.head;        /* drop host leftovers */
    } else if (d->mode == LINK_TAKEOVER && !inject_empty(d)) {
        usart_enable_tx_interrupt(d->dst->base);
    }
}

/* A byte from the source of direction `port` (interrupt context). */
static void rx_byte(int port, uint8_t b)
{
    struct dir *d = &dirs[port];
    volatile struct link_stats *st = &link_stats[port];

    st->rx_bytes++;
    d->last_rx_ms = link_ms;
    if (b & 0x80) {
        st->rx_frames++;
        apply_mode(port);
        d->replacing = d->mode == LINK_MONITOR && take_injected_frame(port);
        if (d->replacing) {
            st->replaced++;
        }
    }

    /*
     * Nothing to the host for LINK_OPEN_QUIET_MS after the port opens: a
     * tty starts in cooked mode with echo on, and would echo our bytes back
     * as host writes until the program sets it raw.
     */
    if (d->host_open && (uint32_t)(link_ms - d->open_ms) >= LINK_OPEN_QUIET_MS) {
        struct ring_host *r = &d->to_host;
        if ((uint16_t)(r->head - r->tail) < TO_HOST_LEN) {
            r->buf[r->head & (TO_HOST_LEN - 1)] = b;
            r->head++;
            st->to_host++;
        } else {
            st->to_host_dropped++;
        }
    }

    if (d->mode == LINK_PASS || (d->mode == LINK_MONITOR && !d->replacing)) {
        tx_put(port, b);
        st->forwarded++;
    }
}

/* Next byte for the UART sending direction `port`, or -1. */
static int tx_next(int port)
{
    struct dir *d = &dirs[port];

    if (d->tx.head != d->tx.tail) {
        uint8_t b = d->tx.buf[d->tx.tail & (TX_LEN - 1)];
        d->tx.tail++;
        return b;
    }
    if (d->mode == LINK_TAKEOVER && !inject_empty(d)) {
        uint8_t b = inject_peek(d);
        d->inject.tail++;
        link_stats[port].injected++;
        return b;
    }
    return -1;
}

static void uart_isr(struct uart *u)
{
    uint32_t sr = USART_SR(u->base);

    if (sr & (USART_SR_RXNE | USART_SR_ORE | USART_SR_FE | USART_SR_NE)) {
        uint8_t b = (uint8_t)USART_DR(u->base);    /* SR then DR clears errors */
        if (sr & (USART_SR_ORE | USART_SR_FE | USART_SR_NE)) {
            link_stats[u->rx_port].rx_errors++;
        }
        if (sr & USART_SR_RXNE) {
            rx_byte(u->rx_port, b);
        }
    }
    if ((USART_CR1(u->base) & USART_CR1_TXEIE) && (sr & USART_SR_TXE)) {
        int b = tx_next(u->tx_port);
        if (b < 0) {
            usart_disable_tx_interrupt(u->base);
        } else {
            USART_DR(u->base) = (uint8_t)b;
        }
    }
}

void usart2_isr(void) { uart_isr(&head_uart); }
void usart1_isr(void) { uart_isr(&body_uart); }

/* -------------------------------------------------------------- setup */

static void uart_init(uint32_t base)
{
    usart_set_baudrate(base, LINK_BAUD);
    usart_set_databits(base, 8);
    usart_set_stopbits(base, USART_STOPBITS_1);
    usart_set_parity(base, USART_PARITY_NONE);
    usart_set_flow_control(base, USART_FLOWCONTROL_NONE);
    usart_set_mode(base, USART_MODE_TX_RX);
    usart_enable_rx_interrupt(base);
    usart_enable(base);
}

void link_setup(void)
{
    rcc_periph_clock_enable(RCC_GPIOA);
    rcc_periph_clock_enable(RCC_GPIOB);
    rcc_periph_clock_enable(RCC_USART1);
    rcc_periph_clock_enable(RCC_USART2);

    /* Head: USART2 PA2 TX, PA3 RX. Body: USART1 PB6 TX, PB7 RX. AF7. */
    gpio_mode_setup(GPIOA, GPIO_MODE_AF, GPIO_PUPD_NONE, GPIO2);
    gpio_mode_setup(GPIOA, GPIO_MODE_AF, GPIO_PUPD_PULLUP, GPIO3);
    gpio_set_af(GPIOA, GPIO_AF7, GPIO2 | GPIO3);
    gpio_mode_setup(GPIOB, GPIO_MODE_AF, GPIO_PUPD_NONE, GPIO6);
    gpio_mode_setup(GPIOB, GPIO_MODE_AF, GPIO_PUPD_PULLUP, GPIO7);
    gpio_set_af(GPIOB, GPIO_AF7, GPIO6 | GPIO7);

    uart_init(USART2);
    uart_init(USART1);

    /* Same priority: the two interrupts must not preempt each other. */
    nvic_set_priority(NVIC_USART1_IRQ, 0x40);
    nvic_set_priority(NVIC_USART2_IRQ, 0x40);
    nvic_enable_irq(NVIC_USART1_IRQ);
    nvic_enable_irq(NVIC_USART2_IRQ);
}

/* ---------------------------------------------------------- host side */

void link_set_lines(int port, bool dtr, bool rts)
{
    struct dir *d = &dirs[port];
    uint8_t mode = !dtr ? LINK_PASS : rts ? LINK_MONITOR : LINK_TAKEOVER;

    if (dtr && !d->host_open) {
        d->to_host.tail = d->to_host.head;     /* consumer side: discard stale */
        d->open_ms = link_ms;
    }
    d->host_open = dtr;
    d->requested = mode;
    link_stats[port].requested = mode;
}

void link_reset_all(void)
{
    for (int p = 0; p < PORT_COUNT; p++) {
        link_set_lines(p, false, false);
    }
}

bool link_any_host(void)
{
    return dirs[0].host_open || dirs[1].host_open;
}

uint16_t link_host_room(int port)
{
    struct ring_inj *r = &dirs[port].inject;
    return (uint16_t)(INJECT_LEN - (uint16_t)(r->head - r->tail));
}

void link_host_write(int port, const uint8_t *data, uint16_t len)
{
    struct dir *d = &dirs[port];
    struct ring_inj *r = &d->inject;
    uint16_t head = r->head;

    if (!d->host_open) {
        return;
    }
    for (uint16_t i = 0; i < len; i++) {
        r->buf[head & (INJECT_LEN - 1)] = data[i];
        head++;
    }
    r->head = head;     /* publish the whole USB packet at once */

    if (d->mode == LINK_TAKEOVER) {
        /* TXEIE is also cleared by the interrupt: keep the RMW atomic */
        cm_disable_interrupts();
        usart_enable_tx_interrupt(d->dst->base);
        cm_enable_interrupts();
    }
}

uint16_t link_host_read(int port, uint8_t *data, uint16_t max)
{
    struct ring_host *r = &dirs[port].to_host;
    uint16_t n = 0;

    while (n < max && r->tail != r->head) {
        data[n++] = r->buf[r->tail & (TO_HOST_LEN - 1)];
        r->tail++;
    }
    return n;
}

void link_poll(void)
{
    /* A silent source has no frame starts: change mode once it is idle. */
    for (int p = 0; p < PORT_COUNT; p++) {
        struct dir *d = &dirs[p];
        if (d->mode != d->requested &&
            (uint32_t)(link_ms - d->last_rx_ms) >= LINK_IDLE_MS) {
            cm_disable_interrupts();
            if ((uint32_t)(link_ms - d->last_rx_ms) >= LINK_IDLE_MS) {
                apply_mode(p);
            }
            cm_enable_interrupts();
        }
    }
}
