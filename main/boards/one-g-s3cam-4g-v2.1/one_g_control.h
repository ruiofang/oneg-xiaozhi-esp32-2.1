#pragma once

#include <cstdint>
#include <string>
#include <string_view>

struct cJSON;

namespace one_g_control {
void ReleaseBluetoothMemory();
void StartBluetooth();
bool BluetoothRunning();
void StartLan();
bool LanPowerSave(bool enabled);
// Application thread. Show the current station IP and return it for the control URL.
std::string ShowWifiAddress();
cJSON* RemoteStatus();
// CFG is a local snapshot. Only D/V/S can operate hardware outside the
// application thread. The LAN handler marks repeats of a confirmed press.
struct DriveWindow {
    int64_t send_before_us = 0;
    bool renewal = false;
};
std::string Execute(std::string_view command, DriveWindow window = {});
}
