#ifndef SERVO_PROTOCOL_H
#define SERVO_PROTOCOL_H

#define SERVO_CHANNEL_COUNT    4
#define SERVO_ALL_CHANNELS     ((1u << SERVO_CHANNEL_COUNT) - 1u)

#define SERVO_MIN_US           500u
#define SERVO_NEUTRAL_US       1500u
#define SERVO_MAX_US           2500u
#define SERVO_PERIOD_US        20000u

#define SERVO_REQUEST_MAX      192u
#define SERVO_RESPONSE_MAX     112u
#define SERVO_BUILD_ID         "20261228-car3"

#define RGB_MAX_COUNT          60u
#define RGB_SOLID              0u
#define RGB_RAINBOW            1u
#define RGB_BREATHE            2u
#define RGB_DEFAULTS           {0, 0, 0, 20, RGB_MAX_COUNT, RGB_SOLID}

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
} ServoSettings;

#define SERVO_WRITE_PWM  1u
#define SERVO_WRITE_RGB  2u
#define SERVO_WRITE_PORTS 3u
#define SERVO_WRITE_DRIVE 4u

typedef struct {
    unsigned char kind;
    unsigned char index;  /* zero-based RGB channel */
} ServoUpdate;

/* Parses one line without LF. Returns the reply length including LF. */
unsigned char servo_process_request(ServoSettings *settings,
                                    const volatile unsigned char *request,
                                    unsigned char length,
                                    char *response,
                                    unsigned char levels,
                                    ServoUpdate *update);

#endif
