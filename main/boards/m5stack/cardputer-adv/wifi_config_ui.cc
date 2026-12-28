#include "wifi_config_ui.h"

#include "lvgl_theme.h"

#include <esp_log.h>
#include <esp_wifi.h>
#include <ssid_manager.h>
#include <wifi_manager.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <unordered_map>

#define TAG "WifiConfigUI"

namespace {
constexpr int kHeaderHeight = 24;
constexpr int kFooterHeight = 21;
constexpr int kContentTop = 26;
constexpr int kContentBottom = 112;  // 135 - 23
constexpr int kScreenWidth = 240;

// Trim control characters and verify printable/UTF-8 bytes for SSID display
std::string SanitizeSsid(const uint8_t* raw_ssid, size_t max_len) {
    size_t len = strnlen(reinterpret_cast<const char*>(raw_ssid), max_len);
    std::string out;
    out.reserve(len);
    for (size_t i = 0; i < len; ++i) {
        unsigned char c = raw_ssid[i];
        if (c >= 0x20 && c != 0x7F) {
            out.push_back(static_cast<char>(c));
        }
    }
    return out;
}
}  // namespace

WifiConfigUI::WifiConfigUI(LcdDisplay* display) : display_(display) {}

WifiConfigUI::~WifiConfigUI() {
    is_active_.store(false);
    if (screen_ == nullptr) {
        return;
    }
    DisplayLockGuard lock(display_);
    lv_obj_delete(screen_);
    screen_ = nullptr;
}

void WifiConfigUI::OpenScreen() {
    DisplayLockGuard lock(display_);
    if (screen_ != nullptr) {
        return;
    }

    // Grab and retain the active theme's text font (supports full Chinese + ASCII glyphs).
    if (display_ != nullptr && display_->GetTheme() != nullptr) {
        auto* lvgl_theme = static_cast<LvglTheme*>(display_->GetTheme());
        text_font_ = lvgl_theme->text_font();
    }
    ui_font_ = (text_font_ && text_font_->font() != nullptr) ? text_font_->font()
                                                             : &lv_font_montserrat_14;

    int line_h = ui_font_->line_height > 0 ? ui_font_->line_height : 16;
    row_height_ = std::max(line_h + 4, 24);
    int content_h = kContentBottom - kContentTop;
    max_visible_items_ = std::max(1, content_h / row_height_);

    screen_ = lv_obj_create(lv_layer_top());
    lv_obj_remove_style_all(screen_);
    lv_obj_set_size(screen_, LV_PCT(100), LV_PCT(100));
    lv_obj_set_style_bg_color(screen_, lv_color_hex(0x0B0F14), 0);
    lv_obj_set_style_bg_opa(screen_, LV_OPA_COVER, 0);
    lv_obj_set_style_text_font(screen_, ui_font_, 0);
    lv_obj_remove_flag(screen_, LV_OBJ_FLAG_SCROLLABLE);
}

lv_obj_t* WifiConfigUI::ClearScreen() {
    DisplayLockGuard lock(display_);
    lv_obj_clean(screen_);
    return screen_;
}

bool WifiConfigUI::IsEscKey(const KeyEvent& event, bool is_text_input) const {
    if (event.key_code == KC_ESC) {
        return true;
    }
    // Cardputer / Cardputer-Adv physical top-left key is labeled "esc" (` / ~).
    // In navigation screens it always acts as Esc; in text input screens plain
    // press acts as Esc while Shift+esc still types "~".
    if (event.key_code == KC_GRAVE) {
        if (!is_text_input) {
            return true;
        }
        bool is_tilde = (event.key_char != nullptr && std::strcmp(event.key_char, "~") == 0);
        return !is_tilde;
    }
    return false;
}

void WifiConfigUI::Start() {
    ESP_LOGI(TAG, "Starting WiFi config UI");
    OpenScreen();
    is_active_.store(true);
    entered_from_saved_ = false;
    show_password_ = false;
    state_ = WifiConfigState::Scanning;
    selected_index_ = 0;
    scroll_offset_ = 0;
    input_ssid_.clear();
    input_password_.clear();
    selected_ssid_.clear();
    selected_is_encrypted_ = true;

    LoadSavedWifiList();
    StartScanning();
}

void WifiConfigUI::StartWithSavedList() {
    ESP_LOGI(TAG, "Starting WiFi config UI with saved list");
    OpenScreen();
    is_active_.store(true);
    entered_from_saved_ = true;
    show_password_ = false;
    selected_index_ = 0;
    scroll_offset_ = 0;
    input_ssid_.clear();
    input_password_.clear();
    selected_ssid_.clear();
    selected_is_encrypted_ = true;

    ShowSavedList();
}

void WifiConfigUI::StartScanning() {
    state_ = WifiConfigState::Scanning;
    selected_index_ = 0;
    scroll_offset_ = 0;

    {
        DisplayLockGuard lock(display_);
        lv_obj_t* canvas = ClearScreen();
        DrawHeader("扫描 WiFi");

        lv_obj_t* msg = lv_label_create(canvas);
        lv_label_set_text(msg, "正在扫描周边网络...");
        lv_obj_set_style_text_color(msg, lv_color_hex(0xE2E8F0), 0);
        lv_obj_align(msg, LV_ALIGN_CENTER, 0, -4);

        DrawFooter("请稍候...");
    }

    DoWifiScan();

    if (!is_active_.load()) {
        return;
    }

    if (scan_results_.empty()) {
        DisplayLockGuard lock(display_);
        lv_obj_t* canvas = ClearScreen();
        DrawHeader("未找到 WiFi");

        lv_obj_t* msg = lv_label_create(canvas);
        lv_label_set_text(msg, "未扫描到可用网络");
        lv_obj_set_style_text_color(msg, lv_color_hex(0xFBBF24), 0);
        lv_obj_align(msg, LV_ALIGN_CENTER, 0, -6);

        DrawFooter("R重扫 W手动 S已存 Esc退");
    } else {
        state_ = WifiConfigState::SelectWifi;
        ShowScanResults();
    }
}

void WifiConfigUI::DoWifiScan() {
    scan_results_.clear();

    // Stop both Config AP and Station first so their WIFI_EVENT_SCAN_DONE handlers
    // do not drain and clear ESP-IDF's scan results buffer before we read it.
    auto& wifi_manager = WifiManager::GetInstance();
    if (wifi_manager.IsConfigMode()) {
        wifi_manager.StopConfigAp();
    }
    wifi_manager.StopStation();
    esp_wifi_scan_stop();
    esp_wifi_stop();

    esp_err_t err = esp_wifi_set_mode(WIFI_MODE_STA);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "esp_wifi_set_mode(STA) failed: %s", esp_err_to_name(err));
        return;
    }
    err = esp_wifi_start();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "esp_wifi_start failed: %s", esp_err_to_name(err));
        return;
    }
    vTaskDelay(pdMS_TO_TICKS(150));

    wifi_scan_config_t scan_config = {};
    scan_config.show_hidden = false;
    scan_config.scan_type = WIFI_SCAN_TYPE_ACTIVE;
    scan_config.scan_time.active.min = 120;
    scan_config.scan_time.active.max = 300;

    err = esp_wifi_scan_start(&scan_config, true);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "WiFi scan failed: %s", esp_err_to_name(err));
        esp_wifi_stop();
        return;
    }

    uint16_t ap_count = 0;
    if (esp_wifi_scan_get_ap_num(&ap_count) != ESP_OK || ap_count == 0) {
        ESP_LOGI(TAG, "WiFi scan found 0 APs");
        esp_wifi_stop();
        return;
    }

    uint16_t fetch_count = std::min<uint16_t>(ap_count, 32);
    std::vector<wifi_ap_record_t> ap_records(fetch_count);
    if (esp_wifi_scan_get_ap_records(&fetch_count, ap_records.data()) != ESP_OK) {
        ESP_LOGE(TAG, "Failed to read AP records");
        esp_wifi_stop();
        return;
    }
    esp_wifi_stop();

    // Deduplicate by SSID, keeping strongest RSSI
    std::unordered_map<std::string, size_t> seen;
    for (uint16_t i = 0; i < fetch_count; ++i) {
        std::string ssid = SanitizeSsid(ap_records[i].ssid, sizeof(ap_records[i].ssid));
        if (ssid.empty()) {
            continue;
        }
        bool encrypted = (ap_records[i].authmode != WIFI_AUTH_OPEN);
        auto it = seen.find(ssid);
        if (it == seen.end()) {
            seen[ssid] = scan_results_.size();
            WifiScanResult res;
            res.ssid = std::move(ssid);
            res.rssi = ap_records[i].rssi;
            res.channel = ap_records[i].primary;
            res.is_encrypted = encrypted;
            scan_results_.push_back(std::move(res));
        } else {
            auto& existing = scan_results_[it->second];
            if (ap_records[i].rssi > existing.rssi) {
                existing.rssi = ap_records[i].rssi;
                existing.channel = ap_records[i].primary;
                existing.is_encrypted = encrypted;
            }
        }
    }

    // Sort strongest signal first
    std::sort(scan_results_.begin(), scan_results_.end(),
              [](const WifiScanResult& a, const WifiScanResult& b) { return a.rssi > b.rssi; });

    if (scan_results_.size() > 20) {
        scan_results_.resize(20);
    }

    ESP_LOGI(TAG, "Found %d unique WiFi networks", static_cast<int>(scan_results_.size()));
}

void WifiConfigUI::ShowScanResults() { DrawWifiList(); }

void WifiConfigUI::ShowPasswordInput() {
    if (state_ != WifiConfigState::InputPassword) {
        state_ = WifiConfigState::InputPassword;
        input_password_.clear();
        show_password_ = false;
    }
    RedrawPasswordInput();
}

void WifiConfigUI::RedrawPasswordInput() {
    DisplayLockGuard lock(display_);
    lv_obj_t* canvas = ClearScreen();

    DrawHeader(selected_is_encrypted_ ? "输入密码" : "开放网络",
               show_password_ ? "TXT" : "***");

    // Selected SSID line (cleanly below header, scrolling if long)
    lv_obj_t* ssid_label = lv_label_create(canvas);
    lv_label_set_text_fmt(ssid_label, "网络: %s", selected_ssid_.c_str());
    lv_obj_set_width(ssid_label, kScreenWidth - 10);
    lv_label_set_long_mode(ssid_label, LV_LABEL_LONG_SCROLL_CIRCULAR);
    lv_obj_set_style_text_color(ssid_label, lv_color_hex(0x4ADE80), 0);
    lv_obj_set_pos(ssid_label, 5, kContentTop + 2);

    // Input box container
    lv_obj_t* box = lv_obj_create(canvas);
    lv_obj_remove_style_all(box);
    lv_obj_set_size(box, kScreenWidth - 10, 32);
    lv_obj_set_pos(box, 5, kContentTop + 34);
    lv_obj_set_style_bg_color(box, lv_color_hex(0x161F2C), 0);
    lv_obj_set_style_bg_opa(box, LV_OPA_COVER, 0);
    lv_obj_set_style_border_color(box, lv_color_hex(0x38BDF8), 0);
    lv_obj_set_style_border_width(box, 1, 0);
    lv_obj_set_style_radius(box, 4, 0);
    lv_obj_remove_flag(box, LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_t* input_label = lv_label_create(box);
    std::string display_pwd;
    if (!selected_is_encrypted_ && input_password_.empty()) {
        display_pwd = "(无需密码，直接按Enter)";
        lv_obj_set_style_text_color(input_label, lv_color_hex(0x94A3B8), 0);
    } else {
        display_pwd =
            show_password_ ? input_password_ : std::string(input_password_.length(), '*');
        display_pwd += cursor_visible_ ? "_" : " ";
        lv_obj_set_style_text_color(input_label, lv_color_hex(0xFDE047), 0);
    }
    lv_label_set_text(input_label, display_pwd.c_str());
    lv_obj_set_width(input_label, kScreenWidth - 22);
    lv_label_set_long_mode(input_label, LV_LABEL_LONG_CLIP);
    lv_obj_align(input_label, LV_ALIGN_LEFT_MID, 6, 0);

    // Hint line
    lv_obj_t* hint = lv_label_create(canvas);
    lv_label_set_text_fmt(hint, "长度: %d  Tab显隐密码", static_cast<int>(input_password_.size()));
    lv_obj_set_style_text_color(hint, lv_color_hex(0x94A3B8), 0);
    lv_obj_set_pos(hint, 6, kContentTop + 70);

    DrawFooter("Enter连 Tab显隐 Esc返回");
}

void WifiConfigUI::ShowManualInput() {
    if (state_ != WifiConfigState::InputSsid && state_ != WifiConfigState::InputManualPwd) {
        state_ = WifiConfigState::InputSsid;
        input_ssid_.clear();
        input_password_.clear();
        input_focus_on_password_ = false;
        show_password_ = true;
    }
    RedrawManualInput();
}

void WifiConfigUI::RedrawManualInput() {
    DisplayLockGuard lock(display_);
    lv_obj_t* canvas = ClearScreen();

    DrawHeader("手动连接 WiFi", input_focus_on_password_ ? "2/2" : "1/2");

    // SSID row
    lv_obj_t* ssid_box = lv_obj_create(canvas);
    lv_obj_remove_style_all(ssid_box);
    lv_obj_set_size(ssid_box, kScreenWidth - 10, 34);
    lv_obj_set_pos(ssid_box, 5, kContentTop + 4);
    lv_obj_set_style_bg_color(ssid_box, lv_color_hex(0x161F2C), 0);
    lv_obj_set_style_bg_opa(ssid_box, LV_OPA_COVER, 0);
    lv_obj_set_style_border_color(
        ssid_box, lv_color_hex(input_focus_on_password_ ? 0x334155 : 0x38BDF8), 0);
    lv_obj_set_style_border_width(ssid_box, 1, 0);
    lv_obj_set_style_radius(ssid_box, 4, 0);
    lv_obj_remove_flag(ssid_box, LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_t* ssid_label = lv_label_create(ssid_box);
    std::string ssid_text = "名:" + input_ssid_;
    if (!input_focus_on_password_) {
        ssid_text += cursor_visible_ ? "_" : " ";
    }
    lv_label_set_text(ssid_label, ssid_text.c_str());
    lv_obj_set_width(ssid_label, kScreenWidth - 20);
    lv_label_set_long_mode(ssid_label, LV_LABEL_LONG_CLIP);
    lv_obj_set_style_text_color(
        ssid_label, lv_color_hex(input_focus_on_password_ ? 0xCBD5E1 : 0xFDE047), 0);
    lv_obj_align(ssid_label, LV_ALIGN_LEFT_MID, 5, 0);

    // Password row
    lv_obj_t* pwd_box = lv_obj_create(canvas);
    lv_obj_remove_style_all(pwd_box);
    lv_obj_set_size(pwd_box, kScreenWidth - 10, 34);
    lv_obj_set_pos(pwd_box, 5, kContentTop + 44);
    lv_obj_set_style_bg_color(pwd_box, lv_color_hex(0x161F2C), 0);
    lv_obj_set_style_bg_opa(pwd_box, LV_OPA_COVER, 0);
    lv_obj_set_style_border_color(
        pwd_box, lv_color_hex(input_focus_on_password_ ? 0x38BDF8 : 0x334155), 0);
    lv_obj_set_style_border_width(pwd_box, 1, 0);
    lv_obj_set_style_radius(pwd_box, 4, 0);
    lv_obj_remove_flag(pwd_box, LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_t* pwd_label = lv_label_create(pwd_box);
    std::string pwd_text = "密:" + input_password_;
    if (input_focus_on_password_) {
        pwd_text += cursor_visible_ ? "_" : " ";
    }
    lv_label_set_text(pwd_label, pwd_text.c_str());
    lv_obj_set_width(pwd_label, kScreenWidth - 20);
    lv_label_set_long_mode(pwd_label, LV_LABEL_LONG_CLIP);
    lv_obj_set_style_text_color(
        pwd_label, lv_color_hex(input_focus_on_password_ ? 0xFDE047 : 0xCBD5E1), 0);
    lv_obj_align(pwd_label, LV_ALIGN_LEFT_MID, 5, 0);

    DrawFooter("Tab切项 Enter连 Esc返");
}

void WifiConfigUI::ShowSavedList() {
    state_ = WifiConfigState::SavedList;
    saved_selected_index_ = 0;
    saved_scroll_offset_ = 0;

    LoadSavedWifiList();
    DrawSavedWifiList();
}

void WifiConfigUI::DrawSavedWifiList() {
    DisplayLockGuard lock(display_);
    lv_obj_t* canvas = ClearScreen();

    char badge[24];
    snprintf(badge, sizeof(badge), "%d/10", static_cast<int>(saved_wifi_list_.size()));
    DrawHeader("已保存 WiFi", badge);

    if (saved_wifi_list_.empty()) {
        lv_obj_t* empty_label = lv_label_create(canvas);
        lv_label_set_text(empty_label, "暂无已保存网络");
        lv_obj_set_style_text_color(empty_label, lv_color_hex(0x94A3B8), 0);
        lv_obj_align(empty_label, LV_ALIGN_CENTER, 0, -4);
        DrawFooter(entered_from_saved_ ? "W扫描 Esc退出" : "Esc返回");
        return;
    }

    int total = TotalSavedItems();
    int visible = std::min(total - saved_scroll_offset_, max_visible_items_);
    int y = kContentTop;

    for (int i = 0; i < visible; ++i) {
        int idx = saved_scroll_offset_ + i;
        bool is_selected = (idx == saved_selected_index_);
        bool is_exit_row = (idx == static_cast<int>(saved_wifi_list_.size()));

        lv_obj_t* row = lv_obj_create(canvas);
        lv_obj_remove_style_all(row);
        lv_obj_set_size(row, kScreenWidth - 4, row_height_ - 2);
        lv_obj_set_pos(row, 2, y);
        lv_obj_set_style_radius(row, 4, 0);
        lv_obj_remove_flag(row, LV_OBJ_FLAG_SCROLLABLE);

        if (is_selected) {
            lv_obj_set_style_bg_color(row, lv_color_hex(is_exit_row ? 0x3F1D1D : 0x14452F), 0);
            lv_obj_set_style_bg_opa(row, LV_OPA_COVER, 0);
            lv_obj_set_style_border_color(
                row, lv_color_hex(is_exit_row ? 0xF87171 : 0x4ADE80), 0);
            lv_obj_set_style_border_width(row, 1, 0);
        }

        lv_obj_t* label = lv_label_create(row);
        if (is_exit_row) {
            lv_label_set_text(label, entered_from_saved_ ? "< 退出配网 (Esc)" : "< 返回列表 (Esc)");
            lv_obj_set_style_text_color(
                label, lv_color_hex(is_selected ? 0xFCA5A5 : 0x94A3B8), 0);
        } else {
            std::string text =
                std::to_string(idx + 1) + ". " + saved_wifi_list_[idx].first;
            lv_label_set_text(label, text.c_str());
            lv_obj_set_style_text_color(
                label, lv_color_hex(is_selected ? 0x4ADE80 : 0xF1F5F9), 0);
        }
        lv_obj_set_width(label, kScreenWidth - 16);
        lv_label_set_long_mode(
            label, is_selected ? LV_LABEL_LONG_SCROLL_CIRCULAR : LV_LABEL_LONG_DOT);
        lv_obj_align(label, LV_ALIGN_LEFT_MID, 6, 0);

        y += row_height_;
    }

    DrawFooter("Enter连 Del删 Esc退");
}

void WifiConfigUI::ShowConnecting() {
    state_ = WifiConfigState::Connecting;

    DisplayLockGuard lock(display_);
    lv_obj_t* canvas = ClearScreen();

    DrawHeader("正在连接...");

    lv_obj_t* ssid_label = lv_label_create(canvas);
    lv_label_set_text_fmt(ssid_label, "%s", selected_ssid_.c_str());
    lv_obj_set_width(ssid_label, kScreenWidth - 16);
    lv_label_set_long_mode(ssid_label, LV_LABEL_LONG_SCROLL_CIRCULAR);
    lv_obj_set_style_text_align(ssid_label, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_text_color(ssid_label, lv_color_hex(0xFDE047), 0);
    lv_obj_align(ssid_label, LV_ALIGN_CENTER, 0, -10);

    lv_obj_t* sub = lv_label_create(canvas);
    lv_label_set_text(sub, "等待路由器分配 IP...");
    lv_obj_set_style_text_color(sub, lv_color_hex(0x94A3B8), 0);
    lv_obj_align(sub, LV_ALIGN_CENTER, 0, 14);

    DrawFooter("Esc取消连接");
}

void WifiConfigUI::ShowSuccess() {
    state_ = WifiConfigState::Success;

    DisplayLockGuard lock(display_);
    lv_obj_t* canvas = ClearScreen();

    DrawHeader("连接成功");

    lv_obj_t* ssid_label = lv_label_create(canvas);
    lv_label_set_text_fmt(ssid_label, "已连: %s", selected_ssid_.c_str());
    lv_obj_set_width(ssid_label, kScreenWidth - 16);
    lv_label_set_long_mode(ssid_label, LV_LABEL_LONG_SCROLL_CIRCULAR);
    lv_obj_set_style_text_align(ssid_label, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_text_color(ssid_label, lv_color_hex(0x4ADE80), 0);
    lv_obj_align(ssid_label, LV_ALIGN_CENTER, 0, -12);

    lv_obj_t* saved_label = lv_label_create(canvas);
    lv_label_set_text(saved_label, "WiFi 配置已保存");
    lv_obj_set_style_text_color(saved_label, lv_color_hex(0x38BDF8), 0);
    lv_obj_align(saved_label, LV_ALIGN_CENTER, 0, 14);

    DrawFooter("Enter/Esc 进入小智");
}

void WifiConfigUI::ShowFailed() {
    state_ = WifiConfigState::Failed;

    DisplayLockGuard lock(display_);
    lv_obj_t* canvas = ClearScreen();

    DrawHeader("连接失败");

    lv_obj_t* ssid_label = lv_label_create(canvas);
    lv_label_set_text_fmt(ssid_label, "无法连接: %s", selected_ssid_.c_str());
    lv_obj_set_width(ssid_label, kScreenWidth - 16);
    lv_label_set_long_mode(ssid_label, LV_LABEL_LONG_SCROLL_CIRCULAR);
    lv_obj_set_style_text_align(ssid_label, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_text_color(ssid_label, lv_color_hex(0xF87171), 0);
    lv_obj_align(ssid_label, LV_ALIGN_CENTER, 0, -10);

    lv_obj_t* tip = lv_label_create(canvas);
    lv_label_set_text(tip, "请检查密码或信号强度");
    lv_obj_set_style_text_color(tip, lv_color_hex(0x94A3B8), 0);
    lv_obj_align(tip, LV_ALIGN_CENTER, 0, 14);

    DrawFooter("Enter重输 Esc返回");
}

void WifiConfigUI::DrawHeader(const char* title, const char* right_badge) {
    DisplayLockGuard lock(display_);
    lv_obj_t* bar = lv_obj_create(screen_);
    lv_obj_remove_style_all(bar);
    lv_obj_set_size(bar, kScreenWidth, kHeaderHeight);
    lv_obj_set_pos(bar, 0, 0);
    lv_obj_set_style_bg_color(bar, lv_color_hex(0x0F2942), 0);
    lv_obj_set_style_bg_opa(bar, LV_OPA_COVER, 0);
    lv_obj_remove_flag(bar, LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_t* header = lv_label_create(bar);
    lv_label_set_text(header, title);
    lv_obj_set_width(header, right_badge ? kScreenWidth - 58 : kScreenWidth - 10);
    lv_label_set_long_mode(header, LV_LABEL_LONG_CLIP);
    lv_obj_set_style_text_color(header, lv_color_hex(0x38BDF8), 0);
    lv_obj_align(header, LV_ALIGN_LEFT_MID, 5, 0);

    if (right_badge != nullptr) {
        lv_obj_t* badge = lv_label_create(bar);
        lv_label_set_text(badge, right_badge);
        lv_obj_set_style_text_font(badge, &lv_font_montserrat_14, 0);
        lv_obj_set_style_text_color(badge, lv_color_hex(0x93C5FD), 0);
        lv_obj_align(badge, LV_ALIGN_RIGHT_MID, -5, 0);
    }
}

void WifiConfigUI::DrawFooter(const char* hint) {
    DisplayLockGuard lock(display_);
    lv_obj_t* bar = lv_obj_create(screen_);
    lv_obj_remove_style_all(bar);
    lv_obj_set_size(bar, kScreenWidth, kFooterHeight);
    lv_obj_align(bar, LV_ALIGN_BOTTOM_LEFT, 0, 0);
    lv_obj_set_style_bg_color(bar, lv_color_hex(0x161B22), 0);
    lv_obj_set_style_bg_opa(bar, LV_OPA_COVER, 0);
    lv_obj_remove_flag(bar, LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_t* footer = lv_label_create(bar);
    lv_label_set_text(footer, hint);
    lv_obj_set_width(footer, kScreenWidth - 8);
    lv_label_set_long_mode(footer, LV_LABEL_LONG_SCROLL_CIRCULAR);
    lv_obj_set_style_text_color(footer, lv_color_hex(0xCBD5E1), 0);
    lv_obj_align(footer, LV_ALIGN_LEFT_MID, 4, 0);
}

lv_color_t WifiConfigUI::GetRssiColor(int8_t rssi) {
    if (rssi >= -60) {
        return lv_color_hex(0x4ADE80);  // Strong: green
    }
    if (rssi >= -75) {
        return lv_color_hex(0xFACC15);  // Medium: yellow
    }
    return lv_color_hex(0xF87171);      // Weak: red
}

void WifiConfigUI::DrawWifiList() {
    DisplayLockGuard lock(display_);
    lv_obj_t* canvas = ClearScreen();

    char badge[24];
    int total = TotalSelectItems();
    snprintf(badge, sizeof(badge), "%d/%d", selected_index_ + 1,
             static_cast<int>(scan_results_.size()));
    DrawHeader("选择 WiFi", selected_index_ < static_cast<int>(scan_results_.size()) ? badge : "ESC");

    int visible = std::min(total - scroll_offset_, max_visible_items_);
    int y = kContentTop;

    for (int i = 0; i < visible; ++i) {
        int idx = scroll_offset_ + i;
        bool is_selected = (idx == selected_index_);
        bool is_exit_row = (idx == static_cast<int>(scan_results_.size()));

        lv_obj_t* row = lv_obj_create(canvas);
        lv_obj_remove_style_all(row);
        lv_obj_set_size(row, kScreenWidth - 4, row_height_ - 2);
        lv_obj_set_pos(row, 2, y);
        lv_obj_set_style_radius(row, 4, 0);
        lv_obj_remove_flag(row, LV_OBJ_FLAG_SCROLLABLE);

        if (is_selected) {
            lv_obj_set_style_bg_color(row, lv_color_hex(is_exit_row ? 0x3F1D1D : 0x14452F), 0);
            lv_obj_set_style_bg_opa(row, LV_OPA_COVER, 0);
            lv_obj_set_style_border_color(
                row, lv_color_hex(is_exit_row ? 0xF87171 : 0x4ADE80), 0);
            lv_obj_set_style_border_width(row, 1, 0);
        }

        if (is_exit_row) {
            lv_obj_t* exit_label = lv_label_create(row);
            lv_label_set_text(exit_label, "< 退出配网 (Esc)");
            lv_obj_set_width(exit_label, kScreenWidth - 16);
            lv_obj_set_style_text_color(
                exit_label, lv_color_hex(is_selected ? 0xFCA5A5 : 0x94A3B8), 0);
            lv_obj_align(exit_label, LV_ALIGN_LEFT_MID, 6, 0);
        } else {
            const WifiScanResult& wifi = scan_results_[idx];

            // Left: index + real UTF-8 SSID (never byte-truncated)
            lv_obj_t* name_label = lv_label_create(row);
            std::string name_text = std::to_string(idx + 1) + "." + wifi.ssid;
            lv_label_set_text(name_label, name_text.c_str());
            lv_obj_set_width(name_label, kScreenWidth - 68);
            lv_label_set_long_mode(
                name_label, is_selected ? LV_LABEL_LONG_SCROLL_CIRCULAR : LV_LABEL_LONG_DOT);
            lv_obj_set_style_text_color(
                name_label, lv_color_hex(is_selected ? 0x4ADE80 : 0xF1F5F9), 0);
            lv_obj_align(name_label, LV_ALIGN_LEFT_MID, 5, 0);

            // Right: lock marker + RSSI in dBm using crisp compact ASCII font
            lv_obj_t* rssi_label = lv_label_create(row);
            char rssi_buf[16];
            snprintf(rssi_buf, sizeof(rssi_buf), "%s%d", wifi.is_encrypted ? "*" : " ",
                     static_cast<int>(wifi.rssi));
            lv_label_set_text(rssi_label, rssi_buf);
            lv_obj_set_style_text_font(rssi_label, &lv_font_montserrat_14, 0);
            lv_obj_set_style_text_color(rssi_label, GetRssiColor(wifi.rssi), 0);
            lv_obj_align(rssi_label, LV_ALIGN_RIGHT_MID, -5, 0);
        }

        y += row_height_;
    }

    DrawFooter("Esc退 R重扫 W手动 S已存");
}

void WifiConfigUI::LoadSavedWifiList() {
    saved_wifi_list_.clear();
    auto& ssid_manager = SsidManager::GetInstance();
    const auto& ssid_list = ssid_manager.GetSsidList();

    for (const auto& item : ssid_list) {
        saved_wifi_list_.push_back({item.ssid, item.password});
    }
}

void WifiConfigUI::DeleteSavedWifi(int index) {
    if (index >= 0 && index < static_cast<int>(saved_wifi_list_.size())) {
        auto& ssid_manager = SsidManager::GetInstance();
        ssid_manager.RemoveSsid(index);
        ESP_LOGI(TAG, "Deleted saved WiFi at index: %d", index);
        LoadSavedWifiList();
    }
}

void WifiConfigUI::AttemptConnection() {
    ShowConnecting();

    if (connect_callback_) {
        connect_callback_(selected_ssid_, input_password_);
    }
}

void WifiConfigUI::OnConnectResult(bool success) {
    if (!is_active_.load() || state_ != WifiConfigState::Connecting) {
        return;
    }
    if (success) {
        ShowSuccess();
    } else {
        ShowFailed();
    }
}

void WifiConfigUI::ReturnToListOrExit() {
    if (scan_results_.empty()) {
        is_active_.store(false);
        return;
    }
    state_ = WifiConfigState::SelectWifi;
    ShowScanResults();
}

WifiConfigResult WifiConfigUI::HandleKeyEvent(const KeyEvent& event) {
    if (!event.pressed || event.is_modifier) {
        return WifiConfigResult::None;
    }

    if (!is_active_.load()) {
        return WifiConfigResult::Cancelled;
    }

    switch (state_) {
        case WifiConfigState::Scanning:
            HandleScanningKey(event);
            break;
        case WifiConfigState::SelectWifi:
            HandleSelectWifiKey(event);
            break;
        case WifiConfigState::InputPassword:
            HandlePasswordInputKey(event);
            break;
        case WifiConfigState::InputSsid:
        case WifiConfigState::InputManualPwd:
            HandleManualInputKey(event);
            break;
        case WifiConfigState::SavedList:
            HandleSavedListKey(event);
            break;
        case WifiConfigState::Connecting:
            HandleConnectingKey(event);
            break;
        case WifiConfigState::Success:
            if (event.key_code == KC_ENTER || IsEscKey(event, false)) {
                is_active_.store(false);
                return WifiConfigResult::Connected;
            }
            break;
        case WifiConfigState::Failed:
            HandleResultKey(event);
            break;
    }

    if (!is_active_.load()) {
        return WifiConfigResult::Cancelled;
    }
    return WifiConfigResult::None;
}

void WifiConfigUI::HandleScanningKey(const KeyEvent& event) {
    if (IsEscKey(event, false)) {
        is_active_.store(false);
        return;
    }
    if (event.key_code == KC_R) {
        StartScanning();
    } else if (event.key_code == KC_W) {
        ShowManualInput();
    } else if (event.key_code == KC_S) {
        ShowSavedList();
    }
}

void WifiConfigUI::HandleSelectWifiKey(const KeyEvent& event) {
    if (IsEscKey(event, false)) {
        is_active_.store(false);
        return;
    }

    int total = TotalSelectItems();
    switch (event.key_code) {
        case KC_UP:
        case KC_SEMICOLON:  // ; key is Cardputer UP
            if (selected_index_ > 0) {
                selected_index_--;
                if (selected_index_ < scroll_offset_) {
                    scroll_offset_ = selected_index_;
                }
                ShowScanResults();
            }
            break;

        case KC_DOWN:
        case KC_DOT:  // . key is Cardputer DOWN
            if (selected_index_ < total - 1) {
                selected_index_++;
                if (selected_index_ >= scroll_offset_ + max_visible_items_) {
                    scroll_offset_ = selected_index_ - max_visible_items_ + 1;
                }
                ShowScanResults();
            }
            break;

        case KC_ENTER:
            if (selected_index_ == static_cast<int>(scan_results_.size())) {
                // Explicit "< 退出配网 (Esc)" item
                is_active_.store(false);
            } else if (selected_index_ < static_cast<int>(scan_results_.size())) {
                const auto& wifi = scan_results_[selected_index_];
                selected_ssid_ = wifi.ssid;
                selected_is_encrypted_ = wifi.is_encrypted;
                ShowPasswordInput();
            }
            break;

        case KC_R:
            StartScanning();
            break;

        case KC_W:
            ShowManualInput();
            break;

        case KC_S:
            ShowSavedList();
            break;

        default:
            break;
    }
}

void WifiConfigUI::HandlePasswordInputKey(const KeyEvent& event) {
    if (IsEscKey(event, true)) {
        ReturnToListOrExit();
        return;
    }

    switch (event.key_code) {
        case KC_ENTER:
            if (!input_password_.empty() || !selected_is_encrypted_) {
                AttemptConnection();
            }
            break;

        case KC_TAB:
            show_password_ = !show_password_;
            RedrawPasswordInput();
            break;

        case KC_BACKSPACE:
            if (!input_password_.empty()) {
                input_password_.pop_back();
                RedrawPasswordInput();
            }
            break;

        case KC_SPACE:
            if (input_password_.length() < MAX_INPUT_LENGTH) {
                input_password_ += ' ';
                RedrawPasswordInput();
            }
            break;

        default:
            if (event.key_char != nullptr && std::strlen(event.key_char) > 0 &&
                input_password_.length() < MAX_INPUT_LENGTH) {
                input_password_ += event.key_char;
                RedrawPasswordInput();
            }
            break;
    }
}

void WifiConfigUI::HandleManualInputKey(const KeyEvent& event) {
    if (IsEscKey(event, true)) {
        ReturnToListOrExit();
        return;
    }

    std::string* current_input = input_focus_on_password_ ? &input_password_ : &input_ssid_;

    switch (event.key_code) {
        case KC_TAB:
            input_focus_on_password_ = !input_focus_on_password_;
            state_ =
                input_focus_on_password_ ? WifiConfigState::InputManualPwd : WifiConfigState::InputSsid;
            RedrawManualInput();
            break;

        case KC_ENTER:
            if (!input_ssid_.empty()) {
                selected_ssid_ = input_ssid_;
                selected_is_encrypted_ = !input_password_.empty();
                AttemptConnection();
            }
            break;

        case KC_BACKSPACE:
            if (!current_input->empty()) {
                current_input->pop_back();
                RedrawManualInput();
            }
            break;

        case KC_SPACE:
            if (current_input->length() < MAX_INPUT_LENGTH) {
                *current_input += ' ';
                RedrawManualInput();
            }
            break;

        default:
            if (event.key_char != nullptr && std::strlen(event.key_char) > 0 &&
                current_input->length() < MAX_INPUT_LENGTH) {
                *current_input += event.key_char;
                RedrawManualInput();
            }
            break;
    }
}

void WifiConfigUI::HandleSavedListKey(const KeyEvent& event) {
    if (IsEscKey(event, false)) {
        if (entered_from_saved_ || scan_results_.empty()) {
            is_active_.store(false);
        } else {
            state_ = WifiConfigState::SelectWifi;
            ShowScanResults();
        }
        return;
    }

    if (saved_wifi_list_.empty()) {
        if (event.key_code == KC_W) {
            entered_from_saved_ = false;
            StartScanning();
        }
        return;
    }

    int total = TotalSavedItems();
    switch (event.key_code) {
        case KC_UP:
        case KC_SEMICOLON:
            if (saved_selected_index_ > 0) {
                saved_selected_index_--;
                if (saved_selected_index_ < saved_scroll_offset_) {
                    saved_scroll_offset_ = saved_selected_index_;
                }
                DrawSavedWifiList();
            }
            break;

        case KC_DOWN:
        case KC_DOT:
            if (saved_selected_index_ < total - 1) {
                saved_selected_index_++;
                if (saved_selected_index_ >= saved_scroll_offset_ + max_visible_items_) {
                    saved_scroll_offset_ = saved_selected_index_ - max_visible_items_ + 1;
                }
                DrawSavedWifiList();
            }
            break;

        case KC_ENTER:
            if (saved_selected_index_ == static_cast<int>(saved_wifi_list_.size())) {
                if (entered_from_saved_ || scan_results_.empty()) {
                    is_active_.store(false);
                } else {
                    state_ = WifiConfigState::SelectWifi;
                    ShowScanResults();
                }
            } else if (saved_selected_index_ < static_cast<int>(saved_wifi_list_.size())) {
                selected_ssid_ = saved_wifi_list_[saved_selected_index_].first;
                input_password_ = saved_wifi_list_[saved_selected_index_].second;
                selected_is_encrypted_ = !input_password_.empty();
                AttemptConnection();
            }
            break;

        case KC_BACKSPACE:
            if (saved_selected_index_ < static_cast<int>(saved_wifi_list_.size())) {
                DeleteSavedWifi(saved_selected_index_);
                int new_total = TotalSavedItems();
                if (saved_selected_index_ >= new_total && saved_selected_index_ > 0) {
                    saved_selected_index_--;
                }
                if (saved_scroll_offset_ > saved_selected_index_) {
                    saved_scroll_offset_ = saved_selected_index_;
                }
                DrawSavedWifiList();
            }
            break;

        default:
            break;
    }
}

void WifiConfigUI::HandleConnectingKey(const KeyEvent& event) {
    if (IsEscKey(event, false)) {
        ESP_LOGI(TAG, "User cancelled WiFi connection attempt");
        is_active_.store(false);
    }
}

void WifiConfigUI::HandleResultKey(const KeyEvent& event) {
    if (state_ == WifiConfigState::Failed) {
        if (event.key_code == KC_ENTER) {
            state_ = WifiConfigState::InputPassword;
            RedrawPasswordInput();
        } else if (IsEscKey(event, false)) {
            ReturnToListOrExit();
        }
    }
}

void WifiConfigUI::UpdateCursor() {
    uint32_t now = esp_log_timestamp();
    if (now - last_cursor_toggle_ >= CURSOR_BLINK_MS) {
        cursor_visible_ = !cursor_visible_;
        last_cursor_toggle_ = now;

        if (state_ == WifiConfigState::InputPassword) {
            RedrawPasswordInput();
        } else if (state_ == WifiConfigState::InputSsid ||
                   state_ == WifiConfigState::InputManualPwd) {
            RedrawManualInput();
        }
    }
}
