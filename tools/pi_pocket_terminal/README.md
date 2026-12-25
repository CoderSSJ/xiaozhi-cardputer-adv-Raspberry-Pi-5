# Cardputer-Adv 随身口袋终端（树莓派 USB Shell）

仅需一根 **USB-A 转 Type-C 数据线**，将 Cardputer-Adv 插到树莓派 USB 口，即可在无显示器、无网络的环境下随时按 **`Ctrl + T`** 切入树莓派 Linux Shell。

## 树莓派端配置（仅需执行一次，纯 Python 标准库，无需联网装包）

### 方式一：安装开机自启服务（推荐，以后插线即用）
将本目录 `tools/pi_pocket_terminal/` 复制到树莓派后执行：

```bash
cd pi_pocket_terminal
sudo bash install_pi_terminal.sh
```

### 方式二：临时手动运行测试
```bash
python3 pi_shell_bridge.py
```

## Cardputer-Adv 终端快捷键

| 快捷键 | 功能 |
|---|---|
| **`Ctrl + T`** | 进入 / 退出树莓派口袋终端（秒切回小智） |
| **`Opt + Esc`** | 退出口袋终端 |
| **`Alt` 或 `Opt` + `;` / `.` / `,` / `/`** | 方向键 上 / 下 / 左 / 右（翻命令历史、操作 `nmtui`） |
| **`Ctrl + ;` / `Ctrl + .`** | 向上 / 向下翻阅终端 48 行历史输出 |
| **`Ctrl + C`** | 中断当前命令（SIGINT） |
| **`Ctrl + L`** | 清屏并刷新提示符 |
| **`Tab`** | Bash 自动补全 |
| **`Esc` / `Shift + Esc` / `Alt + Esc`** | 分别发送 ESC（`0x1B`）/ `~` / `` ` `` |

## 常用离线救急命令
- 查 IP：`ip -br a`
- 图形化配 Wi-Fi：`sudo nmtui`
- 命令行连 Wi-Fi：`nmcli dev wifi connect "名称" password "密码"`
- 查温度：`vcgencmd measure_temp`
- 重启服务：`sudo systemctl restart <服务名>`
