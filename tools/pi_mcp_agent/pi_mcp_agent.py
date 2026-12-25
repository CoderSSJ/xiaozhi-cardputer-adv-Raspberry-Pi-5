#!/usr/bin/env python3
# @Author: 孙士杰 <static_ssj@outlook.com>
# @Date: 2026-12-24 18:44:37 +08:00
# @Description: 树莓派 5 端小智 MCP HTTP 代理服务（纯 Python 标准库，零外部依赖）
# Copyright (c) 2026 孙士杰 (CoderSSJ). All rights reserved.

import argparse
import datetime
import json
import os
import re
import shutil
import socket
import subprocess
import threading
import time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

MAX_OUTPUT_CHARS = 1200
NOTES_PATH = os.path.expanduser("~/xiaozhi_notes.md")

# Block blatantly destructive commands for safety
DANGEROUS_PATTERNS = [
    r"\brm\s+-[^\n]*r[^\n]*f[^\n]*\s+/(?:\s|$|\*)",
    r"\brm\s+-[^\n]*f[^\n]*r[^\n]*\s+/(?:\s|$|\*)",
    r"\bmkfs(\.\w+)?\b",
    r"\bdd\s+[^\n]*of=/dev/(sd|nvme|mmcblk)",
    r":\(\)\s*\{\s*:\s*\|\s*:\s*&\s*\}\s*;",
    r">\s*/dev/(sd|nvme|mmcblk)",
]

SERVICE_NAME_RE = re.compile(r"^[a-zA-Z0-9@._-]+$")


def get_cpu_temp_c():
    try:
        with open("/sys/class/thermal/thermal_zone0/temp", "r", encoding="utf-8") as f:
            return round(int(f.read().strip()) / 1000.0, 1)
    except OSError:
        pass
    try:
        out = subprocess.check_output(["vcgencmd", "measure_temp"], text=True, timeout=2)
        m = re.search(r"temp=([0-9.]+)", out)
        if m:
            return float(m.group(1))
    except Exception:
        pass
    return None


def get_memory_info():
    info = {}
    try:
        with open("/proc/meminfo", "r", encoding="utf-8") as f:
            for line in f:
                parts = line.split()
                if len(parts) >= 2:
                    info[parts[0].rstrip(":")] = int(parts[1])
        total_mb = round(info.get("MemTotal", 0) / 1024.0, 1)
        avail_mb = round(info.get("MemAvailable", 0) / 1024.0, 1)
        used_mb = round(max(0.0, total_mb - avail_mb), 1)
        pct = round((used_mb / total_mb) * 100.0, 1) if total_mb > 0 else 0.0
        return {"used_mb": used_mb, "total_mb": total_mb, "percent": pct}
    except OSError:
        return {}


def get_uptime_human():
    try:
        with open("/proc/uptime", "r", encoding="utf-8") as f:
            secs = int(float(f.read().split()[0]))
        days, rem = divmod(secs, 86400)
        hours, rem = divmod(rem, 3600)
        mins, _ = divmod(rem, 60)
        if days > 0:
            return f"{days}d {hours}h {mins}m"
        return f"{hours}h {mins}m"
    except OSError:
        return "unknown"


def get_ip_addresses():
    try:
        out = subprocess.check_output(["hostname", "-I"], text=True, timeout=2).strip()
        return out.split() if out else []
    except Exception:
        return []


def get_wifi_info():
    ssid = ""
    try:
        ssid = subprocess.check_output(["iwgetid", "-r"], text=True, timeout=2).strip()
    except Exception:
        pass
    rssi = None
    try:
        with open("/proc/net/wireless", "r", encoding="utf-8") as f:
            for line in f:
                if "wlan0:" in line:
                    parts = line.split()
                    if len(parts) >= 4:
                        rssi = int(float(parts[3].rstrip(".")))
    except OSError:
        pass
    return {"ssid": ssid, "rssi_dbm": rssi}


def build_status():
    disk = shutil.disk_usage("/")
    load1, load5, load15 = os.getloadavg()
    return {
        "hostname": socket.gethostname(),
        "ips": get_ip_addresses(),
        "cpu_temp_c": get_cpu_temp_c(),
        "cpu_cores": os.cpu_count() or 1,
        "load_avg": [round(load1, 2), round(load5, 2), round(load15, 2)],
        "memory": get_memory_info(),
        "disk_root": {
            "used_gb": round(disk.used / (1024**3), 1),
            "total_gb": round(disk.total / (1024**3), 1),
            "percent": round((disk.used / disk.total) * 100.0, 1) if disk.total else 0.0,
        },
        "uptime": get_uptime_human(),
        "wifi": get_wifi_info(),
    }


def is_dangerous_command(cmd):
    for pat in DANGEROUS_PATTERNS:
        if re.search(pat, cmd):
            return True
    return False


def clip_text(text, max_chars=MAX_OUTPUT_CHARS):
    if len(text) <= max_chars:
        return text
    return text[:max_chars] + "\n...(truncated)"


def handle_command(payload):
    cmd = str(payload.get("command", "")).strip()
    timeout_sec = int(payload.get("timeout_sec", 10))
    timeout_sec = max(1, min(30, timeout_sec))

    if not cmd:
        return 400, {"ok": False, "error": "empty command"}
    if is_dangerous_command(cmd):
        return 403, {"ok": False, "error": "blocked dangerous command for safety"}

    try:
        proc = subprocess.run(
            cmd,
            shell=True,
            capture_output=True,
            text=True,
            timeout=timeout_sec,
            cwd=os.path.expanduser("~"),
        )
        return 200, {
            "ok": proc.returncode == 0,
            "exit_code": proc.returncode,
            "stdout": clip_text(proc.stdout.strip()),
            "stderr": clip_text(proc.stderr.strip(), 400),
        }
    except subprocess.TimeoutExpired:
        return 200, {"ok": False, "error": f"command timed out after {timeout_sec}s"}
    except Exception as exc:
        return 500, {"ok": False, "error": str(exc)}


def handle_notes(payload):
    action = str(payload.get("action", "")).strip()
    content = str(payload.get("content", "")).strip()

    if action == "add":
        if not content:
            return 400, {"ok": False, "error": "content is required for add"}
        ts = datetime.datetime.now().strftime("%Y-%m-%d %H:%M")
        entry = f"- [{ts}] {content}\n"
        with open(NOTES_PATH, "a", encoding="utf-8") as f:
            f.write(entry)
        return 200, {"ok": True, "saved": entry.strip(), "file": NOTES_PATH}

    if action == "clear":
        with open(NOTES_PATH, "w", encoding="utf-8") as f:
            f.write("")
        return 200, {"ok": True, "cleared": True}

    lines = []
    if os.path.exists(NOTES_PATH):
        with open(NOTES_PATH, "r", encoding="utf-8") as f:
            lines = [ln.strip() for ln in f if ln.strip()]

    if action == "search":
        keyword = content.lower()
        matched = [ln for ln in lines if keyword in ln.lower()]
        return 200, {
            "ok": True,
            "total_matches": len(matched),
            "notes": matched[-10:],
        }

    if action == "list":
        return 200, {
            "ok": True,
            "total": len(lines),
            "notes": lines[-10:],
        }

    return 400, {"ok": False, "error": f"unsupported action: {action}"}


def delayed_system_action(args):
    time.sleep(2.0)
    subprocess.run(args, check=False)


def handle_power(payload):
    action = str(payload.get("action", "")).strip()
    service = str(payload.get("service", "")).strip()

    if action == "service_restart":
        if not service or not SERVICE_NAME_RE.match(service):
            return 400, {"ok": False, "error": "invalid service name"}
        proc = subprocess.run(
            ["sudo", "-n", "systemctl", "restart", service],
            capture_output=True,
            text=True,
            timeout=10,
        )
        return 200, {
            "ok": proc.returncode == 0,
            "service": service,
            "stderr": clip_text(proc.stderr.strip(), 300),
        }

    if action == "reboot":
        threading.Thread(
            target=delayed_system_action, args=(["sudo", "-n", "reboot"],), daemon=True
        ).start()
        return 200, {"ok": True, "message": "Raspberry Pi will reboot in 2 seconds"}

    if action == "shutdown":
        threading.Thread(
            target=delayed_system_action, args=(["sudo", "-n", "poweroff"],), daemon=True
        ).start()
        return 200, {"ok": True, "message": "Raspberry Pi will shut down in 2 seconds"}

    return 400, {"ok": False, "error": f"unsupported action: {action}"}


class PiMcpHandler(BaseHTTPRequestHandler):
    def send_json(self, code, data):
        body = json.dumps(data, ensure_ascii=False).encode("utf-8")
        self.send_response(code)
        self.send_header("Content-Type", "application/json; charset=utf-8")
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)

    def read_json_body(self):
        length = int(self.headers.get("Content-Length", "0"))
        if length <= 0 or length > 16384:
            return {}
        raw = self.rfile.read(length)
        return json.loads(raw.decode("utf-8"))

    def do_GET(self):
        if self.path == "/api/status" or self.path == "/health":
            self.send_json(200, build_status())
        else:
            self.send_json(404, {"ok": False, "error": "not found"})

    def do_POST(self):
        try:
            payload = self.read_json_body()
        except Exception as exc:
            self.send_json(400, {"ok": False, "error": f"invalid json: {exc}"})
            return

        if self.path == "/api/command":
            code, data = handle_command(payload)
        elif self.path == "/api/notes":
            code, data = handle_notes(payload)
        elif self.path == "/api/power":
            code, data = handle_power(payload)
        else:
            code, data = 404, {"ok": False, "error": "not found"}
        self.send_json(code, data)

    def log_message(self, fmt, *args):
        print(f"[pi_mcp_agent] {self.address_string()} - {fmt % args}", flush=True)


def main():
    parser = argparse.ArgumentParser(description="Raspberry Pi 5 XiaoZhi MCP HTTP Agent")
    parser.add_argument("--host", default="0.0.0.0", help="Listen host (default: 0.0.0.0)")
    parser.add_argument("--port", type=int, default=8765, help="Listen port (default: 8765)")
    args = parser.parse_args()

    server = ThreadingHTTPServer((args.host, args.port), PiMcpHandler)
    print(f"[pi_mcp_agent] Listening on http://{args.host}:{args.port}", flush=True)
    server.serve_forever()


if __name__ == "__main__":
    main()
