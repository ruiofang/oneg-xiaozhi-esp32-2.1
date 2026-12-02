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

typedef struct {
    unsigned short pulse_us[SERVO_CHANNEL_COUNT];
    unsigned char enable_mask;
} ServoSettings;

/* Parses one line without LF. Returns the reply length including LF. */
unsigned char servo_process_request(ServoSettings *settings,
                                    const volatile unsigned char *request,
                                    unsigned char length,
                                    char *response,
                                    unsigned char *written);

#endif
