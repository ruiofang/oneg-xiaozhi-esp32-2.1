#ifndef SERVO_USB_CDC_H
#define SERVO_USB_CDC_H

/* Public declarations from the STC USB library's ai_usb.h. */
#define USB_STATE_CONFIGURED 4u
#define USB_STATE_SUSPENDED  5u
#define USB_CDC_PACKET_SIZE  64u

void usb_init(void);
void usb_OUT_done(void);
void USB_SendData(unsigned char *dat, int size);

extern volatile unsigned char DeviceState;
#ifdef __SDCC_mcs251
extern volatile unsigned char UsbOutBuffer[USB_CDC_PACKET_SIZE];
extern volatile unsigned char OutNumber;
extern volatile unsigned char bUsbOutReady;
extern volatile unsigned char UsbInBusy;
#define bUsbInBusy UsbInBusy
void usb_cdc_service(void);
void usb_isr(void) __interrupt(25);
#else
extern unsigned char volatile xdata UsbOutBuffer[USB_CDC_PACKET_SIZE];
extern volatile unsigned char OutNumber;
extern volatile bit bUsbOutReady;
extern volatile bit bUsbInBusy;
#endif

#endif
