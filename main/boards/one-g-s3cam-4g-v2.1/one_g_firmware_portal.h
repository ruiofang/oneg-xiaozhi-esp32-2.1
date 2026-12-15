#pragma once

#include <esp_http_server.h>

void RegisterOneGFirmwareHandlers(httpd_handle_t server, bool (*wifi_is_connecting)());
bool IsOneGFirmwareUploadActive();
bool TryStartOneGPortalWifiScan();
bool OneGProvisioningFailed();
void CheckOneGProvisioningAp();
void NotifyOneGProvisioningResult(bool saved);
