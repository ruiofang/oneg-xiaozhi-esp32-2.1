#include "sdkconfig.h"

#ifdef CONFIG_USE_CUSTOM_WAKE_WORD

#include "one_g_wake_word_config.h"
#include "assets.h"

#include <cJSON.h>
#include <esp_log.h>
#include <esp_mn_iface.h>
#include <nvs.h>

#include <memory>
#include <mutex>
#include <string_view>

namespace one_g_wake {
namespace {

constexpr char kTag[] = "OneGWakeWord";
// Keep the NVS namespace used by firmware already installed on devices.
constexpr char kNamespace[] = "ruio_wake";
constexpr char kKey[] = "phrase";
constexpr size_t kMaxCommandBytes = ESP_MN_MAX_PHRASE_LEN;
constexpr size_t kMaxTextBytes = 64;
constexpr size_t kMaxBodyBytes = 256;
std::mutex wake_settings_mutex;
bool factory_reset_pending = false;

using Json = std::unique_ptr<cJSON, decltype(&cJSON_Delete)>;
using JsonText = std::unique_ptr<char, decltype(&cJSON_free)>;

bool ValidLabel(std::string_view text) {
    if (text.empty() || text.size() > kMaxTextBytes) {
        return false;
    }
    // Keep the label well-formed UTF-8; it is returned by the portal and sent to the voice service.
    for (size_t i = 0; i < text.size();) {
        const auto lead = static_cast<unsigned char>(text[i++]);
        if (lead < 0x80) {
            if (lead < 0x20 || lead == 0x7f) {
                return false;
            }
            continue;
        }
        const size_t count = lead >= 0xf0 ? 3 : lead >= 0xe0 ? 2 : 1;
        if (lead < 0xc2 || lead > 0xf4 || text.size() - i < count) {
            return false;
        }
        const auto second = static_cast<unsigned char>(text[i]);
        if ((lead == 0xe0 && second < 0xa0) || (lead == 0xed && second >= 0xa0) ||
            (lead == 0xf0 && second < 0x90) || (lead == 0xf4 && second >= 0x90)) {
            return false;
        }
        for (size_t byte = 0; byte < count; ++byte) {
            if ((static_cast<unsigned char>(text[i++]) & 0xc0) != 0x80) {
                return false;
            }
        }
    }
    return text.find_first_not_of(' ') != std::string_view::npos;
}

bool ValidCommand(std::string_view command) {
    if (command.empty() || command.size() > kMaxCommandBytes ||
        command.front() == ' ' || command.back() == ' ') {
        return false;
    }
    return command.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ '-") ==
               std::string_view::npos &&
           command.find_first_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ") !=
               std::string_view::npos &&
           command.find("  ") == std::string_view::npos;
}

// The request schema is a flat JSON object. Reject nested input before invoking cJSON.
bool IsFlatJson(std::string_view body) {
    bool quoted = false;
    bool escaped = false;
    int depth = 0;
    for (char ch : body) {
        if (ch == '\0') {
            return false;
        }
        if (quoted) {
            if (escaped) {
                escaped = false;
            } else if (ch == '\\') {
                escaped = true;
            } else if (ch == '"') {
                quoted = false;
            }
        } else if (ch == '"') {
            quoted = true;
        } else if (ch == '[' || ch == ']') {
            return false;
        } else if (ch == '{') {
            if (++depth > 1) {
                return false;
            }
        } else if (ch == '}') {
            if (--depth < 0) {
                return false;
            }
        }
    }
    return depth == 0 && !quoted;
}

Phrase ReadDefaultPhrase() {
    void* data = nullptr;
    size_t bytes = 0;
    if (Assets::GetInstance().GetAssetData("index.json", data, bytes)) {
        const Json index(cJSON_ParseWithLength(static_cast<const char*>(data), bytes), cJSON_Delete);
        const auto* model = cJSON_GetObjectItemCaseSensitive(index.get(), "multinet_model");
        const auto* commands = cJSON_GetObjectItemCaseSensitive(model, "commands");
        const cJSON* entry = nullptr;
        cJSON_ArrayForEach(entry, commands) {
            const char* action = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(entry, "action"));
            const char* command = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(entry, "command"));
            const char* text = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(entry, "text"));
            if (action && std::string_view(action) == "wake" && command && text) {
                return {command, text};
            }
        }
    }
    return {CONFIG_CUSTOM_WAKE_WORD, CONFIG_CUSTOM_WAKE_WORD_DISPLAY};
}

esp_err_t WriteOverride(const Phrase* phrase, bool factory_reset) {
    const std::lock_guard<std::mutex> lock(wake_settings_mutex);
    if (factory_reset_pending && !factory_reset) {
        return ESP_ERR_INVALID_STATE;
    }
    nvs_handle_t nvs;
    auto result = nvs_open(kNamespace, NVS_READWRITE, &nvs);
    if (result != ESP_OK) {
        return result;
    }
    if (phrase) {
        const auto serialized = phrase->command + '\n' + phrase->text;
        result = nvs_set_str(nvs, kKey, serialized.c_str());
    } else {
        result = nvs_erase_key(nvs, kKey);
    }
    if (result == ESP_OK || (!phrase && result == ESP_ERR_NVS_NOT_FOUND)) {
        result = nvs_commit(nvs);
    }
    nvs_close(nvs);
    if (factory_reset && result == ESP_OK) {
        factory_reset_pending = true;
    }
    return result;
}

esp_err_t SendJson(httpd_req_t* request, const char* json) {
    httpd_resp_set_type(request, "application/json");
    httpd_resp_set_hdr(request, "Cache-Control", "no-store");
    return httpd_resp_sendstr(request, json);
}

esp_err_t ReadConfig(httpd_req_t* request) {
    const auto override = ReadOverride();
    const auto phrase = override ? *override : ReadDefaultPhrase();
    const Json json(cJSON_CreateObject(), cJSON_Delete);
    if (!cJSON_AddStringToObject(json.get(), "command", phrase.command.c_str()) ||
        !cJSON_AddStringToObject(json.get(), "text", phrase.text.c_str()) ||
        !cJSON_AddBoolToObject(json.get(), "custom", override.has_value())) {
        return httpd_resp_send_500(request);
    }
    const JsonText response(cJSON_PrintUnformatted(json.get()), cJSON_free);
    return response ? SendJson(request, response.get()) : httpd_resp_send_500(request);
}

esp_err_t SaveConfig(httpd_req_t* request) {
    char content_type[32];
    if (httpd_req_get_hdr_value_str(request, "Content-Type", content_type, sizeof(content_type)) != ESP_OK ||
        std::string_view(content_type) != "application/json" ||
        request->content_len == 0 || request->content_len > kMaxBodyBytes) {
        return httpd_resp_send_err(request, HTTPD_400_BAD_REQUEST, "Expected wake word JSON");
    }
    std::string body(request->content_len, '\0');
    size_t received = 0;
    while (received < body.size()) {
        const int bytes = httpd_req_recv(request, body.data() + received, body.size() - received);
        if (bytes <= 0) {
            return httpd_resp_send_err(request, HTTPD_400_BAD_REQUEST, "Incomplete wake word JSON");
        }
        received += bytes;
    }
    const Json json(IsFlatJson(body)
        ? cJSON_ParseWithLengthOpts(body.c_str(), body.size() + 1, nullptr, true) : nullptr, cJSON_Delete);
    if (!cJSON_IsObject(json.get())) {
        return httpd_resp_send_err(request, HTTPD_400_BAD_REQUEST, "Invalid wake word JSON");
    }

    esp_err_t result;
    if (cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(json.get(), "reset"))) {
        result = ClearOverride();
    } else {
        const char* command = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(json.get(), "command"));
        const char* text = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(json.get(), "text"));
        if (!command || !ValidCommand(command) || !text || !ValidLabel(text)) {
            return httpd_resp_send_err(request, HTTPD_400_BAD_REQUEST, "Invalid wake command or name");
        }
        const Phrase phrase{command, text};
        result = WriteOverride(&phrase, false);
    }
    if (result != ESP_OK) {
        ESP_LOGE(kTag, "Cannot save wake word configuration: %s", esp_err_to_name(result));
        return httpd_resp_send_500(request);
    }
    return ReadConfig(request);
}

}  // namespace

std::optional<Phrase> ReadOverride() {
    const std::lock_guard<std::mutex> lock(wake_settings_mutex);
    nvs_handle_t nvs;
    if (nvs_open(kNamespace, NVS_READONLY, &nvs) != ESP_OK) {
        return std::nullopt;
    }
    char data[kMaxCommandBytes + 1 + kMaxTextBytes + 1];
    size_t size = sizeof(data);
    const auto result = nvs_get_str(nvs, kKey, data, &size);
    nvs_close(nvs);
    if (result != ESP_OK || size == 0) {
        return std::nullopt;
    }
    const std::string_view saved(data, size - 1);
    const auto separator = saved.find('\n');
    if (separator == std::string_view::npos) {
        return std::nullopt;
    }
    const auto command = saved.substr(0, separator);
    const auto text = saved.substr(separator + 1);
    if (!ValidCommand(command) || !ValidLabel(text)) {
        return std::nullopt;
    }
    return Phrase{std::string(command), std::string(text)};
}

esp_err_t ClearOverride(bool factory_reset) {
    return WriteOverride(nullptr, factory_reset);
}

void RegisterWakeWordConfigHandlers(httpd_handle_t server) {
    const httpd_uri_t get = {
        .uri = "/wake-word/config",
        .method = HTTP_GET,
        .handler = ReadConfig,
    };
    const httpd_uri_t post = {
        .uri = "/wake-word/config",
        .method = HTTP_POST,
        .handler = SaveConfig,
    };
    ESP_ERROR_CHECK(httpd_register_uri_handler(server, &get));
    ESP_ERROR_CHECK(httpd_register_uri_handler(server, &post));
}

}  // namespace one_g_wake

#endif
