#ifndef WIFI_CONFIG_UI_H
#define WIFI_CONFIG_UI_H

#include "cardputer_keyboard.h"
#include "display/lcd_display.h"
#include "lvgl_font.h"

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <utility>
#include <vector>

// WiFi scan result structure
struct WifiScanResult {
    std::string ssid;
    int8_t rssi = -100;
    uint8_t channel = 0;
    bool is_encrypted = true;
};

// WiFi configuration UI state machine
enum class WifiConfigState {
    Scanning,        // Scanning for WiFi networks
    SelectWifi,      // Selecting from WiFi list
    InputPassword,   // Entering password for selected WiFi
    InputSsid,       // Manual SSID input
    InputManualPwd,  // Manual password input (after SSID)
    SavedList,       // Viewing saved WiFi list
    Connecting,      // Connecting to WiFi
    Success,         // Connection successful
    Failed           // Connection failed
};

// Result of WiFi configuration
enum class WifiConfigResult {
    None,       // Still in progress
    Connected,  // Successfully connected
    Cancelled   // User cancelled
};

class WifiConfigUI {
public:
    using ConnectCallback =
        std::function<void(const std::string& ssid, const std::string& password)>;

    explicit WifiConfigUI(LcdDisplay* display);
    ~WifiConfigUI();

    // Start the WiFi configuration UI (scan & select)
    void Start();

    // Start directly with saved WiFi list
    void StartWithSavedList();

    // Handle keyboard events, returns result
    WifiConfigResult HandleKeyEvent(const KeyEvent& event);

    // Set callback for when connection should be attempted
    void SetConnectCallback(ConnectCallback callback) { connect_callback_ = std::move(callback); }

    // Notify connection result (thread-safe, may be called from worker task)
    void OnConnectResult(bool success);

    // Check if UI is active
    bool IsActive() const { return is_active_.load(); }

    // Update cursor blink state (optional periodic call)
    void UpdateCursor();

private:
    LcdDisplay* display_;
    lv_obj_t* screen_ = nullptr;
    std::shared_ptr<LvglFont> text_font_;
    const lv_font_t* ui_font_ = nullptr;
    int row_height_ = 28;
    int max_visible_items_ = 3;

    WifiConfigState state_ = WifiConfigState::Scanning;
    std::atomic<bool> is_active_{false};
    bool entered_from_saved_ = false;
    bool show_password_ = false;
    ConnectCallback connect_callback_;

    // WiFi scan results (sorted by RSSI descending, deduplicated by SSID)
    std::vector<WifiScanResult> scan_results_;
    int selected_index_ = 0;
    int scroll_offset_ = 0;

    // Saved WiFi list
    std::vector<std::pair<std::string, std::string>> saved_wifi_list_;
    int saved_selected_index_ = 0;
    int saved_scroll_offset_ = 0;

    // Input buffers
    std::string input_ssid_;
    std::string input_password_;
    std::string selected_ssid_;
    bool selected_is_encrypted_ = true;
    bool input_focus_on_password_ = false;

    // Cursor blinking
    bool cursor_visible_ = true;
    uint32_t last_cursor_toggle_ = 0;
    static constexpr uint32_t CURSOR_BLINK_MS = 500;
    static constexpr int MAX_INPUT_LENGTH = 64;

    void OpenScreen();
    lv_obj_t* ClearScreen();
    bool IsEscKey(const KeyEvent& event, bool is_text_input) const;
    int TotalSelectItems() const { return static_cast<int>(scan_results_.size()) + 1; }
    int TotalSavedItems() const { return static_cast<int>(saved_wifi_list_.size()) + 1; }

    // State transitions & rendering
    void StartScanning();
    void ShowScanResults();
    void ShowPasswordInput();
    void ShowManualInput();
    void ShowSavedList();
    void ShowConnecting();
    void ShowSuccess();
    void ShowFailed();

    void RedrawPasswordInput();
    void RedrawManualInput();

    // Key handlers
    void HandleScanningKey(const KeyEvent& event);
    void HandleSelectWifiKey(const KeyEvent& event);
    void HandlePasswordInputKey(const KeyEvent& event);
    void HandleManualInputKey(const KeyEvent& event);
    void HandleSavedListKey(const KeyEvent& event);
    void HandleConnectingKey(const KeyEvent& event);
    void HandleResultKey(const KeyEvent& event);

    // Drawing helpers
    void DrawHeader(const char* title, const char* right_badge = nullptr);
    void DrawFooter(const char* hint);
    void DrawWifiList();
    void DrawSavedWifiList();
    static lv_color_t GetRssiColor(int8_t rssi);

    // Data & network helpers
    void LoadSavedWifiList();
    void DeleteSavedWifi(int index);
    void DoWifiScan();
    void AttemptConnection();
    void ReturnToListOrExit();
};

#endif  // WIFI_CONFIG_UI_H
