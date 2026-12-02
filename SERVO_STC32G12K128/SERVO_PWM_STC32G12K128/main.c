#ifdef __SDCC_mcs251
#include "stc251.h"
#else
#include "STC32G.h"
#endif
#include "servo_protocol.h"
#include "usb_cdc.h"

/* The IRC frequency is selected in STC-ISP when programming the chip. */
#define SYSCLK_HZ          24000000UL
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
    {SERVO_NEUTRAL_US, SERVO_NEUTRAL_US, SERVO_NEUTRAL_US, SERVO_NEUTRAL_US}, 0
};

/* The ISRs only write request bytes while request_ready is clear. */
static volatile unsigned char request[SERVO_REQUEST_MAX];
static char response[SERVO_RESPONSE_MAX];
static volatile unsigned char rx_length;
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

static void pwm_apply_settings(void)
{
    unsigned short pulse;

    /* Commit the four compare values on a single PWM period boundary. */
    PWMB_CR1 |= PWM_UDIS;
    pulse = settings.enable_mask & 0x01u ? settings.pulse_us[0] : 0u;
    PWMB_CCR5H = (unsigned char)(pulse >> 8);
    PWMB_CCR5L = (unsigned char)pulse;
    pulse = settings.enable_mask & 0x02u ? settings.pulse_us[1] : 0u;
    PWMB_CCR6H = (unsigned char)(pulse >> 8);
    PWMB_CCR6L = (unsigned char)pulse;
    pulse = settings.enable_mask & 0x04u ? settings.pulse_us[2] : 0u;
    PWMB_CCR7H = (unsigned char)(pulse >> 8);
    PWMB_CCR7L = (unsigned char)pulse;
    pulse = settings.enable_mask & 0x08u ? settings.pulse_us[3] : 0u;
    PWMB_CCR8H = (unsigned char)(pulse >> 8);
    PWMB_CCR8L = (unsigned char)pulse;
    PWMB_CR1 &= (unsigned char)~PWM_UDIS;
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

#ifdef __SDCC_mcs251
void pwmb_isr(void) __interrupt(PWMB_VECTOR)
#else
void pwmb_isr(void) interrupt PWMB_VECTOR
#endif
{
    PWMB_SR1 &= (unsigned char)~PWM_UPDATE;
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
    unsigned char written;

    response_length = servo_process_request(&settings, line, length, reply, &written);
    if (written) {
        pwm_apply_settings();
        run_activity_periods = RUN_ACTIVITY_PERIODS;
    }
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
    }
}
