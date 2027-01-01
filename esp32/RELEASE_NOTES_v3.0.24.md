# Muse Sticky v3.0.24 Release Notes (reTerminal Sticky)

- **Version**: `3.0.24` (ESP-IDF v6.0.3, ESP32-S3, 32 MB Flash DIO 80 MHz, 8 MB Octal PSRAM)
- **Target Board**: Seeed Studio reTerminal Sticky (`480x800` Portrait / `800x480` Landscape SSD1677 e-paper)
- **Dual-Boot**: Compatible with `CrossPlay r148` (`ota_1 @ 0x820000`)

---

## v3.0.21 → v3.0.24 核心修復摘要

### v3.0.24（雙系統分區安全修復）
- **Split-Partition Safe Storage**（`components/muse/eink/taurus/sticky_flash_assets.h`、`components/muse/eink/muse_sticky_push.cpp`）：
  - LittleFS `/storage` 改掛載至原先閒置的 **`apps`（`2 MB @ 0x1000000`）**。
  - **`storage`（`8 MB @ 0x1800000`）** 維持純唯讀 raw 分區，防止 LittleFS 格式化／寫入覆蓋 CrossPlay r148 的 raw `1AFT` 中文字庫（`0x1860000`，CRC32 `0x57917d36`）。
- **實機雙機驗證**：
  - `MuseGadget-Disp-3D8250`（全機 `erase-flash` 重刷 9 分區）：`APPS_IS_LITTLEFS=True`、`STORAGE_IS_LITTLEFS=False`、`1AFT` CRC32 `0x57917d36` 吻合、Wi-Fi／HA（8/8）／SDK token（`token_set=true`）正常。
  - `MuseGadget-Disp-192288`（保留 NVS 無痛升級 `3.0.20+nogit → 3.0.24`）：`@version 3.0.24`、Wi-Fi／HA（8/8）／SDK token／配對金鑰（`paired=true`）全數保留；`/storage` 自動重建於 `apps`（`fonts/` 3 檔齊全）。

### v3.0.23（休眠／深眠／喚醒／省電修復）
- 修復雙重 `esp_pm_configure()` CPU 鎖頻、`ds_sleeping_banner` 被設定／子頁面遮蔽、橫向喚醒方向異常、`GPIO9==1` 喚醒競態、缺 BQ27220 `0x06` 電池溫度讀取、`ds_mode`/`ds_sync_mode` 標籤不一致、缺 `GPIO2/3/18` 隔離與 SD 卸載，以及 1 秒閒置喚醒問題。

### v3.0.22（v3.0.21 審查修補）
- 依 `AUDIT_REPORT_v3.0.21.md` 修補 P0/P1/P2 問題（含 `freeink-sdk` 建置依賴與 Stocks/Quiz/Notes/Calendar/Settings/Tuner/Weather/Games/HA/Chat 強化）。

---

## v3.0.24 分區映像與校驗（`release_bin/`）

> **無痛升級（保留 NVS 與 `ota_1`）**：僅燒錄以下 5 檔，**切勿執行 `erase-flash`**，否則會清空 `0x9000` NVS（Wi-Fi、HA、SDK token 與 Muse App 配對金鑰）。

| 燒錄位移 | 檔名 | 大小 (B) | SHA-256 |
| --- | --- | ---: | --- |
| `0x0` | `bootloader.bin` | 20,208 | `f6cf3e33c31d2ae6f8f8f2d2c0810c3bcbbaa925fa99ba25a482dc3a4be403c6` |
| `0x8000` | `partition-table.bin` | 3,072 | `7d25daed99ba5facf3fa4d8e863d4a2e7c29ffa6bf934ad2dd78c67ce6f4c779` |
| `0x15000` | `ota_data_initial.bin` | 8,192 | `7d2c7ac4888bfd75cd5f56e8d61f69595121183afc81556c876732fd3782c62f` |
| `0x17000` | `phy_init_data.bin` | 144 | `6ab5d4967e217525a869b23b4a6cb737bed91ca56d793d58474d168464eec1dd` |
| `0x20000` | `muse-gadget.bin` | 6,164,480 | `0f6e190e2f3c985c383eee1e7cf56df2c961ac7186dc16a048c020282f717af5` |

### 升級注意事項（從 `v3.0.20r4` / `v3.0.21` 升至 `v3.0.24`）
- 舊版將 LittleFS `/storage` 置於 `storage`（`0x1800000`）；`v3.0.24` 改置於 `apps`（`0x1000000`，2 MB）。舊 `storage` 上的資料不會被刪除，但原 LittleFS 內的便利貼（`s*.ink`）與相簿推圖不會自動搬移到 `apps`。
- 若先前使用 `v3.0.21–v3.0.23` 導致 CrossPlay `1AFT` 字庫毀損，需另外以 `CrossPlay` / `sticky_cjk_tc_mirror.bin` 修復 `0x1860000`。
- 本韌體預設 `CONFIG_GADGET_SDK_TOKEN=""`（不含任何個人密鑰或 Wi-Fi/HA 憑證）。
