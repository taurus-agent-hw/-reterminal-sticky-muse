# Muse_Sticky (v2.9.94) — reTerminal Sticky 單板精簡韌體

[![CodeCraft Hub](https://img.shields.io/badge/CodeCraft%20Hub-Muse__Sticky-blue)](https://codecraft.seeed.cc/hub/view-application/14295-muse_sticky)
[![Buy Me A Coffee](https://img.shields.io/badge/Buy%20Me%20A%20Coffee-taurus.lhw-FFDD00?style=flat&logo=buy-me-a-coffee&logoColor=black)](https://buymeacoffee.com/taurus.lhw)
[![Release](https://img.shields.io/badge/Release-v2.9.94-green)](https://github.com/taurus-agent-hw/-reterminal-sticky-muse/releases/tag/v2.9.94)
[![License: AGPL v3](https://img.shields.io/badge/License-AGPL%20v3-blue.svg)](LICENSE)

專為 **Seeed Studio reTerminal Sticky**（ESP32-S3、32 MB Flash DIO 80 MHz、8 MB Octal PSRAM、3.97" 800×480 SSD1677 電子紙、GT911 觸控、PCF8563 RTC、SHT40、BQ27220）調校的單板極簡、安全強化版 **Muse Gadget SDK** 韌體。

> **English README**：Please refer to [README.md](README.md)｜**發布說明**：[RELEASE_NOTES_v2.9.94.md](RELEASE_NOTES_v2.9.94.md)
>
> **先前公開 GitHub 基準版本**：[`taurus-agent-hw/-reterminal-sticky-muse`](https://github.com/taurus-agent-hw/-reterminal-sticky-muse)（`v2.9.61`，79-Patch）。
>
> **⚠️ 禁刷警示**：**`v2.9.77`** 與 **`v2.9.83`** 已知有 OOM 問題，請勿刷寫。

## v2.9.94 核心更新

- **編譯與記憶體閘門**：使用 **ESP-IDF v6.0.3**（`xtensa-esp-elf/esp-15.2.0_20251204`）完整實編。`muse-gadget.bin` 為 **`3,805,184 B`（`0x3a1000`）**，`0x700000` 分區剩餘 **`48%`（`0x35f000`）**，較 `v2.9.93`（`0x3c1000` / 46%）**縮減 128 KB**；記憶體閘門 **PASS**（`flash_mode=DIO`、`IRAM_seg4=93,700 B`、`DRAM_seg1=0x3fc9ba00`）。
- **單板極簡瘦身（-40.3%）**：已刪除 211 個過時／非 Sticky 檔案（`34.41 MB → 20.55 MB`），並再移除 6 個零引用之非 Sticky 分區表與設定檔（`partitions_c3_oled_042.csv`、`partitions_cyd_4mb.csv`、`partitions_mosaico_vibe2.csv`、`partitions_opengnd_sku01.csv`、`partitions_waveshare_c6_lcd_147.csv`、`sdkconfig.defaults.esp32c61`）。**字型僅保留中英字型**（CJK 16 / HD 16 / HD 22 + Latin），並保留 `esp32/components/muse_apps/` 供未來擴充。
- **不安全 C API 歸零**：`main/` 與 `components/muse/` 內所有 `strcpy`、`strcat`、`sprintf`、`atoi` 全數替換為安全有界函式（`strlcpy`、`snprintf`、`strtol`、`strtoul`），實測為 **0/0/0/0/0**（唯一正規式命中之 `gets(` 為 `muse_app_view.h:36` 註解文字）。
- **省電與 UI 回歸確認**：已納入 `pdca317`（`CONFIG_BT_CTRL_MODEM_SLEEP=y`、`MODE_1`、`CONFIG_ESP_WIFI_SLP_IRAM_OPT=n`）、`pdca312` 同心弧形 Wi-Fi 圖示（`draw_wifi_badge`）與 `pdca315` 雙省電設定（`每小時(極致省電)`、`靜默聯網(無觸控)`）。
- **`dev_signing_key.pem` 安全說明**：經核實為上游公開共用開發測試金鑰（`sdkconfig.defaults` 標註 `SHARED DEV KEY checked into the repo`），保留供編譯驗證；`.gitignore` 已補上 `*.env`、`muse.env` 與 `.sdk-token`。

## 版本演進摘要（`v2.9.61` → `v2.9.94`）

自先前公開 GitHub 版本（`v2.9.61`，79-Patch）以來之重要功能與架構修訂摘錄：

| 版本區間 | 功能與架構修訂重點 |
| --- | --- |
| **v2.9.94** *(最新推薦)* | 單板瘦身 -40.3%（移除 217 個過時／非 Sticky 檔案）、不安全 C API 歸零（0/0/0/0/0）、納入 `pdca317` BT 省電／`pdca312` 同心弧形 Wi-Fi 圖示／`pdca315` 雙省電模式；韌體再縮減 128 KB（`0x3a1000`，剩餘 48%）。 |
| **v2.9.91 – v2.9.93** | 同心弧形 Wi-Fi 圖示（`draw_wifi_badge`）、雙模式深眠時鐘與靜默聯網省電修正、`每小時(極致省電)` 設定與 PDCA #306–#315 穩定性整併。 |
| **v2.9.88 – v2.9.90** | 還原 A96 新版行事曆 UI（`v2.9.90`）、動態色溫條與 Camera 預覽、序列埠 8 格介面、移除舊相框分支（`v2.9.88`）。 |
| **v2.9.84 – v2.9.87** | 修復關鍵 OOM 崩潰迴圈（`v2.9.84`）、P0 穩定性與 P1 HA 通用化（`v2.9.85`）、NVS key／番茄鐘與股市 Mutex／離線繪製修正（`v2.9.86`）、HA 2×2 兩頁 8 槽位可配置版面與動態 `input_select`／風扇 `preset_modes`／`media_stop` 獨立按鈕（`v2.9.87`）。 |
| **v2.9.83 / v2.9.77** | 🚫 **禁刷（已知 OOM）** — 請改刷 `v2.9.84+` 或最新版 `v2.9.94`。 |
| **v2.9.78 – v2.9.82** | 低記憶體 OOM 修復（`v2.9.78`）、PDCA #271–#284 批次整併（`v2.9.79`）、共用筆畫元件與準即時手寫刷新優化（`v2.9.80`）。 |
| **v2.9.71 – v2.9.76** | 共用向量圖示庫與家電特大 2 字標籤／首頁防變淡（`v2.9.71`）、家電局部刷新與 Muse 按鈕加寬（`v2.9.72`）、4+1 可自訂語音快捷引導按鈕與 NVS 持久化（`v2.9.73`）、語音快捷引導面板最大化（`v2.9.74`）。 |
| **v2.9.66 – v2.9.70** | 行事曆共用元件重構（`v2.9.67`）、共用觸控喚醒重置修復（`v2.9.68`）、DMA/Wi-Fi/LWIP 快取組態與家電統一水位圖（`v2.9.69`）、ESP-IDF v6.0.3 編譯基準確立（`v2.9.70`）。 |
| **v2.9.62 – v2.9.65** | 統一 16 px 思源黑體繁中字型、SD 注音詞庫一鍵同步包、累計 95 → 103 支補丁整併。 |
| **v2.9.61** *(先前 GitHub 發布版)* | 先前公開基準版本（79-Patch：`A30–A69, B27–B65`），見 [`taurus-agent-hw/-reterminal-sticky-muse`](https://github.com/taurus-agent-hw/-reterminal-sticky-muse)。 |

## 介面預覽

### 實機展示（Seeed reTerminal Sticky 3.97" 四灰階電子紙）

<p align="center">
  <img src="assets/Muse_Sticky_Real_Device_Showcase.jpg" alt="Muse Sticky 實機展示" width="360">
</p>

### 模擬器功能總覽

| 對話與閱讀介面 | 系統狀態與設定 | 直向／橫向輸入法 | 益智遊戲與雙系統 |
| :---: | :---: | :---: | :---: |
| ![UI Preview](assets/Taurus_Muse_v21_Upgraded_UI_Preview.png) | ![System Screens](assets/Taurus_Muse_System_Screens_Sim.png) | ![Keyboard Sim](assets/Taurus_Muse_UI_Sim_Portrait_Landscape.png) | ![Games DualBoot](assets/Taurus_Muse_v22_Games_DualBoot_Preview.png) |

## 燒錄方式（預設 `921600` baud）

請至 [Releases (`v2.9.94`)](https://github.com/taurus-agent-hw/-reterminal-sticky-muse/releases/tag/v2.9.94) 下載 `muse-gadget-v2.9.94-bin.zip`。

### 推薦：僅燒錄 App（保留 NVS / Wi-Fi / 配對資料）
```bash
python -m esptool --chip esp32s3 -p <COM_PORT> -b 921600 --before default-reset --after hard-reset write-flash --flash-mode dio --flash-size keep --flash-freq 80m 0x20000 muse-gadget.bin
```

### 完整燒錄（空白板或首次燒錄）
```bash
python -m esptool --chip esp32s3 -p <COM_PORT> -b 921600 --before default-reset --after hard-reset write-flash --flash-mode dio --flash-size keep --flash-freq 80m 0x0 bootloader.bin 0x8000 partition-table.bin 0x15000 ota_data_initial.bin 0x17000 phy_init_data.bin 0x20000 muse-gadget.bin
```

## v2.9.94 二進位檔 SHA-256 校驗碼

| 檔案 | 位移 | 大小 (B) | SHA-256 |
| --- | --- | ---: | --- |
| `muse-gadget-v2.9.94-bin.zip` | — | 2,516,996 | `b78726cd68379e9ab1bac23b4fb071969e06e4629ca67c76943b41ed36f10584` |
| `muse-gadget.bin` | `0x20000` | 3,805,184 | `66de6a00ba127b3b803a69f994a15ef4869e8e35873487f422f229d9d30fe050` |
| `bootloader.bin` | `0x0` | 20,208 | `9808cfdd2620ae01cc307e62c9c72b531f94f012f0d03c3d56cafaa8f6f62339` |
| `partition-table.bin` | `0x8000` | 3,072 | `7d25daed99ba5facf3fa4d8e863d4a2e7c29ffa6bf934ad2dd78c67ce6f4c779` |
| `ota_data_initial.bin` | `0x15000` | 8,192 | `7d2c7ac4888bfd75cd5f56e8d61f69595121183afc81556c876732fd3782c62f` |
| `phy_init_data.bin` | `0x17000` | 144 | `6ab5d4967e217525a869b23b4a6cb737bed91ca56d793d58474d168464eec1dd` |

## 獨立注音輸入法模組（Sticky Zhuyin IME）

- **發布就緒版（`v2.9.33-B167-pdca321`）**：`sticky-zhuyin-ime-v2.9.33-B167_PDCA318_321_ReleaseReady.zip` — 已整併 `pdca318`（ZWS/keycap 過濾）、`pdca320`（`canEraseWithinRegion()` Flash 擦除邊界防護）與 `pdca321`（繁中避頭尾斷行），並已清理 `__pycache__/*.pyc`。

## 授權條款說明

- **GitHub 儲存庫根目錄（`taurus-agent-hw/-reterminal-sticky-muse`）**：**GNU AGPL-3.0**（`LICENSE`）。
- **上游 `esp32/` Muse Gadget SDK**：**Apache-2.0**（詳見原始碼標頭之 Meta Platforms 版權聲明）。
- **獨立 `sticky-zhuyin-ime` 模組**：**MIT**。

---

## 贊助與支持

如果這個專案對您有幫助，歡迎請我喝杯咖啡支持持續開發！

[![Buy Me A Coffee](https://img.shields.io/badge/Buy%20Me%20A%20Coffee-Support%20taurus.lhw-FFDD00?style=for-the-badge&logo=buy-me-a-coffee&logoColor=black)](https://buymeacoffee.com/taurus.lhw)

---

## 開發故事與實測隨筆 / Story & Dev Log
- 繁體中文（方格子 vocus）：[把像素風 Muse 養進桌面電子紙：從一句玩笑話到破百次迭代的 Vibe Coding](https://vocus.cc/article/6b24009ffd897800010f229c)
- Bilingual EN/ZH（Substack）：[Bringing Pixel Muse to My Desk: Over 100 Vibe Coding Iterations Later](https://taurusliang.substack.com/p/bringing-pixel-muse-to-my-desk-over)
