/*
 * @Author: 孙士杰 <static_ssj@outlook.com>
 * @Date: 2026-12-24 14:52:18 +08:00
 * @Description: M5Stack Cardputer-Adv BMI270 六轴 IMU 驱动、姿态解算与摇一摇检测实现
 * Copyright (c) 2026 孙士杰 (CoderSSJ). All rights reserved.
 */

#include "cardputer_imu.h"

#include <cmath>
#include <cstdlib>
#include <cstring>

#include <esp_log.h>
#include <esp_timer.h>

#include "config.h"

#define TAG "CardputerImu"

extern "C" {
int8_t bmi270_init(struct bmi2_dev* dev);
}

namespace {
constexpr float kRadToDeg = 57.2957795f;
}  // namespace

CardputerImu::CardputerImu(i2c_bus_handle_t i2c_bus) : i2c_bus_(i2c_bus) {}

CardputerImu::~CardputerImu() {
    stop_requested_.store(true);
    if (task_handle_ != nullptr) {
        xTaskNotifyGive(task_handle_);
        for (int i = 0; i < 20 && task_handle_ != nullptr; ++i) {
            vTaskDelay(pdMS_TO_TICKS(10));
        }
    }
    std::lock_guard<std::mutex> lock(imu_mutex_);
    if (bmi_handle_ != nullptr) {
        bmi270_sensor_del(&bmi_handle_);
        bmi_handle_ = nullptr;
    }
    ready_.store(false);
}

esp_err_t CardputerImu::Initialize(bool shake_enabled, ShakeSensitivity sensitivity) {
    if (ready_.load()) {
        return ESP_OK;
    }
    if (i2c_bus_ == nullptr) {
        ESP_LOGE(TAG, "Invalid I2C bus handle");
        return ESP_ERR_INVALID_ARG;
    }

    shake_enabled_.store(shake_enabled);
    sensitivity_.store(sensitivity);

    {
        std::lock_guard<std::mutex> lock(imu_mutex_);
        const uint8_t candidate_addrs[2] = {
            IMU_BMI270_ADDR,
            static_cast<uint8_t>(IMU_BMI270_ADDR == 0x69 ? 0x68 : 0x69),
        };

        esp_err_t ret = ESP_FAIL;
        for (uint8_t addr : candidate_addrs) {
            ret = CreateSensorAtAddress(addr);
            if (ret == ESP_OK) {
                ESP_LOGI(TAG, "BMI270 detected and initialized at I2C 0x%02X", addr);
                break;
            }
        }
        if (ret != ESP_OK || bmi_handle_ == nullptr) {
            ESP_LOGW(TAG, "BMI270 init failed on 0x69/0x68: %s", esp_err_to_name(ret));
            bmi_handle_ = nullptr;
            return ret == ESP_OK ? ESP_FAIL : ret;
        }

        ret = ConfigureSensors();
        if (ret != ESP_OK) {
            bmi270_sensor_del(&bmi_handle_);
            bmi_handle_ = nullptr;
            return ret;
        }
    }

    ready_.store(true);
    stop_requested_.store(false);

    BaseType_t created =
        xTaskCreatePinnedToCore(ImuTask, "imu_task", 3072, this, 4, &task_handle_, 1);
    if (created != pdPASS) {
        ESP_LOGE(TAG, "Failed to create imu_task");
        ready_.store(false);
        std::lock_guard<std::mutex> lock(imu_mutex_);
        if (bmi_handle_ != nullptr) {
            bmi270_sensor_del(&bmi_handle_);
            bmi_handle_ = nullptr;
        }
        return ESP_ERR_NO_MEM;
    }

    ESP_LOGI(TAG, "BMI270 initialized (shake=%s, sensitivity=%s)",
             shake_enabled ? "on" : "off", SensitivityToString(sensitivity));
    return ESP_OK;
}

esp_err_t CardputerImu::CreateSensorAtAddress(uint8_t i2c_addr) {
    bmi270_handle_t dev = static_cast<bmi270_handle_t>(std::calloc(1, sizeof(struct bmi2_dev)));
    if (dev == nullptr) {
        return ESP_ERR_NO_MEM;
    }

    int8_t rslt = bmi2_interface_init(dev, BMI2_I2C_INTF, i2c_addr, i2c_bus_);
    if (rslt != BMI2_OK) {
        ESP_LOGW(TAG, "BMI270 interface init at 0x%02X failed: %d", i2c_addr, rslt);
        bmi270_sensor_del(&dev);
        return ESP_ERR_INVALID_STATE;
    }

    dev->chip_id = BMI270_CHIP_ID;
    dev->config_file_ptr = bmi270_config_file;
    dev->config_size = BMI270_CONFIG_FILE_SIZE;
    dev->variant_feature = BMI2_GYRO_CROSS_SENS_ENABLE | BMI2_CRT_RTOSK_ENABLE;
    dev->dummy_byte = 0;

    rslt = bmi270_init(dev);
    if (rslt != BMI2_OK) {
        ESP_LOGW(TAG, "BMI270 init at 0x%02X failed: %d", i2c_addr, rslt);
        bmi270_sensor_del(&dev);
        return ESP_ERR_INVALID_STATE;
    }

    bmi_handle_ = dev;
    return ESP_OK;
}

esp_err_t CardputerImu::ConfigureSensors() {
    const uint8_t sens_list[] = {BMI2_ACCEL, BMI2_GYRO};
    int8_t rslt = bmi270_sensor_enable(sens_list, 2, bmi_handle_);
    if (rslt != BMI2_OK) {
        ESP_LOGW(TAG, "BMI270 enable accel/gyro failed: %d", rslt);
        return ESP_FAIL;
    }

    struct bmi2_sens_config configs[2] = {};
    configs[0].type = BMI2_ACCEL;
    configs[1].type = BMI2_GYRO;
    rslt = bmi270_get_sensor_config(configs, 2, bmi_handle_);
    if (rslt != BMI2_OK) {
        ESP_LOGW(TAG, "BMI270 get sensor config failed: %d", rslt);
        return ESP_FAIL;
    }

    configs[0].cfg.acc.odr = BMI2_ACC_ODR_50HZ;
    configs[0].cfg.acc.range = BMI2_ACC_RANGE_4G;
    configs[0].cfg.acc.bwp = BMI2_ACC_NORMAL_AVG4;
    configs[0].cfg.acc.filter_perf = BMI2_PERF_OPT_MODE;

    configs[1].cfg.gyr.odr = BMI2_GYR_ODR_50HZ;
    configs[1].cfg.gyr.range = BMI2_GYR_RANGE_500;
    configs[1].cfg.gyr.bwp = BMI2_GYR_NORMAL_MODE;
    configs[1].cfg.gyr.noise_perf = BMI2_POWER_OPT_MODE;
    configs[1].cfg.gyr.filter_perf = BMI2_PERF_OPT_MODE;

    rslt = bmi270_set_sensor_config(configs, 2, bmi_handle_);
    if (rslt != BMI2_OK) {
        ESP_LOGW(TAG, "BMI270 set sensor config failed: %d", rslt);
        return ESP_FAIL;
    }

    return ESP_OK;
}

bool CardputerImu::ReadRawLocked(struct bmi2_sens_data& data) {
    if (bmi_handle_ == nullptr) {
        return false;
    }
    return bmi2_get_sensor_data(&data, bmi_handle_) == BMI2_OK;
}

bool CardputerImu::ReadSample(ImuSample& sample) {
    sample = {};
    if (!ready_.load()) {
        return false;
    }

    struct bmi2_sens_data raw = {};
    {
        std::lock_guard<std::mutex> lock(imu_mutex_);
        if (!ReadRawLocked(raw)) {
            return false;
        }
    }

    sample.valid = true;
    sample.accel_x_g = static_cast<float>(raw.acc.x) / kAccelLsbPerG;
    sample.accel_y_g = static_cast<float>(raw.acc.y) / kAccelLsbPerG;
    sample.accel_z_g = static_cast<float>(raw.acc.z) / kAccelLsbPerG;
    sample.gyro_x_dps = static_cast<float>(raw.gyr.x) / kGyroLsbPerDps;
    sample.gyro_y_dps = static_cast<float>(raw.gyr.y) / kGyroLsbPerDps;
    sample.gyro_z_dps = static_cast<float>(raw.gyr.z) / kGyroLsbPerDps;

    const float yz_norm =
        std::sqrt(sample.accel_y_g * sample.accel_y_g + sample.accel_z_g * sample.accel_z_g);
    sample.pitch_deg = std::atan2(-sample.accel_x_g, yz_norm) * kRadToDeg;
    sample.roll_deg = std::atan2(sample.accel_y_g, sample.accel_z_g) * kRadToDeg;
    sample.posture = ClassifyPosture(sample.accel_x_g, sample.accel_y_g, sample.accel_z_g);
    return true;
}

void CardputerImu::SetShakeCallback(ShakeCallback callback) {
    std::lock_guard<std::mutex> lock(callback_mutex_);
    shake_callback_ = std::move(callback);
}

void CardputerImu::SetShakeEnabled(bool enabled) {
    bool prev = shake_enabled_.exchange(enabled);
    if (enabled && !prev && task_handle_ != nullptr) {
        xTaskNotifyGive(task_handle_);
    }
}

void CardputerImu::SetShakeSensitivity(ShakeSensitivity sensitivity) {
    sensitivity_.store(sensitivity);
}

float CardputerImu::GetShakeThresholdG() const {
    switch (sensitivity_.load()) {
        case ShakeSensitivity::kLow:
            return 2.4f;
        case ShakeSensitivity::kHigh:
            return 1.2f;
        case ShakeSensitivity::kMedium:
        default:
            return 1.7f;
    }
}

const char* CardputerImu::SensitivityToString(ShakeSensitivity sensitivity) {
    switch (sensitivity) {
        case ShakeSensitivity::kLow:
            return "low";
        case ShakeSensitivity::kHigh:
            return "high";
        case ShakeSensitivity::kMedium:
        default:
            return "medium";
    }
}

bool CardputerImu::ParseSensitivity(const char* name, ShakeSensitivity& out) {
    if (name == nullptr) {
        return false;
    }
    if (std::strcmp(name, "low") == 0) {
        out = ShakeSensitivity::kLow;
        return true;
    }
    if (std::strcmp(name, "medium") == 0) {
        out = ShakeSensitivity::kMedium;
        return true;
    }
    if (std::strcmp(name, "high") == 0) {
        out = ShakeSensitivity::kHigh;
        return true;
    }
    return false;
}

const char* CardputerImu::ClassifyPosture(float ax, float ay, float az) {
    if (az > 0.7f) {
        return "face_up";
    }
    if (az < -0.7f) {
        return "face_down";
    }
    if (ay > 0.7f) {
        return "upright";
    }
    if (ay < -0.7f) {
        return "upside_down";
    }
    if (ax > 0.7f) {
        return "tilted_right";
    }
    if (ax < -0.7f) {
        return "tilted_left";
    }
    return "tilted";
}

void CardputerImu::ImuTask(void* arg) {
    auto* self = static_cast<CardputerImu*>(arg);
    if (self == nullptr) {
        vTaskDelete(nullptr);
        return;
    }

    bool has_prev = false;
    float prev_ax = 0.0f;
    float prev_ay = 0.0f;
    float prev_az = 0.0f;
    int64_t last_shake_ms = 0;

    while (!self->stop_requested_.load()) {
        if (!self->shake_enabled_.load()) {
            // Sleep with zero I2C traffic until shake detection is re-enabled or stopped.
            has_prev = false;
            ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
            continue;
        }

        struct bmi2_sens_data raw = {};
        bool ok = false;
        {
            std::lock_guard<std::mutex> lock(self->imu_mutex_);
            ok = self->ReadRawLocked(raw);
        }

        if (ok) {
            const float ax = static_cast<float>(raw.acc.x) / kAccelLsbPerG;
            const float ay = static_cast<float>(raw.acc.y) / kAccelLsbPerG;
            const float az = static_cast<float>(raw.acc.z) / kAccelLsbPerG;

            if (has_prev) {
                const float delta =
                    std::fabs(ax - prev_ax) + std::fabs(ay - prev_ay) + std::fabs(az - prev_az);
                const float threshold = self->GetShakeThresholdG();
                const int64_t now_ms = esp_timer_get_time() / 1000;

                if (delta >= threshold && (now_ms - last_shake_ms) >= kShakeCooldownMs) {
                    last_shake_ms = now_ms;
                    self->shake_count_.fetch_add(1);
                    ESP_LOGI(TAG, "Shake detected (delta=%.2fg, threshold=%.2fg)", delta,
                             threshold);

                    ShakeCallback cb;
                    {
                        std::lock_guard<std::mutex> lock(self->callback_mutex_);
                        cb = self->shake_callback_;
                    }
                    if (cb) {
                        cb();
                    }
                }
            }

            prev_ax = ax;
            prev_ay = ay;
            prev_az = az;
            has_prev = true;
        }

        ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(kPollIntervalMs));
    }

    self->task_handle_ = nullptr;
    vTaskDelete(nullptr);
}
