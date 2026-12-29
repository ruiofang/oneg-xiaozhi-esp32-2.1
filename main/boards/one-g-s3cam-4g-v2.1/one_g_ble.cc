#include "sdkconfig.h"
#include "one_g_control.h"

#ifdef CONFIG_BT_NIMBLE_ENABLED
#include "one_g_servo_config.h"
#include "application.h"
#include <atomic>
#include <cstring>
#include <esp_bt.h>
#include <esp_log.h>
#include <esp_mac.h>
#include <esp_timer.h>
#include "nimble/nimble_port.h"
#include "nimble/nimble_port_freertos.h"
#include "host/ble_hs.h"
#include "host/ble_sm.h"
#include "host/util/util.h"
#include "services/gap/ble_svc_gap.h"
#include "services/gatt/ble_svc_gatt.h"

// ESP-IDF's NimBLE examples declare this C entry point locally.
extern "C" void ble_store_config_init(void);

namespace {
constexpr char kTag[] = "OneGBle";
// Nordic UART Service, 6e40000{1,2,3}-b5a3-f393-e0a9-e50e24dcca9e, little endian.
#define NUS_UUID(id) BLE_UUID128_INIT(0x9e,0xca,0xdc,0x24,0x0e,0xe5,0xa9,0xe0,0x93,0xf3,0xa3,0xb5,id,0x00,0x40,0x6e)
const ble_uuid128_t service_id = NUS_UUID(1);
const ble_uuid128_t rx_id = NUS_UUID(2);
const ble_uuid128_t tx_id = NUS_UUID(3);
#undef NUS_UUID
uint16_t tx_handle;
uint8_t address_type;
uint32_t passkey;
std::string config_prefix;
std::atomic<uint32_t> generation{0};
std::atomic<bool> pending{false}, stop_pending{false};
std::atomic<bool> running{false};
bool authenticated = false;

bool Notify(uint16_t connection, std::string text) {
    text += '\n';
    auto* packet = ble_hs_mbuf_from_flat(text.data(), text.size());
    const int result = packet ? ble_gatts_notify_custom(connection, tx_handle, packet) : BLE_HS_ENOMEM;
    if (result) ESP_LOGW(kTag, "BLE notification failed (%d)", result);
    return result == 0;
}

// The host task must not block on UART or retain a queue of stale motion requests.
int Access(uint16_t connection, uint16_t, ble_gatt_access_ctxt* ctx, void*) {
    if (ctx->op != BLE_GATT_ACCESS_OP_WRITE_CHR) return BLE_ATT_ERR_READ_NOT_PERMITTED;
    if (!authenticated) return BLE_ATT_ERR_INSUFFICIENT_AUTHEN;
    char message[20];
    uint16_t size = 0;
    if (OS_MBUF_PKTLEN(ctx->om) > sizeof(message) ||
        ble_hs_mbuf_to_flat(ctx->om, message, sizeof(message), &size) || !size)
        return BLE_ATT_ERR_INVALID_ATTR_VALUE_LEN;
    std::string command(message, size);
    while (!command.empty() && (command.back() == '\r' || command.back() == '\n')) command.pop_back();
    // Layout changes at reboot, but a remote may have saved a new speed.
    // Neither a flash operation nor UART belongs in the NimBLE host task.
    if (command == "CFG") {
        return Notify(connection, config_prefix + std::to_string(one_g_servo::ActiveCarSpeed()))
            ? 0 : BLE_ATT_ERR_INSUFFICIENT_RES;
    }
    const bool stop = command == "S";
    if (stop) {
        if (stop_pending.exchange(true)) return 0;
        ++generation;
    } else if (stop_pending || pending.exchange(true)) {
        Notify(connection, "ERR BUSY");
        return 0;
    }
    const auto epoch = generation.load();
    const auto received = esp_timer_get_time();
    Application::GetInstance().Schedule([connection, command = std::move(command), epoch, received, stop] {
        if (epoch == generation) {
            auto reply = stop || esp_timer_get_time() - received < 200000
                ? one_g_control::Execute(command, {.send_before_us = received + 200000}) : "ERR EXPIRED";
            if (epoch == generation) Notify(connection, std::move(reply));
        }
        (stop ? stop_pending : pending) = false;
    });
    return 0;
}

const ble_gatt_chr_def characteristics[] = {
    {.uuid = &rx_id.u, .access_cb = Access,
     .flags = BLE_GATT_CHR_F_WRITE | BLE_GATT_CHR_F_WRITE_NO_RSP |
              BLE_GATT_CHR_F_WRITE_ENC | BLE_GATT_CHR_F_WRITE_AUTHEN, .min_key_size = 16},
    {.uuid = &tx_id.u, .access_cb = Access,
     .flags = BLE_GATT_CHR_F_NOTIFY | BLE_GATT_CHR_F_NOTIFY_INDICATE_ENC |
              BLE_GATT_CHR_F_NOTIFY_INDICATE_AUTHEN, .min_key_size = 16, .val_handle = &tx_handle},
    {}
};
const ble_gatt_svc_def services[] = {
    {.type = BLE_GATT_SVC_TYPE_PRIMARY, .uuid = &service_id.u, .characteristics = characteristics},
    {}
};

void Advertise();

int GapEvent(ble_gap_event* event, void*) {
    switch (event->type) {
        case BLE_GAP_EVENT_CONNECT: {
            authenticated = false;
            if (event->connect.status) {
                Advertise();
                break;
            }
            // The phone can initiate pairing before our connection callback.
            // Access remains locked until an authenticated ENC_CHANGE event.
            const int result = ble_gap_security_initiate(event->connect.conn_handle);
            if (result && result != BLE_HS_EALREADY) {
                ESP_LOGW(kTag, "Pairing could not start (%d)", result);
                ble_gap_terminate(event->connect.conn_handle, BLE_ERR_AUTH_FAIL);
            }
            break;
        }
        case BLE_GAP_EVENT_PASSKEY_ACTION: {
            ble_sm_io io{};
            io.action = BLE_SM_IOACT_DISP;
            io.passkey = passkey;
            if (event->passkey.params.action != BLE_SM_IOACT_DISP ||
                ble_sm_inject_io(event->passkey.conn_handle, &io)) {
                ESP_LOGW(kTag, "Pairing input unavailable (action %u)", event->passkey.params.action);
                ble_gap_terminate(event->passkey.conn_handle, BLE_ERR_AUTH_FAIL);
            }
            break;
        }
        case BLE_GAP_EVENT_ENC_CHANGE: {
            ble_gap_conn_desc desc{};
            authenticated = !event->enc_change.status &&
                !ble_gap_conn_find(event->enc_change.conn_handle, &desc) &&
                desc.sec_state.encrypted && desc.sec_state.authenticated && desc.sec_state.key_size == 16;
            if (!authenticated) {
                ESP_LOGW(kTag, "Pairing authentication failed (%d)", event->enc_change.status);
                ble_gap_terminate(event->enc_change.conn_handle, BLE_ERR_AUTH_FAIL);
            }
            break;
        }
        case BLE_GAP_EVENT_DISCONNECT:
            if (!authenticated) ESP_LOGW(kTag, "Disconnected before authentication (%d)", event->disconnect.reason);
            ++generation;
            if (authenticated) Application::GetInstance().Schedule(one_g_servo::StopDriveIfConfigured);
            authenticated = false;
            Advertise();
            break;
        case BLE_GAP_EVENT_ADV_COMPLETE:
            Advertise();
            break;
    }
    return 0;
}

void Advertise() {
    ble_hs_adv_fields adv{};
    adv.flags = BLE_HS_ADV_F_DISC_GEN | BLE_HS_ADV_F_BREDR_UNSUP;
    adv.uuids128 = &service_id;
    adv.num_uuids128 = 1;
    adv.uuids128_is_complete = 1;
    ble_hs_adv_fields scan{};
    const char* name = ble_svc_gap_device_name();
    scan.name = reinterpret_cast<const uint8_t*>(name);
    scan.name_len = strlen(name);
    scan.name_is_complete = 1;
    ble_gap_adv_params params{};
    params.conn_mode = BLE_GAP_CONN_MODE_UND;
    params.disc_mode = BLE_GAP_DISC_MODE_GEN;
    params.itvl_min = 480;  // 300 to 400 ms, no background scanning.
    params.itvl_max = 640;
    if (ble_gap_adv_set_fields(&adv) || ble_gap_adv_rsp_set_fields(&scan) ||
        ble_gap_adv_start(address_type, nullptr, BLE_HS_FOREVER, &params, GapEvent, nullptr)) {
        running = false;
        ESP_LOGE(kTag, "Cannot advertise BLE UART");
    } else {
        running = true;
    }
}
}  // namespace

bool one_g_control::BluetoothRunning() { return running.load(); }

void one_g_control::ReleaseBluetoothMemory() {
    const auto err = esp_bt_mem_release(ESP_BT_MODE_BLE);
    if (err != ESP_OK) ESP_LOGW(kTag, "Cannot release BLE memory: %s", esp_err_to_name(err));
}

void one_g_control::StartBluetooth() {
    const auto config = one_g_servo::GetRemoteConfig();
    if (!config.bluetooth || config.pin < 100000) return;
    passkey = config.pin;
    if (nimble_port_init() != ESP_OK) {
        ESP_LOGE(kTag, "Cannot initialize NimBLE");
        return;
    }
    ble_hs_cfg.sync_cb = [] {
        if (!ble_hs_util_ensure_addr(0) && !ble_hs_id_infer_auto(0, &address_type)) Advertise();
    };
    ble_hs_cfg.reset_cb = [](int) {
        ++generation;
        running = false;
        authenticated = false;
        Application::GetInstance().Schedule(one_g_servo::StopDriveIfConfigured);
    };
    ble_hs_cfg.sm_io_cap = BLE_SM_IO_CAP_DISP_ONLY;
    ble_hs_cfg.sm_bonding = 0;
    ble_hs_cfg.sm_mitm = 1;
    ble_hs_cfg.sm_sc = 1;
    // IDF 5.5 checks store capacity on incoming pairing even with runtime
    // bonding off. Without read callbacks it returns ENOTSUP before passkey
    // entry. NVS persistence stays disabled, so this store is RAM only.
    ble_store_config_init();
    config_prefix = Execute("CFG");
    config_prefix.resize(config_prefix.rfind(' ') + 1);
    ble_svc_gap_init();
    ble_svc_gatt_init();
    uint8_t mac[6]{};
    esp_read_mac(mac, ESP_MAC_BT);
    char name[16];
    snprintf(name, sizeof(name), "ONE-G-%02X%02X", mac[4], mac[5]);
    if (ble_svc_gap_device_name_set(name) || ble_gatts_count_cfg(services) || ble_gatts_add_svcs(services)) {
        ESP_LOGE(kTag, "Cannot register BLE UART");
        nimble_port_deinit();
        return;
    }
    nimble_port_freertos_init([](void*) {
        nimble_port_run();
        nimble_port_freertos_deinit();
    });
}
#else
void one_g_control::StartBluetooth() {}
void one_g_control::ReleaseBluetoothMemory() {}
bool one_g_control::BluetoothRunning() { return false; }
#endif
