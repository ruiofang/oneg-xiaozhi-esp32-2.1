#include "servo_protocol.h"

typedef const volatile unsigned char *InputPtr;

typedef struct {
    InputPtr cursor;
    InputPtr end;
} JsonInput;

enum {
    FIELD_ID, FIELD_CMD, FIELD_CH1, FIELD_CH2, FIELD_CH3, FIELD_CH4,
    FIELD_ENABLE, FIELD_UNKNOWN
};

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

static const char *parse_request(ServoSettings *settings, InputPtr request,
                                 unsigned char length, unsigned short *id,
                                 unsigned char *has_id, unsigned char *written)
{
    JsonInput input;
    JsonInput string;
    ServoSettings next;
    unsigned short value;
    unsigned char field;
    unsigned char fields = 0;
    unsigned char command = 0;
    unsigned char invalid_value = 0;
    const unsigned char header_fields = (1u << FIELD_ID) | (1u << FIELD_CMD);

    if (length > SERVO_REQUEST_MAX) {
        return "frame_too_long";
    }
    input.cursor = request;
    input.end = request + length;
    next = *settings;

    if (!take(&input, '{')) {
        return "invalid_request";
    }
    do {
        if (!take_string(&input, &string) || !take(&input, ':')) {
            return "invalid_request";
        }
        field = field_index(&string);
        if (field == FIELD_UNKNOWN || (fields & (1u << field))) {
            return "invalid_request";
        }
        fields |= (unsigned char)(1u << field);
        if (field == FIELD_CMD) {
            if (!take_string(&input, &string)) {
                return "invalid_request";
            }
            if (matches(&string, "get")) command = 1;
            if (matches(&string, "set")) command = 2;
            continue;
        }
        if (!take_uint16(&input, &value)) {
            return "invalid_value";
        }
        if (field == FIELD_ID) {
            *id = value;
            *has_id = 1;
        } else if (field == FIELD_ENABLE) {
            if (value > SERVO_ALL_CHANNELS) invalid_value = 1;
            next.enable_mask = (unsigned char)value;
        } else {
            if (value < SERVO_MIN_US || value > SERVO_MAX_US) invalid_value = 1;
            next.pulse_us[field - FIELD_CH1] = value;
        }
    } while (take(&input, ','));

    if (!take(&input, '}')) {
        return "invalid_request";
    }
    skip_space(&input);
    if (input.cursor != input.end || (fields & header_fields) != header_fields) {
        return "invalid_request";
    }
    if (command == 1u && fields == header_fields) {
        return 0;
    }
    if (command == 2u && fields != header_fields) {
        if (invalid_value) {
            return "invalid_value";
        }
        *settings = next;
        *written = 1;
        return 0;
    }
    return command == 0u ? "unknown_command" : "invalid_request";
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

unsigned char servo_process_request(ServoSettings *settings, InputPtr request,
                                    unsigned char length, char *response,
                                    unsigned char *written)
{
    unsigned short id = 0;
    unsigned char has_id = 0;
    const char *error;
    char *out;

    *written = 0;
    error = parse_request(settings, request, length, &id, &has_id, written);
    out = write_text(response, "{\"id\":");
    out = has_id ? write_uint16(out, id) : write_text(out, "null");
    if (error) {
        out = write_text(out, ",\"ok\":false,\"error\":\"");
        out = write_text(out, error);
        out = write_text(out, "\"}\n");
    } else {
        out = write_uint16(write_text(out, ",\"ok\":true,\"ch1_us\":"), settings->pulse_us[0]);
        out = write_uint16(write_text(out, ",\"ch2_us\":"), settings->pulse_us[1]);
        out = write_uint16(write_text(out, ",\"ch3_us\":"), settings->pulse_us[2]);
        out = write_uint16(write_text(out, ",\"ch4_us\":"), settings->pulse_us[3]);
        out = write_uint16(write_text(out, ",\"enable_mask\":"), settings->enable_mask);
        out = write_text(out, "}\n");
    }
    return (unsigned char)(out - response);
}
