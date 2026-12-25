/*
 * @Author: 孙士杰 <static_ssj@outlook.com>
 * @Date: 2026-12-24 16:57:53 +08:00
 * @Description: M5Stack Cardputer-Adv USB 串口口袋终端模块（Ctrl+T 切换树莓派 Shell）
 * Copyright (c) 2026 孙士杰 (CoderSSJ). All rights reserved.
 */

#ifndef CARDPUTER_TERMINAL_H
#define CARDPUTER_TERMINAL_H

#include "cardputer_keyboard.h"
#include "display/lcd_display.h"

#include <atomic>
#include <cstdint>
#include <deque>
#include <mutex>
#include <string>

#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

class CardputerTerminal {
public:
    explicit CardputerTerminal(LcdDisplay* display);
    ~CardputerTerminal();

    CardputerTerminal(const CardputerTerminal&) = delete;
    CardputerTerminal& operator=(const CardputerTerminal&) = delete;

    // Enter / exit USB pocket terminal mode
    bool Start();
    void Stop();
    bool IsActive() const { return active_.load(); }

    // Handle a keyboard event while terminal is active.
    // Returns false when the user requests to exit terminal mode (Ctrl+T or Opt+Esc).
    bool HandleKeyEvent(const KeyEvent& event, uint8_t modifier_mask);

private:
    enum class AnsiState : uint8_t {
        kNormal = 0,
        kEsc,
        kCsi,
        kOsc,
        kOscEsc,
    };

    static constexpr int kMaxCols = 31;
    static constexpr int kVisibleRows = 7;
    static constexpr size_t kMaxHistoryLines = 48;
    static constexpr int64_t kMinRedrawIntervalMs = 60;

    LcdDisplay* display_ = nullptr;
    lv_obj_t* screen_ = nullptr;
    lv_obj_t* status_label_ = nullptr;
    lv_obj_t* scroll_label_ = nullptr;
    lv_obj_t* body_label_ = nullptr;

    TaskHandle_t rx_task_handle_ = nullptr;
    std::atomic<bool> active_{false};
    std::atomic<bool> stop_requested_{false};
    std::atomic<bool> dirty_{false};
    std::atomic<bool> usb_connected_{false};

    std::mutex buffer_mutex_;
    std::deque<std::string> lines_;
    int cursor_col_ = 0;
    int scroll_offset_ = 0;  // 0 = pinned to live bottom, >0 = scrolled up N lines

    AnsiState ansi_state_ = AnsiState::kNormal;
    std::string csi_params_;

    void OpenUi();
    void CloseUi();
    void EnsureUsbDriverInstalled();
    void SendBytes(const char* data, size_t len);
    void SendString(const char* str);

    void ClearBufferLocked();
    void PushNewLineLocked();
    void AppendLocalNoticeLocked(const char* line);
    void FeedRxData(const uint8_t* data, size_t len);
    void ProcessByteLocked(uint8_t ch);
    void HandleCsiLocked(char final_ch);
    void RenderScreen();

    static void RxTask(void* arg);
};

#endif  // CARDPUTER_TERMINAL_H
