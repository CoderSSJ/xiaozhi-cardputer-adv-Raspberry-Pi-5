# XiaoZhi Cardputer-Adv × Raspberry Pi 5

基于 [78/xiaozhi-esp32](https://github.com/78/xiaozhi-esp32)（ESP-IDF 6.1）针对 **M5Stack Cardputer-Adv** 与 **Raspberry Pi 5** 深度重构与扩展的小智 AI 语音终端固件。

除完整保留小智 AI 语音对话与 MCP 能力外，新增 **BMI270 六轴 IMU 摇一摇交互**、**中文实体键盘 Wi-Fi 配网重构**、**`Ctrl+T` USB 离线口袋终端** 以及 **局域网语音直控树莓派 5（8 个自定义板级 MCP 工具）**。

---

## 核心特性

### 1. BMI270 六轴 IMU 与摇一摇交互
- 实测修正 Cardputer-Adv 板载 BMI270 实际 I2C 地址为 **`0x69`**（自动兼容 `0x68`），与 ES8311（`0x18`）、TCA8418（`0x34`）共享 I2C0（`G8/G9`）。
- 支持**摇一摇机身**切换聆听 / 打断播报，内置 `low` / `medium` / `high` 三档灵敏度，配置持久化至 NVS。
- 支持通过 MCP 实时读取三轴加速度、角速度、俯仰/横滚角与机身姿态。

### 2. 中文界面与重写的实体键盘 Wi-Fi 配网
- 全固件切换 `zh-CN` 中文字体，解决中文与 UTF-8 Wi-Fi 名称乱码、截断问题。
- 完整适配实体左上角 `esc` 键（TCA8418 键码 `KC_GRAVE`）及退出选项，支持 `Tab` 密码显隐、开放 Wi-Fi、扫描去重并按信号强度排序。
- 修复 `WifiManager` 事件抢占导致的扫描列表为空问题，并支持配网失败自动回滚无效密码。

### 3. `Ctrl + T` USB 口袋终端（树莓派离线救砖 / 终端）
- 任意状态下按 **`Ctrl + T`** 切入 / 退出 USB-Serial/JTAG 口袋终端（`Opt + Esc` 也可退出），自动静默小智串口日志。
- 内置轻量 VT100/ANSI 解析器、7×31 字符显示、48 行历史回滚（`Ctrl + ; / .`）、`Alt/Opt + ; . , /` 方向键与完整 `Ctrl + A..Z`。
- 配套树莓派端零第三方依赖守护进程（`tools/pi_pocket_terminal/`），无屏幕状态下插一根 Type-C 线即可直接给树莓派 5 配网、开 SSH 与排障。

### 4. 小智语音直控树莓派 5（局域网 HTTP MCP 桥接）
- 树莓派 5 运行纯 Python 标准库 HTTP 守护进程（默认端口 `8765`，`tools/pi_mcp_agent/`），拔掉数据线后依然可通过局域网无线语音控制。
- 支持查硬件状态、跑命令（带高危命令拦截与超时截断）、读写 `~/xiaozhi_notes.md` 备忘录、重启 systemd 服务与电源管理。

---

## 自定义 MCP 工具一览（共 8 个）

| 工具名 | 功能说明 | 语音示例 |
|---|---|---|
| `self.pi.get_status` | 查树莓派 5 CPU 温度、负载、内存、磁盘、IP、运行时长与 Wi-Fi 信号 | “看看树莓派现在的温度和内存占用” |
| `self.pi.run_command` | 执行树莓派 Shell 命令（带高危拦截、超时和输出截断） | “看看树莓派家目录下有哪些文件” |
| `self.pi.notes` | 增/查/搜/清空树莓派 `~/xiaozhi_notes.md` 备忘录 | “记一条备忘：明天下午三点开会” |
| `self.pi.power` | 重启指定 systemd 服务、重启或关机 | “重启一下树莓派的 ssh 服务” |
| `self.pi.set_host` | 动态修改树莓派 IP 与端口（持久化到 NVS） | “把树莓派 IP 改成 192.168.5.15” |
| `self.imu.get_data` | 读取 BMI270 加速度、角速度、俯仰/横滚角与姿态分类 | “看看我现在把机器怎么拿的” |
| `self.imu.set_shake_to_talk` | 开关摇一摇唤醒/打断，设置 `low`/`medium`/`high` 灵敏度 | “把摇一摇灵敏度调高一点” |
| `self.imu.get_status` | 查询 IMU 就绪状态、摇一摇配置与触发计数 | “摇一摇现在开着吗” |

---

## 硬件规格与实测说明

| 组件 | 规格 / 地址 | 备注 |
|---|---|---|
| MCU | ESP32-S3FN8 @ 240MHz | 8MB Flash，**无 PSRAM** |
| 显示屏 | ST7789V2 1.14" 240×135 | SPI（`G33`~`G38`） |
| 音频编解码 | ES8311 (`0x18`) + NS4150B | I2C0 + I2S |
| 实体键盘 | TCA8418 (`0x34`, INT `G11`) | 56 键 |
| 六轴 IMU | BMI270 (`0x69`) | 400kHz，与 ES8311/TCA8418 共用 I2C0 |
| 电池监测 | ADC `G10` | 1750mAh |

> **关于唤醒方式**：Cardputer-Adv 搭载无 PSRAM 的 ESP32-S3FN8，因此离线语音唤醒词默认关闭，可通过 **摇一摇机身**、按 **`Enter` 键** 或机身 **`G0` 按键** 直接发起 / 打断语音对话。

---

## 快捷键速查

| 场景 | 按键 | 功能 |
|---|---|---|
| 日常语音 | 摇一摇 / `Enter` / `G0` | 开始聆听 / 打断播报 |
| 全局切换 | `Ctrl + T` | 进入 / 退出 USB 口袋终端 |
| Wi-Fi 配网 | `esc`（左上角） | 返回上一级 / 退出配网 |
| Wi-Fi 配网 | `Tab` | 显示 / 隐藏密码，或切换手动输入项 |
| 口袋终端 | `Alt/Opt + ; . , /` | 方向键 `↑ ↓ ← →` |
| 口袋终端 | `Ctrl + ;` / `Ctrl + .` | 向上 / 向下翻阅 48 行历史输出 |
| 口袋终端 | `Opt + Esc` | 退出终端回到小智界面 |

---

## 编译与烧录

### 环境要求
- [ESP-IDF `release/v6.1`](https://github.com/espressif/esp-idf/tree/release/v6.1)（支持 ESP-IDF v6.0.1+，不再支持 5.x）

### 编译并烧录到 Cardputer-Adv

```bash
source ~/esp/esp-idf/export.sh
python3 scripts/build.py --board m5stack-cardputer-adv
python3 ~/esp/esp-idf/tools/idf.py -p /dev/cu.usbmodem1101 flash monitor
```

> 若在首次全量编译后仅微调板级源码，可直接运行 `python3 ~/esp/esp-idf/tools/idf.py build`。

---

## 树莓派 5 配套工具安装

### 1. 小智语音 MCP 代理服务（局域网端口 `8765`）

```bash
scp -r tools/pi_mcp_agent <user>@<pi-ip>:~/
ssh <user>@<pi-ip> "cd ~/pi_mcp_agent && sudo bash install_pi_mcp.sh"
```

详细说明见 [tools/pi_mcp_agent/README.md](tools/pi_mcp_agent/README.md)。

### 2. USB 口袋终端桥接服务（热插拔自动拉起 Shell）

```bash
scp -r tools/pi_pocket_terminal <user>@<pi-ip>:~/
ssh <user>@<pi-ip> "cd ~/pi_pocket_terminal && sudo bash install_pi_terminal.sh"
```

详细说明见 [tools/pi_pocket_terminal/README.md](tools/pi_pocket_terminal/README.md)。

---

## 核心改动目录

```text
main/boards/m5stack/cardputer-adv/
├── cardputer_imu.h / .cc        # BMI270 六轴 IMU 驱动、姿态解算与摇一摇检测
├── cardputer_terminal.h / .cc   # Ctrl+T USB-Serial/JTAG 口袋终端与 VT100 解析
├── cardputer_pi_mcp.h / .cc     # 树莓派 5 局域网 HTTP MCP 工具桥接
├── wifi_config_ui.h / .cc       # 重写的中文实体键盘 Wi-Fi 配网 UI
├── m5stack_cardputer_adv.cc     # 板级总控、共享 I2C 总线与 8 个 MCP 工具注册
├── config.h                     # 引脚与 BMI270 0x69 I2C 地址配置
└── README.md                    # 板级硬件引脚与烧录参数说明

tools/
├── pi_mcp_agent/                # 树莓派 5 端小智 MCP HTTP 代理（零外部依赖）
└── pi_pocket_terminal/          # 树莓派 5 端 USB 口袋终端自启守护进程
```

---

## 开源协议（非商用）

- 本项目新增与重构部分（Cardputer-Adv IMU 驱动、中文配网 UI、USB 口袋终端、树莓派 5 MCP 语音桥接及配套脚本、文档）版权归 **孙士杰（CoderSSJ）** 所有，采用 **[PolyForm Noncommercial License 1.0.0](LICENSE)** 协议开源：
  - 允许个人学习、研究、自用及非商业用途的修改与分发；
  - **禁止任何形式的商业用途**（包括但不限于商业销售、商业产品集成、付费服务等）；
  - 如需商业授权，请联系 `static_ssj@outlook.com`。
- 详细声明见 [LICENSE](LICENSE) 与 [NOTICE](NOTICE)。

---

## 致谢

本项目基于优秀的开源项目 **[78/xiaozhi-esp32](https://github.com/78/xiaozhi-esp32)**（小智 AI 聊天机器人）二次开发与深度适配，衷心感谢小智原版作者及全体开源社区贡献者。原版基础代码的 MIT 开源许可与版权声明完整保留于 [LICENSE-UPSTREAM](LICENSE-UPSTREAM)。
