# M5Stack Cardputer Adv

M5Stack Cardputer Adv 是一款基于 ESP32-S3FN8 (Stamp-S3A) 的卡片式电脑。

## 硬件规格

| 组件 | 规格 |
|------|------|
| MCU | ESP32-S3FN8 @ 240MHz |
| Flash | 8MB |
| 显示屏 | ST7789V2 1.14" 240x135 |
| 音频编解码 | ES8311 |
| 功放 | NS4150B |
| 麦克风 | MEMS |
| 键盘 | 56键 (TCA8418) |
| IMU | BMI270 |
| 电池 | 1750mAh (带ADC电量监测) |

## 引脚定义

### 显示屏 (ST7789V2)
| 功能 | GPIO |
|------|------|
| MOSI | GPIO35 |
| SCLK | GPIO36 |
| CS | GPIO37 |
| DC | GPIO34 |
| RST | GPIO33 |
| BL | GPIO38 |

### 音频 (ES8311)
| 功能 | GPIO |
|------|------|
| I2C SDA | GPIO8 |
| I2C SCL | GPIO9 |
| I2S BCLK | GPIO41 |
| I2S LRCK | GPIO43 |
| I2S DOUT | GPIO42 |
| I2S DIN | GPIO46 |

### 六轴 IMU (BMI270)
| 功能 | 参数 | 备注 |
|------|------|------|
| I2C 总线 | GPIO8 (SDA) / GPIO9 (SCL) | 与 ES8311、TCA8418 共用 I2C0 |
| I2C 地址 | `0x69`（自动兼容 `0x68`） | 400kHz |
| 摇一摇交互 | 默认开启（medium 灵敏度） | 摇动机身切换聆听/打断播报，配置持久化至 NVS |

### 板级 MCP 工具
- `self.imu.get_data`：读取 BMI270 三轴加速度（g）、三轴角速度（deg/s）、俯仰/横滚角、姿态分类及摇一摇状态
- `self.imu.set_shake_to_talk`：开关摇一摇唤醒/打断，并可选设置灵敏度（`low` / `medium` / `high`）
- `self.imu.get_status`：查询 IMU 就绪状态、摇一摇开关、灵敏度及触发次数
- `self.pi.get_status` / `self.pi.run_command` / `self.pi.notes` / `self.pi.power` / `self.pi.set_host`：局域网语音控制树莓派 5（配套树莓派端服务见 `tools/pi_mcp_agent/`）

### USB 口袋终端（树莓派离线 Shell）
- 任意状态下按 **`Ctrl + T`** 切入/退出 USB 串口口袋终端（`Opt + Esc` 也可退出），自动屏蔽小智日志避免干扰远端 Shell。
- 支持 `Alt/Opt + ; . , /` 发送 ANSI 方向键、`Ctrl + ; / .` 翻阅 48 行历史输出、`Ctrl + C` 中断、`Tab` 补全。
- 配套树莓派端一键自启桥接脚本见 `tools/pi_pocket_terminal/`。

### 电池监测
| 功能 | GPIO | 备注 |
|------|------|------|
| ADC | GPIO10 | 100KΩ / 100KΩ 分压 |

## 使用方法

1. 按下 BOOT 按钮进入配网模式
2. 连接 WiFi 后即可使用语音助手功能

## 烧录参数

芯片: ESP32-S3, Flash: 8MB, 模式: DIO, 频率: 80MHz

| 地址 | 文件 |
|------|------|
| 0x0 | bootloader/bootloader.bin |
| 0x8000 | partition_table/partition-table.bin |
| 0xd000 | ota_data_initial.bin |
| 0x20000 | xiaozhi.bin |
| 0x600000 | generated_assets.bin |

烧录命令 (build 目录为 `build-cardputer-adv`):

```bash
python -m esptool --chip esp32s3 -b 460800 -p PORT \
  --before default_reset --after hard_reset \
  write_flash --flash_mode dio --flash_size 8MB --flash_freq 80m \
  0x0 build-cardputer-adv/bootloader/bootloader.bin \
  0x8000 build-cardputer-adv/partition_table/partition-table.bin \
  0xd000 build-cardputer-adv/ota_data_initial.bin \
  0x20000 build-cardputer-adv/xiaozhi.bin \
  0x600000 build-cardputer-adv/generated_assets.bin
```

将 `PORT` 替换为实际串口设备路径（如 `/dev/cu.usbmodem21101`）。

## 参考链接

- [M5Stack Cardputer Adv 官方文档](https://docs.m5stack.com/en/core/Cardputer-Adv)
