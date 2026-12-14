#!/usr/bin/env python3
"""Seeed reTerminal Sticky 雙系統一鍵燒錄工具 (上下鍵選單 + 單次連線防斷線)"""
import importlib.util
import lzma
import os
import subprocess
import sys
import time

BASE_DIR = os.path.dirname(os.path.abspath(__file__))
BINS_DIR = os.path.join(BASE_DIR, "bins")
ENV_FILE = os.path.join(BASE_DIR, "muse.env")

KNOWN_VIDS = {0x10C4, 0x1A86, 0x0403, 0x303A}
KEYWORDS = (
    "cp210", "ch340", "ch343", "ch9102", "usb serial",
    "usb-enhanced-serial", "jtag", "esp32", "silicon labs", "wch"
)

# Enable ANSI escape sequences on Windows 10/11 Console
ANSI_OK = True
if os.name == "nt":
    try:
        import ctypes
        k32 = ctypes.windll.kernel32
        h = k32.GetStdHandle(-11)  # STD_OUTPUT_HANDLE
        mode = ctypes.c_ulong()
        if k32.GetConsoleMode(h, ctypes.byref(mode)):
            k32.SetConsoleMode(h, mode.value | 0x0004)  # ENABLE_VIRTUAL_TERMINAL_PROCESSING
    except Exception:
        ANSI_OK = False

C_RESET = "\033[0m" if ANSI_OK else ""
C_CYAN = "\033[96m" if ANSI_OK else ""
C_GREEN = "\033[92m" if ANSI_OK else ""
C_YELLOW = "\033[93m" if ANSI_OK else ""
C_RED = "\033[91m" if ANSI_OK else ""
C_INV = "\033[7;1m" if ANSI_OK else ""
C_DIM = "\033[90m" if ANSI_OK else ""


def clear_screen():
    os.system("cls" if os.name == "nt" else "clear")


def read_key():
    """讀取鍵盤：回傳 'UP', 'DOWN', 'ENTER', 'ESC' 或字元"""
    if os.name == "nt":
        import msvcrt
        ch = msvcrt.getwch()
        if ch in ("\x00", "\xe0"):
            ch2 = msvcrt.getwch()
            if ch2 == "H":
                return "UP"
            if ch2 == "P":
                return "DOWN"
            return ""
        if ch in ("\r", "\n"):
            return "ENTER"
        if ch == "\x1b":
            return "ESC"
        return ch.lower()
    else:
        import termios
        import tty
        fd = sys.stdin.fileno()
        old = termios.tcgetattr(fd)
        try:
            tty.setraw(fd)
            ch = sys.stdin.read(1)
            if ch == "\x1b":
                import select
                if select.select([sys.stdin], [], [], 0.05)[0]:
                    nxt = sys.stdin.read(2)
                    if nxt == "[A":
                        return "UP"
                    if nxt == "[B":
                        return "DOWN"
                return "ESC"
            if ch in ("\r", "\n"):
                return "ENTER"
            return ch.lower()
        finally:
            termios.tcsetattr(fd, termios.TCSADRAIN, old)


def arrow_menu(title, subtitle_lines, options, default_idx=0):
    """上下鍵互動選單，支援 ↑/↓ 移動、Enter 確認、數字鍵快選"""
    idx = default_idx
    while True:
        clear_screen()
        print(f"{C_CYAN}============================================================================{C_RESET}")
        print(f"  {title}")
        print(f"{C_CYAN}============================================================================{C_RESET}")
        for line in subtitle_lines:
            print(f"  {line}")
        print(f"{C_CYAN}----------------------------------------------------------------------------{C_RESET}")
        print(f"  {C_DIM}操作提示：使用 [↑/↓] 方向鍵切換，按 [Enter] 確認執行{C_RESET}\n")

        for i, (key, label, desc) in enumerate(options):
            if i == idx:
                print(f"  {C_INV} ▶ {label} {C_RESET}")
                if desc:
                    print(f"      {C_YELLOW}{desc}{C_RESET}")
            else:
                print(f"     {label}")
                if desc:
                    print(f"      {C_DIM}{desc}{C_RESET}")
        print()

        k = read_key()
        if k in ("UP", "w"):
            idx = (idx - 1) % len(options)
        elif k in ("DOWN", "s"):
            idx = (idx + 1) % len(options)
        elif k == "ENTER":
            return options[idx][0]
        elif k == "ESC":
            return "quit"
        elif k.isdigit():
            n = int(k) - 1
            if 0 <= n < len(options):
                idx = n


def ensure_dependencies():
    missing = []
    if importlib.util.find_spec("esptool") is None:
        missing.append("esptool")
    if importlib.util.find_spec("serial") is None:
        missing.append("pyserial")
    if missing:
        print(f"{C_YELLOW}[安裝套件] 正在自動安裝：{' '.join(missing)}...{C_RESET}")
        rc = subprocess.call([sys.executable, "-m", "pip", "install", "--user"] + missing)
        if rc != 0:
            rc = subprocess.call([sys.executable, "-m", "pip", "install"] + missing)
        if rc != 0:
            print(f"{C_RED}[錯誤] 自動安裝失敗，請確認網路連線後手動執行：pip install esptool pyserial{C_RESET}")
            sys.exit(1)


def is_likely_esp(p):
    if p.vid in KNOWN_VIDS:
        return True
    text = f"{p.device} {p.description} {p.hwid} {p.manufacturer}".lower()
    return any(k in text for k in KEYWORDS)


def select_port():
    from serial.tools import list_ports
    while True:
        ports = sorted(list(list_ports.comports()), key=lambda x: x.device)
        matched = [p for p in ports if is_likely_esp(p)]

        if len(matched) == 1:
            return matched[0].device, matched[0].description

        if not ports:
            clear_screen()
            print(f"{C_YELLOW}[等待裝置] 目前偵測不到任何 USB 序列埠。{C_RESET}")
            print("  請插上 reTerminal Sticky 的 USB-C 數據線，")
            ans = input("  插好後按 [Enter] 重新掃描，或輸入 Q 離開：").strip().lower()
            if ans == "q":
                return None, ""
            continue

        opts = []
        for p in ports:
            tag = " [疑似 ESP32 / Sticky]" if is_likely_esp(p) else ""
            opts.append((p.device, f"{p.device} - {p.description}{tag}", ""))
        opts.append(("__rescan__", "重新掃描序列埠", ""))
        opts.append(("quit", "離開程式", ""))

        choice = arrow_menu(
            "選擇 reTerminal Sticky 序列埠",
            ["偵測到多個序列埠，請用上下鍵選擇裝置："],
            opts
        )
        if choice == "quit":
            return None, ""
        if choice == "__rescan__":
            continue
        desc = next((p.description for p in ports if p.device == choice), "")
        return choice, desc


def esptool_is_v5():
    try:
        import esptool
        ver = getattr(esptool, "__version__", "4.0")
        return int(str(ver).split(".")[0]) >= 5
    except Exception:
        return False


def build_write_cmd(port, write_pairs, erase_all=False):
    v5 = esptool_is_v5()
    cmd = [
        sys.executable, "-m", "esptool",
        "--chip", "esp32s3",
        "-p", port,
        "-b", os.environ.get("STICKY_FLASH_BAUD", "921600"),
        "--before", "default-reset" if v5 else "default_reset",
        "--after", "hard-reset" if v5 else "hard_reset",
        "write-flash" if v5 else "write_flash",
        "--flash-mode" if v5 else "--flash_mode", "dio",
        "--flash-freq" if v5 else "--flash_freq", "80m",
        "--flash-size" if v5 else "--flash_size", "32MB",
    ]
    if erase_all:
        cmd.append("--erase-all")
    for addr, filepath in write_pairs:
        cmd.extend([addr, filepath])
    return cmd


def run_flash(port, mode_title, write_pairs, erase_all=False):
    while True:
        clear_screen()
        print(f"{C_CYAN}============================================================================{C_RESET}")
        print(f"  正在執行：{mode_title}")
        print(f"  目標埠號：{port}  |  模式：{'單次連線清空＋燒錄 (--erase-all)' if erase_all else '保留資料快速燒錄'}")
        print(f"{C_CYAN}============================================================================{C_RESET}\n")

        cmd = build_write_cmd(port, write_pairs, erase_all=erase_all)
        rc = subprocess.call(cmd)
        if rc == 0:
            print(f"\n{C_GREEN}============================================================================{C_RESET}")
            print(f"{C_GREEN}  [成功] 韌體燒錄完成！裝置正在重新開機...{C_RESET}")
            print(f"{C_GREEN}============================================================================{C_RESET}")
            return True

        print(f"\n{C_RED}============================================================================{C_RESET}")
        print(f"{C_RED}  [燒錄失敗] 無法連線或寫入 {port}！{C_RESET}")
        print("  請檢查：")
        print(f"  1. 關閉其他佔用 {port} 的序列埠工具（Arduino IDE、PuTTY 等）。")
        print("  2. 若裝置處於深度休眠：按住 BOOT 鍵不放 → 點按一下 RESET 鍵 → 放開 BOOT 鍵。")
        print(f"{C_RED}============================================================================{C_RESET}")
        ans = input("\n按 [Enter] 立即重試，輸入 [M] 返回主選單：").strip().lower()
        if ans == "m":
            return False



def usb_hard_reset(port, show_log_sec=0.0):
    """透過 CH343P RTS 脈衝對 ESP32-S3 執行硬體重開機（不進下載模式），並可選擇顯示開機序列埠日誌"""
    import serial
    print(f"{C_CYAN}[USB 重啟] 正在透過 {port} 送出硬體 RESET 脈衝...{C_RESET}")
    try:
        ser = serial.Serial()
        ser.port = port
        ser.baudrate = 115200
        ser.timeout = 0.2
        ser.dtr = False
        ser.rts = False
        ser.open()
        # Pulse EN (RTS=True pulls EN LOW, DTR=False keeps IO0 HIGH for normal boot)
        ser.dtr = False
        ser.rts = True
        time.sleep(0.15)
        ser.rts = False
        print(f"{C_GREEN}[USB 重啟] 已送出重置訊號，裝置正在從 Flash 開機...{C_RESET}")
        if show_log_sec > 0:
            print(f"{C_DIM}--- 監看開機訊息 ({int(show_log_sec)} 秒) ---{C_RESET}")
            deadline = time.time() + show_log_sec
            while time.time() < deadline:
                data = ser.read(ser.in_waiting or 1)
                if data:
                    sys.stdout.write(data.decode("utf-8", errors="replace"))
                    sys.stdout.flush()
            print(f"\n{C_DIM}--- 監看結束 ---{C_RESET}")
        ser.close()
        return True
    except Exception as e:
        print(f"{C_RED}[USB 重啟失敗] {e}{C_RESET}")
        print(f"{C_YELLOW}提示：請確認沒有其他程式佔用 {port}，或改按機身 RESET 鍵。{C_RESET}")
        return False


def atomic_decompress_xz(xz_path, out_path, label):
    if os.path.exists(out_path) or not os.path.exists(xz_path):
        return
    print(f"{C_CYAN}[初始化] 正在解壓縮{label}...{C_RESET}")
    tmp_path = out_path + ".tmp"
    try:
        with lzma.open(xz_path, "rb") as fin, open(tmp_path, "wb") as fout:
            while True:
                chunk = fin.read(262144)
                if not chunk:
                    break
                fout.write(chunk)
        os.replace(tmp_path, out_path)
    except Exception as exc:
        if os.path.exists(tmp_path):
            try:
                os.remove(tmp_path)
            except OSError:
                pass
        print(f"{C_RED}[錯誤] 解壓縮 {os.path.basename(xz_path)} 失敗：{exc}{C_RESET}")
        sys.exit(1)


def run_apply_env(port, wait_boot=False):
    if not os.path.exists(ENV_FILE):
        print(f"\n{C_YELLOW}[提示] 尚未建立 muse.env。{C_RESET}")
        print("       將 muse.env.example 複製改名為 muse.env 並填入 Wi-Fi / Token 後，")
        print("       可從主選單選「僅套用 muse.env 設定」一鍵寫入。")
        return
    extra = ["--wait-boot", "25"] if wait_boot else []
    if wait_boot:
        print(f"\n{C_CYAN}[環境寫入] 偵測到 muse.env，等待 USB 序列埠重新列舉並寫入設定（最長 25 秒）...{C_RESET}")
        from serial.tools import list_ports
        for _ in range(10):
            if any(p.device == port for p in list_ports.comports()):
                break
            time.sleep(0.5)
        time.sleep(1.5)
    rc = subprocess.call([
        sys.executable, os.path.join(BASE_DIR, "apply_env.py"),
        "--port", port, "--env", ENV_FILE
    ] + extra)
    if rc != 0:
        print(f"{C_YELLOW}[警告] muse.env 寫入未完全成功 (exit={rc})，可稍後從主選單再試一次。{C_RESET}")


def main():
    ensure_dependencies()
    if "--usb-reset" in sys.argv:
        port, port_desc = select_port()
        if port:
            print(f"目標序列埠：{port} ({port_desc})")
            usb_hard_reset(port, show_log_sec=8.0)
        return

    # Check required bin files
    req = ["bootloader.bin", "partition-table.bin", "ota_data_initial.bin", "phy_init_data.bin", "muse-gadget.bin"]
    for fn in req:
        if not os.path.exists(os.path.join(BINS_DIR, fn)):
            print(f"{C_RED}[錯誤] 找不到必要映像檔：{os.path.join(BINS_DIR, fn)}{C_RESET}")
            sys.exit(1)

    cp_path = os.path.join(BINS_DIR, "crossplay_r148_ota2.bin")
    cp_xz_path = os.path.join(BINS_DIR, "crossplay_r148_ota2.bin.xz")
    atomic_decompress_xz(cp_xz_path, cp_path, " CrossPlay R148 韌體映像")
    has_cp = os.path.exists(cp_path)
    dict_path = os.path.join(BINS_DIR, "sticky_zhuyin_dict.bin")
    has_dict = os.path.exists(dict_path)
    font_path = os.path.join(BINS_DIR, "sticky_cjk_tc_mirror.bin")
    font_xz_path = os.path.join(BINS_DIR, "sticky_cjk_tc_mirror.bin.xz")
    atomic_decompress_xz(font_xz_path, font_path, "共用繁中向量字型鏡像")
    has_font = os.path.exists(font_path)
    ime_v2_path = os.path.join(BINS_DIR, "taurus_ime_v2.bin")
    ime_v2_xz_path = os.path.join(BINS_DIR, "taurus_ime_v2.bin.xz")
    atomic_decompress_xz(ime_v2_xz_path, ime_v2_path, "共用 McBopomofo 整句詞庫 (taurus_ime_v2.bin)")
    has_ime_v2 = os.path.exists(ime_v2_path)

    port, port_desc = select_port()
    if not port:
        return

    while True:
        env_status = (
            f"{C_GREEN}已偵測到 muse.env（刷完自動寫入 Wi-Fi / Token / 偏好）{C_RESET}"
            if os.path.exists(ENV_FILE)
            else f"{C_YELLOW}尚未建立 muse.env（可複製 muse.env.example 填入設定）{C_RESET}"
        )
        dual_status = (
            f"{C_GREEN}已內含 Muse v2.9.54 (ota_0) + CrossPlay R148 繁中整合版 (ota_1) + 共用注音詞庫與繁中向量字型{C_RESET}"
            if has_cp
            else f"{C_YELLOW}僅含 Muse v2.9.54 (ota_0){C_RESET}"
        )

        options = [
            (
                "full_dual",
                "[1] 全機清空重刷：32MB 統一分區表 + Muse v2.9.54 + CrossPlay R148 + 共用繁中字型  ★推薦",
                "清空並重建統一 32MB 分區（含 chat_hist 與 8MB 共用 storage），刷完自動套用 muse.env"
            ),
            (
                "upgrade_dual",
                "[2] 保留設定升級雙系統：更新分區表 + Muse v2.9.54 + CrossPlay R148 + 共用字型/詞庫",
                "不清空 NVS（保留 Wi-Fi / Token / 遊戲最高分），一次同步更新雙系統、注音詞庫與共用繁中字型"
            ),
            (
                "fast_muse",
                "[3] 快速僅升級 Muse v2.9.54（保留 Wi-Fi / Token 與既有 ota_1）",
                "僅覆寫 ota_0 (0x20000)，不更動 NVS 設定與 CrossPlay"
            ),
            (
                "apply_env",
                "[4] 僅套用 muse.env 設定（不重刷韌體）",
                "直接透過 USB 序列埠寫入 Wi-Fi、SDK Token、音量、休眠與手寫網址"
            ),
            (
                "usb_reset",
                "[5] 透過 USB 強制重開機並檢視開機訊息 (Reset + Boot Log)",
                "直接由 USB 送出硬體 RESET 脈衝（免按實體鍵），並顯示 8 秒開機除錯訊息"
            ),
            (
                "reselect",
                "[6] 重新偵測 / 切換序列埠",
                f"目前序列埠：{port} ({port_desc})"
            ),
            (
                "quit",
                "[7] 離開工具",
                ""
            ),
        ]

        choice = arrow_menu(
            "Seeed reTerminal Sticky - 一鍵重刷與環境寫入工具 (Muse v2.9.54 + CrossPlay R148)",
            [
                f"目前鎖定序列埠：{C_GREEN}{port}{C_RESET} ({port_desc})",
                f"雙系統映像狀態：{dual_status}",
                f"環境設定檔狀態：{env_status}",
            ],
            options,
            default_idx=0
        )

        if choice == "quit":
            return
        if choice == "reselect":
            new_port, new_desc = select_port()
            if new_port:
                port, port_desc = new_port, new_desc
            continue

        base_pairs = [
            ("0x0", os.path.join(BINS_DIR, "bootloader.bin")),
            ("0x8000", os.path.join(BINS_DIR, "partition-table.bin")),
            ("0x15000", os.path.join(BINS_DIR, "ota_data_initial.bin")),
            ("0x17000", os.path.join(BINS_DIR, "phy_init_data.bin")),
            ("0x20000", os.path.join(BINS_DIR, "muse-gadget.bin")),
        ]

        if choice == "full_dual":
            pairs = list(base_pairs)
            if has_cp:
                pairs.append(("0x820000", cp_path))
            if has_dict:
                pairs.append(("0x1820000", dict_path))
            if has_font:
                pairs.append(("0x1860000", font_path))
            if has_ime_v2:
                pairs.append(("0x1D00000", ime_v2_path))
            ok = run_flash(port, "全機清空重刷（32MB 統一雙系統 + 共用注音詞庫與繁中字型）", pairs, erase_all=True)
            if ok:
                time.sleep(0.4)
                usb_hard_reset(port, show_log_sec=0.0)
                run_apply_env(port, wait_boot=True)
                input("\n按 [Enter] 返回主選單...")

        elif choice == "upgrade_dual":
            pairs = [
                ("0x8000", os.path.join(BINS_DIR, "partition-table.bin")),
                ("0x15000", os.path.join(BINS_DIR, "ota_data_initial.bin")),
                ("0x17000", os.path.join(BINS_DIR, "phy_init_data.bin")),
                ("0x20000", os.path.join(BINS_DIR, "muse-gadget.bin")),
            ]
            if has_cp:
                pairs.append(("0x820000", cp_path))
            if has_dict:
                pairs.append(("0x1820000", dict_path))
            if has_font:
                pairs.append(("0x1860000", font_path))
            if has_ime_v2:
                pairs.append(("0x1D00000", ime_v2_path))
            ok = run_flash(port, "保留設定升級雙系統（Muse v2.9.54 + CrossPlay R148 + 共用字型）", pairs, erase_all=False)
            if ok:
                time.sleep(0.4)
                usb_hard_reset(port, show_log_sec=0.0)
                input("\n按 [Enter] 返回主選單...")

        elif choice == "fast_muse":
            pairs = [
                ("0x8000", os.path.join(BINS_DIR, "partition-table.bin")),
                ("0x15000", os.path.join(BINS_DIR, "ota_data_initial.bin")),
                ("0x17000", os.path.join(BINS_DIR, "phy_init_data.bin")),
                ("0x20000", os.path.join(BINS_DIR, "muse-gadget.bin")),
            ]
            if has_ime_v2:
                pairs.append(("0x1D00000", ime_v2_path))
            ok = run_flash(port, "快速僅升級 Muse v2.9.54 (保留設定與 ota_1)", pairs, erase_all=False)
            if ok:
                input("\n按 [Enter] 返回主選單...")

        elif choice == "apply_env":
            clear_screen()
            run_apply_env(port, wait_boot=False)
            input("\n按 [Enter] 返回主選單...")

        elif choice == "usb_reset":
            clear_screen()
            usb_hard_reset(port, show_log_sec=8.0)
            input("\n按 [Enter] 返回主選單...")


if __name__ == "__main__":
    try:
        main()
    except KeyboardInterrupt:
        print("\n[離開] 使用者中斷操作。")
        sys.exit(0)
