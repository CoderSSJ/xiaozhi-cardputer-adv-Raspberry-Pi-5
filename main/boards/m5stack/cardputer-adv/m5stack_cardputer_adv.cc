#include "wifi_board.h"
#include "wifi_config_ui.h"
#include "codecs/es8311_audio_codec.h"
#include "display/lcd_display.h"
#include "application.h"
#include "button.h"
#include "config.h"
#include "i2c_device.h"
#include "tca8418_keyboard.h"
#include "adc_battery_monitor.h"
#include "cardputer_imu.h"
#include "cardputer_pi_mcp.h"
#include "cardputer_terminal.h"
#include "mcp_server.h"
#include "settings.h"

#include <esp_idf_version.h>
#include <esp_log.h>
#include <sdkconfig.h>
#include <driver/i2c_master.h>
#include <driver/i2s_common.h>
#include <driver/spi_common.h>
#include <esp_lcd_panel_io.h>
#include <esp_lcd_panel_ops.h>
#include <esp_lcd_panel_vendor.h>
#include <i2c_bus.h>
#include <wifi_manager.h>
#include <ssid_manager.h>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <memory>
#include <mutex>

#define TAG "CardputerAdv"

// Backlight uses percentage scale (0-100). Keep a minimum of 30% to avoid a too-dim screen.
#define MIN_BRIGHTNESS 30

class M5StackCardputerAdvBoard : public WifiBoard {
private:
    i2c_bus_handle_t shared_i2c_bus_handle_ = nullptr;
    i2c_master_bus_handle_t i2c_bus_ = nullptr;
    LcdDisplay* display_;
    Button boot_button_;
    esp_lcd_panel_io_handle_t panel_io_ = nullptr;
    esp_lcd_panel_handle_t panel_ = nullptr;
    Tca8418Keyboard* keyboard_ = nullptr;
    AdcBatteryMonitor* battery_monitor_ = nullptr;
    std::unique_ptr<CardputerImu> imu_;
    std::unique_ptr<CardputerPiMcp> pi_mcp_;
    std::unique_ptr<CardputerTerminal> terminal_;
    std::atomic<bool> terminal_mode_{false};
    bool shake_enabled_ = true;
    ShakeSensitivity shake_sensitivity_ = ShakeSensitivity::kMedium;
    std::unique_ptr<WifiConfigUI> wifi_config_ui_;
    std::mutex wifi_ui_mutex_;
    std::atomic<bool> wifi_config_mode_{false};
    std::atomic<bool> wifi_connect_cancel_{false};
    std::atomic<uint32_t> wifi_connect_epoch_{0};

    struct WifiConnectJob {
        M5StackCardputerAdvBoard* board;
        std::string ssid;
        std::string password;
        uint32_t epoch;
    };

    static double Round3(float v) {
        return std::round(static_cast<double>(v) * 1000.0) / 1000.0;
    }

    static double Round1(float v) {
        return std::round(static_cast<double>(v) * 10.0) / 10.0;
    }

    void InitializeI2c() {
        ESP_LOGI(TAG, "Initialize shared I2C bus (ES8311 / TCA8418 / BMI270)");
        i2c_config_t i2c_cfg = {
            .mode = I2C_MODE_MASTER,
            .sda_io_num = AUDIO_CODEC_I2C_SDA_PIN,
            .scl_io_num = AUDIO_CODEC_I2C_SCL_PIN,
            .sda_pullup_en = true,
            .scl_pullup_en = true,
            .master =
                {
                    .clk_speed = IMU_I2C_FREQ_HZ,
                },
            .clk_flags = 0,
        };
        shared_i2c_bus_handle_ = i2c_bus_create(I2C_NUM_0, &i2c_cfg);
        if (shared_i2c_bus_handle_ == nullptr) {
            ESP_LOGE(TAG, "Failed to create shared I2C bus");
            ESP_ERROR_CHECK(ESP_FAIL);
        }
#if ESP_IDF_VERSION >= ESP_IDF_VERSION_VAL(5, 3, 0) && !CONFIG_I2C_BUS_BACKWARD_CONFIG
        i2c_bus_ = i2c_bus_get_internal_bus_handle(shared_i2c_bus_handle_);
#else
#error "Cardputer Adv requires i2c_bus_get_internal_bus_handle() support"
#endif
        if (i2c_bus_ == nullptr) {
            ESP_LOGE(TAG, "Failed to obtain internal I2C master handle");
            ESP_ERROR_CHECK(ESP_FAIL);
        }
    }

    void I2cDetect() {
        uint8_t address;
        ESP_LOGI(TAG, "I2C device scan:");
        printf("     0  1  2  3  4  5  6  7  8  9  a  b  c  d  e  f\r\n");
        for (int i = 0; i < 128; i += 16) {
            printf("%02x: ", i);
            for (int j = 0; j < 16; j++) {
                fflush(stdout);
                address = i + j;
                esp_err_t ret = i2c_master_probe(i2c_bus_, address, pdMS_TO_TICKS(200));
                if (ret == ESP_OK) {
                    printf("%02x ", address);
                } else if (ret == ESP_ERR_TIMEOUT) {
                    printf("UU ");
                } else {
                    printf("-- ");
                }
            }
            printf("\r\n");
        }
    }

    void InitializeSpi() {
        ESP_LOGI(TAG, "Initialize SPI bus");
        spi_bus_config_t buscfg = {};
        buscfg.mosi_io_num = DISPLAY_SPI_MOSI_PIN;
        buscfg.miso_io_num = GPIO_NUM_NC;
        buscfg.sclk_io_num = DISPLAY_SPI_SCLK_PIN;
        buscfg.quadwp_io_num = GPIO_NUM_NC;
        buscfg.quadhd_io_num = GPIO_NUM_NC;
        buscfg.max_transfer_sz = DISPLAY_WIDTH * DISPLAY_HEIGHT * sizeof(uint16_t);
        ESP_ERROR_CHECK(spi_bus_initialize(SPI3_HOST, &buscfg, SPI_DMA_CH_AUTO));
    }

    void InitializeSt7789Display() {
        ESP_LOGI(TAG, "Initialize ST7789V2 display");

        esp_lcd_panel_io_spi_config_t io_config = {};
        io_config.cs_gpio_num = DISPLAY_SPI_CS_PIN;
        io_config.dc_gpio_num = DISPLAY_DC_PIN;
        io_config.spi_mode = 0;
        io_config.pclk_hz = 40 * 1000 * 1000;
        io_config.trans_queue_depth = 10;
        io_config.lcd_cmd_bits = 8;
        io_config.lcd_param_bits = 8;
        io_config.flags.sio_mode = 1;  // 3-wire SPI mode (M5GFX uses spi_3wire = true)
        ESP_ERROR_CHECK(esp_lcd_new_panel_io_spi(SPI3_HOST, &io_config, &panel_io_));

        ESP_LOGI(TAG, "Install ST7789 panel driver");
        esp_lcd_panel_dev_config_t panel_config = {};
        panel_config.reset_gpio_num = DISPLAY_RST_PIN;
        panel_config.rgb_ele_order = LCD_RGB_ELEMENT_ORDER_RGB;
        panel_config.bits_per_pixel = 16;

        ESP_ERROR_CHECK(esp_lcd_new_panel_st7789(panel_io_, &panel_config, &panel_));
        ESP_ERROR_CHECK(esp_lcd_panel_reset(panel_));
        ESP_ERROR_CHECK(esp_lcd_panel_init(panel_));
        ESP_ERROR_CHECK(esp_lcd_panel_invert_color(panel_, true));
        ESP_ERROR_CHECK(esp_lcd_panel_swap_xy(panel_, DISPLAY_SWAP_XY));
        ESP_ERROR_CHECK(esp_lcd_panel_mirror(panel_, DISPLAY_MIRROR_X, DISPLAY_MIRROR_Y));

        display_ = new SpiLcdDisplay(panel_io_, panel_,
            DISPLAY_WIDTH, DISPLAY_HEIGHT, DISPLAY_OFFSET_X, DISPLAY_OFFSET_Y,
            DISPLAY_MIRROR_X, DISPLAY_MIRROR_Y, DISPLAY_SWAP_XY);
    }

    void InitializeButtons() {
        boot_button_.OnClick([this]() {
            auto& app = Application::GetInstance();
            if (app.GetDeviceState() == kDeviceStateStarting) {
                EnterWifiConfigMode();
                return;
            }
            app.ToggleChatState();
        });
    }

    void InitializeBatteryMonitor() {
        ESP_LOGI(TAG, "Initialize battery monitor (GPIO%d, %dK/%dK divider)",
                 BATTERY_ADC_CHANNEL, (int)(BATTERY_UPPER_RESISTOR / 1000), (int)(BATTERY_LOWER_RESISTOR / 1000));
        battery_monitor_ = new AdcBatteryMonitor(
            BATTERY_ADC_UNIT, BATTERY_ADC_CHANNEL,
            BATTERY_UPPER_RESISTOR, BATTERY_LOWER_RESISTOR,
            BATTERY_CHARGING_PIN);
    }

    void InitializeKeyboard() {
        ESP_LOGI(TAG, "Initialize TCA8418 keyboard");
        keyboard_ = new Tca8418Keyboard(i2c_bus_, KEYBOARD_TCA8418_ADDR, KEYBOARD_INT_PIN);
        keyboard_->Initialize();

        // Set legacy callback for volume/brightness control
        keyboard_->SetKeyCallback([this](LegacyKeyCode key) {
            HandleLegacyKeyPress(key);
        });

        // Set full key event callback for WiFi config and text input
        keyboard_->SetKeyEventCallback([this](const KeyEvent& event) {
            HandleKeyEvent(event);
        });
    }

    void HandleKeyEvent(const KeyEvent& event) {
        uint8_t mods = keyboard_ ? keyboard_->GetModifierMask() : 0;

        // Handle active USB Pocket Terminal mode
        if (terminal_mode_.load()) {
            if (terminal_ && !terminal_->HandleKeyEvent(event, mods)) {
                ExitTerminalMode();
            }
            return;
        }

        // Handle active WiFi config UI
        if (wifi_config_mode_.load()) {
            WifiConfigResult result = WifiConfigResult::None;
            {
                std::lock_guard<std::mutex> lock(wifi_ui_mutex_);
                if (wifi_config_ui_) {
                    result = wifi_config_ui_->HandleKeyEvent(event);
                }
            }
            if (result == WifiConfigResult::Connected) {
                ESP_LOGI(TAG, "WiFi connected via keyboard config");
                ExitWifiConfigMode(true);
            } else if (result == WifiConfigResult::Cancelled) {
                ESP_LOGI(TAG, "WiFi config cancelled");
                ExitWifiConfigMode(false);
            }
            return;
        }

        if (!event.pressed || event.is_modifier) {
            return;
        }

        // Ctrl+T toggles USB Pocket Terminal (Raspberry Pi Shell) from any normal state
        if ((mods & KEY_MOD_CTRL) != 0 && event.key_code == KC_T) {
            EnterTerminalMode();
            return;
        }

        auto& app = Application::GetInstance();
        auto state = app.GetDeviceState();
        bool has_ctrl_or_opt = (mods & (KEY_MOD_CTRL | KEY_MOD_OPT)) != 0;

        // W / S work directly during WiFi config or startup scanning;
        // Ctrl+W / Opt+W also opens WiFi config from Idle anytime.
        if (state == kDeviceStateWifiConfiguring || state == kDeviceStateStarting) {
            if (event.key_code == KC_W) {
                ESP_LOGI(TAG, "W key pressed - entering keyboard WiFi config");
                StartKeyboardWifiConfig();
            } else if (event.key_code == KC_S) {
                ESP_LOGI(TAG, "S key pressed - showing saved WiFi list");
                StartKeyboardWifiConfigSaved();
            }
        } else if (state == kDeviceStateIdle && has_ctrl_or_opt) {
            if (event.key_code == KC_W) {
                ESP_LOGI(TAG, "Ctrl/Opt+W pressed - entering keyboard WiFi config");
                StartKeyboardWifiConfig();
            } else if (event.key_code == KC_S) {
                ESP_LOGI(TAG, "Ctrl/Opt+S pressed - showing saved WiFi list");
                StartKeyboardWifiConfigSaved();
            }
        }
    }

    void HandleLegacyKeyPress(LegacyKeyCode key) {
        // Skip if in WiFi config mode or USB Pocket Terminal mode
        if (wifi_config_mode_.load() || terminal_mode_.load()) {
            return;
        }

        auto& app = Application::GetInstance();
        auto* codec = GetAudioCodec();
        auto* backlight = GetBacklight();

        switch (key) {
            case KEY_UP: {
                // Volume up
                int current_vol = codec->output_volume();
                int step = (current_vol <= 20 || current_vol >= 80) ? 1 : 10;
                int new_vol = std::min(100, current_vol + step);
                codec->SetOutputVolume(new_vol);
                char msg[32];
                snprintf(msg, sizeof(msg), "Volume: %d%%", new_vol);
                display_->ShowNotification(msg, 1500);
                ESP_LOGI(TAG, "Volume up: %d%%", new_vol);
                break;
            }
            case KEY_DOWN: {
                // Volume down
                int current_vol = codec->output_volume();
                int step = (current_vol <= 20 || current_vol >= 80) ? 1 : 10;
                int new_vol = std::max(0, current_vol - step);
                codec->SetOutputVolume(new_vol);
                char msg[32];
                snprintf(msg, sizeof(msg), "Volume: %d%%", new_vol);
                display_->ShowNotification(msg, 1500);
                ESP_LOGI(TAG, "Volume down: %d%%", new_vol);
                break;
            }
            case KEY_RIGHT: {
                // Brightness up
                uint8_t current_br = backlight->brightness();
                int step = (current_br <= (MIN_BRIGHTNESS + 20) || current_br >= 80) ? 1 : 10;
                int new_br = std::min(100, (int)current_br + step);
                backlight->SetBrightness(new_br, true);
                char msg[32];
                snprintf(msg, sizeof(msg), "Brightness: %d%%", new_br);
                display_->ShowNotification(msg, 1500);
                ESP_LOGI(TAG, "Brightness up: %d%%", new_br);
                break;
            }
            case KEY_LEFT: {
                // Brightness down (minimum 30%)
                uint8_t current_br = backlight->brightness();
                int step = (current_br <= (MIN_BRIGHTNESS + 20) || current_br >= 80) ? 1 : 10;
                int new_br = std::max((int)MIN_BRIGHTNESS, (int)current_br - step);
                backlight->SetBrightness(new_br, true);
                char msg[32];
                snprintf(msg, sizeof(msg), "Brightness: %d%%", new_br);
                display_->ShowNotification(msg, 1500);
                ESP_LOGI(TAG, "Brightness down: %d%%", new_br);
                break;
            }
            case KEY_ENTER: {
                // Match boot button behavior (start/stop chat depending on current state).
                if (app.GetDeviceState() != kDeviceStateStarting) {
                    app.ToggleChatState();
                    ESP_LOGI(TAG, "Enter key: Toggle chat state");
                }
                break;
            }
            default:
                break;
        }
    }

    void StartKeyboardWifiConfig() {
        ESP_LOGI(TAG, "Starting keyboard WiFi config UI");
        {
            std::lock_guard<std::mutex> lock(wifi_ui_mutex_);
            wifi_config_mode_.store(true);
            wifi_config_ui_ = std::make_unique<WifiConfigUI>(display_);
            wifi_config_ui_->SetConnectCallback(
                [this](const std::string& ssid, const std::string& password) {
                    AttemptWifiConnection(ssid, password);
                });
        }
        std::lock_guard<std::mutex> lock(wifi_ui_mutex_);
        if (wifi_config_ui_) {
            wifi_config_ui_->Start();
        }
    }

    void StartKeyboardWifiConfigSaved() {
        ESP_LOGI(TAG, "Starting keyboard WiFi config UI (saved list)");
        std::lock_guard<std::mutex> lock(wifi_ui_mutex_);
        wifi_config_mode_.store(true);
        wifi_config_ui_ = std::make_unique<WifiConfigUI>(display_);
        wifi_config_ui_->SetConnectCallback(
            [this](const std::string& ssid, const std::string& password) {
                AttemptWifiConnection(ssid, password);
            });
        wifi_config_ui_->StartWithSavedList();
    }

    static void WifiConnectTask(void* arg) {
        std::unique_ptr<WifiConnectJob> job(static_cast<WifiConnectJob*>(arg));
        auto* self = job->board;
        auto& ssid_manager = SsidManager::GetInstance();
        auto& wifi_manager = WifiManager::GetInstance();

        // Check whether this SSID was already saved before this attempt
        bool existed_before = false;
        std::string old_password;
        for (const auto& item : ssid_manager.GetSsidList()) {
            if (item.ssid == job->ssid) {
                existed_before = true;
                old_password = item.password;
                break;
            }
        }

        // Stop both Config AP and active Station so StartStation() always reconnects cleanly
        if (wifi_manager.IsConfigMode()) {
            wifi_manager.StopConfigAp();
        }
        wifi_manager.StopStation();

        ssid_manager.AddSsid(job->ssid, job->password);
        wifi_manager.StartStation();

        bool connected = false;
        bool cancelled = false;
        for (int i = 0; i < 150; ++i) {  // 15s timeout, responsive to Esc cancel every 100ms
            if (self->wifi_connect_cancel_.load() ||
                self->wifi_connect_epoch_.load() != job->epoch) {
                cancelled = true;
                break;
            }
            if (wifi_manager.IsConnected() && wifi_manager.GetSsid() == job->ssid) {
                connected = true;
                break;
            }
            vTaskDelay(pdMS_TO_TICKS(100));
        }

        if (!connected) {
            // Roll back temporary or wrong password entry so saved list stays clean
            const auto& list = ssid_manager.GetSsidList();
            if (!list.empty() && list[0].ssid == job->ssid) {
                if (existed_before) {
                    ssid_manager.AddSsid(job->ssid, old_password);
                } else {
                    ssid_manager.RemoveSsid(0);
                }
            }
            if (!cancelled) {
                wifi_manager.StopStation();
            }
        }

        if (!cancelled) {
            std::lock_guard<std::mutex> lock(self->wifi_ui_mutex_);
            if (self->wifi_config_mode_.load() && self->wifi_config_ui_ &&
                self->wifi_connect_epoch_.load() == job->epoch) {
                self->wifi_config_ui_->OnConnectResult(connected);
            }
        }

        vTaskDelete(nullptr);
    }

    void AttemptWifiConnection(const std::string& ssid, const std::string& password) {
        ESP_LOGI(TAG, "Attempting WiFi connection to: %s", ssid.c_str());
        uint32_t epoch = wifi_connect_epoch_.fetch_add(1) + 1;
        wifi_connect_cancel_.store(false);

        auto* job = new WifiConnectJob{this, ssid, password, epoch};
        if (xTaskCreate(WifiConnectTask, "wifi_conn_task", 4096, job, 5, nullptr) != pdPASS) {
            delete job;
            ESP_LOGE(TAG, "Failed to spawn wifi_conn_task");
            if (wifi_config_ui_) {
                wifi_config_ui_->OnConnectResult(false);
            }
        }
    }

    bool ShouldReconnectOnConfigModeExit() const override {
        return !wifi_config_mode_.load();
    }

    void ExitWifiConfigMode(bool connected) {
        ESP_LOGI(TAG, "Exiting keyboard WiFi config mode (connected=%d)", connected ? 1 : 0);
        wifi_connect_cancel_.store(true);
        wifi_connect_epoch_.fetch_add(1);
        {
            std::lock_guard<std::mutex> lock(wifi_ui_mutex_);
            wifi_config_mode_.store(false);
            wifi_config_ui_.reset();
        }

        if (connected) {
            return;
        }

        // Restore normal WiFi flow if we are not already connected
        auto& wifi_manager = WifiManager::GetInstance();
        if (!wifi_manager.IsConnected()) {
            auto& app = Application::GetInstance();
            if (app.GetDeviceState() == kDeviceStateWifiConfiguring) {
                if (SsidManager::GetInstance().GetSsidList().empty()) {
                    wifi_manager.StartConfigAp();
                } else {
                    TryWifiConnect();
                }
            } else {
                wifi_manager.StartStation();
            }
        }
    }

    void EnterTerminalMode() {
        if (terminal_mode_.load()) {
            return;
        }
        terminal_ = std::make_unique<CardputerTerminal>(display_);
        if (terminal_->Start()) {
            terminal_mode_.store(true);
        } else {
            terminal_.reset();
        }
    }

    void ExitTerminalMode() {
        terminal_mode_.store(false);
        if (terminal_) {
            terminal_->Stop();
            terminal_.reset();
        }
    }

    void InitializeImu() {
        Settings settings("cardputer");
        shake_enabled_ = settings.GetInt("shake_enabled", 1) != 0;
        int sens_raw = settings.GetInt("shake_sens", static_cast<int>(ShakeSensitivity::kMedium));
        if (sens_raw < static_cast<int>(ShakeSensitivity::kLow) ||
            sens_raw > static_cast<int>(ShakeSensitivity::kHigh)) {
            sens_raw = static_cast<int>(ShakeSensitivity::kMedium);
        }
        shake_sensitivity_ = static_cast<ShakeSensitivity>(sens_raw);

        imu_ = std::make_unique<CardputerImu>(shared_i2c_bus_handle_);
        esp_err_t ret = imu_->Initialize(shake_enabled_, shake_sensitivity_);
        if (ret == ESP_OK) {
            imu_->SetShakeCallback([this]() { HandleShakeDetected(); });
        } else {
            ESP_LOGW(TAG, "BMI270 IMU unavailable (%s), shake interaction disabled",
                     esp_err_to_name(ret));
        }
    }

    void HandleShakeDetected() {
        if (wifi_config_mode_.load() || terminal_mode_.load()) {
            return;
        }
        Application::GetInstance().Schedule([this]() {
            if (wifi_config_mode_.load() || terminal_mode_.load()) {
                return;
            }
            auto& app = Application::GetInstance();
            auto state = app.GetDeviceState();
            if (state != kDeviceStateIdle && state != kDeviceStateListening &&
                state != kDeviceStateSpeaking && state != kDeviceStateNotifying) {
                ESP_LOGD(TAG, "Shake ignored in device state %d", static_cast<int>(state));
                return;
            }
            if (display_ != nullptr) {
#ifdef CONFIG_LANGUAGE_ZH_CN
                const char* toast = "摇一摇: 开始聆听";
                if (state == kDeviceStateSpeaking) {
                    toast = "摇一摇: 已打断";
                } else if (state == kDeviceStateListening) {
                    toast = "摇一摇: 停止聆听";
                }
#else
                const char* toast = "Shake: Listening";
                if (state == kDeviceStateSpeaking) {
                    toast = "Shake: Interrupted";
                } else if (state == kDeviceStateListening) {
                    toast = "Shake: Stop";
                }
#endif
                display_->ShowNotification(toast, 1200);
            }
            app.ToggleChatState();
        });
    }

    void InitializeMcpTools() {
        auto& mcp_server = McpServer::GetInstance();

        mcp_server.AddTool(
            "self.imu.get_data",
            "Read 6-axis IMU (BMI270) accelerometer (g), gyroscope (deg/s), pitch/roll angles, "
            "posture, and shake-to-talk status on Cardputer-Adv.",
            PropertyList(),
            [this](const PropertyList&) -> ToolResult {
                cJSON* root = cJSON_CreateObject();
                if (root == nullptr) {
                    return std::unexpected("Failed to allocate JSON object");
                }

                bool ready = imu_ && imu_->IsReady();
                cJSON_AddBoolToObject(root, "ready", ready);
                if (!ready) {
                    cJSON_AddStringToObject(root, "error", "BMI270 IMU not initialized");
                    return root;
                }

                ImuSample sample;
                if (!imu_->ReadSample(sample)) {
                    cJSON_Delete(root);
                    return std::unexpected("Failed to read BMI270 sensor data");
                }

                cJSON* accel = cJSON_AddObjectToObject(root, "accel_g");
                if (accel != nullptr) {
                    cJSON_AddNumberToObject(accel, "x", Round3(sample.accel_x_g));
                    cJSON_AddNumberToObject(accel, "y", Round3(sample.accel_y_g));
                    cJSON_AddNumberToObject(accel, "z", Round3(sample.accel_z_g));
                }

                cJSON* gyro = cJSON_AddObjectToObject(root, "gyro_dps");
                if (gyro != nullptr) {
                    cJSON_AddNumberToObject(gyro, "x", Round1(sample.gyro_x_dps));
                    cJSON_AddNumberToObject(gyro, "y", Round1(sample.gyro_y_dps));
                    cJSON_AddNumberToObject(gyro, "z", Round1(sample.gyro_z_dps));
                }

                cJSON* orient = cJSON_AddObjectToObject(root, "orientation");
                if (orient != nullptr) {
                    cJSON_AddNumberToObject(orient, "pitch_deg", Round1(sample.pitch_deg));
                    cJSON_AddNumberToObject(orient, "roll_deg", Round1(sample.roll_deg));
                    cJSON_AddStringToObject(orient, "posture", sample.posture);
                }

                cJSON* shake = cJSON_AddObjectToObject(root, "shake_to_talk");
                if (shake != nullptr) {
                    cJSON_AddBoolToObject(shake, "enabled", imu_->IsShakeEnabled());
                    cJSON_AddStringToObject(
                        shake, "sensitivity",
                        CardputerImu::SensitivityToString(imu_->GetShakeSensitivity()));
                    cJSON_AddNumberToObject(shake, "trigger_count", imu_->GetShakeCount());
                }
                return root;
            });

        mcp_server.AddTool(
            "self.imu.set_shake_to_talk",
            "Enable or disable shake-to-talk / shake-to-interrupt on Cardputer-Adv, and optionally "
            "set sensitivity ('low', 'medium', or 'high'). Settings are saved across reboots.",
            PropertyList({
                Property("enabled", kPropertyTypeBoolean),
                Property("sensitivity", kPropertyTypeString, std::string("")),
            }),
            [this](const PropertyList& properties) -> ToolResult {
                bool enabled = properties["enabled"].value<bool>();
                std::string sens_str = properties["sensitivity"].value<std::string>();

                ShakeSensitivity next_sens = shake_sensitivity_;
                if (!sens_str.empty()) {
                    if (!CardputerImu::ParseSensitivity(sens_str.c_str(), next_sens)) {
                        return std::unexpected(
                            "Invalid sensitivity '" + sens_str +
                            "'. Expected 'low', 'medium', or 'high'.");
                    }
                }

                shake_enabled_ = enabled;
                shake_sensitivity_ = next_sens;

                Settings settings("cardputer", true);
                settings.SetInt("shake_enabled", shake_enabled_ ? 1 : 0);
                settings.SetInt("shake_sens", static_cast<int>(shake_sensitivity_));

                if (imu_) {
                    imu_->SetShakeSensitivity(shake_sensitivity_);
                    imu_->SetShakeEnabled(shake_enabled_);
                }

                const char* sens_label = CardputerImu::SensitivityToString(shake_sensitivity_);
                Application::GetInstance().Schedule([this, enabled, sens_label]() {
                    if (display_ != nullptr) {
                        char msg[48];
#ifdef CONFIG_LANGUAGE_ZH_CN
                        snprintf(msg, sizeof(msg), "摇一摇: %s (%s)", enabled ? "开启" : "关闭",
                                 sens_label);
#else
                        snprintf(msg, sizeof(msg), "Shake: %s (%s)", enabled ? "ON" : "OFF",
                                 sens_label);
#endif
                        display_->ShowNotification(msg, 1500);
                    }
                });

                cJSON* root = cJSON_CreateObject();
                if (root == nullptr) {
                    return std::unexpected("Failed to allocate JSON object");
                }
                cJSON_AddBoolToObject(root, "ready", imu_ && imu_->IsReady());
                cJSON_AddBoolToObject(root, "shake_enabled", shake_enabled_);
                cJSON_AddStringToObject(root, "sensitivity", sens_label);
                return root;
            });

        mcp_server.AddTool(
            "self.imu.get_status",
            "Get Cardputer-Adv BMI270 IMU status, shake-to-talk switch state, sensitivity, and "
            "total shake trigger count.",
            PropertyList(),
            [this](const PropertyList&) -> ToolResult {
                cJSON* root = cJSON_CreateObject();
                if (root == nullptr) {
                    return std::unexpected("Failed to allocate JSON object");
                }
                bool ready = imu_ && imu_->IsReady();
                cJSON_AddBoolToObject(root, "ready", ready);
                cJSON_AddBoolToObject(root, "shake_enabled",
                                      imu_ ? imu_->IsShakeEnabled() : shake_enabled_);
                cJSON_AddStringToObject(
                    root, "sensitivity",
                    CardputerImu::SensitivityToString(imu_ ? imu_->GetShakeSensitivity()
                                                           : shake_sensitivity_));
                cJSON_AddNumberToObject(root, "trigger_count",
                                        imu_ ? imu_->GetShakeCount() : 0);
                return root;
            });

        pi_mcp_ = std::make_unique<CardputerPiMcp>(display_);
        pi_mcp_->Initialize();
    }

public:
    M5StackCardputerAdvBoard() : boot_button_(BOOT_BUTTON_GPIO) {
        InitializeI2c();
        I2cDetect();
        InitializeSpi();
        InitializeSt7789Display();
        InitializeButtons();
        InitializeKeyboard();
        InitializeBatteryMonitor();
        InitializeImu();
        InitializeMcpTools();
        GetBacklight()->RestoreBrightness();
    }

    virtual AudioCodec* GetAudioCodec() override {
        // Cardputer Adv (no MCLK, internal clocking) needs I2S channels
        // disabled after construction so esp_codec_dev_open can configure
        // the ES8311 codec before channels start running.
        static struct CardputerAdvEs8311 : public Es8311AudioCodec {
            CardputerAdvEs8311(void* i2c, i2c_port_t port, int in_rate, int out_rate,
                gpio_num_t mclk, gpio_num_t bclk, gpio_num_t ws,
                gpio_num_t dout, gpio_num_t din, gpio_num_t pa,
                uint8_t addr, bool use_mclk)
                : Es8311AudioCodec(i2c, port, in_rate, out_rate,
                    mclk, bclk, ws, dout, din, pa, addr, use_mclk) {
                i2s_channel_disable(tx_handle_);
                i2s_channel_disable(rx_handle_);
            }
        } audio_codec(
            i2c_bus_, I2C_NUM_0,
            AUDIO_INPUT_SAMPLE_RATE, AUDIO_OUTPUT_SAMPLE_RATE,
            AUDIO_I2S_GPIO_MCLK, AUDIO_I2S_GPIO_BCLK, AUDIO_I2S_GPIO_WS,
            AUDIO_I2S_GPIO_DOUT, AUDIO_I2S_GPIO_DIN,
            AUDIO_CODEC_PA_PIN, AUDIO_CODEC_ES8311_ADDR,
            false);  // use_mclk = false
        return &audio_codec;
    }

    virtual Display* GetDisplay() override {
        return display_;
    }

    virtual Backlight* GetBacklight() override {
        // M5GFX uses 256Hz PWM frequency for Cardputer backlight
        static PwmBacklight backlight(DISPLAY_BACKLIGHT_PIN, DISPLAY_BACKLIGHT_OUTPUT_INVERT, 256);
        return &backlight;
    }

    virtual bool GetBatteryLevel(int& level, bool& charging, bool& discharging) override {
        if (battery_monitor_ == nullptr) {
            return false;
        }
        charging = battery_monitor_->IsCharging();
        discharging = battery_monitor_->IsDischarging();
        level = battery_monitor_->GetBatteryLevel();
        return true;
    }
};

DECLARE_BOARD(M5StackCardputerAdvBoard);
