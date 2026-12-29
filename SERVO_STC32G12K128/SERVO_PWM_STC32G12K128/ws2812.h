#ifndef ONE_G_WS2812_H
#define ONE_G_WS2812_H

#include "servo_protocol.h"

/* P2.0..P2.3, 24 MHz STC32G source mode, WTST=CKCON=0. */
#if SYSCLK_HZ != 24000000UL
#error Recalculate WS2812 pulse timing for this clock
#endif

#define WS_PHASES 96u
#define WS_HUES (2u * WS_PHASES)
#if RGB_MAX_COUNT * 3u > 255u
#error WS2812 frame length must fit an unsigned byte
#endif

#ifdef __SDCC_mcs251
#define WS_RAM __xdata
#define WS_NOP() __asm nop __endasm
#else
#include <intrins.h>
#define WS_RAM xdata
#define WS_NOP() _nop_()
#endif

#define WS_NOP2() WS_NOP(); WS_NOP()
#define WS_NOP6() WS_NOP2(); WS_NOP2(); WS_NOP2()
#define WS_NOP8() WS_NOP6(); WS_NOP2()

/* Reuse one GRB frame for all four outputs. Render with interrupts enabled. */
static unsigned char WS_RAM ws_grb[3u * RGB_MAX_COUNT];

#ifdef __SDCC_mcs251
/* Eight bits per byte, MSB first. RLC puts the next bit in C, independent
 * of its old value. High for 8 or 16 clocks, 30 clocks per bit. Only
 * ACC/B/DPX and flags are clobbered. The argument and result use DPL. */
#define WS_HIGH(pin) \
    __asm setb _##pin __endasm; WS_NOP6(); \
    __asm rlc a __endasm; __asm mov _##pin,c __endasm; \
    WS_NOP6(); WS_NOP(); __asm clr _##pin __endasm
#define WS_BIT(pin) WS_HIGH(pin); WS_NOP6(); WS_NOP6(); WS_NOP()
/* The last bit uses its 13 padding clocks to poll UART4 and load the
 * next byte. NOP/MOV/JB/DEC/MOV/JZ = 6, EJMP = 3, MOVX/INC = 4.
 * Abort within 10 us of a pending RX byte and retry the whole frame. */
#define WS_START \
    __asm mov b,dpl __endasm; \
    __asm mov dptr,#_ws_grb __endasm; \
    __asm mov dpxl,#(_ws_grb >> 16) __endasm; \
    __asm 00010$: __endasm; \
    __asm movx a,@dptr __endasm; \
    __asm inc dptr __endasm
#define WS_END \
    WS_NOP(); \
    __asm mov a,_S4CON __endasm; \
    __asm jb acc.0,00011$ __endasm; \
    __asm dec b __endasm; \
    __asm mov a,b __endasm; \
    __asm jz 00012$ __endasm; \
    __asm ejmp 00010$ __endasm; \
    __asm 00011$: __endasm; \
    __asm mov dpl,#0 __endasm; \
    __asm eret __endasm; \
    __asm 00012$: __endasm; \
    __asm mov dpl,#1 __endasm; \
    __asm eret __endasm
#define WS_STRIP(pin) \
static unsigned char ws_strip_##pin(unsigned char bytes) __naked { \
    (void)bytes; \
    WS_START; \
    WS_BIT(pin); WS_BIT(pin); WS_BIT(pin); WS_BIT(pin); \
    WS_BIT(pin); WS_BIT(pin); WS_BIT(pin); WS_HIGH(pin); \
    WS_END; \
}
#else
/* C251 exposes the bit-addressable B register as B0..B7. The host
 * fixture captures the same three pin writes for each payload bit. */
#ifdef __GNUC__
static unsigned char ws_octet;
#define WS_OCTET ws_octet
#define WS_CURRENT(n) ((ws_octet >> (n)) & 1u)
#else
#define WS_OCTET B
#define WS_CURRENT(n) B##n
#endif
#define WS_HIGH(pin, n) pin = 1; WS_NOP6(); pin = WS_CURRENT(n); WS_NOP6(); WS_NOP(); pin = 0
#define WS_BIT(pin, n) WS_HIGH(pin, n); WS_NOP6(); WS_NOP6(); WS_NOP()
#define WS_STRIP(pin) \
static unsigned char ws_strip_##pin(unsigned char bytes) \
{ \
    const unsigned char WS_RAM *src = ws_grb; \
    do { \
        WS_OCTET = *src++; \
        WS_BIT(pin, 7); WS_BIT(pin, 6); WS_BIT(pin, 5); WS_BIT(pin, 4); \
        WS_BIT(pin, 3); WS_BIT(pin, 2); WS_BIT(pin, 1); WS_HIGH(pin, 0); \
        if (S4CON & 1u) return 0; \
    } while (--bytes); \
    return 1; \
}
#endif

WS_STRIP(P20)
WS_STRIP(P21)
WS_STRIP(P22)
WS_STRIP(P23)

static void ws2812_latch(void)
{
    unsigned char i = 0;
    /* At least 8192 clocks low (> 280 us), with interrupts allowed. */
    do {
        WS_NOP8(); WS_NOP8(); WS_NOP8(); WS_NOP8();
    } while (++i);
}

static unsigned char ws_scale(unsigned char channel, unsigned char percent)
{
    return (unsigned char)(((unsigned short)channel * percent + 50u) / 100u);
}

static unsigned char ws_breathe(unsigned char value, unsigned char phase)
{
    /* Half cosine, peak to black. Mirror the table for the rising half. */
    static const unsigned char envelope[] = {
        255, 255, 254, 253, 251, 248, 245, 242, 238, 234, 229, 223,
        218, 212, 205, 198, 191, 184, 176, 168, 160, 152, 144, 136,
        128, 119, 111, 103, 95, 87, 79, 71, 64, 57, 50, 43,
        37, 32, 26, 21, 17, 13, 10, 7, 4, 2, 1, 0,
        0
    };
    if (phase > WS_PHASES / 2u) phase = WS_PHASES - phase;
    return (unsigned char)(((unsigned short)value * envelope[phase] + 127u) / 255u);
}

/* 0 is peak, 48 is dark. Scale once per frame, never inside the pixel loop.
 * Custom breathing starts at black and follows the same half-cosine table. */
static unsigned char ws_timed_phase(const RgbSettings *rgb, unsigned short elapsed)
{
    unsigned short duration, remaining;
    if (rgb->effect == RGB_BLINK) return elapsed < rgb->on_ms ? 0u : WS_PHASES / 2u;
    if (elapsed < rgb->on_ms) {
        remaining = rgb->on_ms - elapsed;
        duration = rgb->on_ms;
    } else {
        remaining = elapsed - rgb->on_ms;
        duration = rgb->off_ms;
    }
    return (unsigned char)(((unsigned long)remaining * (WS_PHASES / 2u) + duration / 2u) / duration);
}

static void ws_render(const RgbSettings *rgb, unsigned char phase)
{
    unsigned char WS_RAM *out = ws_grb;
    unsigned char count = rgb->count;
    unsigned char r, g, b;
    unsigned char peak, up, down, stride, remainder, error;
    unsigned short hue;

    if (rgb->effect != RGB_RAINBOW || !rgb->brightness) {
        r = ws_scale(rgb->r, rgb->brightness);
        g = ws_scale(rgb->g, rgb->brightness);
        b = ws_scale(rgb->b, rgb->brightness);
        if (rgb->effect == RGB_BREATHE) {
            r = ws_breathe(r, phase);
            g = ws_breathe(g, phase);
            b = ws_breathe(b, phase);
        } else if (rgb->effect == RGB_BLINK && phase >= WS_PHASES / 2u) {
            r = g = b = 0;
        }
        do {
            *out++ = g;
            *out++ = r;
            *out++ = b;
        } while (--count);
        return;
    }

    /* One complete hue wheel per strip, advancing towards the far end.
     * Distribute the fractional step without doing a divide per LED. */
    peak = ws_scale(255u, rgb->brightness);
    hue = phase ? WS_HUES - 2u * phase : 0u;
    stride = WS_HUES / count;
    remainder = WS_HUES % count;
    error = 0;
    do {
        up = (unsigned char)(((unsigned short)peak * (hue & 31u) + 16u) >> 5);
        down = peak - up;
        switch (hue >> 5) {
            case 0: r = peak; g = up;   b = 0;    break;
            case 1: r = down; g = peak; b = 0;    break;
            case 2: r = 0;    g = peak; b = up;   break;
            case 3: r = 0;    g = down; b = peak; break;
            case 4: r = up;   g = 0;    b = peak; break;
            default: r = peak; g = 0;    b = down; break;
        }
        *out++ = g;
        *out++ = r;
        *out++ = b;
        hue += stride;
        error += remainder;
        if (error >= rgb->count) {
            error -= rgb->count;
            ++hue;
        }
        if (hue >= WS_HUES) hue -= WS_HUES;
    } while (--count);
}

static unsigned char ws2812_apply(unsigned char index, const RgbSettings *rgb, unsigned char phase)
{
    static unsigned char last_count[SERVO_CHANNEL_COUNT] = {
        RGB_MAX_COUNT, RGB_MAX_COUNT, RGB_MAX_COUNT, RGB_MAX_COUNT
    };
    unsigned char bytes = 3u * rgb->count;
    unsigned char complete = 0;
    ws_render(rgb, phase);
    /* A shorter frame alone would leave trailing LEDs lit. Pad once. */
    if (rgb->count > last_count[index]) last_count[index] = rgb->count;
    while (bytes < 3u * last_count[index]) ws_grb[bytes++] = 0;

    EA = 0;
    switch (index) {
        case 0: complete = ws_strip_P20(bytes); break;
        case 1: complete = ws_strip_P21(bytes); break;
        case 2: complete = ws_strip_P22(bytes); break;
        case 3: complete = ws_strip_P23(bytes); break;
    }
    EA = 1;
    ws2812_latch();
    if (complete) last_count[index] = rgb->count;
    return complete;
}

#endif
