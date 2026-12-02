#include "stc.h"
#include "usb.h"
#include "usb_req_class.h"
#include "usb_cdc.h"

volatile unsigned char UsbOutBuffer[USB_CDC_PACKET_SIZE];
volatile unsigned char OutNumber;
volatile unsigned char bUsbOutReady;

#define TIMER0_RUN       0x10u
#define TIMER0_OVERFLOW  0x20u
#define TIMER0_RELOAD    (65536UL - FOSC / 12UL / 40UL)

static void enter_isp(void)
{
    unsigned char interval;

    EA = 0;
    PWMB_ENO = 0;
    WDT_CONTR = 0;
    USBCON = 0;

    /* Keep D+ detached for 125 ms so the host drops the CDC device. */
    AUXR &= 0x7Fu;  /* Timer 0 uses FOSC/12. */
    TMOD = (TMOD & 0xF0u) | 0x01u;
    for (interval = 0; interval < 5u; ++interval) {
        TCON &= (unsigned char)~(TIMER0_RUN | TIMER0_OVERFLOW);
        TH0 = (unsigned char)(TIMER0_RELOAD >> 8);
        TL0 = (unsigned char)TIMER0_RELOAD;
        TCON |= TIMER0_RUN;
        while (!(TCON & TIMER0_OVERFLOW)) {
        }
    }
    TCON &= (unsigned char)~(TIMER0_RUN | TIMER0_OVERFLOW);

    IAP_CONTR = 0x60u;
    for (;;) {
    }
}

void usb_cdc_service(void)
{
    static const unsigned char token[] = "@STCISP#";
    static unsigned char token_prefix;
    unsigned char byte;
    unsigned char count;

    if (DeviceState != DEVSTATE_CONFIGURED) {
        bUsbOutReady = 0;
        token_prefix = 0;
        return;
    }
    if (bUsbOutReady || RxRptr == RxWptr) {
        return;
    }

    IE2 &= 0x7Fu;
    count = 0;
    while (RxRptr != RxWptr && count < USB_CDC_PACKET_SIZE) {
        byte = RxBuffer[RxRptr++];
        UsbOutBuffer[count++] = byte;
        /* CDC can split a command across packets. Do not match within JSON. */
        if (byte == '\n') {
            token_prefix = 0;
        } else if (token_prefix < sizeof(token) - 1u && byte == token[token_prefix]) {
            if (++token_prefix == sizeof(token) - 1u) {
                enter_isp();
            }
        } else {
            token_prefix = sizeof(token);
        }
    }
    if (UsbOutBusy && (unsigned char)(RxWptr - RxRptr) < 256u - EP1OUT_SIZE) {
        UsbOutBusy = 0;
        usb_write_reg(INDEX, 1);
        usb_write_reg(OUTCSR1, 0);
    }
    IE2 |= 0x80u;

    OutNumber = count;
    bUsbOutReady = count != 0u;
}

void usb_OUT_done(void)
{
    bUsbOutReady = 0;
}

void USB_SendData(unsigned char *data, int size)
{
    IE2 &= 0x7Fu;
    if (DeviceState == DEVSTATE_CONFIGURED && !UsbInBusy) {
        UsbInBusy = 1;
        usb_write_reg(INDEX, 1);
        usb_write_fifo(FIFO1, data, (unsigned char)size);
        usb_write_reg(INCSR1, INIPRDY);
    }
    IE2 |= 0x80u;
}
