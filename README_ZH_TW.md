# Muse_Sticky (v2.9.103) — reTerminal Sticky 單板精簡韌體

[![CodeCraft Hub](https://img.shields.io/badge/CodeCraft%20Hub-Muse__Sticky-blue)](https://codecraft.seeed.cc/hub/view-application/14295-muse_sticky)
[![Buy Me A Coffee](https://img.shields.io/badge/Buy%20Me%20A%20Coffee-taurus.lhw-FFDD00?style=flat&logo=buy-me-a-coffee&logoColor=black)](https://buymeacoffee.com/taurus.lhw)
[![Release](https://img.shields.io/badge/Release-v2.9.103-green)](https://github.com/taurus-agent-hw/-reterminal-sticky-muse/releases/tag/v2.9.103)
[![License: AGPL v3](https://img.shields.io/badge/License-AGPL%20v3-blue.svg)](LICENSE)

專為 **Seeed Studio reTerminal Sticky**（ESP32-S3、32 MB Flash DIO 80 MHz、8 MB Octal PSRAM、3.97" 800×480 SSD1677 電子紙、GT911 觸控、PCF8563 RTC、SHT40、BQ27220）調校的單板極簡、安全強化版 **Muse Gadget SDK** 韌體。

> **English README**：Please refer to [README.md](README.md)｜**發布說明**：[RELEASE_NOTES_v2.9.103.md](RELEASE_NOTES_v2.9.103.md)
>
> **先前公開 GitHub 基準版本**：[`taurus-agent-hw/-reterminal-sticky-muse`](https://github.com/taurus-agent-hw/-reterminal-sticky-muse)（`v2.9.94`）。
>
> **⚠️ 禁刷警示**：**`v2.9.77`**、**`v2.9.83`** 以及誤標 `v2.9.42base` 之建置包（`pdca348`/`pdca366`/`pdca369`）請勿刷寫。

## v2.9.103 核心更新

- **編譯與實機驗證**：使用 **ESP-IDF v6.0.3**（`Dec 25 2026 08:59:56`）編譯，`muse-gadget.bin` 為 **`4,001,792 B`（`0x3d1000`）**、`IRAM=101,376 B`、`DRAM=40,384 B`（`DIO 80 MHz 32MB`）。已完成 **`3D8250`** 與 **`192288`** 雙機實測（`tunnel_up`、`hatch.state: "Connected"`、`link.state: "Online"`、`hb min=48–57 KB`、穩態 DMA `95–96 KB`）。
- **燒錄偏移安全**：`flash_manifest.json` 固定 `ota_data_initial.bin` 為 **`0x15000`**（切勿誤用 `0xd000`，會覆寫 NVS）。
- **動態自選股清單 v2（`v2.9.102–v2.9.103`）**：最多 20 檔動態管理（`add/remove/clear/replace`、`tab/order/visible/note`、每頁 4 檔分頁、移除舊相容層）。
- **注音輸入法 `B227–B233` 同步**：更新 `sticky_keyboard.h`、`taurus_phrase_dict.h`、`taurus_viterbi_ime.h`（排序二分搜尋 `kAssoc2Sorted`、擴充 AI／維運／硬體詞庫、快速路徑與狀態保護，並保留 Muse 擴充）。
- **工具箱與音樂功能（`v2.9.96–v2.9.101`）**：新增 `muse_eink_tuner.{cpp,h}`（16 kHz PDM 麥克風 YIN 吉他調音器、60 和弦、節拍器）、`muse_eink_ha_core.h`、`muse_eink_reader_core.h`、`muse_guitar_core.h`、`muse_frame_cache.h`、`muse_photo_clock_core.h`，以及 UTF-8／Stocks 16 KB 回退修訂。
- **`link.register` 容量提醒**：目前 payload 為 **`6,326 / 8,192 B`**（77.2%，剩餘 `1,866 B`），後續擴充工具 schema 時請留意勿超過 `8,192 B`。

## 版本演進摘要（`v2.9.61` → `v2.9.103`）

自先前公開 GitHub 版本（`v2.9.94` / `v2.9.61`）以來之重要功能與架構修訂摘錄：

| 版本區間 | 功能與架構修訂重點 |
| --- | --- |
| **v2.9.103** *(最新推薦)* | 納入 `flash_manifest.json`、動態自選股清單 v2、注音 IME `B233`、工具箱共用核心標頭，並完成雙機（`3D8250` & `192288`）驗證。 |
| **v2.9.102** | 動態自選股清單 v2（最多 20 檔、`add/remove/clear/replace`、`tab/order/visible/note`、每頁 4 檔分頁、零舊相容層）。 |
| **v2.9.96 – v2.9.101** | 即時 16 kHz PDM 麥克風 YIN 吉他調音器、60 和弦、節拍器、睡眠風格設定、`TB03–TB08` 工具箱重構、IME `B227–B232`，並修正 `esp_app_desc_t` 與 `0x15000` 燒錄偏移。 |
| **v2.9.95 (`v2994base`)** | 改由真正 `v2.9.94` ReleaseReady 基底重編（`pdca373–pdca378`），取代誤用 `v2.9.42base` 之 `pdca369`。 |
| **v2.9.94** *(先前 GitHub 發布版)* | 單板瘦身 -40.3%（移除 217 個過時／非 Sticky 檔案）、不安全 C API 歸零（0/0/0/0/0）、納入 `pdca317` BT 省電／`pdca312` 同心弧形 Wi-Fi 圖示／`pdca315` 雙省電模式；韌體再縮減 128 KB（`0x3a1000`，剩餘 48%）。 |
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

請至 [Releases (`v2.9.103`)](https://github.com/taurus-agent-hw/-reterminal-sticky-muse/releases/tag/v2.9.103) 下載 `muse-gadget-v2.9.103-bin.zip`。

### 推薦：僅燒錄 App（保留 NVS / Wi-Fi / 配對資料）
```bash
python -m esptool --chip esp32s3 -p <COM_PORT> -b 921600 --before default-reset --after hard-reset write-flash --flash-mode dio --flash-size keep --flash-freq 80m 0x20000 muse-gadget.bin
```

### 完整燒錄（空白板或首次燒錄）
```bash
python -m esptool --chip esp32s3 -p <COM_PORT> -b 921600 --before default-reset --after hard-reset write-flash --flash-mode dio --flash-size keep --flash-freq 80m 0x0 bootloader.bin 0x8000 partition-table.bin 0x15000 ota_data_initial.bin 0x17000 phy_init_data.bin 0x20000 muse-gadget.bin
```

## v2.9.103 二進位檔 SHA-256 校驗碼

| 檔案 | 位移 | 大小 (B) | SHA-256 |
| --- | --- | ---: | --- |
| `muse-gadget-v2.9.103-bin.zip` | — | 2,614,053 | `8cf1c93e3fd3d3cec0fca01902370052e94e7e143a9bc666c98a6bef30bf9dc7` |
| `muse-gadget.bin` | `0x20000` | 4,001,792 | `5a9cc1fdc3ab6868461fbceb5c69c6412b4d41d18715f9c76bcd163e976e8758` |
| `bootloader.bin` | `0x0` | 21,312 | `f3a4c6a8a7a4bafd58d7f8ab0eeb11138e5f36d0aa01fd9ac9968749e6886a36` |
| `partition-table.bin` | `0x8000` | 3,072 | `7d25daed99ba5facf3fa4d8e863d4a2e7c29ffa6bf934ad2dd78c67ce6f4c779` |
| `ota_data_initial.bin` | `0x15000` | 8,192 | `7d2c7ac4888bfd75cd5f56e8d61f69595121183afc81556c876732fd3782c62f` |

## 獨立注音輸入法模組（Sticky Zhuyin IME）

- **最新版（`v2.9.33-B233`）**：[`taurus-agent-hw/sticky-zhuyin-ime`](https://github.com/taurus-agent-hw/sticky-zhuyin-ime)（`sticky-zhuyin-ime-v2.9.33-B233_FullPatched.zip`）— 已與 `Muse_Sticky v2.9.103` 同步。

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
