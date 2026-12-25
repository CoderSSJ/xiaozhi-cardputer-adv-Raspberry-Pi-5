/*
 * @Author: 孙士杰 <static_ssj@outlook.com>
 * @Date: 2026-12-24 16:57:53 +08:00
 * @Description: M5Stack Cardputer-Adv USB 串口口袋终端实现（轻量 VT100/ANSI 解析与全键盘映射）
 * Copyright (c) 2026 孙士杰 (CoderSSJ). All rights reserved.
 */

#include "cardputer_terminal.h"

#include <driver/usb_serial_jtag.h>
#include <esp_log.h>
#include <esp_timer.h>

#include <algorithm>
#include <cstdio>
#include <cstring>

#define TAG "CardputerTerm"

CardputerTerminal::CardputerTerminal(LcdDisplay* display) : display_(display) {}

CardputerTerminal::~CardputerTerminal() { Stop(); }

void CardputerTerminal::EnsureUsbDriverInstalled() {
    if (usb_serial_jtag_is_driver_installed()) {
        return;
    }
    usb_serial_jtag_driver_config_t cfg = {
        .tx_buffer_size = 1024,
        .rx_buffer_size = 2048,
    };
    esp_err_t err = usb_serial_jtag_driver_install(&cfg);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "usb_serial_jtag_driver_install failed: %s", esp_err_to_name(err));
    }
}

bool CardputerTerminal::Start() {
    if (active_.load()) {
        return true;
    }

    ESP_LOGI(TAG, "Entering USB Pocket Terminal mode");
    EnsureUsbDriverInstalled();

    // Silence XiaoZhi ESP_LOG output while terminal is active so logs never leak into Pi's shell.
    esp_log_level_set("*", ESP_LOG_NONE);

    // Flush any stale bytes sitting in the USB RX FIFO
    uint8_t discard[64];
    while (usb_serial_jtag_read_bytes(discard, sizeof(discard), 0) > 0) {
    }

    {
        std::lock_guard<std::mutex> lock(buffer_mutex_);
        ClearBufferLocked();
        AppendLocalNoticeLocked("-- Pocket Shell (USB) --");
        AppendLocalNoticeLocked("^T:Exit Alt+;.,/:Arrow");
        AppendLocalNoticeLocked("^C:Stop ^;/.:Scroll");
        PushNewLineLocked();
    }

    OpenUi();
    stop_requested_.store(false);
    active_.store(true);
    usb_connected_.store(usb_serial_jtag_is_connected());
    dirty_.store(true);
    RenderScreen();

    BaseType_t ok =
        xTaskCreatePinnedToCore(RxTask, "term_rx_task", 3072, this, 4, &rx_task_handle_, 1);
    if (ok != pdPASS) {
        active_.store(false);
        CloseUi();
        esp_log_level_set("*", ESP_LOG_INFO);
        ESP_LOGE(TAG, "Failed to create term_rx_task");
        return false;
    }

    // Wake up remote shell prompt if USB host is already connected
    if (usb_serial_jtag_is_connected()) {
        SendString("\r");
    }
    return true;
}

void CardputerTerminal::Stop() {
    if (!active_.exchange(false)) {
        return;
    }

    stop_requested_.store(true);
    for (int i = 0; i < 30 && rx_task_handle_ != nullptr; ++i) {
        vTaskDelay(pdMS_TO_TICKS(10));
    }

    CloseUi();
    esp_log_level_set("*", ESP_LOG_INFO);
    ESP_LOGI(TAG, "Exited USB Pocket Terminal mode");
}

void CardputerTerminal::OpenUi() {
    DisplayLockGuard lock(display_);
    if (screen_ != nullptr) {
        return;
    }

    screen_ = lv_obj_create(lv_layer_top());
    lv_obj_remove_style_all(screen_);
    lv_obj_set_size(screen_, LV_PCT(100), LV_PCT(100));
    lv_obj_set_style_bg_color(screen_, lv_color_hex(0x05080D), 0);
    lv_obj_set_style_bg_opa(screen_, LV_OPA_COVER, 0);
    lv_obj_remove_flag(screen_, LV_OBJ_FLAG_SCROLLABLE);

    // Compact top status bar (17px tall)
    lv_obj_t* header = lv_obj_create(screen_);
    lv_obj_remove_style_all(header);
    lv_obj_set_size(header, 240, 17);
    lv_obj_set_pos(header, 0, 0);
    lv_obj_set_style_bg_color(header, lv_color_hex(0x0F2942), 0);
    lv_obj_set_style_bg_opa(header, LV_OPA_COVER, 0);
    lv_obj_remove_flag(header, LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_t* title = lv_label_create(header);
    lv_label_set_text(title, "PI TERM");
    lv_obj_set_style_text_font(title, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(title, lv_color_hex(0x38BDF8), 0);
    lv_obj_align(title, LV_ALIGN_LEFT_MID, 4, 0);

    status_label_ = lv_label_create(header);
    lv_label_set_text(status_label_, "USB:--");
    lv_obj_set_style_text_font(status_label_, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(status_label_, lv_color_hex(0xFACC15), 0);
    lv_obj_align(status_label_, LV_ALIGN_CENTER, 4, 0);

    scroll_label_ = lv_label_create(header);
    lv_label_set_text(scroll_label_, "^T:Exit");
    lv_obj_set_style_text_font(scroll_label_, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(scroll_label_, lv_color_hex(0x94A3B8), 0);
    lv_obj_align(scroll_label_, LV_ALIGN_RIGHT_MID, -4, 0);

    // Terminal text area (7 visible lines x 31 cols)
    body_label_ = lv_label_create(screen_);
    lv_obj_set_pos(body_label_, 3, 18);
    lv_obj_set_size(body_label_, 234, 116);
    lv_label_set_long_mode(body_label_, LV_LABEL_LONG_CLIP);
    lv_obj_set_style_text_font(body_label_, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(body_label_, lv_color_hex(0x34D399), 0);
    lv_obj_set_style_text_line_space(body_label_, 1, 0);
    lv_label_set_text(body_label_, "");
}

void CardputerTerminal::CloseUi() {
    DisplayLockGuard lock(display_);
    if (screen_ != nullptr) {
        lv_obj_delete(screen_);
        screen_ = nullptr;
        status_label_ = nullptr;
        scroll_label_ = nullptr;
        body_label_ = nullptr;
    }
}

void CardputerTerminal::SendBytes(const char* data, size_t len) {
    if (data == nullptr || len == 0 || !usb_serial_jtag_is_driver_installed()) {
        return;
    }
    usb_serial_jtag_write_bytes(data, len, pdMS_TO_TICKS(50));
}

void CardputerTerminal::SendString(const char* str) {
    if (str != nullptr) {
        SendBytes(str, std::strlen(str));
    }
}

bool CardputerTerminal::HandleKeyEvent(const KeyEvent& event, uint8_t modifier_mask) {
    if (!active_.load()) {
        return false;
    }
    if (!event.pressed || event.is_modifier) {
        return true;
    }

    const bool ctrl = (modifier_mask & KEY_MOD_CTRL) != 0;
    const bool alt = (modifier_mask & KEY_MOD_ALT) != 0;
    const bool opt = (modifier_mask & KEY_MOD_OPT) != 0;
    const bool arrow_mod = alt || opt;

    // Exit shortcuts: Ctrl+T (toggle) or Opt+Esc
    if (ctrl && event.key_code == KC_T) {
        return false;
    }
    if (opt && (event.key_code == KC_GRAVE || event.key_code == KC_ESC)) {
        return false;
    }

    // Local scrollback controls: Ctrl+; (up) and Ctrl+. (down)
    if (ctrl && event.key_code == KC_SEMICOLON) {
        std::lock_guard<std::mutex> lock(buffer_mutex_);
        int max_scroll = std::max(0, static_cast<int>(lines_.size()) - kVisibleRows);
        scroll_offset_ = std::min(max_scroll, scroll_offset_ + 3);
        dirty_.store(true);
        return true;
    }
    if (ctrl && event.key_code == KC_DOT) {
        std::lock_guard<std::mutex> lock(buffer_mutex_);
        scroll_offset_ = std::max(0, scroll_offset_ - 3);
        dirty_.store(true);
        return true;
    }

    // Any normal input snaps scrollback to live bottom
    {
        std::lock_guard<std::mutex> lock(buffer_mutex_);
        if (scroll_offset_ != 0) {
            scroll_offset_ = 0;
            dirty_.store(true);
        }
    }

    // Cardputer hardware silk-screen arrow keys: Alt/Opt + ; . , /
    if (arrow_mod) {
        switch (event.key_code) {
            case KC_SEMICOLON:
                SendString("\x1b[A");  // Up
                return true;
            case KC_DOT:
                SendString("\x1b[B");  // Down
                return true;
            case KC_COMMA:
                SendString("\x1b[D");  // Left
                return true;
            case KC_SLASH:
                SendString("\x1b[C");  // Right
                return true;
            case KC_GRAVE:
                // Alt+esc sends literal backtick `
                if (alt) {
                    SendString("`");
                    return true;
                }
                break;
            default:
                break;
        }
    }

    // Ctrl+A .. Ctrl+Z control characters
    if (ctrl && event.key_code >= KC_A && event.key_code <= KC_Z) {
        char ctrl_ch = static_cast<char>(event.key_code - KC_A + 1);
        if (event.key_code == KC_L) {
            std::lock_guard<std::mutex> lock(buffer_mutex_);
            ClearBufferLocked();
            dirty_.store(true);
        }
        SendBytes(&ctrl_ch, 1);
        return true;
    }

    switch (event.key_code) {
        case KC_ENTER:
            SendString("\r");
            return true;
        case KC_BACKSPACE:
            SendString("\x7f");
            return true;
        case KC_TAB:
            SendString("\t");
            return true;
        case KC_SPACE:
            SendString(" ");
            return true;
        case KC_UP:
            SendString("\x1b[A");
            return true;
        case KC_DOWN:
            SendString("\x1b[B");
            return true;
        case KC_LEFT:
            SendString("\x1b[D");
            return true;
        case KC_RIGHT:
            SendString("\x1b[C");
            return true;
        case KC_ESC:
            SendString("\x1b");
            return true;
        case KC_GRAVE: {
            // Shift+esc sends "~"; plain esc sends real ESC (0x1B) for vim/nmtui/less
            bool is_tilde = (event.key_char != nullptr && std::strcmp(event.key_char, "~") == 0);
            if (is_tilde) {
                SendString("~");
            } else {
                SendString("\x1b");
            }
            return true;
        }
        default:
            if (event.key_char != nullptr && std::strlen(event.key_char) > 0) {
                SendString(event.key_char);
            }
            return true;
    }
}

void CardputerTerminal::ClearBufferLocked() {
    lines_.clear();
    lines_.emplace_back();
    cursor_col_ = 0;
    scroll_offset_ = 0;
}

void CardputerTerminal::PushNewLineLocked() {
    lines_.emplace_back();
    while (lines_.size() > kMaxHistoryLines) {
        lines_.pop_front();
    }
    cursor_col_ = 0;
}

void CardputerTerminal::AppendLocalNoticeLocked(const char* line) {
    if (lines_.size() == 1 && lines_.back().empty()) {
        lines_.back() = line;
    } else {
        lines_.emplace_back(line);
        while (lines_.size() > kMaxHistoryLines) {
            lines_.pop_front();
        }
    }
    cursor_col_ = static_cast<int>(lines_.back().size());
}

void CardputerTerminal::FeedRxData(const uint8_t* data, size_t len) {
    std::lock_guard<std::mutex> lock(buffer_mutex_);
    if (lines_.empty()) {
        lines_.emplace_back();
    }
    for (size_t i = 0; i < len; ++i) {
        ProcessByteLocked(data[i]);
    }
    dirty_.store(true);
}

void CardputerTerminal::ProcessByteLocked(uint8_t ch) {
    // Lightweight VT100 / ANSI state machine
    switch (ansi_state_) {
        case AnsiState::kEsc:
            if (ch == '[') {
                ansi_state_ = AnsiState::kCsi;
                csi_params_.clear();
            } else if (ch == ']') {
                ansi_state_ = AnsiState::kOsc;
            } else if (ch == '(' || ch == ')') {
                // Charset designation (skip one more byte implicitly next)
                ansi_state_ = AnsiState::kNormal;
            } else {
                ansi_state_ = AnsiState::kNormal;
            }
            return;

        case AnsiState::kCsi:
            if (ch >= 0x40 && ch <= 0x7E) {
                HandleCsiLocked(static_cast<char>(ch));
                ansi_state_ = AnsiState::kNormal;
            } else if (csi_params_.size() < 24) {
                csi_params_.push_back(static_cast<char>(ch));
            }
            return;

        case AnsiState::kOsc:
            if (ch == 0x07) {
                ansi_state_ = AnsiState::kNormal;
            } else if (ch == 0x1B) {
                ansi_state_ = AnsiState::kOscEsc;
            }
            return;

        case AnsiState::kOscEsc:
            ansi_state_ = AnsiState::kNormal;
            return;

        case AnsiState::kNormal:
            break;
    }

    if (ch == 0x1B) {
        ansi_state_ = AnsiState::kEsc;
        return;
    }
    if (ch == '\r') {
        cursor_col_ = 0;
        return;
    }
    if (ch == '\n') {
        PushNewLineLocked();
        return;
    }
    if (ch == '\b' || ch == 0x7F) {
        if (cursor_col_ > 0) {
            cursor_col_--;
        }
        return;
    }
    if (ch == '\t') {
        int spaces = 4 - (cursor_col_ % 4);
        for (int i = 0; i < spaces; ++i) {
            ProcessByteLocked(' ');
        }
        return;
    }
    if (ch < 0x20) {
        return;  // Ignore BEL and other control chars
    }
    if (ch >= 0x80) {
        // Non-ASCII byte (montserrat_14 is ASCII-only): replace leading UTF-8 byte with '?'
        if ((ch & 0xC0) == 0x80) {
            return;  // Skip UTF-8 continuation bytes
        }
        ch = '?';
    }

    if (cursor_col_ >= kMaxCols) {
        PushNewLineLocked();
    }

    std::string& line = lines_.back();
    if (cursor_col_ < static_cast<int>(line.size())) {
        line[cursor_col_] = static_cast<char>(ch);
    } else {
        if (cursor_col_ > static_cast<int>(line.size())) {
            line.append(cursor_col_ - line.size(), ' ');
        }
        line.push_back(static_cast<char>(ch));
    }
    cursor_col_++;
}

void CardputerTerminal::HandleCsiLocked(char final_ch) {
    if (final_ch == 'J') {
        // Clear screen (2J / 3J / J)
        if (csi_params_.empty() || csi_params_ == "2" || csi_params_ == "3") {
            ClearBufferLocked();
        }
    } else if (final_ch == 'K') {
        // Erase in line (0K or K: cursor to end of line; 2K: whole line)
        std::string& line = lines_.back();
        if (csi_params_ == "2") {
            line.clear();
            cursor_col_ = 0;
        } else if (cursor_col_ < static_cast<int>(line.size())) {
            line.resize(cursor_col_);
        }
    } else if (final_ch == 'H' || final_ch == 'f') {
        // Cursor home
        if (csi_params_.empty() || csi_params_ == "1;1") {
            cursor_col_ = 0;
        }
    } else if (final_ch == 'D') {
        int n = csi_params_.empty() ? 1 : std::max(1, std::atoi(csi_params_.c_str()));
        cursor_col_ = std::max(0, cursor_col_ - n);
    } else if (final_ch == 'C') {
        int n = csi_params_.empty() ? 1 : std::max(1, std::atoi(csi_params_.c_str()));
        cursor_col_ = std::min(kMaxCols, cursor_col_ + n);
    } else if (final_ch == 'P') {
        // Delete character(s) at cursor
        int n = csi_params_.empty() ? 1 : std::max(1, std::atoi(csi_params_.c_str()));
        std::string& line = lines_.back();
        if (cursor_col_ < static_cast<int>(line.size())) {
            line.erase(cursor_col_, n);
        }
    }
    // SGR ('m') and private modes ('h'/'l') are intentionally consumed cleanly
}

void CardputerTerminal::RenderScreen() {
    std::string view;
    int scroll = 0;
    {
        std::lock_guard<std::mutex> lock(buffer_mutex_);
        scroll = scroll_offset_;
        int total = static_cast<int>(lines_.size());
        int end_idx = std::max(0, total - scroll);
        int start_idx = std::max(0, end_idx - kVisibleRows);

        view.reserve(kVisibleRows * (kMaxCols + 2));
        for (int i = start_idx; i < end_idx; ++i) {
            if (i > start_idx) {
                view.push_back('\n');
            }
            if (i == total - 1 && scroll == 0) {
                // Show visible block/underscore cursor at live line
                std::string cur = lines_[i];
                if (cursor_col_ >= static_cast<int>(cur.size())) {
                    cur.push_back('_');
                }
                view += cur;
            } else {
                view += lines_[i];
            }
        }
    }

    const bool connected = usb_connected_.load();

    DisplayLockGuard lock(display_);
    if (body_label_ != nullptr) {
        lv_label_set_text(body_label_, view.c_str());
    }
    if (status_label_ != nullptr) {
        lv_label_set_text(status_label_, connected ? "USB:OK" : "USB:--");
        lv_obj_set_style_text_color(
            status_label_, lv_color_hex(connected ? 0x4ADE80 : 0xFACC15), 0);
    }
    if (scroll_label_ != nullptr) {
        if (scroll > 0) {
            char buf[16];
            snprintf(buf, sizeof(buf), "UP:%d", scroll);
            lv_label_set_text(scroll_label_, buf);
            lv_obj_set_style_text_color(scroll_label_, lv_color_hex(0xFDE047), 0);
        } else {
            lv_label_set_text(scroll_label_, "^T:Exit");
            lv_obj_set_style_text_color(scroll_label_, lv_color_hex(0x94A3B8), 0);
        }
    }
}

void CardputerTerminal::RxTask(void* arg) {
    auto* self = static_cast<CardputerTerminal*>(arg);
    if (self == nullptr) {
        vTaskDelete(nullptr);
        return;
    }

    uint8_t rx_buf[128];
    int64_t last_draw_ms = 0;

    while (!self->stop_requested_.load()) {
        int n = usb_serial_jtag_read_bytes(rx_buf, sizeof(rx_buf), pdMS_TO_TICKS(40));
        if (n > 0) {
            self->FeedRxData(rx_buf, static_cast<size_t>(n));
        }

        bool conn = usb_serial_jtag_is_connected();
        if (conn != self->usb_connected_.exchange(conn)) {
            self->dirty_.store(true);
        }

        int64_t now_ms = esp_timer_get_time() / 1000;
        if (self->dirty_.load() && (now_ms - last_draw_ms) >= kMinRedrawIntervalMs) {
            self->dirty_.store(false);
            last_draw_ms = now_ms;
            self->RenderScreen();
        }
    }

    self->rx_task_handle_ = nullptr;
    vTaskDelete(nullptr);
}
