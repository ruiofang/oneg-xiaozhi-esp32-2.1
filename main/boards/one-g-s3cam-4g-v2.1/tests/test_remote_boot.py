"""Regression checks for the V2.1 captive portal and mutually exclusive controls."""
import os
from pathlib import Path
import re
import subprocess
import tempfile
import unittest

BOARD = Path(__file__).resolve().parents[1]
PROJECT = BOARD.parents[2]


class RemoteBoot(unittest.TestCase):
    def test_wifi_address_on_station_events(self):
        board = (BOARD.parent / "common/wifi_board.cc").read_text()
        start = board.index("    wifi_station.OnConnected(")
        callback = board[start:board.index("    wifi_station.Start();", start)]
        lan = (BOARD / "one_g_lan.cc").read_text()
        show = lan[lan.index("std::string one_g_control::ShowWifiAddress()"):
                   lan.index("cJSON* one_g_control::RemoteStatus()")]
        fixture = r"""
#include <cassert>
#include <cstdio>
#include <functional>
#include <string>
#include "one_g_control.h"
#define CONFIG_BOARD_TYPE_ONE_G_S3CAM_4G_V2_1 1
namespace Lang::Strings { const char* CONNECTED_TO = "Connected "; }
static std::string latest;
static int shown = 0;
struct Display {
    void ShowNotification(const char* s, int ms) { assert(std::string(s) == "Connected home" && ms > 0); }
};
struct OneGLcdDisplay : Display {
    void ShowWifiAddress(const char* ip) { latest = ip; ++shown; }
};
struct Application {
    static Application& GetInstance() { static Application app; return app; }
    std::function<void()> pending;
    void Schedule(std::function<void()> f) { pending = f; }
};
struct WifiStation {
    static WifiStation& GetInstance() { static WifiStation station; return station; }
    bool up = false;
    bool IsConnected() { return up; }
    std::function<void(const std::string&)> event;
    void OnConnected(std::function<void(const std::string&)> f) { event = f; }
};
struct Board {
    static Board& GetInstance() { static Board board; return board; }
    Display* GetDisplay() { static OneGLcdDisplay lcd; return &lcd; }
    void setup() {
        auto& wifi_station = WifiStation::GetInstance();
""" + callback + r"""
    }
};
struct esp_netif_ip_info_t { struct { unsigned addr; } ip; };
static int station, result;
static unsigned ip_address;
constexpr int ESP_OK = 0;
static int* esp_netif_get_handle_from_ifkey(const std::string& key) {
    assert(key == "WIFI_STA_DEF"); return station ? &station : nullptr;
}
static int esp_netif_get_ip_info(int*, esp_netif_ip_info_t* info) {
    info->ip.addr = ip_address; return result;
}
#define IPSTR "%u.%u.%u.%u"
#define IP2STR(p) (p)->addr >> 24, ((p)->addr >> 16) & 255, ((p)->addr >> 8) & 255, (p)->addr & 255
""" + show + r"""
int main() {
    Board::GetInstance().setup();
    auto& wifi = WifiStation::GetInstance();
    auto& app = Application::GetInstance();
    wifi.up = true;
    wifi.event("home");
    assert(!shown && app.pending);
    app.pending();                         // station missing
    station = 1;
    app.pending();                         // 0.0.0.0
    ip_address = 0xc0a80164;
    result = 1; app.pending();             // netif error
    result = 0; wifi.up = false; app.pending();
    assert(!shown);
    wifi.up = true; wifi.event("home"); app.pending();
    assert(shown == 1 && latest == "192.168.1.100");
    wifi.event("home");
    ip_address = 0x0a01021b;               // changed while queued
    app.pending();
    assert(shown == 2 && latest == "10.1.2.27");
    assert(one_g_control::ShowWifiAddress() == latest && shown == 3);
}
"""
        with tempfile.TemporaryDirectory() as temp:
            program = Path(temp) / "wifi-ip"
            subprocess.run([os.getenv("CXX", "c++"), "-std=c++17", "-Wall", "-Werror",
                            "-I", BOARD, "-x", "c++", "-", "-o", program],
                           input=fixture, text=True, check=True)
            subprocess.run([program], check=True)

    def test_service_selection_at_boot(self):
        # Exercise the actual constructor decision and StartNetwork(), even if
        # the network layer were to return from AP setup in a future version.
        source = (BOARD / "one_g_s3cam_board.cc").read_text()
        service = source[source.index("    enum class RemoteService"):source.index("    const one_g_hardware::LcdProfile")]
        start = source.index("    void StartNetwork() override")
        method = source[start:source.index("\n    }", start) + 6]
        start = source.index("        if (!hardware_.use_modem", source.index("    OneGS3CamBoard() :"))
        init = source[start:source.index("        InitializeI2c();", start)]
        fixture = """
#include <cassert>
#include <string>
static int web, ble, released, network;
static bool forced, saved, bt, pin;
struct Settings {
    explicit Settings(const char* ns) { assert(std::string(ns) == "wifi"); }
    int GetInt(const char* key) const { assert(std::string(key) == "force_ap"); return forced; }
};
struct SsidManager {
    static SsidManager GetInstance() { return {}; }
    std::string GetSsidList() { return saved ? "ssid" : ""; }
};
namespace one_g_servo {
    struct Config { bool bluetooth; int pin; };
    Config GetRemoteConfig() { return {bt, pin ? 100001 : 0}; }
}
namespace one_g_control {
    void StartLan() { assert(network == 1); ++web; }
    void StartBluetooth() { assert(network == 1); ++ble; }
    void ReleaseBluetoothMemory() { assert(network == 0); ++released; }
}
void StartOneGInputs() { assert(network == 0); }
void EnableOneGInputActions() { assert(network == 1); }
struct DualNetworkBoard { virtual void StartNetwork() { ++network; } };
struct Board : DualNetworkBoard {
    struct { bool use_modem; } hardware_;
    """ + service + method + """
    Board(bool modem) : hardware_{modem} {
        """ + init + """
    }
};
int main() {
    for (int mask = 0; mask < 32; ++mask) {
        web = ble = released = network = 0;
        forced = mask & 1; saved = mask & 2; bt = mask & 4; pin = mask & 8;
        const bool modem = mask & 16;
        Board device(modem);
        assert(web == 0 && ble == 0);
        device.StartNetwork();
        const bool enabled = !modem && !forced && saved && pin;
        assert(network == 1 && web == (enabled && !bt) && ble == (enabled && bt));
        assert(released == !ble);
    }
}
"""
        with tempfile.TemporaryDirectory() as temp:
            program = Path(temp) / "boot"
            subprocess.run([os.getenv("CXX", "c++"), "-std=c++17", "-Wall", "-Werror",
                            "-x", "c++", "-", "-o", program], input=fixture, text=True, check=True)
            subprocess.run([program], check=True)

    def test_captive_portal_routes_fit(self):
        build = Path(os.getenv("BUILD_DIR", PROJECT / "build"))
        generated = build / "one_g_wifi_portal" / "wifi_configuration_ap.cc"
        if not generated.is_file():
            self.skipTest("Run idf.py build first")
        portal = generated.read_text()
        capacity = int(re.search(r"config.max_uri_handlers = (\d+);", portal)[1])
        # The redirect loop registers one entry per captive portal probe.
        probes = portal.split("captive_portal_urls", 1)[1].split("};", 1)[0].count('"/')
        self.assertGreater(probes, 0)
        count = portal.count("httpd_register_uri_handler(") - 1 + probes
        for source in ("wifi_compat/provisioning.inc", "one_g_hardware_config.cc",
                       "one_g_servo_config.cc", "one_g_wake_word_config.cc"):
            count += (BOARD / source).read_text().count("httpd_register_uri_handler(")
        count += (BOARD / "one_g_firmware_portal.cc").read_text().count('.uri = "/firmware/')
        self.assertLessEqual(count, capacity, f"AP needs {count} HTTP handlers, only {capacity} configured")
        lan = (BOARD / "one_g_lan.cc").read_text()
        self.assertEqual(re.findall(r'\.uri = "([^"]+)"', lan), ["/", "/session", "/command"])
        for route in ('"/session"', '"/command"'):
            self.assertNotIn(route, portal)


if __name__ == "__main__":
    unittest.main()
