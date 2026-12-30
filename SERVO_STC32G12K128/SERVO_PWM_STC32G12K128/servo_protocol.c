#include "servo_protocol.h"

typedef const volatile unsigned char *InputPtr;

typedef struct {
    InputPtr cursor;
    InputPtr end;
} JsonInput;

enum {
    FIELD_ID, FIELD_CMD, FIELD_CH1, FIELD_CH2, FIELD_CH3, FIELD_CH4,
    FIELD_ENABLE, FIELD_R, FIELD_G, FIELD_B, FIELD_BRIGHTNESS, FIELD_COUNT,
    FIELD_CHANNEL, FIELD_RGB_MASK, FIELD_INPUT_MASK, FIELD_SPIN_MASK, FIELD_MS, FIELD_EFFECT,
    FIELD_ON_MS, FIELD_OFF_MS, FIELD_VIB_MASK, FIELD_UNKNOWN
};

enum { CMD_UNKNOWN, CMD_GET, CMD_SET, CMD_RGB_GET, CMD_RGB_SET, CMD_PORTS_GET, CMD_PORTS_SET,
       CMD_DRIVE, CMD_STOP, CMD_INFO, CMD_VIBRATE };

static void skip_space(JsonInput *input)
{
    unsigned char ch;

    while (input->cursor != input->end) {
        ch = *input->cursor;
        if (ch != ' ' && ch != '\t' && ch != '\r' && ch != '\n') {
            break;
        }
        ++input->cursor;
    }
}

static unsigned char take(JsonInput *input, unsigned char token)
{
    skip_space(input);
    if (input->cursor == input->end || *input->cursor != token) {
        return 0;
    }
    ++input->cursor;
    return 1;
}

static unsigned char take_string(JsonInput *input, JsonInput *string)
{
    unsigned char ch;

    if (!take(input, '"')) {
        return 0;
    }
    string->cursor = input->cursor;
    while (input->cursor != input->end) {
        ch = *input->cursor++;
        if (ch == '"') {
            string->end = input->cursor - 1;
            return 1;
        }
        if (ch < 0x20u || ch > 0x7Eu || ch == '\\') {
            return 0;
        }
    }
    return 0;
}

static unsigned char matches(const JsonInput *string, const char *text)
{
    InputPtr cursor = string->cursor;

    while (cursor != string->end) {
        if (*text == '\0' || *cursor++ != (unsigned char)*text++) {
            return 0;
        }
    }
    return *text == '\0';
}

static unsigned char field_index(const JsonInput *key)
{
    if (matches(key, "id")) return FIELD_ID;
    if (matches(key, "cmd")) return FIELD_CMD;
    if (matches(key, "ch1_us")) return FIELD_CH1;
    if (matches(key, "ch2_us")) return FIELD_CH2;
    if (matches(key, "ch3_us")) return FIELD_CH3;
    if (matches(key, "ch4_us")) return FIELD_CH4;
    if (matches(key, "enable_mask")) return FIELD_ENABLE;
    if (matches(key, "r")) return FIELD_R;
    if (matches(key, "g")) return FIELD_G;
    if (matches(key, "b")) return FIELD_B;
    if (matches(key, "brightness")) return FIELD_BRIGHTNESS;
    if (matches(key, "count")) return FIELD_COUNT;
    if (matches(key, "channel")) return FIELD_CHANNEL;
    if (matches(key, "rgb_mask")) return FIELD_RGB_MASK;
    if (matches(key, "input_mask")) return FIELD_INPUT_MASK;
    if (matches(key, "spin_mask")) return FIELD_SPIN_MASK;
    if (matches(key, "vib_mask")) return FIELD_VIB_MASK;
    if (matches(key, "ms")) return FIELD_MS;
    if (matches(key, "effect")) return FIELD_EFFECT;
    if (matches(key, "on_ms")) return FIELD_ON_MS;
    if (matches(key, "off_ms")) return FIELD_OFF_MS;
    return FIELD_UNKNOWN;
}

static unsigned char is_digit(unsigned char ch)
{
    return ch >= '0' && ch <= '9';
}

static unsigned char take_uint16(JsonInput *input, unsigned short *value)
{
    unsigned short number = 0;
    unsigned char digit;

    skip_space(input);
    if (input->cursor == input->end || !is_digit(*input->cursor)) {
        return 0;
    }
    if (*input->cursor == '0') {
        ++input->cursor;
    } else {
        do {
            digit = (unsigned char)(*input->cursor++ - '0');
            if (number > 6553u || (number == 6553u && digit > 5u)) {
                return 0;
            }
            number = (unsigned short)(number * 10u + digit);
        } while (input->cursor != input->end && is_digit(*input->cursor));
    }
    *value = number;
    return 1;
}

/* SDCC mcs251 4.6 can narrow a constant-index 16-bit array load to
 * the first (high) byte on this big-endian MCU. Pass the entire word
 * through a function boundary before extracting its validated low byte. */
static unsigned char field_byte(unsigned short value)
{
    return (unsigned char)value;
}

static const char *parse_request(ServoSettings *settings, InputPtr request,
                                 unsigned char length, unsigned short *id,
                                 unsigned char *has_id, unsigned char *command,
                                 unsigned char *index, unsigned char *ticks)
{
    JsonInput input;
    JsonInput string;
    unsigned short values[FIELD_UNKNOWN];
    unsigned char reserved;
    unsigned char i;
    RgbSettings *rgb;
    unsigned short value;
    unsigned char field;
    unsigned long fields = 0;

    const unsigned char header_fields = (1u << FIELD_ID) | (1u << FIELD_CMD);
    const unsigned short pwm_fields = (1u << FIELD_R) - (1u << FIELD_CH1);
    const unsigned long time_fields = (1UL << FIELD_ON_MS) | (1UL << FIELD_OFF_MS);
    const unsigned long rgb_fields = ((1UL << FIELD_CHANNEL) - (1UL << FIELD_R)) |
                                     (1UL << FIELD_EFFECT) | time_fields;
    const unsigned short port_fields = (1u << FIELD_RGB_MASK) | (1u << FIELD_INPUT_MASK);
    const unsigned short pulses = (1u << FIELD_ENABLE) - (1u << FIELD_CH1);
    unsigned short spin, vib;
    unsigned char selected;

    if (length > SERVO_REQUEST_MAX) {
        return "frame_too_long";
    }
    input.cursor = request;
    input.end = request + length;

    if (!take(&input, '{')) {
        return "invalid_request";
    }
    do {
        if (!take_string(&input, &string) || !take(&input, ':')) {
            return "invalid_request";
        }
        field = field_index(&string);
        if (field == FIELD_UNKNOWN || (fields & (1UL << field))) {
            return "invalid_request";
        }
        fields |= (1UL << field);
        if (field == FIELD_CMD) {
            if (!take_string(&input, &string)) {
                return "invalid_request";
            }
            if (matches(&string, "get")) *command = CMD_GET;
            else if (matches(&string, "set")) *command = CMD_SET;
            else if (matches(&string, "rgb_get")) *command = CMD_RGB_GET;
            else if (matches(&string, "rgb_set")) *command = CMD_RGB_SET;
            else if (matches(&string, "ports_get")) *command = CMD_PORTS_GET;
            else if (matches(&string, "ports_set")) *command = CMD_PORTS_SET;
            else if (matches(&string, "drive")) *command = CMD_DRIVE;
            else if (matches(&string, "vibrate")) *command = CMD_VIBRATE;
            else if (matches(&string, "stop")) *command = CMD_STOP;
            else if (matches(&string, "info")) *command = CMD_INFO;
            continue;
        }
        if (!take_uint16(&input, &value)) {
            return "invalid_value";
        }
        values[field] = value;
        if (field == FIELD_ID) {
            *id = value;
            *has_id = 1;
        }
    } while (take(&input, ','));

    if (!take(&input, '}')) {
        return "invalid_request";
    }
    skip_space(&input);
    if (input.cursor != input.end || (fields & header_fields) != header_fields) {
        return "invalid_request";
    }
    fields &= ~(unsigned long)header_fields;
    selected = (unsigned char)((fields & pulses) >> FIELD_CH1);
    if (*command == CMD_GET || *command == CMD_PORTS_GET || *command == CMD_INFO) {
        return fields ? "invalid_request" : 0;
    }
    if (*command == CMD_PORTS_SET) {
        static const RgbSettings preset = RGB_DEFAULTS;
        spin = (fields & (1UL << FIELD_SPIN_MASK)) ? values[FIELD_SPIN_MASK] : 0;
        vib = (fields & (1UL << FIELD_VIB_MASK)) ? values[FIELD_VIB_MASK] : 0;
        if (vib > SERVO_ALL_CHANNELS || (vib & (spin | values[FIELD_RGB_MASK] | values[FIELD_INPUT_MASK])))
            return "invalid_value";
        if (spin > SERVO_ALL_CHANNELS) return "invalid_value";
        if ((fields & port_fields) != port_fields ||
            (fields & ~(port_fields | (1UL << FIELD_SPIN_MASK) | (1UL << FIELD_VIB_MASK) | pulses)) ||
            selected != spin) return "invalid_request";
        if (values[FIELD_RGB_MASK] > SERVO_ALL_CHANNELS ||
            values[FIELD_INPUT_MASK] > SERVO_ALL_CHANNELS ||
            (spin & (values[FIELD_RGB_MASK] | values[FIELD_INPUT_MASK])) ||
            (values[FIELD_RGB_MASK] & values[FIELD_INPUT_MASK])) return "invalid_value";

        for (i = 0; i < SERVO_CHANNEL_COUNT; ++i) {
            if (!(spin & (1u << i))) continue;
            value = values[FIELD_CH1 + i];
            if (value < 1300u || value > 1700u) return "invalid_value";
        }
        /* Disarm first. No foreground write changes a running wheel's neutral. */
        settings->drive_ticks = 0;
        settings->drive_mask = 0;
        for (i = 0; i < SERVO_CHANNEL_COUNT; ++i) {
            settings->release_ticks[i] = 0;
            if ((settings->rgb_mask ^ values[FIELD_RGB_MASK]) & (1u << i)) settings->rgb[i] = preset;
            if (spin & (1u << i)) {
                settings->neutral_us[i] = values[FIELD_CH1 + i];
                settings->pulse_us[i] = values[FIELD_CH1 + i];
            } else if (settings->spin_mask & (1u << i)) {
                settings->pulse_us[i] = SERVO_NEUTRAL_US;
            }
        }
        settings->rgb_mask = field_byte(values[FIELD_RGB_MASK]);
        settings->input_mask = field_byte(values[FIELD_INPUT_MASK]);
        settings->spin_mask = field_byte(spin);
        settings->vib_mask = field_byte(vib);
        settings->enable_mask &= (unsigned char)~(settings->rgb_mask | settings->input_mask | spin | vib);
        return 0;
    }
    if (*command == CMD_STOP) {
        if (fields) return "invalid_request";
        if (settings->drive_ticks) settings->drive_ticks = DRIVE_SETTLE_TICKS;
        return 0;
    }
    if (*command == CMD_DRIVE) {
        if (!selected || (fields & ~(unsigned long)pulses) != (1UL << FIELD_MS)) return "invalid_request";
        if (selected & ~settings->spin_mask) return "wrong_mode";
        if (values[FIELD_MS] < DRIVE_MIN_MS || values[FIELD_MS] > DRIVE_MAX_MS) return "invalid_value";
        for (i = 0; i < SERVO_CHANNEL_COUNT; ++i) {
            if (!(selected & (1u << i))) continue;
            value = values[FIELD_CH1 + i];
            if (value < settings->neutral_us[i] - 500u || value > settings->neutral_us[i] + 500u)
                return "invalid_value";
        }
        /* Replacing a car command with a single servo command (or vice versa)
         * must give the previous channels their calibrated neutral frames.
         * Renewal of the new group must not keep the old channels energized. */
        value = settings->drive_ticks ? settings->drive_mask : 0;
        settings->drive_ticks = 0;
        for (i = 0; i < SERVO_CHANNEL_COUNT; ++i) {
            if (selected & (1u << i)) {
                settings->release_ticks[i] = 0;
                settings->pulse_us[i] = values[FIELD_CH1 + i];
            } else if (value & (1u << i)) {
                settings->release_ticks[i] = DRIVE_SETTLE_TICKS;
            }
        }
        settings->drive_mask = selected;
        settings->drive_ticks = (unsigned char)((values[FIELD_MS] + DRIVE_PERIOD_MS - 1u) /
                                                 DRIVE_PERIOD_MS + DRIVE_SETTLE_TICKS);
        return 0;
    }
    if (*command == CMD_SET) {
        if (!fields || (fields & ~(unsigned long)pwm_fields)) return "invalid_request";
        reserved = settings->rgb_mask | settings->input_mask | settings->spin_mask | settings->vib_mask;
        if (fields & (1u << FIELD_ENABLE)) {
            if (values[FIELD_ENABLE] > SERVO_ALL_CHANNELS) return "invalid_value";
            if (values[FIELD_ENABLE] & reserved) return "wrong_mode";
        }
        /* Validate every selected pin before changing any PWM value. */
        for (i = 0; i < SERVO_CHANNEL_COUNT; ++i) {
            if (!(fields & (1u << (FIELD_CH1 + i)))) continue;
            if (reserved & (1u << i)) return "wrong_mode";
            value = values[FIELD_CH1 + i];
            if (value < SERVO_MIN_US || value > SERVO_MAX_US) return "invalid_value";
        }
        for (i = 0; i < SERVO_CHANNEL_COUNT; ++i) {
            if (fields & (1u << (FIELD_CH1 + i))) settings->pulse_us[i] = values[FIELD_CH1 + i];
        }
        if (fields & (1u << FIELD_ENABLE)) settings->enable_mask = field_byte(values[FIELD_ENABLE]);
        return 0;
    }
    if (*command != CMD_RGB_SET && *command != CMD_RGB_GET && *command != CMD_VIBRATE) return "unknown_command";
    if (!(fields & (1u << FIELD_CHANNEL))) return "invalid_request";
    if (values[FIELD_CHANNEL] < 1u || values[FIELD_CHANNEL] > SERVO_CHANNEL_COUNT) return "invalid_value";
    *index = field_byte(values[FIELD_CHANNEL]) - 1u;
    if (*command == CMD_VIBRATE) {
        if (fields != ((1UL << FIELD_CHANNEL) | (1UL << FIELD_MS))) return "invalid_request";
        if (!(settings->vib_mask & (1u << *index))) return "wrong_mode";
        value = values[FIELD_MS];
        if (value && (value < VIB_MIN_MS || value > VIB_MAX_MS || value % DRIVE_PERIOD_MS))
            return "invalid_value";
        *ticks = field_byte(value / DRIVE_PERIOD_MS);
        return 0;
    }
    if (!(settings->rgb_mask & (1u << *index))) return "wrong_mode";
    fields &= ~(1UL << FIELD_CHANNEL);
    if (*command == CMD_RGB_GET) return fields ? "invalid_request" : 0;
    if (!fields || (fields & ~rgb_fields)) return "invalid_request";
    for (i = FIELD_R; i <= FIELD_B; ++i) {
        if ((fields & (1u << i)) && values[i] > 255u) return "invalid_value";
    }
    if ((fields & (1u << FIELD_BRIGHTNESS)) && values[FIELD_BRIGHTNESS] > 100u) return "invalid_value";
    if ((fields & (1u << FIELD_COUNT)) &&
        (values[FIELD_COUNT] < 1u || values[FIELD_COUNT] > RGB_MAX_COUNT)) return "invalid_value";
    if ((fields & (1UL << FIELD_EFFECT)) && values[FIELD_EFFECT] > RGB_BLINK) return "invalid_value";

    rgb = &settings->rgb[*index];
    /* Older clients send a colour without an effect. A brightness-only edit
     * (including off) leaves the chosen effect intact. */
    selected = rgb->effect;
    if (fields & (1UL << FIELD_EFFECT)) selected = field_byte(values[FIELD_EFFECT]);
    else if (fields & ((1u << FIELD_R) | (1u << FIELD_G) | (1u << FIELD_B))) selected = RGB_SOLID;
    if (fields & time_fields) {
        if ((fields & time_fields) != time_fields || selected < RGB_BREATHE) return "invalid_request";
        if (values[FIELD_ON_MS] < RGB_MIN_STAGE_MS || values[FIELD_ON_MS] > RGB_MAX_STAGE_MS ||
            values[FIELD_OFF_MS] < RGB_MIN_STAGE_MS || values[FIELD_OFF_MS] > RGB_MAX_STAGE_MS ||
            values[FIELD_ON_MS] + values[FIELD_OFF_MS] < RGB_MIN_CYCLE_MS) return "invalid_value";
        rgb->on_ms = values[FIELD_ON_MS];
        rgb->off_ms = values[FIELD_OFF_MS];
    } else if (selected != rgb->effect || (fields & (1UL << FIELD_EFFECT))) {
        rgb->on_ms = rgb->off_ms = selected == RGB_BLINK ? 500u : 0u;
    }
    rgb->effect = selected;
    if (fields & (1u << FIELD_R)) rgb->r = field_byte(values[FIELD_R]);
    if (fields & (1u << FIELD_G)) rgb->g = field_byte(values[FIELD_G]);
    if (fields & (1u << FIELD_B)) rgb->b = field_byte(values[FIELD_B]);
    if (fields & (1u << FIELD_BRIGHTNESS)) rgb->brightness = field_byte(values[FIELD_BRIGHTNESS]);
    if (fields & (1u << FIELD_COUNT)) rgb->count = field_byte(values[FIELD_COUNT]);
    return 0;
}

static char *write_text(char *out, const char *text)
{
    while (*text != '\0') {
        *out++ = *text++;
    }
    return out;
}

static char *write_uint16(char *out, unsigned short value)
{
    char digits[5];
    unsigned char count = 0;

    do {
        digits[count++] = (char)('0' + value % 10u);
        value /= 10u;
    } while (value != 0u);
    while (count != 0u) {
        *out++ = digits[--count];
    }
    return out;
}

unsigned char servo_sample_inputs(ServoInputs *state, unsigned char mask,
                                  unsigned char levels, char *out)
{
    unsigned char changed;
    char *start = out;
    levels &= mask;
    if (!mask || mask != state->mask) {
        state->mask = mask;
        state->previous = levels;
        state->ready = 0;
        return 0;
    }
    /* Each pin debounces independently. The first snapshot never counts
     * as a press, even if a button is held through power-up. */
    if (!state->ready && levels != state->previous) {
        state->previous = levels;
        return 0;
    }
    changed = (levels ^ state->stable) & ~(levels ^ state->previous) & mask;
    state->previous = levels;
    if (!state->ready) {
        state->ready = 1;
        state->stable = levels;
        changed = 0;
    } else {
        if (!changed) return 0;
        state->stable ^= changed;
    }
    out = write_uint16(write_text(out, "{\"event\":\"io\",\"input_mask\":"), mask);
    out = write_uint16(write_text(out, ",\"levels\":"), state->stable);
    out = write_uint16(write_text(out, ",\"changed\":"), changed);
    out = write_text(out, "}\n");
    return (unsigned char)(out - start);
}

unsigned char servo_process_request(ServoSettings *settings, InputPtr request,
                                    unsigned char length, char *response,
                                    unsigned char levels, ServoUpdate *update)
{
    unsigned short id = 0;
    unsigned char has_id = 0;
    unsigned char command = CMD_UNKNOWN;
    const char *error;
    char *out;
    const RgbSettings *rgb;
    unsigned char active;
    unsigned char i;

    update->kind = 0;
    update->index = 0;
    update->ticks = 0;
    error = parse_request(settings, request, length, &id, &has_id, &command, &update->index, &update->ticks);
    out = write_text(response, "{\"id\":");
    out = has_id ? write_uint16(out, id) : write_text(out, "null");
    if (error) {
        out = write_text(out, ",\"ok\":false,\"error\":\"");
        out = write_text(out, error);
        out = write_text(out, "\"}\n");
    } else if (command == CMD_INFO) {
        out = write_text(out, ",\"ok\":true,\"app\":\"ONE-G-STC32G12K128\",\"build\":\"" SERVO_BUILD_ID "\",\"max_effect\":3,\"io\":1}\n");
    } else if (command == CMD_VIBRATE) {
        update->kind = SERVO_WRITE_VIB;
        out = write_uint16(write_text(out, ",\"ok\":true,\"channel\":"), update->index + 1u);
        out = write_uint16(write_text(out, ",\"ms\":"), (unsigned short)update->ticks * DRIVE_PERIOD_MS);
        out = write_text(out, "}\n");
    } else if (command == CMD_PORTS_GET || command == CMD_PORTS_SET) {
        if (command == CMD_PORTS_SET) update->kind = SERVO_WRITE_PORTS;
        out = write_uint16(write_text(out, ",\"ok\":true,\"rgb_mask\":"), settings->rgb_mask);
        out = write_uint16(write_text(out, ",\"input_mask\":"), settings->input_mask);
        out = write_uint16(write_text(out, ",\"spin_mask\":"), settings->spin_mask);
        out = write_uint16(write_text(out, ",\"enable_mask\":"), settings->enable_mask);
        out = write_uint16(write_text(out, ",\"vib_mask\":"), settings->vib_mask);
        if (command == CMD_PORTS_GET) {
            out = write_uint16(write_text(out, ",\"levels\":"), levels & settings->input_mask);
        }
        out = write_text(out, "}\n");
    } else if (command == CMD_RGB_GET || command == CMD_RGB_SET) {
        if (command == CMD_RGB_SET) update->kind = SERVO_WRITE_RGB;
        rgb = &settings->rgb[update->index];
        out = write_uint16(write_text(out, ",\"ok\":true,\"channel\":"), update->index + 1u);
        out = write_uint16(write_text(out, ",\"r\":"), rgb->r);
        out = write_uint16(write_text(out, ",\"g\":"), rgb->g);
        out = write_uint16(write_text(out, ",\"b\":"), rgb->b);
        out = write_uint16(write_text(out, ",\"brightness\":"), rgb->brightness);
        out = write_uint16(write_text(out, ",\"count\":"), rgb->count);
        out = write_uint16(write_text(out, ",\"effect\":"), rgb->effect);
        if (rgb->on_ms) {
            out = write_uint16(write_text(out, ",\"on_ms\":"), rgb->on_ms);
            out = write_uint16(write_text(out, ",\"off_ms\":"), rgb->off_ms);
        }
        out = write_text(out, "}\n");
    } else {
        if (command == CMD_SET) update->kind = SERVO_WRITE_PWM;
        if (command == CMD_DRIVE || command == CMD_STOP) update->kind = SERVO_WRITE_DRIVE;
        active = settings->drive_ticks > DRIVE_SETTLE_TICKS ? settings->drive_mask : 0;
        out = write_text(out, ",\"ok\":true");
        for (i = 0; i < SERVO_CHANNEL_COUNT; ++i) {
            out = write_text(out, ",\"ch");
            *out++ = (char)('1' + i);
            out = write_text(out, "_us\":");
            out = write_uint16(out, ((settings->spin_mask & ~active) & (1u << i))
                                   ? settings->neutral_us[i] : settings->pulse_us[i]);
        }
        out = write_uint16(write_text(out, ",\"enable_mask\":"), settings->enable_mask);
        if (settings->spin_mask || command == CMD_STOP) {
            out = write_uint16(write_text(out, ",\"drive_mask\":"), active);
        }
        out = write_text(out, "}\n");
    }
    return (unsigned char)(out - response);
}
