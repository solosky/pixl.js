#include "fake_sleep.h"
#include "boards.h"
#include "bsp.h"
#include "nrf.h"
#include "nrf_delay.h"
#include "nrf_gpio.h"
#include "nrf_nvic.h"
#include "nrf_soc.h"

/*
 * Fake sleep: replaces System OFF on boards whose power circuit cuts the
 * supply when the load becomes too low.
 *
 * On entry the rest of the firmware is silenced (all application interrupts
 * disabled and app_timer stopped), so nothing else runs while the display and
 * the SPI flash are powered down. Only these wake sources stay armed:
 *   - the 3 buttons (GPIO SENSE -> GPIOTE PORT event)
 *   - the NFC field (NFCT FIELDDETECTED event)
 *   - levels 2/3 only: a 1 s safety tick (RTC2) that re-checks buttons and NFC
 * Their interrupts stay disabled in the NVIC; with SEVONPEND set, a pending
 * interrupt just wakes sd_app_evt_wait() without running any handler.
 *
 * When a button or NFC field is detected the chip is reset, which is exactly
 * what a normal wake-up from System OFF does.
 */

#define LAST_IRQN FPU_IRQn
#define RTC2_PRESCALER 4095 /* 32768 / 4096 = 8 Hz */
#define RTC2_TICKS_1S 8

static const uint32_t m_buttons[] = BUTTONS_LIST;

static int is_button_pin(uint32_t pin) {
    for (uint32_t i = 0; i < sizeof(m_buttons) / sizeof(m_buttons[0]); i++) {
        if (m_buttons[i] == pin) {
            return 1;
        }
    }
    return 0;
}

static int any_button_pressed(void) {
    for (uint32_t i = 0; i < sizeof(m_buttons) / sizeof(m_buttons[0]); i++) {
        if (nrf_gpio_pin_read(m_buttons[i]) == BUTTONS_ACTIVE_STATE) {
            return 1;
        }
    }
    return 0;
}

static void clear_fpu_exceptions(void) {
#if (__FPU_USED == 1)
    __set_FPSCR(__get_FPSCR() & ~(0x0000009F));
    (void)__get_FPSCR();
#endif
}

static void clear_all_pending(void) {
    for (int i = 0; i <= (int)LAST_IRQN; i++) {
        sd_nvic_ClearPendingIRQ((IRQn_Type)i); /* fails for SoftDevice-reserved IRQs: ignored */
    }
}

void fake_sleep_run(uint8_t level) {
    bsp_board_leds_off();

    /* Wait until the button that may have triggered sleep is released */
    while (any_button_pressed()) {
        nrf_delay_ms(10);
    }
    nrf_delay_ms(30);

    /* 1) Silence the firmware: no application interrupt handler runs anymore */
    for (int i = 0; i <= (int)LAST_IRQN; i++) {
        sd_nvic_DisableIRQ((IRQn_Type)i); /* fails for SoftDevice-reserved IRQs: ignored */
    }
    NRF_RTC1->TASKS_STOP = 1; /* app_timer */

    /* RAM: cache_save() enables retention for RAM1 (meant for System OFF).
     * In fake sleep the chip stays on: disable retention and make sure the
     * sections stay powered. */
    sd_power_ram_power_clr(1, (POWER_RAM_POWER_S0RETENTION_On << POWER_RAM_POWER_S0RETENTION_Pos) |
                                  (POWER_RAM_POWER_S1RETENTION_On << POWER_RAM_POWER_S1RETENTION_Pos));
    sd_power_ram_power_set(1, (POWER_RAM_POWER_S0POWER_On << POWER_RAM_POWER_S0POWER_Pos) |
                                  (POWER_RAM_POWER_S1POWER_On << POWER_RAM_POWER_S1POWER_Pos));

    /* Disabled + pending interrupt = wakes sd_app_evt_wait() */
    SCB->SCR |= SCB_SCR_SEVONPEND_Msk;

    /* 2) Buttons: only the 3 buttons keep SENSE enabled (any other pin could
     *    hold the DETECT signal high and hide a button press) */
    for (uint32_t pin = 0; pin < 32; pin++) {
        if (!is_button_pin(pin)) {
            nrf_gpio_cfg_sense_set(pin, NRF_GPIO_PIN_NOSENSE);
        }
    }
    for (uint32_t i = 0; i < sizeof(m_buttons) / sizeof(m_buttons[0]); i++) {
        nrf_gpio_cfg_sense_set(m_buttons[i], NRF_GPIO_PIN_SENSE_LOW);
    }
    NRF_GPIOTE->INTENCLR = 0xFFFFFFFF;
    NRF_GPIOTE->EVENTS_PORT = 0;
    NRF_GPIOTE->INTENSET = GPIOTE_INTENSET_PORT_Msk;

    /* 3) NFC: field detection (sense) mode */
    NRF_NFCT->INTENCLR = 0xFFFFFFFF;
    NRF_NFCT->TASKS_DISABLE = 1;
    nrf_delay_us(100);
    NRF_NFCT->EVENTS_FIELDDETECTED = 0;
    NRF_NFCT->INTENSET = NFCT_INTENSET_FIELDDETECTED_Msk;
    NRF_NFCT->TASKS_SENSE = 1;

    /* 4) 1 s safety tick (RTC2, unused elsewhere in this firmware).
     *    Level 1: NO tick. On some boards the regulator cannot handle the
     *    current step when the CPU wakes up from low-power idle (it may lock up).
     *    Without the tick the CPU only wakes on button/NFC, so even if that
     *    happens the resulting reset is just the expected wake-up. */
    NRF_RTC2->TASKS_STOP = 1;
    if (level >= 2) {
        NRF_RTC2->TASKS_CLEAR = 1;
        NRF_RTC2->PRESCALER = RTC2_PRESCALER;
        NRF_RTC2->CC[0] = RTC2_TICKS_1S;
        NRF_RTC2->EVENTS_COMPARE[0] = 0;
        NRF_RTC2->EVTENSET = RTC_EVTENSET_COMPARE0_Msk;
        NRF_RTC2->INTENSET = RTC_INTENSET_COMPARE0_Msk;
        NRF_RTC2->TASKS_START = 1;

        sd_clock_hfclk_request(); /* HFXO on: ~0.3 mA continuous load */
    }

    for (;;) {
        /* Clear events BEFORE checking, so a press that happens between the
         * check and the wait is not missed */
        NRF_GPIOTE->EVENTS_PORT = 0;
        if (NRF_RTC2->EVENTS_COMPARE[0]) {
            NRF_RTC2->EVENTS_COMPARE[0] = 0;
            NRF_RTC2->TASKS_CLEAR = 1;
        }
        (void)NRF_GPIOTE->EVENTS_PORT;
        (void)NRF_RTC2->EVENTS_COMPARE[0];
        clear_fpu_exceptions();
        clear_all_pending();

        if (any_button_pressed()) {
            nrf_delay_ms(30); /* debounce */
            if (any_button_pressed()) {
                break;
            }
        }
        if (NRF_NFCT->EVENTS_FIELDDETECTED) {
            break;
        }

        if (level >= 3) {
            nrf_delay_ms(10); /* CPU always busy */
        } else {
            sd_app_evt_wait();
        }
    }

    sd_nvic_SystemReset();
    for (;;) {
    }
}
