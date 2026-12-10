#!/usr/bin/env python3
"""Muse Sticky v2.8.1 一鍵寫入 muse.env 設定工具（支援 UTF-8 BOM、防 CH343 重置、開機就緒等待）"""
import argparse
import json
import os
import sys
import time

try:
    import serial
    from serial.tools import list_ports
except ImportError:
    print("請先安裝 pyserial：pip install pyserial")
    sys.exit(1)


def parse_env(path):
    cfg = {}
    # utf-8-sig 自動移除 Windows 記事本存檔產生的 UTF-8 BOM (\ufeff)
    with open(path, "r", encoding="utf-8-sig") as f:
        for raw in f:
            line = raw.strip()
            if not line or line.startswith("#") or "=" not in line:
                continue
            k, v = line.split("=", 1)
            cfg[k.strip()] = v.strip().strip('"').strip("'")
    return cfg


def find_port():
    ports = list(list_ports.comports())
    for p in ports:
        desc = f"{p.device} {p.description} {p.hwid}".lower()
        if any(tag in desc for tag in ("cp210", "ch340", "ch343", "ch9102", "usb serial", "usb-enhanced-serial", "jtag", "ttyusb", "ttyacm", "usbmodem", "usbserial")):
            return p.device
    return ports[0].device if ports else None


def open_serial_no_reset(port, baud):
    """開啟序列埠但不拉動 DTR/RTS，避免 CH343/CP210x 自動重置 ESP32-S3"""
    ser = serial.Serial()
    ser.port = port
    ser.baudrate = baud
    ser.timeout = 0.2
    ser.dtr = False
    ser.rts = False
    ser.open()
    return ser


def send_cmd(ser, cmd, expect_prefix, timeout=4.0, debug_lines=None):
    ser.reset_input_buffer()
    # 先送一個換行字元喚醒可能處於 Light Sleep 的 UART0，再送正式指令
    ser.write(b"\n")
    ser.flush()
    time.sleep(0.05)
    ser.write((">" + cmd + "\n").encode("utf-8"))
    ser.flush()
    deadline = time.time() + timeout
    buf = ""
    while time.time() < deadline:
        chunk = ser.read(ser.in_waiting or 1)
        if chunk:
            buf += chunk.decode("utf-8", errors="ignore")
            if "\n" in buf:
                lines = buf.split("\n")
                for ln in lines[:-1]:
                    ln_s = ln.strip()
                    if ln_s and debug_lines is not None:
                        debug_lines.append(ln_s)
                    if ln_s.startswith(expect_prefix):
                        return ln_s
                buf = lines[-1]
        else:
            time.sleep(0.05)
    if buf.strip() and debug_lines is not None:
        debug_lines.append(buf.strip())
    return None


def wait_for_firmware_ready(ser, wait_sec):
    """輪詢 >version 直到韌體完成開機（首次全清空格式化 LittleFS 約需 5~15 秒）"""
    if wait_sec <= 0:
        return send_cmd(ser, "version", "@version", timeout=3.0)
    deadline = time.time() + wait_sec
    attempt = 0
    while time.time() < deadline:
        attempt += 1
        ver = send_cmd(ser, "version", "@version", timeout=1.5)
        if ver:
            return ver
        remain = max(0, int(deadline - time.time()))
        print(f"  等待裝置開機就緒...（第 {attempt} 次偵測，剩餘 {remain} 秒）")
        time.sleep(0.3)
    return None


def main():
    ap = argparse.ArgumentParser(description="套用 muse.env 設定到 reTerminal Sticky")
    ap.add_argument("--env", default="muse.env", help="env 檔案路徑（預設 muse.env）")
    ap.add_argument("--port", default="", help="序列埠名稱（留空自動偵測）")
    ap.add_argument("--baud", type=int, default=115200, help="鮑率（預設 115200）")
    ap.add_argument("--wait-boot", type=int, default=0, help="等待開機就緒的最長秒數（刷完重開機建議 25）")
    args = ap.parse_args()

    if not os.path.exists(args.env):
        print(f"找不到 {args.env}，請先將 muse.env.example 複製為 muse.env 並填入設定。")
        sys.exit(1)

    cfg = parse_env(args.env)
    port = args.port or find_port()
    if not port:
        print("找不到任何 USB 序列埠，請確認裝置已連接並以 --port 指定。")
        sys.exit(1)

    print(f"[INFO] 連線至 {port} ({args.baud} bps，無重置模式)...")
    with open_serial_no_reset(port, args.baud) as ser:
        time.sleep(0.3)
        dbg = []
        ver = wait_for_firmware_ready(ser, args.wait_boot)
        if not ver:
            ver = send_cmd(ser, "version", "@version", timeout=2.5, debug_lines=dbg)
        if ver:
            print(f"[OK]     韌體已就緒：{ver}")
        else:
            print("[WARN]   尚未收到 @version 回應，仍將嘗試寫入設定...")
            if dbg:
                print("[DEBUG]  序列埠近期原始輸出：")
                for dln in dbg[-5:]:
                    print(f"         {dln}")

        if cfg.get("WIFI_SSID_2"):
            payload = json.dumps({"ssid": cfg["WIFI_SSID_2"], "pass": cfg.get("WIFI_PASS_2", "")}, ensure_ascii=False)
            res = send_cmd(ser, "wifi=" + payload, "@wifi") or "無回應"
            print(f"[WIFI_2] {res}")

        if cfg.get("WIFI_SSID") and "你的WiFi" not in cfg["WIFI_SSID"]:
            payload = json.dumps({"ssid": cfg["WIFI_SSID"], "pass": cfg.get("WIFI_PASS", "")}, ensure_ascii=False)
            res = send_cmd(ser, "wifi=" + payload, "@wifi") or "無回應"
            print(f"[WIFI]   {res}")

        vol = cfg.get("VOLUME", "")
        if vol.isdigit():
            res = send_cmd(ser, "vol=" + vol, "@vol") or "無回應"
            print(f"[VOL]    {res}")

        slp = cfg.get("SLEEP_SEC", "")
        if slp.isdigit():
            res = send_cmd(ser, "sleep=" + slp, "@sleep") or "無回應"
            print(f"[SLEEP]  {res}")

        chg = cfg.get("SLEEP_WHEN_CHARGED", "")
        if chg in ("0", "1"):
            res = send_cmd(ser, "sleep_charged=" + chg, "@sleep_charged") or "無回應"
            print(f"[CHARGE] {res}")

        if "HW_ENDPOINT" in cfg:
            hw = cfg["HW_ENDPOINT"]
            res = send_cmd(ser, "hw_url=" + hw, "@hw_url") or "無回應"
            print(f"[HW_URL] {res}")

        st = send_cmd(ser, "env_status", "@env_status")
        if st:
            print(f"[STATUS] {st}")

        tok = cfg.get("SDK_TOKEN", "")
        if tok.startswith("mgst_") and "請替換" not in tok:
            resp = send_cmd(ser, "sdk_token=" + tok, "@sdk_token", timeout=5.0)
            print(f"[TOKEN]  {resp or '無回應'}")
            if resp and "ok" in resp:
                print("[DONE]   所有設定已寫入完成，裝置正在自動重開機並套用設定！")
        else:
            print("[SKIP]   未填入有效的 mgst_ SDK_TOKEN，略過 Token 寫入。")


if __name__ == "__main__":
    main()
