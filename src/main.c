/*
 * FT-7900 head <-> body interloper: sits in the serial link between the
 * radio's head and body. Bytes pass straight through; two USB serial ports
 * (one per direction) let a host monitor the traffic, replace frames or take
 * a direction over. See link.h.
 */

#include <libopencm3/cm3/nvic.h>
#include <libopencm3/cm3/systick.h>
#include <libopencm3/stm32/gpio.h>
#include <libopencm3/stm32/rcc.h>

#include "link.h"
#include "usb_cdc.h"

static void clock_setup(void)
{
    rcc_clock_setup_pll(&rcc_hse_25mhz_3v3[RCC_CLOCK_3V3_96MHZ]);

    /* 1 ms tick for link_ms */
    systick_set_clocksource(STK_CSR_CLKSOURCE_AHB);
    systick_set_reload(rcc_ahb_frequency / 1000 - 1);
    systick_interrupt_enable();
    systick_counter_enable();
}

void sys_tick_handler(void)
{
    link_ms++;
}

static void gpio_setup(void)
{
    rcc_periph_clock_enable(RCC_GPIOA);
    rcc_periph_clock_enable(RCC_GPIOC);

    /* USB: PA11 DM, PA12 DP */
    gpio_mode_setup(GPIOA, GPIO_MODE_AF, GPIO_PUPD_NONE, GPIO11 | GPIO12);
    gpio_set_af(GPIOA, GPIO_AF10, GPIO11 | GPIO12);

    /* Fake VBUS: PA9 high so the OTG core sees VBUS */
    gpio_mode_setup(GPIOA, GPIO_MODE_OUTPUT, GPIO_PUPD_NONE, GPIO9);
    gpio_set(GPIOA, GPIO9);

    /* LED (PC13, active low): on while the host has a port open */
    gpio_mode_setup(GPIOC, GPIO_MODE_OUTPUT, GPIO_PUPD_NONE, GPIO13);
    gpio_set(GPIOC, GPIO13);
}

int main(void)
{
    clock_setup();
    gpio_setup();
    link_setup();       /* pass-through works from here, USB or not */
    usb_cdc_setup();

    while (1) {
        usb_cdc_poll();
        link_poll();
        if (link_any_host()) {
            gpio_clear(GPIOC, GPIO13);
        } else {
            gpio_set(GPIOC, GPIO13);
        }
    }
}
