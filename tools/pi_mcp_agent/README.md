# 树莓派 5 小智 MCP 语音控制代理

配合 Cardputer-Adv 小智固件，通过局域网轻量 HTTP JSON 接口（默认端口 `8765`）实现语音控制树莓派 5，与 `Ctrl+T` USB 口袋终端完全互不干扰，且拔线无线也能控制。

## 1. 在树莓派 5 上一键安装（在项目根目录执行）

```bash
scp -r tools/pi_mcp_agent <user>@<pi-ip>:~/
ssh <user>@<pi-ip> "cd ~/pi_mcp_agent && sudo bash install_pi_mcp.sh"
```

> 例如：`scp -r tools/pi_mcp_agent admin@192.168.5.15:~/`

## 2. 已注册的小智 MCP 工具与语音示例

| MCP 工具 | 能力 | 语音测试示例 |
|---|---|---|
| `self.pi.get_status` | 查 CPU 温度、负载、内存、磁盘、IP、运行时长、Wi-Fi 信号 | “帮我看看树莓派现在的温度和内存占用” |
| `self.pi.run_command` | 执行命令（带高危命令拦截、超时与截断保护） | “帮我看看树莓派家目录下有哪些文件” |
| `self.pi.notes` | 读写/搜索树莓派 `~/xiaozhi_notes.md` 备忘录 | “在树莓派上记一条备忘：明天三点开会” |
| `self.pi.power` | 重启指定 systemd 服务、重启或关机 | “帮我重启一下树莓派的 ssh 服务” |
| `self.pi.set_host` | 修改/查询树莓派 IP 与端口（持久化到 NVS） | “把树莓派 IP 改成 192.168.5.15” |
