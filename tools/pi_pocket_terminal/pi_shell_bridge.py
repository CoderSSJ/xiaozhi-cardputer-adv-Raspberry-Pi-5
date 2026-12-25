#!/usr/bin/env python3
# @Author: 孙士杰 <static_ssj@outlook.com>
# @Date: 2026-12-24 16:57:53 +08:00
# @Description: 树莓派端 USB 口袋终端守护进程（零第三方依赖，支持热插拔自动拉起 Shell）
# Copyright (c) 2026 孙士杰 (CoderSSJ). All rights reserved.

import argparse
import fcntl
import glob
import os
import pty
import select
import signal
import struct
import sys
import termios
import time

ESPRESSIF_VID = "303a"
ESPRESSIF_PID = "1001"


def find_cardputer_port(explicit_port=None):
    """Locate the Cardputer-Adv ESP32-S3 USB-Serial/JTAG tty device."""
    if explicit_port:
        return explicit_port if os.path.exists(explicit_port) else None

    for tty_path in sorted(glob.glob("/dev/ttyACM*")):
        tty_name = os.path.basename(tty_path)
        sys_dev = f"/sys/class/tty/{tty_name}/device/.."
        try:
            real_usb = os.path.realpath(sys_dev)
            vid_file = os.path.join(real_usb, "idVendor")
            pid_file = os.path.join(real_usb, "idProduct")
            if os.path.exists(vid_file) and os.path.exists(pid_file):
                vid = open(vid_file, "r", encoding="utf-8").read().strip().lower()
                pid = open(pid_file, "r", encoding="utf-8").read().strip().lower()
                if vid == ESPRESSIF_VID and pid == ESPRESSIF_PID:
                    return tty_path
        except OSError:
            continue

    # Fallback: first /dev/ttyACM* if sysfs VID/PID lookup isn't available
    candidates = sorted(glob.glob("/dev/ttyACM*"))
    return candidates[0] if candidates else None


def configure_serial_raw(fd, baud=115200):
    attrs = termios.tcgetattr(fd)
    # Raw mode: no echo/canonical/signals on the serial port (PTY handles all of that)
    attrs[0] = 0  # iflag
    attrs[1] = 0  # oflag
    attrs[2] = termios.CS8 | termios.CREAD | termios.CLOCAL
    attrs[3] = 0  # lflag
    attrs[6][termios.VMIN] = 1
    attrs[6][termios.VTIME] = 0
    speed = getattr(termios, f"B{baud}", termios.B115200)
    attrs[4] = speed
    attrs[5] = speed
    termios.tcsetattr(fd, termios.TCSANOW, attrs)


def set_pty_winsize(fd, rows, cols):
    winsize = struct.pack("HHHH", rows, cols, 0, 0)
    fcntl.ioctl(fd, termios.TIOCSWINSZ, winsize)


def bridge_session(port_path, shell_path, rows, cols, baud):
    print(f"[pi_shell_bridge] Connected to {port_path} ({cols}x{rows})", flush=True)
    serial_fd = os.open(port_path, os.O_RDWR | os.O_NOCTTY | os.O_NONBLOCK)
    try:
        configure_serial_raw(serial_fd, baud)
    except termios.error as exc:
        os.close(serial_fd)
        print(f"[pi_shell_bridge] Serial setup failed: {exc}", flush=True)
        return

    pid, master_fd = pty.fork()
    if pid == 0:
        # Child process: launch interactive shell tailored for Cardputer-Adv's 240x135 screen
        os.environ["TERM"] = "vt100"
        os.environ["COLUMNS"] = str(cols)
        os.environ["LINES"] = str(rows)
        os.environ["PS1"] = r"\W\$ "
        home = os.environ.get("HOME", "/")
        try:
            os.chdir(home)
        except OSError:
            pass
        os.execv(shell_path, [shell_path, "--norc", "-i"])
        os._exit(1)

    set_pty_winsize(master_fd, rows, cols)
    os.set_blocking(master_fd, False)

    try:
        while True:
            rlist, _, _ = select.select([serial_fd, master_fd], [], [], 1.0)

            if serial_fd in rlist:
                try:
                    data = os.read(serial_fd, 512)
                except OSError:
                    break
                if not data:
                    break
                os.write(master_fd, data)

            if master_fd in rlist:
                try:
                    data = os.read(master_fd, 1024)
                except OSError:
                    break
                if not data:
                    break
                try:
                    os.write(serial_fd, data)
                except OSError:
                    break

            # Detect unplug or shell exit
            if not os.path.exists(port_path):
                break
            done_pid, _ = os.waitpid(pid, os.WNOHANG)
            if done_pid == pid:
                break
    finally:
        try:
            os.close(master_fd)
        except OSError:
            pass
        try:
            os.close(serial_fd)
        except OSError:
            pass
        try:
            os.kill(pid, signal.SIGHUP)
            os.waitpid(pid, 0)
        except OSError:
            pass
        print(f"[pi_shell_bridge] Session ended for {port_path}", flush=True)


def main():
    parser = argparse.ArgumentParser(
        description="Cardputer-Adv USB Pocket Terminal bridge for Raspberry Pi"
    )
    parser.add_argument("--port", default=None, help="Serial device (default: auto-detect)")
    parser.add_argument("--shell", default="/bin/bash", help="Shell binary (default: /bin/bash)")
    parser.add_argument("--rows", type=int, default=7, help="Terminal rows (default: 7)")
    parser.add_argument("--cols", type=int, default=31, help="Terminal cols (default: 31)")
    parser.add_argument("--baud", type=int, default=115200, help="Baud rate (default: 115200)")
    args = parser.parse_args()

    print("[pi_shell_bridge] Waiting for Cardputer-Adv on USB...", flush=True)
    while True:
        port = find_cardputer_port(args.port)
        if port:
            try:
                bridge_session(port, args.shell, args.rows, args.cols, args.baud)
            except Exception as exc:
                print(f"[pi_shell_bridge] Error: {exc}", flush=True)
            time.sleep(1.0)
        else:
            time.sleep(1.0)


if __name__ == "__main__":
    try:
        main()
    except KeyboardInterrupt:
        sys.exit(0)
