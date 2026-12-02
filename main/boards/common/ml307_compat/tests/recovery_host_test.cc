// Host regression: compile the actual production recovery functions below.
// UART replies and FreeRTOS scheduling are simulated, not hardware acceptance.
#include <algorithm>
#include <cstdint>
#include <functional>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

using EventBits_t = uint32_t;
using EventGroupHandle_t = void*;
using TaskHandle_t = void*;
constexpr EventBits_t BIT8 = 1U << 8;
constexpr EventBits_t AT_EVENT_DATA_AVAILABLE = 1U << 1;
constexpr EventBits_t AT_EVENT_BUFFER_FULL = 1U << 4;
constexpr EventBits_t AT_EVENT_FIFO_OVF = 1U << 5;
constexpr EventBits_t AT_EVENT_BREAK = 1U << 6;
constexpr int ESP_OK = 0;
constexpr bool pdTRUE = true, pdFALSE = false;
constexpr uint32_t portMAX_DELAY = UINT32_MAX;
constexpr uint32_t pdMS_TO_TICKS(uint32_t ms) { return ms; }
constexpr const char* TAG = "AtUart";
template <typename... Args> void fake_log(Args&&...) {}
#define ESP_LOGI(...) fake_log(__VA_ARGS__)
#define ESP_LOGW(...) fake_log(__VA_ARGS__)
#define ESP_LOGE(...) fake_log(__VA_ARGS__)
enum eTaskState { eRunning, eSuspended };

void check(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}
struct Command { int baud; std::string text; size_t timeout; };
struct Reply { bool ok; size_t delay_ms; };
struct Fake {
    int host_baud = 115200;
    uint64_t elapsed_ms = 0;
    std::vector<int> baud_changes;
    std::vector<Command> commands;
    std::vector<std::string> lifecycle;
    std::function<Reply(const Command&)> answer;
    std::function<void()> run_receiver;
    EventBits_t pending_bits = 0;
    bool group_deleted = false;
    eTaskState receiver_state = eRunning;
    int state_polls = 0, rx_reads = 0, parses = 0, urcs = 0;
    bool ipr_ack = true;
    int modem_baud = 921600;
    unsigned response_delay_ms = 20;
    bool dirty_line = true;
} fake;
int event_task_token, receive_task_token, group_token;

int uart_wait_tx_done(int, uint32_t) { return ESP_OK; }
int uart_set_baudrate(int, int baud) {
    fake.host_baud = baud;
    fake.baud_changes.push_back(baud);
    return ESP_OK;
}
void vTaskDelay(uint32_t ticks) {
    fake.elapsed_ms += ticks;
    if (fake.run_receiver) {
        auto run = std::move(fake.run_receiver);
        fake.run_receiver = nullptr;
        run();
    }
}
EventBits_t xEventGroupSetBits(EventGroupHandle_t, EventBits_t bits) {
    check(!fake.group_deleted, "event group used after deletion");
    fake.lifecycle.push_back("stop_requested");
    fake.pending_bits |= bits;
    return fake.pending_bits;
}
EventBits_t xEventGroupWaitBits(EventGroupHandle_t, EventBits_t requested,
                              bool clear, bool all, uint32_t timeout) {
    check(!fake.group_deleted, "event group waited after deletion");
    check(clear && !all && timeout == portMAX_DELAY, "receiver wait semantics changed");
    check(requested & BIT8, "receiver does not wake on stop");
    const auto bits = fake.pending_bits & requested;
    check(bits != 0, "test receiver would block without an event");
    fake.pending_bits &= ~bits;
    fake.lifecycle.push_back("wait_bits");
    return bits;
}
void vTaskSuspend(TaskHandle_t task) {
    check(task == nullptr, "receiver must suspend itself");
    fake.receiver_state = eSuspended;
    fake.lifecycle.push_back("receiver_suspended");
}
eTaskState eTaskGetState(TaskHandle_t task) {
    check(task == &receive_task_token, "unexpected task-state query");
    check(++fake.state_polls < 10, "receiver stop never reached suspension");
    return fake.receiver_state;
}
void vTaskDelete(TaskHandle_t task) {
    if (task == &receive_task_token) {
        check(fake.receiver_state == eSuspended, "receiver deleted while parser may hold locks");
        fake.lifecycle.push_back("delete_receiver");
    } else {
        check(task == &event_task_token, "unexpected task deleted");
        fake.lifecycle.push_back("delete_event");
    }
}
void vEventGroupDelete(EventGroupHandle_t) {
    check(fake.receiver_state == eSuspended, "event group freed before receiver stopped");
    fake.group_deleted = true;
    fake.lifecycle.push_back("delete_group");
}
int uart_driver_delete(int) {
    check(fake.group_deleted, "UART deleted before event group cleanup");
    fake.lifecycle.push_back("delete_uart");
    return ESP_OK;
}
int uart_get_buffered_data_len(int, size_t* available) { *available = 4; return ESP_OK; }
int uart_read_bytes(int, void*, size_t size, uint32_t) { ++fake.rx_reads; return size; }

class AtUart {
public:
    ~AtUart();
    bool DetectBaudRate();
    bool SetBaudRate(int);
    void ReceiveTask();
    bool SendCommand(const std::string& text, size_t timeout = 1000) {
        const Command command{fake.host_baud, text, timeout};
        fake.commands.push_back(command);
        if (fake.answer) {
            const auto reply = fake.answer(command);
            fake.elapsed_ms += std::min(timeout, reply.delay_ms);
            return reply.ok && reply.delay_ms <= timeout;
        }
        if (command.baud != fake.modem_baud) {
            fake.dirty_line = true;
            fake.elapsed_ms += timeout;
            return false;
        }
        if (text.rfind("\r\n", 0) == 0) fake.dirty_line = false;
        if (fake.dirty_line || timeout < fake.response_delay_ms) {
            fake.elapsed_ms += timeout;
            return false;
        }
        if (text.rfind("AT+IPR=", 0) == 0) {
            fake.modem_baud = std::stoi(text.substr(7));
            fake.elapsed_ms += fake.ipr_ack ? fake.response_delay_ms : timeout;
            return fake.ipr_ack;
        }
        fake.elapsed_ms += fake.response_delay_ms;
        return text == "AT" || text == "\r\nAT";
    }
    bool ParseResponse() { ++fake.parses; return false; }
    void HandleUrc(const std::string&, const std::vector<int>&) { ++fake.urcs; }
    TaskHandle_t event_task_handle_ = nullptr;
    TaskHandle_t receive_task_handle_ = nullptr;
    EventGroupHandle_t event_group_handle_ = nullptr;
    bool initialized_ = false;
    int uart_num_ = 1, baud_rate_ = 115200;
    std::string rx_buffer_;
};

#include "../at_uart_recovery.inc"

void check_commands(const std::vector<Command>& expected) {
    check(fake.commands.size() == expected.size(), "unexpected command count");
    for (size_t i = 0; i < expected.size(); ++i) {
        check(fake.commands[i].baud == expected[i].baud, "unexpected command baud");
        check(fake.commands[i].text == expected[i].text, "unexpected command text");
        check(fake.commands[i].timeout == expected[i].timeout, "unexpected command timeout");
    }
}
void warm_start_fast_replies() {
    for (unsigned delay : {1U, 20U, 50U}) {
        fake = Fake{};
        fake.response_delay_ms = delay;
        AtUart uart;
        check(uart.SetBaudRate(921600), "warm start failed at retained modem baud");
        check(fake.baud_changes == std::vector<int>{921600}, "warm start probes wrong baud first");
        check_commands({{921600, "\r\nAT", 50}, {921600, "AT", 50}});
        check(fake.elapsed_ms == 100 + 2 * delay, "fast replies waited for full timeout");
        check(uart.baud_rate_ == 921600, "warm start baud not retained");
    }
}
void warm_start_delayed_replies() {
    for (unsigned delay : {100U, 200U}) {
        fake = Fake{};
        fake.response_delay_ms = delay;
        AtUart uart;
        check(uart.SetBaudRate(921600), "warm start did not retry delayed replies");
        check(fake.baud_changes == std::vector<int>{921600}, "warm retry changed baud too early");
        check_commands({{921600, "\r\nAT", 50}, {921600, "\r\nAT", 200},
                        {921600, "AT", 200}});
        check(fake.elapsed_ms == 150 + 2 * delay, "warm retry timeout budget changed");
        check(uart.baud_rate_ == 921600, "warm delayed baud not committed");
    }
}
void cold_start_and_delayed_replies() {
    for (unsigned delay : {50U, 100U, 200U}) {
        fake = Fake{};
        fake.modem_baud = 115200;
        fake.response_delay_ms = delay;
        AtUart uart;
        check(uart.SetBaudRate(921600), "cold start with delayed replies failed");
        check(fake.baud_changes == std::vector<int>({921600, 115200, 921600}),
              "cold fallback/baud switch order changed");
        std::vector<Command> expected{{921600, "\r\nAT", 50},
                                     {921600, "\r\nAT", 200}, {921600, "\r\nAT", 200},
                                     {115200, "\r\nAT", 50}};
        if (delay > 50) expected.push_back({115200, "\r\nAT", 200});
        expected.push_back({115200, "AT", delay > 50 ? 200U : 50U});
        expected.push_back({115200, "AT+IPR=921600", 1000});
        expected.push_back({921600, "\r\nAT", 50});
        if (delay > 50) expected.push_back({921600, "\r\nAT", 200});
        expected.push_back({921600, "AT", delay > 50 ? 200U : 50U});
        check_commands(expected);
        check(uart.baud_rate_ == 921600, "new baud not committed after verification");
    }
}
void second_at_failure_uses_slow_retry() {
    for (bool after_switch : {false, true}) {
        fake = Fake{};
        size_t calls = 0;
        // Replies are scripted, but the mock always enforces each command's
        // timeout: the delayed second AT must fail its first 50 ms attempt.
        const size_t delayed_call = after_switch ? 5 : 2;
        fake.answer = [&calls, delayed_call](const Command&) {
            return Reply{true, ++calls == delayed_call ? 100U : 20U};
        };
        AtUart uart;
        check(uart.SetBaudRate(after_switch ? 115200 : 921600),
              "second AT timeout did not recover with slow retry");
        std::vector<Command> expected;
        if (after_switch) {
            expected = {{921600, "\r\nAT", 50}, {921600, "AT", 50},
                        {921600, "AT+IPR=115200", 1000}};
        }
        const int baud = after_switch ? 115200 : 921600;
        expected.insert(expected.end(), {{baud, "\r\nAT", 50}, {baud, "AT", 50},
                                         {baud, "\r\nAT", 200}, {baud, "AT", 200}});
        check_commands(expected);
        check(uart.baud_rate_ == baud, "second AT retry committed wrong baud");
    }
}
void replies_beyond_retry_timeout_rejected() {
    for (unsigned delay : {201U, 300U}) {
        fake = Fake{};
        fake.response_delay_ms = delay;
        AtUart uart;
        check(!uart.SetBaudRate(921600), "reply beyond 200 ms accepted by modem mock");
        check(fake.commands.size() == 24, "late-reply scan stopped early");
        check(fake.elapsed_ms == 4000, "late-reply scan did not respect timeout cap");
    }
    fake = Fake{};
    fake.answer = [](const Command&) { return Reply{true, 201}; };
    AtUart uart;
    check(!uart.SetBaudRate(921600), "scripted reply beyond 200 ms accepted by mock");
    check(fake.elapsed_ms == 4000, "scripted replies bypassed timeout accounting");
}
void isolated_ok_rejected() {
    fake = Fake{};
    size_t calls = 0;
    fake.answer = [&calls](const Command& command) {
        return Reply{++calls == 1, command.timeout}; // A stale OK then total silence.
    };
    AtUart uart;
    check(!uart.DetectBaudRate(), "single stale OK accepted as valid modem");
    check(fake.commands[1].text == "AT" && fake.commands[1].timeout == 50,
          "stale OK was not checked with second command at the same timeout");
    check(fake.commands[2].text == "\r\nAT" && fake.commands[2].timeout == 200,
          "stale OK confirmation failure did not enter slow retry");
    check(fake.baud_changes.size() == 8, "scan terminated early on isolated OK");
    check(fake.commands.size() == 25, "isolated OK retry count changed");
}
void lost_ipr_ack() {
    fake = Fake{};
    fake.modem_baud = 115200;
    fake.ipr_ack = false;
    AtUart uart;
    check(uart.SetBaudRate(921600), "lost IPR ACK rejected working new baud");
    check(fake.modem_baud == 921600 && uart.baud_rate_ == 921600, "lost ACK baud mismatch");
    check(fake.commands.back().text == "AT" && fake.commands.back().baud == 921600,
          "new baud not independently verified after lost ACK");
    check(fake.commands[5].text == "AT+IPR=921600" && fake.commands[5].timeout == 1000,
          "IPR command timeout changed");
}
void silent_modem_returns() {
    fake = Fake{};
    fake.answer = [](const Command& command) { return Reply{false, command.timeout}; };
    AtUart uart;
    check(!uart.SetBaudRate(921600), "silent modem incorrectly accepted");
    check(fake.commands.size() == 24, "silent modem retry budget changed");
    check(fake.baud_changes.size() == 8, "silent scan did not finish supported rates");
    for (size_t rate = 0; rate < fake.baud_changes.size(); ++rate) {
        for (size_t attempt = 0; attempt < 3; ++attempt) {
            const auto& command = fake.commands[rate * 3 + attempt];
            check(command.baud == fake.baud_changes[rate] && command.text == "\r\nAT",
                  "silent scan command sequence changed");
            check(command.timeout == (attempt == 0 ? 50U : 200U),
                  "silent scan did not use 50/200/200 ms per baud");
        }
    }
    check(fake.elapsed_ms == 4000, "silent scan should take 4000 simulated ms");
}
void failed_new_baud_rejected() {
    fake = Fake{};
    fake.modem_baud = 115200;
    fake.answer = [](const Command& command) {
        return Reply{command.baud == 115200, 100};
    };
    AtUart uart;
    check(!uart.SetBaudRate(921600), "IPR ACK alone accepted unresponsive new baud");
    check(uart.baud_rate_ == 115200, "unverified new baud committed");
    const auto size = fake.commands.size();
    check(fake.commands[size - 3].timeout == 50 && fake.commands[size - 2].timeout == 200 &&
          fake.commands[size - 1].timeout == 200, "new baud retry budget changed");
}
void receiver_stop_priority() {
    fake = Fake{};
    fake.pending_bits = BIT8 | AT_EVENT_DATA_AVAILABLE | AT_EVENT_FIFO_OVF |
                        AT_EVENT_BUFFER_FULL | AT_EVENT_BREAK;
    AtUart uart;
    uart.ReceiveTask();
    check(fake.receiver_state == eSuspended, "receiver did not suspend on stop");
    check(fake.rx_reads == 0 && fake.parses == 0 && fake.urcs == 0,
          "receiver parsed/called back after stop request");
    check(fake.lifecycle == std::vector<std::string>({"wait_bits", "receiver_suspended"}),
          "receiver accessed event group after suspension or sent unsafe ACK");
}
void destructor_waits_for_receiver() {
    fake = Fake{};
    {
        AtUart uart;
        uart.initialized_ = true;
        uart.event_task_handle_ = &event_task_token;
        uart.receive_task_handle_ = &receive_task_token;
        uart.event_group_handle_ = &group_token;
        fake.run_receiver = [&uart]() { uart.ReceiveTask(); };
    }
    check(fake.state_polls >= 2, "destructor did not wait for running receiver");
    check(fake.lifecycle == std::vector<std::string>({"delete_event", "stop_requested",
          "wait_bits", "receiver_suspended", "delete_receiver", "delete_group", "delete_uart"}),
          "destructor cleanup order risks parser locks/event group use-after-free");
}
int main() {
    try {
        warm_start_fast_replies();
        warm_start_delayed_replies();
        cold_start_and_delayed_replies();
        second_at_failure_uses_slow_retry();
        replies_beyond_retry_timeout_rejected();
        isolated_ok_rejected();
        lost_ipr_ack();
        silent_modem_returns();
        failed_new_baud_rejected();
        receiver_stop_priority();
        destructor_waits_for_receiver();
        std::cout << "PASS: 11 recovery scenarios (50 ms fast probe, 200 ms retries, 4000 ms silent scan)\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "FAIL: " << error.what() << '\n';
        return 1;
    }
}
