/*
 * @Author: 孙士杰 <static_ssj@outlook.com>
 * @Date: 2026-12-24 14:52:18 +08:00
 * @Description: M5Stack Cardputer-Adv BMI270 六轴 IMU 驱动与摇一摇检测接口
 * Copyright (c) 2026 孙士杰 (CoderSSJ). All rights reserved.
 */

#ifndef CARDPUTER_IMU_H
#define CARDPUTER_IMU_H

#include <atomic>
#include <cstdint>
#include <functional>
#include <mutex>

#include <esp_err.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

#include "bmi270_api.h"
#include "i2c_bus.h"

enum class ShakeSensitivity : int {
    kLow = 0,
    kMedium = 1,
    kHigh = 2,
};

struct ImuSample {
    bool valid = false;
    float accel_x_g = 0.0f;
    float accel_y_g = 0.0f;
    float accel_z_g = 0.0f;
    float gyro_x_dps = 0.0f;
    float gyro_y_dps = 0.0f;
    float gyro_z_dps = 0.0f;
    float pitch_deg = 0.0f;
    float roll_deg = 0.0f;
    const char* posture = "unknown";
};

class CardputerImu {
public:
    using ShakeCallback = std::function<void()>;

    explicit CardputerImu(i2c_bus_handle_t i2c_bus);
    ~CardputerImu();

    CardputerImu(const CardputerImu&) = delete;
    CardputerImu& operator=(const CardputerImu&) = delete;

    esp_err_t Initialize(bool shake_enabled, ShakeSensitivity sensitivity);
    bool IsReady() const { return ready_.load(); }

    bool ReadSample(ImuSample& sample);

    void SetShakeCallback(ShakeCallback callback);
    void SetShakeEnabled(bool enabled);
    bool IsShakeEnabled() const { return shake_enabled_.load(); }

    void SetShakeSensitivity(ShakeSensitivity sensitivity);
    ShakeSensitivity GetShakeSensitivity() const { return sensitivity_.load(); }
    int GetShakeCount() const { return shake_count_.load(); }

    static const char* SensitivityToString(ShakeSensitivity sensitivity);
    static bool ParseSensitivity(const char* name, ShakeSensitivity& out);

private:
    static constexpr float kAccelLsbPerG = 8192.0f;       // +/-4g full scale
    static constexpr float kGyroLsbPerDps = 65.536f;      // +/-500 dps full scale
    static constexpr int kPollIntervalMs = 60;
    static constexpr int64_t kShakeCooldownMs = 1800;

    i2c_bus_handle_t i2c_bus_ = nullptr;
    bmi270_handle_t bmi_handle_ = nullptr;
    TaskHandle_t task_handle_ = nullptr;

    mutable std::mutex imu_mutex_;
    mutable std::mutex callback_mutex_;
    ShakeCallback shake_callback_;

    std::atomic<bool> ready_{false};
    std::atomic<bool> stop_requested_{false};
    std::atomic<bool> shake_enabled_{true};
    std::atomic<ShakeSensitivity> sensitivity_{ShakeSensitivity::kMedium};
    std::atomic<int> shake_count_{0};

    esp_err_t CreateSensorAtAddress(uint8_t i2c_addr);
    esp_err_t ConfigureSensors();
    bool ReadRawLocked(struct bmi2_sens_data& data);
    float GetShakeThresholdG() const;
    static const char* ClassifyPosture(float ax, float ay, float az);
    static void ImuTask(void* arg);
};

#endif  // CARDPUTER_IMU_H
