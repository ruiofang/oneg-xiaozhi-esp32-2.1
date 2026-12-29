#include "one_g_control.h"
#include "one_g_lcd_display.h"
#include "one_g_servo_config.h"
#include "application.h"
#include "board.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <charconv>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <esp_wifi.h>
#include <esp_http_server.h>
#include <esp_heap_caps.h>
#include <esp_mac.h>
#include <esp_netif.h>
#include <esp_log.h>
#include <esp_random.h>
#include <esp_timer.h>
#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>
#include <lwip/sockets.h>
#include <wifi_station.h>

namespace {
extern const char page_start[] asm("_binary_one_g_control_html_gz_start");
extern const char page_end[] asm("_binary_one_g_control_html_gz_end");
constexpr char kTag[] = "OneGLan";

// Only the LAN HTTP task owns this state. No cookies, URL credentials or CORS.
char session[33]{};
int64_t expires = 0;
int failures = 0;
int64_t retry_after = 0;
uint32_t drive_id = 0;
uint32_t drive_seq = 0;
int64_t drive_deadline = 0;

esp_err_t Send(httpd_req_t* req, const char* body, const char* status = "200 OK") {
    // HTTPD normally writes the status, each header fragment and the body
    // separately. Keep the short control response together on the wire.
    char packet[192];
    int size = snprintf(packet, sizeof(packet),
        "HTTP/1.1 %s\r\nContent-Type: text/plain; charset=utf-8\r\n"
        "Cache-Control: no-store\r\nContent-Length: %u\r\n\r\n%s",
        status, static_cast<unsigned>(strlen(body)), body);
    if (size <= 0 || size >= static_cast<int>(sizeof(packet))) return ESP_FAIL;
    for (int sent = 0; sent < size;) {
        const int n = httpd_send(req, packet + sent, size - sent);
        if (n <= 0) return ESP_FAIL;
        sent += n;
    }
    return ESP_OK;
}

esp_err_t Page(httpd_req_t* req) {
    httpd_resp_set_type(req, "text/html; charset=utf-8");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    httpd_resp_set_hdr(req, "X-Frame-Options", "DENY");
    httpd_resp_set_hdr(req, "Content-Encoding", "gzip");
    return httpd_resp_send(req, page_start, page_end - page_start);
}

esp_err_t Login(httpd_req_t* req) {
    const auto now = esp_timer_get_time();
    if (now < retry_after) return Send(req, "ERR WAIT", "429 Too Many Requests");
    char pin[7]{};
    const auto config = one_g_servo::GetRemoteConfig();
    int number = 0;
    if (config.bluetooth || config.pin < 100000 || req->content_len ||
        httpd_req_get_hdr_value_str(req, "X-ONE-G-Pin", pin, sizeof(pin)) != ESP_OK ||
        strlen(pin) != 6 || std::from_chars(pin, pin + 6, number).ptr != pin + 6 || number != config.pin) {
        if (++failures >= 5) {
            retry_after = now + 30000000;
            failures = 0;
        }
        return Send(req, "ERR PIN", "403 Forbidden");
    }
    failures = 0;
    drive_id = 0;
    std::array<uint8_t, 16> bytes;
    esp_fill_random(bytes.data(), bytes.size());
    for (size_t i = 0; i < bytes.size(); ++i) snprintf(session + i * 2, 3, "%02x", bytes[i]);
    expires = now + 900000000;
    return Send(req, session);
}

// One bounded slot for non-driving actions that use the application's
// positioning planner. Wheel commands never wait for that event loop.
SemaphoreHandle_t done;
bool pending = false;  // HTTP task alone consumes the completion semaphore
std::atomic<bool> lan_running{false};
std::string response;

// Keep the station awake during a drive. Restore the application's latest
// power policy even when a client disappears without sending STOP.
std::mutex ps_mutex;
esp_timer_handle_t restore_timer = nullptr;
int64_t awake_until = 0;
wifi_ps_type_t resume_ps = WIFI_PS_MIN_MODEM;

void KeepAwake() {
    if (!restore_timer) return;
    std::lock_guard<std::mutex> lock(ps_mutex);
    if (!awake_until) {
        if (esp_wifi_get_ps(&resume_ps) != ESP_OK || esp_wifi_set_ps(WIFI_PS_NONE) != ESP_OK) return;
        if (esp_timer_start_once(restore_timer, 1500000) != ESP_OK) {
            esp_wifi_set_ps(resume_ps);
            return;
        }
    }
    awake_until = esp_timer_get_time() + 1500000;
}

void RestorePower(void*) {
    Application::GetInstance().Schedule([] {
        std::lock_guard<std::mutex> lock(ps_mutex);
        const auto remaining = awake_until - esp_timer_get_time();
        if (remaining > 0 && esp_timer_start_once(restore_timer, remaining) == ESP_OK) return;
        awake_until = 0;
        if (esp_wifi_set_ps(resume_ps) != ESP_OK) ESP_LOGW(kTag, "Wi-Fi power restore failed");
    });
}

esp_err_t Command(httpd_req_t* req) {
    char key[sizeof(session)]{};
    char data[21]{};
    if (!session[0] || esp_timer_get_time() >= expires ||
        httpd_req_get_hdr_value_str(req, "X-ONE-G-Key", key, sizeof(key)) != ESP_OK ||
        memcmp(key, session, sizeof(key)) != 0)
        return Send(req, "ERR LOGIN", "403 Forbidden");
    if (!req->content_len || req->content_len >= sizeof(data))
        return Send(req, "ERR SIZE", "400 Bad Request");
    size_t received = 0;
    while (received < req->content_len) {
        const int n = httpd_req_recv(req, data + received, req->content_len - received);
        if (n <= 0) return ESP_FAIL;
        received += n;
    }
    std::string_view text(data, received);
    while (text.ends_with('\r') || text.ends_with('\n')) text.remove_suffix(1);
    const auto now = esp_timer_get_time();
    expires = now + 900000000;
    if (text == "CLOSE") {
        drive_id = 0;
        session[0] = '\0';
        return Send(req, "OK CLOSE");
    }
    if (text == "CFG") {
        // A mutex-protected settings snapshot. No motion planning or UART.
        return Send(req, one_g_control::Execute(text).c_str());
    }
    if (text == "ARM") {
        KeepAwake();
        drive_id = esp_random() | 1u;
        drive_seq = 0;
        drive_deadline = now + one_g_servo::kWebDriveMs * 1000;
        return Send(req, std::to_string(drive_id).c_str());
    }
    if (text == "S") {
        drive_id = 0;  // Invalidate every in-flight renewal before touching UART.
        return Send(req, one_g_control::Execute(text).c_str());
    }
    if (text.starts_with("D ") || text.starts_with("V ")) {
        char token[12]{};
        if (!drive_id || now >= drive_deadline ||
            httpd_req_get_hdr_value_str(req, "X-Drive", token, sizeof(token)) != ESP_OK ||
            token != std::to_string(drive_id))
            return Send(req, "ERR EXPIRED", "409 Conflict");
        // A slow POST may reach us after a newer speed on a second socket.
        // Never apply it, extend the lease or invalidate the newer press.
        // An older cached page can only use unsequenced, serial requests.
        uint32_t seq = 0;
        if (drive_seq || httpd_req_get_hdr_value_len(req, "X-Drive-Seq")) {
            char value[11]{};
            if (httpd_req_get_hdr_value_str(req, "X-Drive-Seq", value, sizeof(value)) != ESP_OK)
                return Send(req, "ERR EXPIRED", "409 Conflict");
            const auto end = value + strlen(value);
            const auto parsed = std::from_chars(value, end, seq);
            if (parsed.ec != std::errc{} || parsed.ptr != end || seq <= drive_seq)
                return Send(req, "ERR EXPIRED", "409 Conflict");
        }
        KeepAwake();
        const auto result = one_g_control::Execute(text, {
            .send_before_us = std::min(drive_deadline, now + 200000),
            .renewal = drive_seq != 0,
        });
        const auto elapsed = esp_timer_get_time() - now;
        if (elapsed > 100000) ESP_LOGW(kTag, "Drive dispatch + UART %ld ms", long(elapsed / 1000));
        if (result.starts_with("OK ")) {
            drive_seq = seq;
            drive_deadline = now + one_g_servo::kWebDriveMs * 1000;
        } else {
            drive_id = 0;
        }
        return Send(req, result.c_str());
    }
    if (pending && xSemaphoreTake(done, 0) != pdTRUE) {
        drive_id = 0;
        return Send(req, "ERR BUSY", "503 Service Unavailable");
    }
    pending = true;
    Application::GetInstance().Schedule([command = std::string(text), now] {
        response = esp_timer_get_time() - now < 200000
            ? one_g_control::Execute(command) : "ERR EXPIRED";
        xSemaphoreGive(done);
    });
    if (xSemaphoreTake(done, pdMS_TO_TICKS(850)) != pdTRUE) {
        drive_id = 0;
        return Send(req, "ERR TIMEOUT", "503 Service Unavailable");
    }
    pending = false;
    if (response.starts_with("ERR")) drive_id = 0;
    return Send(req, response.c_str());
}
}  // namespace

bool one_g_control::LanPowerSave(bool enabled) {
    if (!lan_running) return false;
    std::lock_guard<std::mutex> lock(ps_mutex);
    const auto mode = enabled ? WIFI_PS_MIN_MODEM : WIFI_PS_NONE;
    if (awake_until) resume_ps = mode;
    else if (esp_wifi_set_ps(mode) != ESP_OK) return false;
    return true;
}

void one_g_control::StartLan() {
    const auto config = one_g_servo::GetRemoteConfig();
    if (config.bluetooth || config.pin < 100000) return;
    httpd_config_t settings = HTTPD_DEFAULT_CONFIG();
    settings.max_uri_handlers = 3;
    settings.max_open_sockets = 3; // two bounded renewals and independent STOP
    settings.open_fn = [](httpd_handle_t, int fd) -> esp_err_t {
        int yes = 1;
        if (setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &yes, sizeof(yes)) < 0)
            ESP_LOGW(kTag, "TCP_NODELAY unavailable");
        return ESP_OK;
    };
    settings.lru_purge_enable = true;
    settings.recv_wait_timeout = 2;
    settings.send_wait_timeout = 2;
    settings.stack_size = 6144;  // includes the timed wheel exchange, no new task
    httpd_handle_t server = nullptr;
    done = xSemaphoreCreateBinary();
    if (done && httpd_start(&server, &settings) == ESP_OK) {
        const httpd_uri_t routes[] = {
            {.uri = "/", .method = HTTP_GET, .handler = Page},
            {.uri = "/session", .method = HTTP_POST, .handler = Login},
            {.uri = "/command", .method = HTTP_POST, .handler = Command},
        };
        esp_timer_create_args_t args{};
        args.callback = RestorePower;
        args.name = "lan_power";
        if (esp_timer_create(&args, &restore_timer) != ESP_OK) ESP_LOGW(kTag, "No LAN power timer");
        bool valid = true;
        for (const auto& route : routes) valid &= httpd_register_uri_handler(server, &route) == ESP_OK;
        if (valid) {
            lan_running = true;
            return;
        }
        httpd_stop(server);
        if (restore_timer) esp_timer_delete(restore_timer);
    }
    if (done) vSemaphoreDelete(done);
    ESP_LOGE(kTag, "Cannot start local control page");
}

std::string one_g_control::ShowWifiAddress() {
    // Read the address when the scheduled callback actually runs. A link
    // change in the meantime must not put the previous network's IP onscreen.
    if (!WifiStation::GetInstance().IsConnected()) return {};
    auto* station = esp_netif_get_handle_from_ifkey("WIFI_STA_DEF");
    esp_netif_ip_info_t ip{};
    if (!station || esp_netif_get_ip_info(station, &ip) != ESP_OK || !ip.ip.addr) return {};

    char address[16];
    snprintf(address, sizeof(address), IPSTR, IP2STR(&ip.ip));
    auto* lcd = static_cast<OneGLcdDisplay*>(Board::GetInstance().GetDisplay());
    lcd->ShowWifiAddress(address);
    return address;
}

cJSON* one_g_control::RemoteStatus() {
    const auto config = one_g_servo::GetRemoteConfig();
    auto* info = cJSON_CreateObject();
    cJSON_AddStringToObject(info, "mode", config.bluetooth ? "ble" : "web");
    cJSON_AddBoolToObject(info, "pin_set", config.pin != 0);
    cJSON_AddBoolToObject(info, "lan_running", lan_running.load());
    cJSON_AddBoolToObject(info, "ble_running", BluetoothRunning());
    if (lan_running) {
        const auto address = ShowWifiAddress();
        if (!address.empty()) {
            char url[32];
            snprintf(url, sizeof(url), "http://%s/", address.c_str());
            cJSON_AddStringToObject(info, "url", url);
        }
    } else if (BluetoothRunning()) {
        uint8_t mac[6]{};
        if (esp_read_mac(mac, ESP_MAC_BT) == ESP_OK) {
            char name[16];
            snprintf(name, sizeof(name), "ONE-G-%02X%02X", mac[4], mac[5]);
            cJSON_AddStringToObject(info, "ble_name", name);
        }
    }
    constexpr auto memory = MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT;
    cJSON_AddNumberToObject(info, "internal_free", heap_caps_get_free_size(memory));
    cJSON_AddNumberToObject(info, "internal_min_free", heap_caps_get_minimum_free_size(memory));
    cJSON_AddNumberToObject(info, "psram_free", heap_caps_get_free_size(MALLOC_CAP_SPIRAM));
    return info;
}
