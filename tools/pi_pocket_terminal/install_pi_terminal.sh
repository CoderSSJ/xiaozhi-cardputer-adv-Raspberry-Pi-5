#!/usr/bin/env bash
# @Author: 孙士杰 <static_ssj@outlook.com>
# @Date: 2026-12-24 16:57:53 +08:00
# @Description: 树莓派端一键安装 Cardputer-Adv 口袋终端开机自启服务
# Copyright (c) 2026 孙士杰 (CoderSSJ). All rights reserved.

set -euo pipefail

if [[ $EUID -ne 0 ]]; then
    echo "请使用 sudo 运行：sudo bash install_pi_terminal.sh"
    exit 1
fi

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
TARGET_USER="${SUDO_USER:-pi}"
TARGET_HOME="$(eval echo "~${TARGET_USER}")"

echo "[1/3] 安装 pi_shell_bridge.py -> /usr/local/bin/pi_shell_bridge.py"
install -m 0755 "${SCRIPT_DIR}/pi_shell_bridge.py" /usr/local/bin/pi_shell_bridge.py

echo "[2/3] 配置用户 ${TARGET_USER} 串口权限 (dialout)"
usermod -aG dialout "${TARGET_USER}" || true

echo "[3/3] 写入并启用 systemd 服务 cardputer-pocket-shell.service"
cat >/etc/systemd/system/cardputer-pocket-shell.service <<EOF
[Unit]
Description=Cardputer-Adv USB Pocket Terminal Bridge
After=multi-user.target

[Service]
Type=simple
User=${TARGET_USER}
Group=dialout
Environment=HOME=${TARGET_HOME}
ExecStart=/usr/bin/python3 /usr/local/bin/pi_shell_bridge.py --rows 7 --cols 31
Restart=always
RestartSec=2

[Install]
WantedBy=multi-user.target
EOF

systemctl daemon-reload
systemctl enable --now cardputer-pocket-shell.service

echo ""
echo "安装完成！服务状态："
systemctl --no-pager --full status cardputer-pocket-shell.service | head -n 12
echo ""
echo "现在用 USB-A 转 Type-C 线连接树莓派和 Cardputer-Adv，在 Cardputer-Adv 上按 Ctrl+T 即可进入树莓派 Shell！"
