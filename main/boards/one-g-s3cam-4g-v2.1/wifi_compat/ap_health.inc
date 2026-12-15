// Included by provisioning.inc. Only the blocking provisioning loop touches
// the radio here. Event handlers publish observations, never restart Wi-Fi.
namespace {
constexpr char kApTag[] = "OneG-AP";
constexpr int kMaxApRecoveries = 2;
constexpr int64_t kFirstChannelUs = 25 * 1000000LL;

struct ProvisioningRadio {
    wifi_config_t config{};
    std::atomic<int8_t> power{0};
    std::atomic<bool> up{false};
    std::atomic<bool> client_seen{false};
    bool initialized = false;
    int64_t started_us = 0;
    int recoveries = 0;
    int faults = 0;
    bool tried_alternate = false;
};

ProvisioningRadio radio;

void WaitForApPower() {
    const auto reason = esp_reset_reason();
    const bool cold = reason == ESP_RST_POWERON || reason == ESP_RST_BROWNOUT ||
                      reason == ESP_RST_PWR_GLITCH || reason == ESP_RST_EXT || reason == ESP_RST_USB;
    ESP_LOGI(kApTag, "reset=%d, settle_ms=%d", static_cast<int>(reason), cold ? 800 : 0);
    if (cold) {
        vTaskDelay(pdMS_TO_TICKS(800));
    }
}

// Read the driver's power limit, not a measurement of radiated power.
// Do not treat a quantized power limit as a radio fault.
bool CheckApConfig(bool report) {
    wifi_config_t actual{};
    uint8_t channel = 0;
    wifi_second_chan_t secondary{};
    int8_t power = 0;
    const auto cfg_err = esp_wifi_get_config(WIFI_IF_AP, &actual);
    const auto ch_err = esp_wifi_get_channel(&channel, &secondary);
    const auto tx_err = esp_wifi_get_max_tx_power(&power);
    const auto& expected = radio.config.ap;
    const auto length = actual.ap.ssid_len ? actual.ap.ssid_len :
        strnlen(reinterpret_cast<const char*>(actual.ap.ssid), sizeof(actual.ap.ssid));
    const bool ssid_matches = length == expected.ssid_len &&
        memcmp(actual.ap.ssid, expected.ssid, expected.ssid_len) == 0;
    const bool valid = cfg_err == ESP_OK && ch_err == ESP_OK && tx_err == ESP_OK &&
        channel == expected.channel && !actual.ap.ssid_hidden &&
        actual.ap.authmode == expected.authmode && ssid_matches;
    if (report) {
        ESP_LOGI(kApTag, "Provisioning AP %s up=%d channel=%u selected=%u hidden=%u beacon_ms=%u "
                 "tx_limit=%d.%02d dBm requested_qdbm=%d config_ok=%d",
                 reinterpret_cast<const char*>(expected.ssid), radio.up.load(), channel, expected.channel,
                 actual.ap.ssid_hidden, actual.ap.beacon_interval, power / 4, (power % 4) * 25,
                 radio.power.load(), valid);
        if (!valid) {
            ESP_LOGW(kApTag, "readback config=%s channel=%s power=%s ssid_match=%d auth=%d",
                     esp_err_to_name(cfg_err), esp_err_to_name(ch_err), esp_err_to_name(tx_err),
                     ssid_matches, actual.ap.authmode);
        }
    }
    return valid;
}

void StartApRadio() {
    radio.started_us = esp_timer_get_time();
    if (!radio.initialized) {
        wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
        const auto init = esp_wifi_init(&cfg);
        if (init != ESP_OK) {
            ESP_LOGE(kApTag, "Wi-Fi init failed: %s", esp_err_to_name(init));
            return;
        }
        radio.initialized = true;
    }
    esp_err_t err = esp_wifi_set_storage(WIFI_STORAGE_RAM);
    if (err == ESP_OK) err = esp_wifi_set_mode(WIFI_MODE_APSTA);
    if (err == ESP_OK) err = esp_wifi_set_config(WIFI_IF_AP, &radio.config);
    if (err == ESP_OK) err = esp_wifi_set_bandwidth(WIFI_IF_AP, WIFI_BW_HT20);
    if (err == ESP_OK) err = esp_wifi_set_bandwidth(WIFI_IF_STA, WIFI_BW_HT20);
    if (err == ESP_OK) err = esp_wifi_set_ps(WIFI_PS_NONE);
    if (err == ESP_OK) err = esp_wifi_start();
    if (err != ESP_OK) {
        ESP_LOGE(kApTag, "Provisioning AP %s start failed: %s",
                 reinterpret_cast<const char*>(radio.config.ap.ssid), esp_err_to_name(err));
        return;
    }
    ESP_ERROR_CHECK_WITHOUT_ABORT(esp_wifi_set_band_mode(WIFI_BAND_MODE_2G_ONLY));
    ESP_ERROR_CHECK_WITHOUT_ABORT(esp_wifi_set_max_tx_power(radio.power.load()));
    CheckApConfig(true);
}

void BeginApRadio(const wifi_config_t& config, int8_t power) {
    radio.config = config;
    radio.power.store(power);
    radio.up.store(false);
    radio.client_seen.store(false);
    radio.initialized = false;
    radio.recoveries = 0;
    radio.faults = 0;
    radio.tried_alternate = false;
    StartApRadio();
}

bool ApBusy() {
    return provisioning_scanning.load() || IsProvisioningActive() || IsOneGFirmwareUploadActive();
}

}  // namespace

void CheckOneGProvisioningAp() {
    // A router connection may move the shared AP+STA channel. Never try to
    // correct that, or disturb a phone reconnecting after a failed submission.
    if (radio.recoveries >= kMaxApRecoveries) {
        return;
    }
    if ((radio.client_seen.load() && radio.up.load()) || ApBusy()) {
        radio.faults = 0;
        return;
    }
    const bool healthy = radio.up.load() && CheckApConfig(false);
    if (healthy) {
        radio.faults = 0;
        if (radio.tried_alternate || esp_timer_get_time() - radio.started_us < kFirstChannelUs) {
            return;
        }
    } else if (!radio.faults) {
        radio.faults = 1;
        if (radio.initialized) CheckApConfig(true);
        return;
    }

    // Recheck just before acting, including clients whose join callback is
    // still queued. Unknown station count is not permission to stop a live AP.
    wifi_sta_list_t clients{};
    const auto result = radio.initialized ? esp_wifi_ap_get_sta_list(&clients) : ESP_ERR_WIFI_NOT_INIT;
    if (result == ESP_OK && clients.num > 0) {
        radio.client_seen.store(true);
        return;
    }
    const bool unavailable = !radio.up.load() &&
        (result == ESP_ERR_WIFI_NOT_INIT || result == ESP_ERR_WIFI_NOT_STARTED ||
         result == ESP_ERR_WIFI_CONN || result == ESP_ERR_WIFI_MODE);
    if (result != ESP_OK && !unavailable) {
        ESP_LOGW(kApTag, "Station count unknown: %s, skipping recovery", esp_err_to_name(result));
        return;
    }
    if (ApBusy() || (radio.client_seen.load() && radio.up.load())) {
        return;
    }
    radio.tried_alternate = true;
    if (healthy) {
        if (!radio.up.load() || radio.client_seen.load()) return;
        // No clients is not proof of failure. Try another channel only once,
        // without stopping the AP, web server, DNS or DHCP.
        const uint8_t current = radio.config.ap.channel;
        const uint8_t next = current == 1 ? 6 : current == 6 ? 11 : 1;
        const auto changed = esp_wifi_set_channel(next, WIFI_SECOND_CHAN_NONE);
        ESP_LOGI(kApTag, "No client yet, channel %u -> %u: %s", current, next, esp_err_to_name(changed));
        if (changed == ESP_OK) radio.config.ap.channel = next;
        CheckApConfig(true);
        return;
    }

    radio.faults = 0;
    ++radio.recoveries;
    ESP_LOGW(kApTag, "AP recovery %d/%d, up=%d", radio.recoveries, kMaxApRecoveries, radio.up.load());
    if (radio.up.load()) {
        if (radio.client_seen.load()) return;
        const auto stopped = esp_wifi_stop();
        if (stopped != ESP_OK && stopped != ESP_ERR_WIFI_NOT_STARTED) {
            ESP_LOGW(kApTag, "Cannot stop AP: %s", esp_err_to_name(stopped));
            return;
        }
        vTaskDelay(pdMS_TO_TICKS(300));
    }
    StartApRadio();
}
