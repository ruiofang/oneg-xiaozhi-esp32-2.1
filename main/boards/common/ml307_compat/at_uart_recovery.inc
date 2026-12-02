// Shared ONE-G startup recovery for esp-ml307 3.3.7. Injected into the original
// translation unit at configure time; managed_components remains untouched.
namespace {
constexpr EventBits_t kUartStopRequested = BIT8;
// Fast first probe; allow more response time only after a failed attempt.
constexpr size_t kAtProbeTimeoutsMs[] = {50, 200, 200};
}

AtUart::~AtUart() {
    if (event_task_handle_) {
        vTaskDelete(event_task_handle_);
        event_task_handle_ = nullptr;
    }
    if (receive_task_handle_) {
        // Ask the receiver to leave its parser/callback locks, then suspend.
        // A task-state barrier also avoids an event-group ACK/free race on SMP.
        xEventGroupSetBits(event_group_handle_, kUartStopRequested);
        while (eTaskGetState(receive_task_handle_) != eSuspended) {
            vTaskDelay(1);
        }
        vTaskDelete(receive_task_handle_);
        receive_task_handle_ = nullptr;
    }
    if (event_group_handle_) {
        vEventGroupDelete(event_group_handle_);
    }
    if (initialized_) {
        uart_driver_delete(uart_num_);
    }
}

bool AtUart::DetectBaudRate() {
    // The modem can remain powered at 921600 while only the ESP32 is flashed.
    // Trying 115200 first sends garbage into that retained AT command line.
    constexpr int baud_rates[] = {921600, 115200, 460800, 230400, 57600, 38400, 19200, 9600};
    for (int rate : baud_rates) {
        if (uart_wait_tx_done(uart_num_, pdMS_TO_TICKS(1000)) != ESP_OK ||
            uart_set_baudrate(uart_num_, rate) != ESP_OK) {
            ESP_LOGW(TAG, "Cannot configure probe baud rate: %d", rate);
            continue;
        }
        vTaskDelay(pdMS_TO_TICKS(50));
        ESP_LOGI(TAG, "Probing modem at %d baud", rate);
        for (size_t timeout_ms : kAtProbeTimeoutsMs) {
            // Complete any partial command left by boot output/wrong baud.
            // Do not flush RX concurrently with ReceiveTask's buffered read.
            if (!SendCommand("\r\nAT", timeout_ms)) {
                continue;
            }
            vTaskDelay(pdMS_TO_TICKS(50));
            // Reject a stray/delayed OK from the previous baud or command.
            if (SendCommand("AT", timeout_ms)) {
                baud_rate_ = rate;
                ESP_LOGI(TAG, "Detected baud rate: %d", rate);
                return true;
            }
        }
    }
    ESP_LOGW(TAG, "No AT response after baud scan; retrying modem initialization");
    return false;
}

bool AtUart::SetBaudRate(int new_baud_rate) {
    if (!DetectBaudRate()) {
        return false;
    }
    if (new_baud_rate == baud_rate_) {
        return true;
    }

    // Some firmware switches speed before its OK can be decoded at the old
    // speed. Verify the new speed instead of treating that timeout as failure.
    const bool acknowledged = SendCommand("AT+IPR=" + std::to_string(new_baud_rate), 1000);
    if (uart_wait_tx_done(uart_num_, pdMS_TO_TICKS(1000)) != ESP_OK ||
        uart_set_baudrate(uart_num_, new_baud_rate) != ESP_OK) {
        return false;
    }
    vTaskDelay(pdMS_TO_TICKS(100));
    for (size_t timeout_ms : kAtProbeTimeoutsMs) {
        if (SendCommand("\r\nAT", timeout_ms)) {
            vTaskDelay(pdMS_TO_TICKS(50));
            if (SendCommand("AT", timeout_ms)) {
                baud_rate_ = new_baud_rate;
                ESP_LOGI(TAG, "Verified baud rate: %d (IPR acknowledged: %d)",
                         new_baud_rate, acknowledged);
                return true;
            }
        }
    }
    ESP_LOGW(TAG, "Cannot confirm baud rate %d; will detect again", new_baud_rate);
    return false;
}

void AtUart::ReceiveTask() {
    while (true) {
        auto bits = xEventGroupWaitBits(event_group_handle_, AT_EVENT_DATA_AVAILABLE | AT_EVENT_FIFO_OVF | AT_EVENT_BUFFER_FULL | AT_EVENT_BREAK | kUartStopRequested, pdTRUE, pdFALSE, portMAX_DELAY);
        if (bits & kUartStopRequested) {
            // Suspend only outside parsing/callbacks and their mutexes.
            // The destructor waits for this state before deleting the task.
            vTaskSuspend(nullptr);
            return;
        }
        if (bits & AT_EVENT_DATA_AVAILABLE) {
            size_t available;
            uart_get_buffered_data_len(uart_num_, &available);
            if (available > 0) {
                // Extend rx_buffer_ and read into buffer
                rx_buffer_.resize(rx_buffer_.size() + available);
                char* rx_buffer_ptr = &rx_buffer_[rx_buffer_.size() - available];
                uart_read_bytes(uart_num_, rx_buffer_ptr, available, portMAX_DELAY);
                while (ParseResponse()) {}
            }
        }
        if (bits & AT_EVENT_FIFO_OVF) {
            ESP_LOGE(TAG, "FIFO overflow");
            HandleUrc("FIFO_OVERFLOW", {});
        }
        if (bits & AT_EVENT_BREAK) {
            ESP_LOGE(TAG, "Break");
        }
        if (bits & AT_EVENT_BUFFER_FULL) {
            ESP_LOGE(TAG, "Buffer full");
        }
    }
}
