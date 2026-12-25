#!/usr/bin/env bash
# @Author: 孙士杰 <static_ssj@outlook.com>
# @Date: 2026-12-24 18:44:37 +08:00
# @Description: 树莓派 5 一键安装小智 MCP HTTP 代理开机自启服务
# Copyright (c) 2026 孙士杰 (CoderSSJ). All rights reserved.

set -euo pipefail

if [[ $EUID -ne 0 ]]; then
    echo "请使用 sudo 运行：sudo bash install_pi_mcp.sh"
    exit 1
fi

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
TARGET_USER="${SUDO_USER:-admin}"
TARGET_HOME="$(eval echo "~${TARGET_USER}")"

echo "[1/2] 安装 pi_mcp_agent.py -> /usr/local/bin/pi_mcp_agent.py"
install -m 0755 "${SCRIPT_DIR}/pi_mcp_agent.py" /usr/local/bin/pi_mcp_agent.py

echo "[2/2] 写入并启动 cardputer-pi-mcp.service (端口 8765)"
cat >/etc/systemd/system/cardputer-pi-mcp.service <<EOF
[Unit]
Description=XiaoZhi Cardputer-Adv MCP Agent for Raspberry Pi 5
After=network-online.target
Wants=network-online.target

[Service]
Type=simple
User=${TARGET_USER}
Environment=HOME=${TARGET_HOME}
ExecStart=/usr/bin/python3 /usr/local/bin/pi_mcp_agent.py --host 0.0.0.0 --port 8765
Restart=always
RestartSec=2

[Install]
WantedBy=multi-user.target
EOF

systemctl daemon-reload
systemctl enable --now cardputer-pi-mcp.service

echo ""
echo "安装完成！本地自检 /api/status："
sleep 1
curl -s http://127.0.0.1:8765/api/status || true
echo ""
