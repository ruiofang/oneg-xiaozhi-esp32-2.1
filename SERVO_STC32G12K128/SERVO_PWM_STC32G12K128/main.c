#ifdef __SDCC_mcs251
#include "stc251.h"
#else
#include "STC32G.h"
#endif
#include "servo_protocol.h"
#include "usb_cdc.h"

/* The IRC frequency is selected in STC-ISP when programming the chip. */
#define SYSCLK_HZ          24000000UL
#include "ws2812.h"

#define UART4_BAUD         115200UL
#define UART4_DIVISOR      ((SYSCLK_HZ + 2UL * UART4_BAUD) / (4UL * UART4_BAUD))
#define TIMER4_RELOAD      (65536UL - UART4_DIVISOR)

#define PWM_PRESCALER      (SYSCLK_HZ / 1000000UL - 1UL)
#define PWM_RELOAD         (SERVO_PERIOD_US - 1u)
#define PWM_PRELOAD_PWM1   0x68u
#define PWM_ENABLE_PAIR    0x11u
#define PWM_ENABLE_PINS    0x55u
#define PWM_ARPE           0x80u
#define PWM_UDIS           0x02u
#define PWM_CEN            0x01u
#define PWM_UPDATE         0x01u

#define RUN_FLASH_PERIODS     (100000UL / SERVO_PERIOD_US)
#define RUN_ACTIVITY_PERIODS  (200000UL / SERVO_PERIOD_US)

static ServoSettings settings = {
    {SERVO_NEUTRAL_US, SERVO_NEUTRAL_US, SERVO_NEUTRAL_US, SERVO_NEUTRAL_US},
    0, 0, 0, {RGB_DEFAULTS, RGB_DEFAULTS, RGB_DEFAULTS, RGB_DEFAULTS}, 0, 0, 0, {0, 0, 0, 0}, {0, 0, 0, 0}, 0
};
static volatile unsigned char vib_ticks[SERVO_CHANNEL_COUNT];
static unsigned char rgb_pending;
static unsigned char rgb_animated;
static unsigned char rgb_priming;
static volatile unsigned char rgb_clock;
static unsigned char rgb_epoch[SERVO_CHANNEL_COUNT];
static unsigned short rgb_elapsed[SERVO_CHANNEL_COUNT];

/* The ISRs only write request bytes while request_ready is clear. */
static volatile unsigned char request[SERVO_REQUEST_MAX];
static char response[SERVO_RESPONSE_MAX];
static volatile unsigned char rx_length;
static volatile unsigned char rx_tick;
static volatile unsigned char request_length;
static volatile unsigned char request_ready;
static volatile unsigned char rx_discard;
static volatile unsigned char tx_done;
static volatile unsigned char run_activity_periods;
static unsigned char run_flash_periods;

static unsigned char cdc_request[SERVO_REQUEST_MAX];
static char cdc_response[SERVO_RESPONSE_MAX];
static unsigned char cdc_rx_length;
static unsigned char cdc_rx_offset;
static unsigned char cdc_tx_length;
static unsigned char cdc_tx_offset;
static ServoInputs inputs;
static unsigned char input_tick;

/* PWMB_ENO uses alternate bits for PWM5..PWM8. */
static unsigned char pwm_pins(unsigned char mask)
{
    return (unsigned char)((mask & 1u) | ((mask & 2u) << 1) |
                           ((mask & 4u) << 2) | ((mask & 8u) << 3));
}

/* Direct register writes keep the ISR independent of non-reentrant C helpers. */
#define WRITE_COMPARE(n, us) do { \
    PWMB_CCR##n##H = (unsigned char)((us) >> 8); \
    PWMB_CCR##n##L = (unsigned char)(us); \
} while (0)

static unsigned short pwm_pulse(unsigned char i)
{
    unsigned char bit_mask = (unsigned char)(1u << i);
    if (settings.enable_mask & bit_mask) return settings.pulse_us[i];
    if (settings.release_ticks[i]) return settings.neutral_us[i];
    if (!settings.drive_ticks || !(settings.drive_mask & bit_mask)) return 0;
    return settings.drive_ticks > DRIVE_SETTLE_TICKS ? settings.pulse_us[i] : settings.neutral_us[i];
}

static void pwm_apply_settings(void)
{
    unsigned short pulse;
    unsigned char interrupts = PWMB_IER;
    /* Keep UART4 enabled. Update the four preloads as one transaction. */
    PWMB_IER = 0;
    PWMB_CR1 |= PWM_UDIS;
    pulse = pwm_pulse(0); WRITE_COMPARE(5, pulse);
    pulse = pwm_pulse(1); WRITE_COMPARE(6, pulse);
    pulse = pwm_pulse(2); WRITE_COMPARE(7, pulse);
    pulse = pwm_pulse(3); WRITE_COMPARE(8, pulse);
    PWMB_CR1 &= (unsigned char)~PWM_UDIS;
    PWMB_ENO |= pwm_pins(settings.enable_mask | settings.drive_mask);
    PWMB_IER = interrupts;
}

static void ports_apply(unsigned char previous_rgb)
{
    unsigned char inputs = settings.input_mask;
    unsigned char new_rgb = settings.rgb_mask & ~previous_rgb;

    /* Disconnect the peripheral before changing direction. A pin returning
     * to servo stays low until explicitly enabled by a subsequent set. */
    PWMB_ENO &= (unsigned char)~pwm_pins(settings.rgb_mask | inputs | settings.vib_mask);
    P2 &= 0xF0u;
    P2M1 |= inputs;
    P2M0 = (P2M0 & 0xF0u) | (SERVO_ALL_CHANNELS & ~inputs);
    P2M1 = (P2M1 & 0xF0u) | inputs;
    P2IE |= inputs;
    pwm_apply_settings();

    rgb_pending &= settings.rgb_mask;
    rgb_animated &= settings.rgb_mask;
    rgb_priming &= settings.rgb_mask;
    if (new_rgb) {
        ws2812_latch();
        /* Clear stale pixels first. Never flash a rainbow while the host is
         * still assigning routes and has not sent the saved brightness. */
        rgb_priming |= new_rgb;
        rgb_pending |= new_rgb;
    }
}

/* Keep millisecond remainders across cycles. Elapsed is below 60000 ms,
 * plus at most 191 missed 20-ms ticks, so this fits in a 16-bit word. */
static void rgb_advance(unsigned char now, unsigned char previous)
{
    unsigned char i, mask, ticks;
    unsigned short elapsed, period;
    const RgbSettings *rgb;
    for (i = 0; i < SERVO_CHANNEL_COUNT; ++i) {
        mask = (unsigned char)(1u << i);
        if (!(rgb_animated & mask)) continue;
        rgb = &settings.rgb[i];
        if (rgb->on_ms) {
            ticks = (unsigned char)(now >= rgb_epoch[i] ? (unsigned int)now - rgb_epoch[i]
                                                        : now + 2u * WS_PHASES - rgb_epoch[i]);
            rgb_epoch[i] = now;
            period = rgb->on_ms + rgb->off_ms;
            elapsed = rgb_elapsed[i] + (unsigned short)ticks * DRIVE_PERIOD_MS;
            if (elapsed >= period) elapsed %= period;
            if (rgb->effect == RGB_BLINK) {
                /* A latched strip needs a new frame only at a transition.
                 * Never cancel a retry of an interrupted UART/LED transfer. */
                if ((elapsed < rgb->on_ms) != (rgb_elapsed[i] < rgb->on_ms)) rgb_pending |= mask;
                rgb_elapsed[i] = elapsed;
                continue;
            }
            rgb_elapsed[i] = elapsed;
        }
        if ((previous >> 1) != (now >> 1)) rgb_pending |= mask;
    }
}

static void rgb_poll(void)
{
    static unsigned char next, previous;
    static const RgbSettings dark = {0, 0, 0, 0, RGB_MAX_COUNT, RGB_SOLID, 0, 0};
    const RgbSettings *rgb;
    unsigned char now = rgb_clock;
    unsigned char i, mask, n, phase;

    /* Coalesce stale frames. Service at most one strip per main-loop pass
     * so USB and UART processing gets a turn between any two frames. */
    if (previous != now) {
        rgb_advance(now, previous);
        previous = now;
    }
    if (!rgb_pending) return;
    for (n = 0; n < SERVO_CHANNEL_COUNT; ++n) {
        i = next;
        next = (next + 1u) & 3u;
        mask = (unsigned char)(1u << i);
        if (!(rgb_pending & mask)) continue;
        rgb = (rgb_priming & mask) ? &dark : &settings.rgb[i];
        if (rgb->on_ms) {
            phase = ws_timed_phase(rgb, rgb_elapsed[i]);
        } else {
            phase = (now >> 1) + WS_PHASES - (rgb_epoch[i] >> 1);
            if (phase >= WS_PHASES) phase -= WS_PHASES;
        }
        if (ws2812_apply(i, rgb, phase)) rgb_pending &= (unsigned char)~mask;
        return;
    }
}

static void rgb_idle(void)
{
    /* Yield while a UART request is arriving. An incomplete line must not
     * freeze an animation forever. Keep its bytes until LF, as before. */
    if (request_ready || (rx_length && rx_tick == rgb_clock)) return;
    rgb_poll();
}

static void pwm_init(void)
{
    /* PWM5/P2.0 -> H2, PWM6/P2.1 -> H1, PWM7/P2.2 -> H3, PWM8/P2.3 -> H4. */
    P2 &= 0xF0u;
    P2M1 &= 0xF0u;
    P2M0 |= 0x0Fu;
    PWMB_ENO = 0;
    PWMB_CR1 = PWM_ARPE;
    PWMB_CCER1 = 0;
    PWMB_CCER2 = 0;
    PWMB_PS = 0;
    PWMB_CCMR1 = PWM_PRELOAD_PWM1;
    PWMB_CCMR2 = PWM_PRELOAD_PWM1;
    PWMB_CCMR3 = PWM_PRELOAD_PWM1;
    PWMB_CCMR4 = PWM_PRELOAD_PWM1;
    PWMB_CCER1 = PWM_ENABLE_PAIR;
    PWMB_CCER2 = PWM_ENABLE_PAIR;
    PWMB_PSCRH = (unsigned char)(PWM_PRESCALER >> 8);
    PWMB_PSCRL = (unsigned char)PWM_PRESCALER;
    PWMB_ARRH = (unsigned char)(PWM_RELOAD >> 8);
    PWMB_ARRL = (unsigned char)PWM_RELOAD;
    pwm_apply_settings();
    PWMB_EGR = 0x01u;     /* Load ARR, prescaler and CCR before driving the pins. */
    PWMB_SR1 &= (unsigned char)~PWM_UPDATE;
    PWMB_IER = PWM_UPDATE;
    PWMB_BKR = 0x80u;
    PWMB_ENO = PWM_ENABLE_PINS;
    PWMB_CR1 |= PWM_CEN;
}

#define RELEASE_PREVIOUS(i, n) do { \
    if (settings.release_ticks[i] && --settings.release_ticks[i] == 0u) { \
        WRITE_COMPARE(n, 0u); \
    } \
} while (0)

#ifdef __SDCC_mcs251
void pwmb_isr(void) __interrupt(PWMB_VECTOR)
#else
void pwmb_isr(void) interrupt PWMB_VECTOR
#endif
{
    unsigned char mask;
    unsigned short pulse;

    PWMB_SR1 &= (unsigned char)~PWM_UPDATE;
    /* 50 Hz clock only. Rendering and GPIO transfers stay out of the ISR. */
    if (++rgb_clock == 2u * WS_PHASES) rgb_clock = 0;
    /* Independent hardware deadline even if the host disappears. Bit writes
     * leave the other three outputs and their port latches untouched. */
    if (vib_ticks[0] && !--vib_ticks[0]) P20 = 0;
    if (vib_ticks[1] && !--vib_ticks[1]) P21 = 0;
    if (vib_ticks[2] && !--vib_ticks[2]) P22 = 0;
    if (vib_ticks[3] && !--vib_ticks[3]) P23 = 0;
    RELEASE_PREVIOUS(0, 5);
    RELEASE_PREVIOUS(1, 6);
    RELEASE_PREVIOUS(2, 7);
    RELEASE_PREVIOUS(3, 8);
    /* Enforce the deadline on the STC even if both USB and UART go silent.
     * Neutral is held for six 20 ms frames before PWM is released. */
    if (settings.drive_ticks) {
        --settings.drive_ticks;
        if (settings.drive_ticks == DRIVE_SETTLE_TICKS || settings.drive_ticks == 0u) {
            mask = settings.drive_mask;
            if (mask & 1u) {
                pulse = settings.drive_ticks ? settings.neutral_us[0] : 0u;
                WRITE_COMPARE(5, pulse);
            }
            if (mask & 2u) {
                pulse = settings.drive_ticks ? settings.neutral_us[1] : 0u;
                WRITE_COMPARE(6, pulse);
            }
            if (mask & 4u) {
                pulse = settings.drive_ticks ? settings.neutral_us[2] : 0u;
                WRITE_COMPARE(7, pulse);
            }
            if (mask & 8u) {
                pulse = settings.drive_ticks ? settings.neutral_us[3] : 0u;
                WRITE_COMPARE(8, pulse);
            }
        }
    }
    if (run_activity_periods == 0u) {
        P33 = 0;  /* RUN LED is active low. */
        run_flash_periods = 0u;
        return;
    }
    --run_activity_periods;
    if (run_flash_periods == 0u) {
        P33 = !P33;
        run_flash_periods = RUN_FLASH_PERIODS;
    }
    --run_flash_periods;
}

static void uart4_init(void)
{
    P03 = 1;
    P0M1 = (P0M1 & 0xF3u) | 0x04u;  /* P0.2 high impedance, P0.3 push-pull. */
    P0M0 = (P0M0 & 0xF3u) | 0x08u;
    P0PU &= 0xFBu;  /* Keep the 5 V internal pull-up off on ESP32 TX. */
    P_SW2 &= 0xFBu;
    S4CON = 0x50u;  /* 8-bit UART, receiver enabled, Timer4 baud clock. */
    T4T3M = (T4T3M & 0x1Fu) | 0x20u;  /* Timer4 stopped, timer mode, 1T. */
    T4H = (unsigned char)(TIMER4_RELOAD >> 8);
    T4L = (unsigned char)TIMER4_RELOAD;
    T4T3M |= 0x80u;
    IE2 |= 0x10u;
}

#ifdef __SDCC_mcs251
void uart4_isr(void) __interrupt(UART4_VECTOR)
#else
void uart4_isr(void) interrupt UART4_VECTOR
#endif
{
    unsigned char byte;

    if (S4CON & 0x02u) {
        S4CON &= 0xFDu;
        tx_done = 1;
    }
    if (S4CON & 0x01u) {
        byte = S4BUF;
        S4CON &= 0xFEu;
        rx_tick = rgb_clock;
        if (byte == '\n') {
            if (!request_ready && !rx_discard && rx_length != 0u) {
                request_length = rx_length;
                request_ready = 1;
            }
            rx_length = 0;
            rx_discard = 0;
        } else if (request_ready) {
            rx_discard = 1;
        } else if (!rx_discard && rx_length <= SERVO_REQUEST_MAX) {
            if (rx_length < SERVO_REQUEST_MAX) {
                request[rx_length] = byte;
            }
            /* MAX + 1 marks an oversized line until the next LF. */
            ++rx_length;
        }
    }
}

static void uart4_send_response(unsigned char length)
{
    unsigned char index;

    for (index = 0; index < length; ++index) {
        tx_done = 0;
        S4BUF = (unsigned char)response[index];
        while (!tx_done) {
        }
    }
}

static unsigned char process_request(const volatile unsigned char *line,
                                     unsigned char length, char *reply)
{
    unsigned char response_length;
    ServoUpdate update;
    unsigned char previous_rgb = settings.rgb_mask;
    unsigned char previous_inputs = settings.input_mask;
    unsigned char previous_vib = settings.vib_mask;

    response_length = servo_process_request(&settings, line, length, reply, P2, &update);
    if (update.kind == SERVO_WRITE_PWM || update.kind == SERVO_WRITE_DRIVE) {
        pwm_apply_settings();
        run_activity_periods = RUN_ACTIVITY_PERIODS;
    } else if (update.kind == SERVO_WRITE_VIB) {
        unsigned char interrupts = PWMB_IER;
        PWMB_IER = 0;
        vib_ticks[update.index] = update.ticks;
        switch (update.index) {
            case 0: P20 = update.ticks != 0; break;
            case 1: P21 = update.ticks != 0; break;
            case 2: P22 = update.ticks != 0; break;
            case 3: P23 = update.ticks != 0; break;
        }
        PWMB_IER = interrupts;
    } else if (update.kind == SERVO_WRITE_PORTS) {
        /* A new routing transaction always cancels old pulses. */
        vib_ticks[0] = vib_ticks[1] = vib_ticks[2] = vib_ticks[3] = 0;
        if (previous_vib & 1u) P20 = 0;
        if (previous_vib & 2u) P21 = 0;
        if (previous_vib & 4u) P22 = 0;
        if (previous_vib & 8u) P23 = 0;
        /* ESP can reboot while this board stays powered. Even an identical
         * ports_set must start a fresh baseline for that new receiver. */
        inputs.mask = 0;
        if (previous_rgb != settings.rgb_mask || previous_inputs != settings.input_mask ||
            previous_vib != settings.vib_mask)
            ports_apply(previous_rgb);
        else
            pwm_apply_settings();
    } else if (update.kind == SERVO_WRITE_RGB) {
        unsigned char mask = (unsigned char)(1u << update.index);
        const RgbSettings *rgb = &settings.rgb[update.index];
        rgb_priming &= (unsigned char)~mask;
        rgb_epoch[update.index] = rgb_clock;
        rgb_elapsed[update.index] = 0;
        if (rgb->effect != RGB_SOLID && rgb->brightness) rgb_animated |= mask;
        else rgb_animated &= (unsigned char)~mask;
        rgb_pending |= mask;
    }
    if (rgb_pending && (update.kind == SERVO_WRITE_RGB || update.kind == SERVO_WRITE_PORTS)) rgb_poll();
    return response_length;
}

static void usb_cdc_init(void)
{
    P3M0 &= 0xFCu;
    P3M1 |= 0x03u;
    IRC48MCR = 0x80u;
    while (!(IRC48MCR & 0x01u)) {
    }
#ifdef __SDCC_mcs251
    USBCLK = 0;
    USBCON = 0x90u;
#endif
    usb_init();
    IE2 |= 0x80u;
}

static void usb_cdc_poll(void)
{
    unsigned char count;
    unsigned char byte;

#ifdef __SDCC_mcs251
    usb_cdc_service();
#endif
    if (DeviceState == USB_STATE_SUSPENDED) {
        return;
    }
    if (DeviceState != USB_STATE_CONFIGURED) {
        cdc_rx_length = 0;
        cdc_rx_offset = 0;
        cdc_tx_length = 0;
        cdc_tx_offset = 0;
        return;
    }

    /* A busy CDC host must not delay UART4. */
    if (cdc_tx_offset < cdc_tx_length) {
        if (!bUsbInBusy) {
            count = cdc_tx_length - cdc_tx_offset;
            if (count > USB_CDC_PACKET_SIZE) {
                count = USB_CDC_PACKET_SIZE;
            }
            USB_SendData((unsigned char *)cdc_response + cdc_tx_offset, count);
            cdc_tx_offset += count;
        }
        return;
    }

    if (!bUsbOutReady) {
        cdc_rx_offset = 0;
        return;
    }
    while (cdc_rx_offset < OutNumber) {
        byte = UsbOutBuffer[cdc_rx_offset++];
        if (byte == '\n') {
            if (cdc_rx_length != 0u) {
                cdc_tx_offset = 0;
                cdc_tx_length = process_request(cdc_request, cdc_rx_length, cdc_response);
                cdc_rx_length = 0;
                break;
            }
        } else if (cdc_rx_length <= SERVO_REQUEST_MAX) {
            if (cdc_rx_length < SERVO_REQUEST_MAX) {
                cdc_request[cdc_rx_length] = byte;
            }
            ++cdc_rx_length;
        }
    }
    if (cdc_rx_offset >= OutNumber) {
        cdc_rx_offset = 0;
        usb_OUT_done();
    }
}

static void input_poll(void)
{
    unsigned char length, i;
    /* Do not block the 50 Hz ISR or interleave an event with a reply.
     * UART4 owns the live stream. A stalled USB host can miss frames. */
    if (!settings.input_mask || input_tick == rgb_clock || request_ready) return;
    input_tick = rgb_clock;
    length = servo_sample_inputs(&inputs, settings.input_mask, P2, response);
    if (!length) return;
    uart4_send_response(length);
    if (DeviceState == USB_STATE_CONFIGURED && !bUsbInBusy && !bUsbOutReady &&
        cdc_tx_offset == cdc_tx_length) {
        for (i = 0; i < length; ++i) cdc_response[i] = response[i];
        cdc_tx_offset = 0;
        cdc_tx_length = length;
    }
}

void main(void)
{
    unsigned char response_length;

    EA = 0;
    P_SW2 |= 0x80u;
    WTST = 0;
    CKCON = 0;
    CLKDIV = 0;

    P11 = 1;           /* Release the unused bus-servo UART2 TX input. */
    P1M1 |= 0x02u;
    P1M0 &= 0xFDu;
    P1PU |= 0x02u;

    P33 = 0;
    P3M1 &= 0xF7u;
    P3M0 |= 0x08u;
    pwm_init();
    uart4_init();
    usb_cdc_init();
    EA = 1;

    for (;;) {
        if (request_ready) {
            response_length = process_request(request, request_length, response);
            request_ready = 0;
            uart4_send_response(response_length);
        }
        usb_cdc_poll();
        input_poll();
        if (rgb_pending || rgb_animated) rgb_idle();
    }
}
