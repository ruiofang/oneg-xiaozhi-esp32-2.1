#pragma once

#include <esp_http_server.h>

#include <optional>
#include <string>

namespace one_g_wake {

struct Phrase {
    std::string command;
    std::string text;
};

std::optional<Phrase> ReadOverride();
esp_err_t ClearOverride(bool factory_reset = false);
void RegisterWakeWordConfigHandlers(httpd_handle_t server);

}  // namespace one_g_wake
