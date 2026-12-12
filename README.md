# Muse_Sticky — reTerminal Sticky × Muse AI 隨身助理 (v2.9.45)

[![CodeCraft Hub](https://img.shields.io/badge/CodeCraft%20Hub-Muse__Sticky-blue)](https://codecraft.seeed.cc/hub/view-application/14295-muse_sticky)
[![Buy Me A Coffee](https://img.shields.io/badge/Buy%20Me%20A%20Coffee-taurus.lhw-FFDD00?style=flat&logo=buy-me-a-coffee&logoColor=black)](https://buymeacoffee.com/taurus.lhw)

專為 **Seeed Studio reTerminal Sticky**（ESP32-S3 + 3.97 吋 800×480 四灰階電子紙）打造的繁體中文 **Muse AI 隨身助理** 韌體與一鍵燒錄套件，結合 **Muse Gadget SDK** 語音對話與 40 項遠端控制指令、**McBopomofo Viterbi** 離線智慧整句注音輸入法、**GPIO 48 PWM 蜂鳴器**與高對比低殘影的隨身工具箱。

## v2.9.45 重點更新

* **完整 40 項 Sticky 專屬指令（P0 + P1 + P2）**
  * **推播與顯示**：`display.text`（UTF-8 CJK `<= 2 KB`、自動分頁、勿擾時段、`id` 去重）、`display.card`（天氣／行事曆／提醒／倒數）、`display.refresh`、`display.show_file`、`display.slideshow`、`display.clear`。
  * **統一歷史與雙儲存備援**：`history.list/read/mark_read/delete/clear/export`、`storage.info`、`files.list/write/read/delete/mkdir`（鎖定 `/sdcard/muse` 與 `/storage` 沙盒並支援 SHA-256 校驗）、`backup.export/import`。
  * **裝置、設定與感測**：`device.status`（含 `fw`、`commit`、`ip`、`last_push_id`、`unread`、`dnd`）、`device.find`、`device.time`、`device.reboot`（需 `confirm: true`）、`device.sleep`、`device.log`、`device.selftest`、`settings.get/set`、`dict.export/import/list/clear`、`quick_reply.get/set`、`keyboard.config`、`sensors.history/config`、`net.status`。
* **GPIO 48 LEDC PWM 蜂鳴器修復**：每次播放自動執行 `sticky_buzzer_rebind_pin()` 重綁腳位（解決深睡隔離後無聲問題），並透過 `esp_timer` 支援多段節奏與音量控制（`audio.beep`、`device.find` 與 `urgent` 推播）。
* **喚醒直達未讀 & 記憶體最佳化**：`unread > 0` 喚醒直達未讀閱讀器；DIRAM 已用降至 `171,355 B`（剩餘 `170,405 B`），`link.register` 精簡至 `7,981 B`（低於 `8,192 B` 上限），安全掃描 `env_files=0`、`secret_hits=0`。

## 核心功能

* **Muse AI 語音與文字雙模對話**
  * 長按右側 AI 鍵進行最高 60 秒 PDM 語音提問（支援靜音 3 秒自動送出）。
  * 內建 22px 思源黑體繁中字型與 Unifont 後備渲染，支援長文分頁閱讀與 `/storage` LittleFS + SD 卡對話雙備援。
* **離線智慧繁中注音／英文鍵盤（StickyKeyboard）**
  * 整合 McBopomofo 52,000 詞庫與 18,000 筆前字 Bigram 消歧，支援整句 Viterbi 解碼、無聲調模糊輸入與 2–4 字聲母簡拼。
  * 動態 PSRAM 載入／釋放機制，並於 NVS 自動學習常用中文詞與英文／股票代號。
* **隨身工具箱與標準 2-OS 雙系統（`ota_0` Muse 8 MB + `ota_1` CrossPlay 7 MB）**
  * 天氣（IP 自動定位／SHT40 室內溫濕度）、台美股市、行事曆、便利貼、番茄鐘，以及原生繁中四子棋／五子棋（AI／雙人／ESP-NOW）與 CrossPlay 雙系統一鍵切換。

## 介面預覽

| 對話與閱讀介面 | 系統狀態與設定 | 直向／橫向輸入法 | 益智遊戲與雙系統 |
| :---: | :---: | :---: | :---: |
| ![UI Preview](assets/Taurus_Muse_v21_Upgraded_UI_Preview.png) | ![System Screens](assets/Taurus_Muse_System_Screens_Sim.png) | ![Keyboard Sim](assets/Taurus_Muse_UI_Sim_Portrait_Landscape.png) | ![Games DualBoot](assets/Taurus_Muse_v22_Games_DualBoot_Preview.png) |

## 快速開始

### 方式一：透過 CodeCraft Hub 線上燒錄（推薦）
前往 [CodeCraft Hub — Muse_Sticky](https://codecraft.seeed.cc/hub/view-application/14295-muse_sticky)，連接 reTerminal Sticky 並輸入您的 Muse SDK Token（`mgst_...`）即可一鍵線上燒錄 `muse-gadget.bin`。

### 方式二：Windows 本機燒錄套件（GitHub Releases）
請至 [Releases (`v2.9.45`)](https://github.com/taurus-agent-hw/-reterminal-sticky-muse/releases/tag/v2.9.45) 下載 `Muse_Sticky_v2.9.45_AllInOne_Windows_FlashKit.zip`：
1. 複製 `muse.env.example` 為 `muse.env` 並填入您的 Wi-Fi 與 Muse SDK 設定。
2. 執行一鍵燒錄腳本（或 `python flash_sticky_tui.py`）完成燒錄。

## 贊助與支持

如果這個專案對您有幫助，歡迎請我喝杯咖啡支持持續開發！

[![Buy Me A Coffee](https://img.shields.io/badge/Buy%20Me%20A%20Coffee-Support%20taurus.lhw-FFDD00?style=for-the-badge&logo=buy-me-a-coffee&logoColor=black)](https://buymeacoffee.com/taurus.lhw)
