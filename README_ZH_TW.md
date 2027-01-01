# Muse_Sticky (v3.0.53) — reTerminal Sticky 單板精簡韌體

[![CodeCraft Hub](https://img.shields.io/badge/CodeCraft%20Hub-Muse__Sticky-blue)](https://codecraft.seeed.cc/hub/view-application/14295-muse_sticky)
[![Buy Me A Coffee](https://img.shields.io/badge/Buy%20Me%20A%20Coffee-taurus.lhw-FFDD00?style=flat&logo=buy-me-a-coffee&logoColor=black)](https://buymeacoffee.com/taurus.lhw)
[![Release](https://img.shields.io/badge/Release-v3.0.53-green)](https://github.com/taurus-agent-hw/-reterminal-sticky-muse/releases/tag/v3.0.53)
[![License: AGPL v3](https://img.shields.io/badge/License-AGPL%20v3-blue.svg)](LICENSE)

專為 **Seeed Studio reTerminal Sticky**（ESP32-S3、32 MB Flash DIO 80 MHz、8 MB Octal PSRAM、3.97" 800×480 SSD1677 四灰階電子紙、GT911 觸控、PCF8563 RTC、SHT40、BQ27220、PDM 麥克風、microSD）調校的單板精簡、安全強化與統一 FreeType 向量字型版 **Muse Gadget SDK** 韌體。

> **English README**：Please refer to [README.md](README.md)｜**發布說明**：[RELEASE_NOTES_v3.0.53.md](RELEASE_NOTES_v3.0.53.md)｜**完整變更紀錄**：[esp32/CHANGELOG.md](esp32/CHANGELOG.md)
>
> **舊版本與 FlashKit 封存**：已移至 [`archive/v2.9.x/`](archive/v2.9.x/) 與 [`archive/v3.0.2x/`](archive/v3.0.2x/)。
>
> **⚠️ 禁刷警示**：**`v2.9.77`**、**`v2.9.83`** 以及誤標 `v2.9.42base` 之建置包（`pdca348`/`pdca366`/`pdca369`）請勿刷寫。

## v3.0.53 核心更新

- **編譯與分區資訊**：使用 **ESP-IDF v6.0.3**（`Dec 31 2026 18:48:47`）建置，`muse-gadget.bin` 為 **`6,230,016 B`（`0x5f1000`，`0x700000` 分區剩餘 15%）**，`esp_app_desc_t` 版本 **`3.0.53+nogit`**。
- **牆鐘對齊深眠喚醒與夜間策略（`v3.0.53`）**：
  - 白天（`07:00–22:59`）深眠定時收推播（`15 / 30 / 60 分`）對齊牆鐘刻度（`:00 / :15 / :30 / :45`）。
  - 夜間（`23:00–06:59`）僅於 `HH:00:02` 零 Wi-Fi 喚醒更新羅馬數字時鐘。
  - `sticky_deep_sleep_clock_boot()` 改為先刷新時鐘再判斷是否完整開機同步推播，消除整點漏刷。
- **7 頁白話設定選單重整（`v3.0.53`）**：
  - 頂層重整為：**網路與帳號**、**畫面與外觀**、**睡眠與省電**、**聲音與勿擾**、**鍵盤與輸入**、**環境與感測器**、**電池與系統**。
  - 整合「定時聯網方式」與「電池定時喚醒」為單一 **深眠定時收推播**（`關閉(最省電)` / `每 15 分(白天)` / `每 30 分(白天)` / `每 60 分(白天)`）；選擇 `僅淺睡(不斷線)` 時自動提示 `僅深眠時生效`。
  - 移除設定首頁重複的 `清除歷史紀錄`，並將蜂鳴器／勿擾移入 `聲音與勿擾`。
- **低功耗待機修復與推播隔離（`v3.0.51–v3.0.52`）**：
  - 電池待機刷新期間暫升 PM tier 至 `1`（`ESP_PM_NO_LIGHT_SLEEP`），搭配 `refresh_ms < 15` 局部刷新異常防護（`board_reterminal_sticky_eink.cpp`），避免時鐘凍結。
  - 徹底隔離推播與聊天訊息槽（`is_push`），統一 Markdown 渲染（支援 `H1–H3`、`**粗體**`、`*斜體*`、`***粗斜體***`、巢狀項目／編號清單、`> 引言`、`---`、`` `等寬` ``、`~~刪除線~~`、`[連結](url)`），加入 `fit_line()` 避頭尾禁則、剩餘 `strncpy()` 全數升級 `strlcpy()`（不安全 C API `0/0/0/0/0`）、`sticky_cjk.otf` 缺檔 `FATAL_ERROR` 斷言，以及 `noise_control.cpp` `desc[1536]` 移至 heap（堆疊峰值 `-1,536 B`）。
- **實機驗證**：`MuseGadget-Disp-3D8250`（`3.0.53+nogit`、`hatch: Connected`、`link: Online`、LittleFS `mounted=true`、FreeType CFF 正常啟用）。

## 實機畫面預覽（`eink.snap`，480×800 / 800×480）

### 實機照片

<p align="center">
  <img src="assets/Muse_Sticky_Real_Device_Showcase.jpg" alt="Muse Sticky 實機展示" width="320">
</p>

### 電子紙原生截圖（`v3.0.53`，FreeType `NotoSansTC` 向量字型）

| 首頁（`v3.0.53`） | 2027 新年快樂推圖 | 工具箱（12 項功能） | 7 頁白話設定（`v3.0.53`） |
| :---: | :---: | :---: | :---: |
| ![Home v3.0.53](assets/screens/sticky_home_v3053.png) | ![2027 新年快樂](assets/screens/sticky_2027_newyear.png) | ![Toolbox v3.0.53](assets/screens/sticky_toolbox_v3053.png) | ![Settings v3.0.53](assets/screens/sticky_settings_v3053.png) |

| Markdown 推播與歷史 | 直向注音鍵盤 | 益智遊戲中心（6 款遊戲） | 測驗（`今日小挑戰`） |
| :---: | :---: | :---: | :---: |
| ![Markdown History](assets/screens/sticky_markdown_history.png) | ![Zhuyin IME Portrait](assets/screens/sticky_chat_ime_portrait_v3053.png) | ![Games Center](assets/screens/sticky_games_v3053.png) | ![Quiz](assets/screens/sticky_quiz_v3053.png) |

| 便利貼（4 卡總覽） | 股市清單（`1/2`） | 股市分頁（`2/2` 與新增） | 家電控制（2×2） |
| :---: | :---: | :---: | :---: |
| ![Sticky Notes](assets/screens/sticky_notes_v3053.png) | ![Stocks p1](assets/screens/sticky_stocks.png) | ![Stocks p2](assets/screens/sticky_stocks_p2.png) | ![Home Assistant](assets/screens/sticky_home_assistant.png) |

<p align="center">
  <img src="assets/screens/sticky_calendar_landscape.png" alt="橫向農曆行事曆" width="640"><br>
  <sub>橫向農曆行事曆（800×480，含節氣、假日與 SHT40 室內溫濕度）</sub>
</p>

> *註：上方 13 張皆為 reTerminal Sticky 實機原生 `eink.snap` 截圖（`sticky_settings_v3053.png` 已遮蔽家中 Wi-Fi SSID 與區網 IP）。舊版設計示意圖僅留存於 `assets/` 以維持 CodeCraft Hub（`codecraft-app.json`）相容性。*

## 版本演進摘要（`v2.9.61` → `v3.0.53`）

| 版本 | 重點變更 |
| --- | --- |
| **v3.0.53** *(最新)* | 深眠牆鐘對齊喚醒、夜間零 Wi-Fi 整點羅馬時鐘、7 頁白話設定重整。 |
| **v3.0.51 – v3.0.52** | Battery-Eco 待機刷新暫持 `NO_LIGHT_SLEEP` 與快刷防護、推播與聊天訊息槽隔離、Markdown 巢狀清單統一渲染、避頭尾禁則、`strlcpy` 強化（`0/0/0/0/0`）、`desc[1536]` 移至 heap。 |
| **v3.0.46 – v3.0.50** | `display.text` 立即寫入 SD 歸檔、統一 RAM/SD 歷史索引、`sd_worker` Dekker `seq_cst` 屏障、`TCH7` 提交成功才清 dirty flag、待機 SHT40 5 分鐘取樣與整點天氣更新。 |
| **v3.0.32 – v3.0.45** | 恢復 FreeType CFF（`FREEINK_FONT_ENABLE_CFF=1`）、`owner_data.c` LittleFS 防護、裝置端 Markdown 子集渲染、UX-2 `.g4` 推圖顯示、雙槽 `TCH7` codec、`muse_nvs_store` 敏感鍵保護。 |
| **v3.0.21 – v3.0.24** | LittleFS 獨立掛載 `"apps"`（`0x1000000`）保護唯讀 `"storage"`（`0x1800000`）、股市／測驗多頁導覽與橫向 2×2 選項、FreeType `sticky_cjk.otf` 向量引擎、PDM 麥克風仲裁。 |
| **v2.9.94 – v2.9.103** | 單板瘦身（-40.3%）、`0x15000` `ota_data` 偏移鎖定、注音 IME `B233`、YIN 吉他調音器、同心弧 Wi-Fi 圖示、BT 省電。 |
| **v2.9.61** *(基準)* | 初始公開 79-Patch 基準版本。 |

## 燒錄方式（`460800` / `921600` baud）

請至 [Releases (`v3.0.53`)](https://github.com/taurus-agent-hw/-reterminal-sticky-muse/releases/tag/v3.0.53) 下載 `muse-gadget-v3.0.53-bin.zip`。

### 推薦：安全雙檔 USB 升級（保留 NVS / Wi-Fi / HA / 配對 / `ota_1` / `chat_hist` / `apps` / `storage`）
```bash
python -m esptool --chip esp32s3 -p <COM_PORT> -b 460800 --before default-reset --after hard-reset \
  write-flash --flash-mode dio --flash-freq 80m --flash-size keep \
  0x15000 ota_data_initial.bin \
  0x20000 muse-gadget.bin
```

### 僅更新主程式（同分區表且已位於 `ota_0`）
```bash
python -m esptool --chip esp32s3 -p <COM_PORT> -b 921600 --before default-reset --after hard-reset \
  write-flash --flash-mode dio --flash-freq 80m --flash-size keep \
  0x20000 muse-gadget.bin
```

### 完整分區燒錄（空白板或首次燒錄，`ota_data_initial.bin` 必須在 `0x15000`）
```bash
python -m esptool --chip esp32s3 -p <COM_PORT> -b 460800 --before default-reset --after hard-reset \
  write-flash --flash-mode dio --flash-freq 80m --flash-size keep \
  0x0 bootloader.bin 0x8000 partition-table.bin 0x15000 ota_data_initial.bin 0x17000 phy_init_data.bin 0x20000 muse-gadget.bin
```

## 從原始碼建置（ESP-IDF v6.0.3）

```bash
cd esp32
IDF_TARGET=esp32s3 idf.py -DPROJECT_VER=3.0.53 \
  -DSDKCONFIG_DEFAULTS="sdkconfig.defaults;sdkconfig.sticky;devices/sdkconfig.reterminal-sticky" reconfigure
patch -p1 -N -d managed_components/freeink-sdk < patches/freeink_sdk_freetype.patch
IDF_TARGET=esp32s3 idf.py -DPROJECT_VER=3.0.53 \
  -DSDKCONFIG_DEFAULTS="sdkconfig.defaults;sdkconfig.sticky;devices/sdkconfig.reterminal-sticky" build
```

- 透過序列埠輸入 `>sdk_token=mgst_...` 設定 SDK Token（請至 [gadgets.muse.ai](https://gadgets.muse.ai/settings/sdk-tokens) 取得）。
- 預編譯版本採共用開發簽章金鑰（`dev_signing_key.pem`，未燒錄 eFuse）；正式 HTTPS OTA 請設 `CONFIG_HOMEHUB_DEV_BUILD=n` 並以私有金鑰重編。

## v3.0.53 SHA-256 校驗碼（[SHA256SUMS_v3.0.53.txt](SHA256SUMS_v3.0.53.txt)）

| 檔案 | 位移 | 大小 (B) | SHA-256 |
| --- | --- | ---: | --- |
| `muse-gadget-v3.0.53-bin.zip` | — | 4,740,417 | `00828ad9788ff43bd8652e014bbce28950eb819664a50e87cb6205218512fec0` |
| `Muse_Sticky_v3.0.53_Core_Source_Lite.zip` | — | 3,782,535 | `cef5973e6fe45fb242d02520126b579f17c80dc471951cce4c2c4a2a1dbd6c58` |
| `bootloader.bin` | `0x0` | 20,208 | `3194da02860724149042ebe91d609d9cc652fb3299246bec3a28924c41d18e16` |
| `partition-table.bin` | `0x8000` | 3,072 | `7d25daed99ba5facf3fa4d8e863d4a2e7c29ffa6bf934ad2dd78c67ce6f4c779` |
| `ota_data_initial.bin` | `0x15000` | 8,192 | `7d2c7ac4888bfd75cd5f56e8d61f69595121183afc81556c876732fd3782c62f` |
| `phy_init_data.bin` | `0x17000` | 144 | `6ab5d4967e217525a869b23b4a6cb737bed91ca56d793d58474d168464eec1dd` |
| `muse-gadget.bin` | `0x20000` | 6,230,016 | `2572abfb6f0d32abcacd2c7cb52f3db4ded0bc44b618a4123c54932ff9d58591` |

## 儲存庫結構

- `esp32/` — 現行 ESP-IDF `v6.0.3` 韌體原始碼（`version.txt = 3.0.53`、`CHANGELOG.md`、`devices/guides/reterminal-sticky.md`）。
- `assets/screens/` — 實機 `eink.snap` 原生截圖（首頁、Markdown、股市、家電、橫向行事曆）。
- `archive/v2.9.x/` — 已封存之舊版 `v2.9.x` FlashKit、補丁與發布說明。
- `archive/v3.0.2x/` — 已封存之 `v3.0.20–v3.0.25` 發布說明與稽核報告。

## 獨立注音輸入法模組（Sticky Zhuyin IME）

- [`taurus-agent-hw/sticky-zhuyin-ime`](https://github.com/taurus-agent-hw/sticky-zhuyin-ime) — 與 `Muse_Sticky` 同步之注音輸入引擎。

## 授權條款

- **儲存庫根目錄**：**GNU AGPL-3.0**（`LICENSE`）。
- **上游 `esp32/` Muse Gadget SDK**：**Apache-2.0**。
- **內嵌 `sticky_cjk.otf`**：衍生自 `Noto Sans TC`（**SIL OFL 1.1**）。
- **獨立 `sticky-zhuyin-ime`**：**MIT**。

---

## 贊助與支持

[![Buy Me A Coffee](https://img.shields.io/badge/Buy%20Me%20A%20Coffee-Support%20taurus.lhw-FFDD00?style=for-the-badge&logo=buy-me-a-coffee&logoColor=black)](https://buymeacoffee.com/taurus.lhw)

## 開發故事與實測隨筆 / Story & Dev Log

- 繁體中文（方格子 vocus）：[把像素風 Muse 養進桌面電子紙：從一句玩笑話到破百次迭代的 Vibe Coding](https://vocus.cc/article/6b24009ffd897800010f229c)
- Bilingual EN/ZH（Substack）：[Bringing Pixel Muse to My Desk: Over 100 Vibe Coding Iterations Later](https://taurusliang.substack.com/p/bringing-pixel-muse-to-my-desk-over)
