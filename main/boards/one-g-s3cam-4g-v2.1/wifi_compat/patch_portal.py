"""Adapt the esp-wifi-connect 2.6.2 captive portal for this board's page."""

import argparse
from pathlib import Path

DEFAULT_TX_POWER = 18 * 4  # ESP-IDF uses units of 0.25 dBm.


def replace_once(source, old, new):
    if source.count(old) != 1:
        raise ValueError(f"Expected one occurrence of {old!r} in the Wi-Fi component")
    return source.replace(old, new, 1)


def replace_block(source, start, end, updated):
    first = source.index(start)
    last = source.index(end, first + len(start))
    return source[:first] + updated + source[last:]


def patch(source):
    # Keep the production AP health/scan diagnostics when the rest of this
    # firmware is built at WARN to fit both control transports in the OTA slot.
    source = '''#include "sdkconfig.h"
#ifdef CONFIG_LOG_DEFAULT_LEVEL_WARN
#define LOG_LOCAL_LEVEL ESP_LOG_INFO
#endif
''' + source
    source = replace_once(source, "#define WIFI_FAIL_BIT      BIT1",
                          "#define WIFI_FAIL_BIT      BIT1\n"
                          "#define WIFI_ASSOCIATED_BIT BIT2")
    source = replace_once(source, "    config.max_uri_handlers = 24;",
                          "    config.max_uri_handlers = 36;\n    config.stack_size = 8192;\n"
                          "    config.lru_purge_enable = true;")
    source = replace_once(source, '#include "ssid_manager.h"', '#include "ssid_manager.h"\n#include "provisioning.inc"')
    source = replace_once(source, '_binary_wifi_configuration_html_start', '_binary_one_g_provisioning_html_start')
    source = replace_once(source, '            httpd_resp_send(req, index_html_start, strlen(index_html_start));',
                          '            httpd_resp_set_hdr(req, "Cache-Control", "no-store");\n'
                          '            httpd_resp_send(req, index_html_start, strlen(index_html_start));')
    source = replace_once(source, "    // 加载高级配置\n    nvs_handle_t nvs;",
                          f"    // 加载高级配置\n    max_tx_power_ = {DEFAULT_TX_POWER};\n    nvs_handle_t nvs;")
    source = replace_block(source, "        // 读取WiFi功率", "        // 读取BSSID记忆设置",
                           '''        // 读取WiFi功率
        nvs_get_i8(nvs, "max_tx_power", &max_tx_power_);

''')
    source = replace_once(source, "    }\n}\n\nvoid WifiConfigurationAp::StartWebServer()",
                          '''    }
    if (max_tx_power_ < 8 || max_tx_power_ > 84) {
        ESP_LOGW(TAG, "Invalid saved TX limit %d, using board default", max_tx_power_);
        max_tx_power_ = ''' + str(DEFAULT_TX_POWER) + ''';
    }
    BeginApRadio(wifi_config, max_tx_power_);
}

void WifiConfigurationAp::StartWebServer()''')
    source = replace_once(source, '                err = nvs_set_i8(nvs, "max_tx_power", this_->max_tx_power_);',
                          '''                radio.power.store(this_->max_tx_power_);
                err = nvs_set_i8(nvs, "max_tx_power", this_->max_tx_power_);''')
    source = replace_block(source, "        // 读取OTA URL", "        // 读取WiFi功率",
                           '''        size_t ota_url_size = 0;
        ota_url_.clear();
        if (nvs_get_str(nvs, "ota_url", nullptr, &ota_url_size) == ESP_OK && ota_url_size > 0) {
            std::string saved_url(ota_url_size, '\\0');
            if (nvs_get_str(nvs, "ota_url", saved_url.data(), &ota_url_size) == ESP_OK) {
                saved_url.resize(ota_url_size - 1);
                ota_url_ = std::move(saved_url);
            }
        }

''')
    source = replace_once(source, '''            if (!this_->ota_url_.empty()) {
                cJSON_AddStringToObject(json, "ota_url", this_->ota_url_.c_str());
            }''', '''            const char* url = this_->ota_url_.empty() ? CONFIG_ONE_G_OTA_URL : this_->ota_url_.c_str();
            cJSON_AddStringToObject(json, "ota_url", url);
            uint8_t ota_auto = 1;
            nvs_handle_t nvs;
            if (nvs_open("wifi", NVS_READONLY, &nvs) == ESP_OK) {
                nvs_get_u8(nvs, "ota_auto", &ota_auto);
                nvs_close(nvs);
            }
            cJSON_AddBoolToObject(json, "ota_auto", ota_auto != 0);''')
    source = replace_block(source, "            // 保存OTA URL", "            // 保存WiFi功率",
                           '''            const auto* ota_url = cJSON_GetObjectItemCaseSensitive(json, "ota_url");
            const auto* ota_auto = cJSON_GetObjectItemCaseSensitive(json, "ota_auto");
            if ((ota_url && !cJSON_IsString(ota_url)) || (ota_auto && !cJSON_IsBool(ota_auto))) {
                nvs_close(nvs);
                cJSON_Delete(json);
                return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Invalid OTA configuration");
            }

''')
    source = replace_once(source, '''            // 提交更改
            err = nvs_commit(nvs);
            nvs_close(nvs);
            cJSON_Delete(json);''', '''            const char* url = cJSON_GetStringValue(ota_url);
            if (url && strcmp(url, CONFIG_ONE_G_OTA_URL) == 0) {
                url = "";
            }
            err = url ? nvs_set_str(nvs, "ota_url", url) : ESP_OK;
            if (err == ESP_OK && ota_auto) {
                err = nvs_set_u8(nvs, "ota_auto", cJSON_IsTrue(ota_auto) ? 1 : 0);
            }
            if (err == ESP_OK) {
                err = nvs_commit(nvs);
            }
            if (err == ESP_OK && url) {
                this_->ota_url_ = url;
            }
            nvs_close(nvs);
            cJSON_Delete(json);''')
    source = replace_block(source, "    StartAccessPoint();", "std::string WifiConfigurationAp::GetSsid()",
                           '''#ifdef CONFIG_LOG_DEFAULT_LEVEL_WARN
    esp_log_level_set(kApTag, ESP_LOG_INFO);
    esp_log_level_set(TAG, ESP_LOG_INFO);
#endif
    WaitForApPower();
    StartAccessPoint();
    {
        const std::lock_guard<std::mutex> lock(mutex_);
        ap_records_.clear();
        provisioning_initial_scan_pending = true;
        provisioning_scanning = false;
        provisioning_scan_failed = false;
    }
    // Release idle upload sessions even while the radio is idle.
    const esp_timer_create_args_t timer_args = {
        .callback = [](void*) { IsOneGFirmwareUploadActive(); },
        .name = "portal_upload",
        .skip_unhandled_events = true
    };
    ESP_ERROR_CHECK(esp_timer_create(&timer_args, &scan_timer_));
    ESP_ERROR_CHECK(esp_timer_start_periodic(scan_timer_, 5 * 1000000));
    StartWebServer();
}

''')
    # This S3 board derives the AP SSID from esp_read_mac without the driver.
    source = replace_block(source, "    // Initialize the WiFi stack in Access Point mode", "    // Get the SSID", "")
    source = replace_once(source, "    wifi_config.ap.max_connection = 4;",
                          "    wifi_config.ap.max_connection = 4;\n"
                          "    wifi_config.ap.channel = PickProvisioningChannel();")
    # Apply the saved power limit on every radio start, including recovery.
    source = replace_block(source, "    // Start the WiFi Access Point", "    // 加载高级配置", "")
    source = replace_once(source, "    if (event_id == WIFI_EVENT_AP_STACONNECTED) {",
                          '''    if (event_id == WIFI_EVENT_AP_START) {
        radio.up.store(true);
        ESP_LOGI(TAG, "SoftAP start event received");
    } else if (event_id == WIFI_EVENT_AP_STOP) {
        radio.up.store(false);
        ESP_LOGW(TAG, "SoftAP stop event received");
    } else if (event_id == WIFI_EVENT_AP_STACONNECTED) {
        radio.client_seen.store(true);''')
    source = replace_once(source, "    ap_netif_ = esp_netif_create_default_wifi_ap();",
                          "    ap_netif_ = esp_netif_create_default_wifi_ap();\n"
                          "    provisioning_sta_netif = esp_netif_create_default_wifi_sta();\n"
                          '    ESP_LOGI(TAG, "Provisioning AP and STA DHCP interfaces ready");')
    source = replace_once(source, "    esp_wifi_stop();\n    esp_wifi_deinit();",
                          "    esp_wifi_stop();\n"
                          "    if (provisioning_sta_netif) {\n"
                          "        esp_netif_destroy_default_wifi(provisioning_sta_netif);\n"
                          "        provisioning_sta_netif = nullptr;\n"
                          "    }\n    esp_wifi_deinit();")
    source = replace_block(source, "            auto ssid_list =", "        },\n        .user_ctx = NULL",
                          '''            const auto ssid_list = [] {
                std::lock_guard<std::mutex> lock(saved_wifi_mutex);
                return SsidManager::GetInstance().GetSsidList();
            }();
            const std::unique_ptr<cJSON, decltype(&cJSON_Delete)> json(cJSON_CreateArray(), cJSON_Delete);
            if (!json) {
                return httpd_resp_send_500(req);
            }
            for (const auto& item : ssid_list) {
                cJSON_AddItemToArray(json.get(), cJSON_CreateString(item.ssid.c_str()));
            }
            const std::unique_ptr<char, decltype(&cJSON_free)> text(cJSON_PrintUnformatted(json.get()), cJSON_free);
            return text ? SendProvisioningJson(req, text.get()) : httpd_resp_send_500(req);
''')
    for call in ("SetDefaultSsid(index)", "RemoveSsid(index)"):
        line = f"                SsidManager::GetInstance().{call};"
        source = replace_once(source, line, f"                std::lock_guard<std::mutex> lock(saved_wifi_mutex);\n{line}")
    source = replace_block(source, "            std::lock_guard<std::mutex> lock(this_->mutex_);",
                           "        },\n        .user_ctx = this",
                           '''            std::vector<wifi_ap_record_t> records;
            bool scanning;
            bool scan_failed;
            {
                const std::lock_guard<std::mutex> lock(this_->mutex_);
                if (provisioning_initial_scan_pending && !this_->is_connecting_ && !IsProvisioningActive()) {
                    StartProvisioningScan();
                }
                records = this_->ap_records_;
                scanning = provisioning_scanning;
                scan_failed = provisioning_scan_failed;
            }
            const std::unique_ptr<cJSON, decltype(&cJSON_Delete)> json(cJSON_CreateObject(), cJSON_Delete);
            if (!json) {
                return httpd_resp_send_500(req);
            }
            bool support_5g = false;
#ifdef CONFIG_SOC_WIFI_SUPPORT_5G
            support_5g = true;
#endif
            cJSON_AddBoolToObject(json.get(), "support_5g", support_5g);
            cJSON_AddBoolToObject(json.get(), "scanning", scanning);
            cJSON_AddBoolToObject(json.get(), "scan_failed", scan_failed);
            auto* aps = cJSON_AddArrayToObject(json.get(), "aps");
            if (!aps) {
                return httpd_resp_send_500(req);
            }
            for (const auto& ap : records) {
                auto* entry = cJSON_CreateObject();
                if (!entry) {
                    return httpd_resp_send_500(req);
                }
                cJSON_AddItemToArray(aps, entry);
                cJSON_AddStringToObject(entry, "ssid", reinterpret_cast<const char*>(ap.ssid));
                cJSON_AddNumberToObject(entry, "rssi", ap.rssi);
                cJSON_AddNumberToObject(entry, "authmode", ap.authmode);
            }
            const std::unique_ptr<char, decltype(&cJSON_free)> text(cJSON_PrintUnformatted(json.get()), cJSON_free);
            return text ? SendProvisioningJson(req, text.get()) : httpd_resp_send_500(req);
''')
    source = replace_block(source, "    // Register the form submission", "    // Register the done.html page",
                           '''    const httpd_uri_t refresh_scan = {
        .uri = "/scan",
        .method = HTTP_POST,
        .handler = [](httpd_req_t* req) -> esp_err_t {
            if (req->content_len != 0) {
                return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Unexpected scan request body");
            }
            auto* self = static_cast<WifiConfigurationAp*>(req->user_ctx);
            bool started;
            {
                const std::lock_guard<std::mutex> lock(self->mutex_);
                started = !self->is_connecting_ && !IsProvisioningActive() && StartProvisioningScan();
            }
            return SendProvisioningJson(req, started ? R"({"success":true})" : R"({"success":false})");
        },
        .user_ctx = this
    };
    ESP_ERROR_CHECK(httpd_register_uri_handler(server_, &refresh_scan));
    RegisterProvisioningHandlers(server_, this);

''')
    source = replace_once(source, '''        .uri = "/reboot",
        .method = HTTP_POST,
        .handler = [](httpd_req_t *req) -> esp_err_t {''', '''        .uri = "/reboot",
        .method = HTTP_POST,
        .handler = [](httpd_req_t *req) -> esp_err_t {
            if (IsOneGFirmwareUploadActive()) {
                httpd_resp_set_status(req, "409 Conflict");
                return httpd_resp_sendstr(req, "Firmware upload in progress");
            }
            if (IsProvisioningActive()) {
                httpd_resp_set_status(req, "409 Conflict");
                return httpd_resp_sendstr(req, "Wi-Fi connection in progress");
            }''')
    source = replace_block(source, "            int ret = httpd_req_recv(req, buf, buf_len);",
                           "            // 解析JSON数据",
                           '''            size_t received = 0;
            while (received < buf_len) {
                const int ret = httpd_req_recv(req, buf + received, buf_len - received);
                if (ret <= 0) {
                    free(buf);
                    if (ret == HTTPD_SOCK_ERR_TIMEOUT) {
                        httpd_resp_send_408(req);
                    } else {
                        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Failed to receive request");
                    }
                    return ESP_FAIL;
                }
                received += ret;
            }
            buf[received] = '\\0';

''')
    source = replace_block(source, "bool WifiConfigurationAp::ConnectToWifi(", "void WifiConfigurationAp::Save(",
                           '''bool WifiConfigurationAp::ConnectToWifi(const std::string& ssid, const std::string& password) {
    wifi_config_t config{};
    if (ssid.empty() || ssid.size() > sizeof(config.sta.ssid) || password.size() > sizeof(config.sta.password)) {
        return false;
    }
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (is_connecting_) {
            return false;
        }
        is_connecting_ = true;
        provisioning_associated.store(false);
        provisioning_disconnect_reason.store(0);
        provisioning_retrying.store(false);
        int best_rssi = INT8_MIN;
        for (const auto& ap : ap_records_) {
            if (ap.primary && ssid == reinterpret_cast<const char*>(ap.ssid) && ap.rssi > best_rssi &&
                (ap.authmode == WIFI_AUTH_OPEN) == password.empty()) {
                config.sta.channel = ap.primary;
                best_rssi = ap.rssi;
            }
        }
        esp_wifi_scan_stop();
    }

    esp_wifi_disconnect();
    memcpy(config.sta.ssid, ssid.data(), ssid.size());
    memcpy(config.sta.password, password.data(), password.size());
    config.sta.pmf_cfg.capable = true;
#if CONFIG_ESP_WIFI_ENABLE_SAE_H2E
    config.sta.sae_pwe_h2e = WPA3_SAE_PWE_BOTH;
#endif
    constexpr int max_attempts = 3;
    constexpr EventBits_t final_events = WIFI_CONNECTED_BIT | WIFI_FAIL_BIT;
    constexpr EventBits_t all_events = final_events | WIFI_ASSOCIATED_BIT;
    constexpr TickType_t total_timeout = pdMS_TO_TICKS(75000);
    const TickType_t started = xTaskGetTickCount();
    const auto wait_for = [&](EventBits_t events, TickType_t timeout) {
        const TickType_t elapsed = xTaskGetTickCount() - started;
        const TickType_t remaining = elapsed < total_timeout ? total_timeout - elapsed : 0;
        return xEventGroupWaitBits(event_group_, events, pdFALSE, pdFALSE, std::min(timeout, remaining));
    };
    bool connected = false;
    bool dhcp_retried = false;
    for (int attempt = 1; attempt <= max_attempts; ++attempt) {
        config.sta.scan_method = attempt == 1 && config.sta.channel ? WIFI_FAST_SCAN : WIFI_ALL_CHANNEL_SCAN;
        if (attempt == max_attempts) {
            config.sta.channel = 0;
        }
        provisioning_associated.store(false);
        provisioning_disconnect_reason.store(0);
        xEventGroupClearBits(event_group_, all_events);
        ESP_LOGI(TAG, "Provisioning attempt %d/%d, channel hint=%u", attempt, max_attempts,
                 static_cast<unsigned>(config.sta.channel));
        esp_err_t result = esp_wifi_set_config(WIFI_IF_STA, &config);
        if (result == ESP_OK) {
            result = esp_wifi_connect();
        }
        if (result == ESP_OK) {
            EventBits_t bits = wait_for(all_events, pdMS_TO_TICKS(15000));
            if ((bits & WIFI_ASSOCIATED_BIT) && !(bits & final_events)) {
                bits = wait_for(final_events, pdMS_TO_TICKS(20000));
                if (!(bits & final_events) && !dhcp_retried &&
                    xTaskGetTickCount() - started < total_timeout) {
                    dhcp_retried = true;
                    RetryProvisioningDhcp();
                    bits = wait_for(final_events, pdMS_TO_TICKS(12000));
                }
            }
            connected = (bits & WIFI_CONNECTED_BIT) != 0 && (bits & WIFI_FAIL_BIT) == 0;
            const int reason = provisioning_disconnect_reason.load();
            if (connected || !RetryableProvisioningFailure(reason)) {
                break;
            }
            ESP_LOGW(TAG, "Provisioning attempt %d interrupted: reason=%d", attempt, reason);
        } else {
            ESP_LOGW(TAG, "Failed to start provisioning connection: %s", esp_err_to_name(result));
            if (result == ESP_ERR_WIFI_PASSWORD) {
                provisioning_disconnect_reason.store(WIFI_REASON_AUTH_FAIL);
            }
            if (result != ESP_ERR_WIFI_STATE) {
                break;
            }
        }
        if (xTaskGetTickCount() - started >= total_timeout) {
            break;
        }
        if (attempt < max_attempts) {
            provisioning_retrying.store(true);
            provisioning_associated.store(false);
            vTaskDelay(pdMS_TO_TICKS(300));
        }
    }
    if (!connected) {
        ESP_LOGW(TAG, "Provisioning failed: associated=%d, disconnect reason=%d",
                 provisioning_associated.load(), provisioning_disconnect_reason.load());
    }
    {
        std::lock_guard<std::mutex> lock(mutex_);
        is_connecting_ = false;
        if (!connected) {
            // Leave SoftAP and its HTTP server running for the next attempt.
            esp_wifi_disconnect();
        }
    }
    // Keep a successful STA link up while the browser displays the result.
    return connected;
}

''')
    source = replace_once(source, "    SsidManager::GetInstance().AddSsid(ssid, password);",
                          '''    const std::lock_guard<std::mutex> lock(saved_wifi_mutex);
    auto& manager = SsidManager::GetInstance();
    manager.AddSsid(ssid, password);
    const auto saved = manager.GetSsidList();
    const auto entry = std::find_if(saved.begin(), saved.end(), [&ssid](const SsidItem& item) {
        return item.ssid == ssid;
    });
    if (entry != saved.begin() && entry != saved.end()) {
        manager.SetDefaultSsid(static_cast<int>(entry - saved.begin()));
    }''')
    source = replace_once(source, '''    } else if (event_id == WIFI_EVENT_STA_CONNECTED) {
        xEventGroupSetBits(self->event_group_, WIFI_CONNECTED_BIT);
    } else if (event_id == WIFI_EVENT_STA_DISCONNECTED) {
        xEventGroupSetBits(self->event_group_, WIFI_FAIL_BIT);
''', '''    } else if (event_id == WIFI_EVENT_STA_CONNECTED) {
        RestoreProvisioningDhcp();
        std::lock_guard<std::mutex> lock(self->mutex_);
        if (self->is_connecting_) {
            provisioning_associated.store(true);
            ESP_LOGI(TAG, "Provisioning STA associated, waiting for DHCP");
            xEventGroupSetBits(self->event_group_, WIFI_ASSOCIATED_BIT);
        }
    } else if (event_id == WIFI_EVENT_STA_DISCONNECTED) {
        const auto* event = static_cast<wifi_event_sta_disconnected_t*>(event_data);
        std::lock_guard<std::mutex> lock(self->mutex_);
        if (self->is_connecting_ && event->reason != WIFI_REASON_ASSOC_LEAVE) {
            provisioning_disconnect_reason.store(event->reason);
            xEventGroupSetBits(self->event_group_, WIFI_FAIL_BIT);
        }
''')
    source = replace_block(source, "    } else if (event_id == WIFI_EVENT_SCAN_DONE) {",
                           "\n    }\n}",
                           '''    } else if (event_id == WIFI_EVENT_SCAN_DONE) {
        const auto* event = static_cast<const wifi_event_sta_scan_done_t*>(event_data);
        const std::lock_guard<std::mutex> lock(self->mutex_);
        if (provisioning_scanning) {
            provisioning_scan_failed = true;
        }
        if (provisioning_scanning && event->status == 0 && !self->is_connecting_) {
            uint16_t count = 0;
            if (esp_wifi_scan_get_ap_num(&count) == ESP_OK) {
                std::vector<wifi_ap_record_t> records(count);
                if (count == 0 || esp_wifi_scan_get_ap_records(&count, records.data()) == ESP_OK) {
                    records.resize(count);
                    self->ap_records_.swap(records);
                    provisioning_scan_failed = false;
                }
            }
        }
        if (provisioning_scanning) {
            ESP_LOGI(TAG, "Portal scan status=%u failed=%d APs=%u", static_cast<unsigned>(event->status),
                     provisioning_scan_failed, static_cast<unsigned>(self->ap_records_.size()));
        }
        esp_wifi_clear_ap_list();
        provisioning_scanning = false;''')
    source = replace_once(source, '''    if (event_id == IP_EVENT_STA_GOT_IP) {
        ip_event_got_ip_t* event = (ip_event_got_ip_t*) event_data;
        ESP_LOGI(TAG, "Got IP:" IPSTR, IP2STR(&event->ip_info.ip));
        xEventGroupSetBits(self->event_group_, WIFI_CONNECTED_BIT);
''', '''    if (event_id == IP_EVENT_STA_GOT_IP) {
        const auto* event = static_cast<ip_event_got_ip_t*>(event_data);
        std::lock_guard<std::mutex> lock(self->mutex_);
        if (self->is_connecting_ && provisioning_associated.load() &&
            event->esp_netif == provisioning_sta_netif && event->ip_info.ip.addr != 0) {
            ESP_LOGI(TAG, "Provisioning STA got IP:" IPSTR, IP2STR(&event->ip_info.ip));
            xEventGroupSetBits(self->event_group_, WIFI_CONNECTED_BIT);
        }
''')
    return source


def patch_station(source):
    source = replace_block(source, "    // 读取配置", "}\n\nWifiStation::~WifiStation()",
                           f"    max_tx_power_ = {DEFAULT_TX_POWER};\n"
                           '''    remember_bssid_ = 0;
    nvs_handle_t nvs;
    const auto err = nvs_open("wifi", NVS_READONLY, &nvs);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Failed to open NVS: %d", err);
        return;
    }
    nvs_get_i8(nvs, "max_tx_power", &max_tx_power_);
    nvs_get_u8(nvs, "remember_bssid", &remember_bssid_);
    nvs_close(nvs);
''')
    source = replace_once(source, '''    ESP_ERROR_CHECK(esp_wifi_start());

    if (max_tx_power_ != 0) {
        ESP_ERROR_CHECK(esp_wifi_set_max_tx_power(max_tx_power_));
    }

    // Setup the timer to scan WiFi''', '''    // Set up the retry timer before STA_START can trigger a scan.''')
    source = replace_once(source, '''    ESP_ERROR_CHECK(esp_timer_create(&timer_args, &timer_handle_));
}''', '''    ESP_ERROR_CHECK(esp_timer_create(&timer_args, &timer_handle_));
    ESP_ERROR_CHECK(esp_wifi_start());
    ESP_ERROR_CHECK(esp_wifi_set_ps(WIFI_PS_NONE));

    if (max_tx_power_ != 0) {
        ESP_ERROR_CHECK(esp_wifi_set_max_tx_power(max_tx_power_));
    }
}''')
    source = replace_once(source, '''void WifiStation::SetPowerSaveMode(bool enabled) {
    ESP_ERROR_CHECK(esp_wifi_set_ps(enabled ? WIFI_PS_MIN_MODEM : WIFI_PS_NONE));
}''', '''void WifiStation::SetPowerSaveMode(bool /*enabled*/) {
    // Keep the station awake for server pushes and wake-word handshakes.
    // The board manages display standby separately.
}''')
    source = replace_block(source, "    auto& ssid_manager = SsidManager::GetInstance();\n    auto ssid_list",
                           "    free(ap_records);",
                           '''    const auto ssid_list = SsidManager::GetInstance().GetSsidList();
    // Try saved networks in preference order, strongest AP first for each SSID.
    for (const auto& saved : ssid_list) {
        for (uint16_t i = 0; i < ap_num; ++i) {
            const auto& ap_record = ap_records[i];
            if (saved.ssid != reinterpret_cast<const char*>(ap_record.ssid)) {
                continue;
            }
            ESP_LOGI(TAG, "Found AP: %s, BSSID: %02x:%02x:%02x:%02x:%02x:%02x, RSSI: %d, Channel: %d, Authmode: %d",
                saved.ssid.c_str(),
                ap_record.bssid[0], ap_record.bssid[1], ap_record.bssid[2],
                ap_record.bssid[3], ap_record.bssid[4], ap_record.bssid[5],
                ap_record.rssi, ap_record.primary, ap_record.authmode);
            WifiApRecord record = {
                .ssid = saved.ssid,
                .password = saved.password,
                .channel = ap_record.primary,
                .authmode = ap_record.authmode
            };
            memcpy(record.bssid, ap_record.bssid, sizeof(record.bssid));
            connect_queue_.push_back(record);
        }
    }
''')
    source = replace_once(source, '''    strcpy((char *)wifi_config.sta.ssid, ap_record.ssid.c_str());
    strcpy((char *)wifi_config.sta.password, ap_record.password.c_str());''', '''    memcpy(wifi_config.sta.ssid, ap_record.ssid.data(),
           std::min(sizeof(wifi_config.sta.ssid), ap_record.ssid.size()));
    memcpy(wifi_config.sta.password, ap_record.password.data(),
           std::min(sizeof(wifi_config.sta.password), ap_record.password.size()));
    wifi_config.sta.pmf_cfg.capable = true;
#if CONFIG_ESP_WIFI_ENABLE_SAE_H2E
    wifi_config.sta.sae_pwe_h2e = WPA3_SAE_PWE_BOTH;
#endif''')
    source = replace_once(source, '''    if (remember_bssid_) {
        wifi_config.sta.channel = ap_record.channel;''', '''    wifi_config.sta.channel = ap_record.channel;
    if (remember_bssid_) {''')
    source = replace_once(source, '''    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_STA, &wifi_config));

    reconnect_count_ = 0;
    ESP_ERROR_CHECK(esp_wifi_connect());''', '''    reconnect_count_ = 0;
    esp_err_t result = esp_wifi_set_config(WIFI_IF_STA, &wifi_config);
    if (result == ESP_OK) {
        result = esp_wifi_connect();
    }
    if (result != ESP_OK) {
        ESP_LOGW(TAG, "Could not start connection to %s: %s", ssid_.c_str(), esp_err_to_name(result));
        connect_queue_.clear();
        esp_timer_start_once(timer_handle_, 1000 * 1000);
    }''')
    source = replace_once(source, '''    ESP_ERROR_CHECK(esp_wifi_sta_get_ap_info(&ap_info));
    return ap_info.rssi;''', '''    return esp_wifi_sta_get_ap_info(&ap_info) == ESP_OK ? ap_info.rssi : INT8_MIN;''')
    source = replace_once(source, '''    ESP_ERROR_CHECK(esp_wifi_sta_get_ap_info(&ap_info));
    return ap_info.primary;''', '''    return esp_wifi_sta_get_ap_info(&ap_info) == ESP_OK ? ap_info.primary : 0;''')
    return replace_once(source, '''        xEventGroupClearBits(this_->event_group_, WIFI_EVENT_CONNECTED);
        if (this_->reconnect_count_ < MAX_RECONNECT_COUNT) {
            esp_wifi_connect();
            this_->reconnect_count_++;
            ESP_LOGI(TAG, "Reconnecting %s (attempt %d / %d)", this_->ssid_.c_str(), this_->reconnect_count_, MAX_RECONNECT_COUNT);
            return;
        }''', '''        const auto* disconnected = static_cast<const wifi_event_sta_disconnected_t*>(event_data);
        const bool had_ip = xEventGroupClearBits(this_->event_group_, WIFI_EVENT_CONNECTED) & WIFI_EVENT_CONNECTED;
        ESP_LOGW(TAG, "Wi-Fi disconnected from %s: reason=%u, rssi=%d, had_ip=%d",
                 this_->ssid_.c_str(), disconnected->reason, disconnected->rssi, had_ip);
        if (this_->reconnect_count_ < MAX_RECONNECT_COUNT) {
            const esp_err_t result = esp_wifi_connect();
            if (result == ESP_OK) {
                this_->reconnect_count_++;
                ESP_LOGI(TAG, "Reconnecting %s (attempt %d / %d)", this_->ssid_.c_str(),
                         this_->reconnect_count_, MAX_RECONNECT_COUNT);
                return;
            }
            ESP_LOGW(TAG, "Could not start Wi-Fi reconnect: %s", esp_err_to_name(result));
        }''')


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--source", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--station", action="store_true")
    args = parser.parse_args()
    adapt = patch_station if args.station else patch
    result = adapt(args.source.read_text(encoding="utf-8"))
    args.output.parent.mkdir(parents=True, exist_ok=True)
    if not args.output.is_file() or args.output.read_text(encoding="utf-8") != result:
        args.output.write_text(result, encoding="utf-8")


if __name__ == "__main__":
    main()
