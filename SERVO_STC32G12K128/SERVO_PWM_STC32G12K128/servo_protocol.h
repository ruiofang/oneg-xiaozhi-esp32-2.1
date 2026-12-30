#ifndef SERVO_PROTOCOL_H
#define SERVO_PROTOCOL_H

#define SERVO_CHANNEL_COUNT    4
#define SERVO_ALL_CHANNELS     ((1u << SERVO_CHANNEL_COUNT) - 1u)

#define SERVO_MIN_US           500u
#define SERVO_NEUTRAL_US       1500u
#define SERVO_MAX_US           2500u
#define SERVO_PERIOD_US        20000u

#define SERVO_REQUEST_MAX      192u
#define SERVO_RESPONSE_MAX     128u
#define SERVO_BUILD_ID         "20261229-vib1"

#define RGB_MAX_COUNT          60u
#define RGB_SOLID              0u
#define RGB_RAINBOW            1u
#define RGB_BREATHE            2u
#define RGB_BLINK              3u
#define RGB_MIN_STAGE_MS       100u
#define RGB_MAX_STAGE_MS       30000u
#define RGB_MIN_CYCLE_MS       500u
#define RGB_DEFAULTS           {255, 128, 0, 30, RGB_MAX_COUNT, RGB_RAINBOW, 0, 0}

/* 50 Hz one-shot drive. The final six periods send calibrated neutral. */
#define DRIVE_SETTLE_TICKS     6u
#define DRIVE_MAX_MS           3000u
#define DRIVE_MIN_MS           100u
#define DRIVE_PERIOD_MS        (SERVO_PERIOD_US / 1000u)

typedef struct {
    unsigned char r, g, b;
    unsigned char brightness;  /* percent */
    unsigned char count;
    unsigned char effect;
    /* Ramp up/down for breathe, lit/dark for blink. Zero keeps the original
     * 96-frame breathing curve for clients which do not send timings. */
    unsigned short on_ms, off_ms;
} RgbSettings;

typedef struct {
    unsigned short pulse_us[SERVO_CHANNEL_COUNT];
    unsigned char enable_mask;
    unsigned char rgb_mask;
    unsigned char input_mask;
    RgbSettings rgb[SERVO_CHANNEL_COUNT];
    unsigned char spin_mask;
    volatile unsigned char drive_ticks;
    volatile unsigned char drive_mask;
    volatile unsigned short neutral_us[SERVO_CHANNEL_COUNT];
    /* A new drive may hand off to different channels before the old ones stop. */
    volatile unsigned char release_ticks[SERVO_CHANNEL_COUNT];
    unsigned char vib_mask;
} ServoSettings;

#define SERVO_WRITE_PWM  1u
#define SERVO_WRITE_RGB  2u
#define SERVO_WRITE_PORTS 3u
#define SERVO_WRITE_DRIVE 4u

#define SERVO_WRITE_VIB 5u
#define VIB_MAX_MS 3000u
#define VIB_MIN_MS 40u

typedef struct {
    unsigned char kind;
    unsigned char index;  /* zero-based RGB or vibration channel */
    unsigned char ticks;  /* one-shot vibration duration, 0 stops */
} ServoUpdate;

typedef struct {
    unsigned char mask, previous, stable, ready;
} ServoInputs;

/* Called once per observed 20 ms frame. A zero length means no event. */
unsigned char servo_sample_inputs(ServoInputs *state, unsigned char mask,
                                  unsigned char levels, char *out);

/* Parses one line without LF. Returns the reply length including LF. */
unsigned char servo_process_request(ServoSettings *settings,
                                    const volatile unsigned char *request,
                                    unsigned char length,
                                    char *response,
                                    unsigned char levels,
                                    ServoUpdate *update);

#endif
