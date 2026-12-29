#pragma once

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
// Only call from the application thread. One ASCII command, up to 20 bytes.
std::string Execute(std::string_view command);
}
