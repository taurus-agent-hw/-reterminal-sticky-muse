# Muse_Sticky — reTerminal Sticky × Muse AI 隨身助理 (v2.9.35)

[![CodeCraft Hub](https://img.shields.io/badge/CodeCraft%20Hub-Muse__Sticky-blue)](https://codecraft.seeed.cc/hub/view-application/14295-muse_sticky)
[![Buy Me A Coffee](https://img.shields.io/badge/Buy%20Me%20A%20Coffee-taurus.lhw-FFDD00?style=flat&logo=buy-me-a-coffee&logoColor=black)](https://buymeacoffee.com/taurus.lhw)

專為 **Seeed Studio reTerminal Sticky**（ESP32-S3 + 3.97 吋 800×480 四灰階電子紙）打造的繁體中文 **Muse AI 隨身助理** 韌體與一鍵燒錄套件，結合 **Muse Gadget SDK** 語音對話、**McBopomofo Viterbi** 離線智慧整句注音輸入法，以及高對比低殘影的隨身工具箱。

## 核心功能

* **Muse AI 語音與文字雙模對話**
  * 長按右側 AI 鍵進行最高 60 秒 PDM 語音提問（支援靜音 3 秒自動送出）。
  * 內建 22px 思源黑體繁中字型與 Unifont 後備渲染，支援長文分頁閱讀與 SD 卡對話自動歸檔（`/sdcard/sticky/chats/YYYY-MM.md`）。
  * 待機與回覆後提供情境式快捷指令（如：今日行程、重要未讀、台美股況、幫我記）。
* **離線智慧繁中注音／英文鍵盤（StickyKeyboard）**
  * 整合 McBopomofo 52,000 詞庫與 18,000 筆前字 Bigram 消歧，支援整句 Viterbi 解碼、無聲調模糊輸入與 2–4 字聲母簡拼。
  * 動態 PSRAM 載入／釋放機制，並於 NVS 自動學習常用中文詞與英文／股票代號。
* **隨身工具箱（v2.9.35 全面局部刷新優化）**
  * **天氣**：Taurus 時鐘首頁風格、Wi-Fi/IP 自動定位、自訂城市、每 2 小時與未來 3 日預報、SHT40 室內溫濕度。
  * **股市**：台美股即時看盤、TWSE/TPEx 中文股名查詢與走勢圖。
  * **行事曆**：月曆備忘錄（NVS 持久化）。
  * **便利貼**：支援手繪塗鴉與純文字模式切換。
  * **番茄鐘**：進度環與專注任務名稱設定。
  * **益智遊戲與雙系統入口**：內建原生繁中四子棋／五子棋（支援 AI、雙人同機、ESP-NOW 鄰近連線），並支援切換至 `ota_2` CrossPlay 雙系統。

## 介面預覽

| 對話與閱讀介面 | 系統狀態與設定 | 直向／橫向輸入法 | 益智遊戲與雙系統 |
| :---: | :---: | :---: | :---: |
| ![UI Preview](assets/Taurus_Muse_v21_Upgraded_UI_Preview.png) | ![System Screens](assets/Taurus_Muse_System_Screens_Sim.png) | ![Keyboard Sim](assets/Taurus_Muse_UI_Sim_Portrait_Landscape.png) | ![Games DualBoot](assets/Taurus_Muse_v22_Games_DualBoot_Preview.png) |

## 快速開始

### 方式一：透過 CodeCraft Hub 線上燒錄（推薦）
前往 [CodeCraft Hub — Muse_Sticky](https://codecraft.seeed.cc/hub/view-application/14295-muse_sticky)，連接 reTerminal Sticky 並輸入您的 Muse SDK Token（`mgst_...`）即可一鍵線上燒錄 `muse-gadget.bin`。

### 方式二：Windows 本機燒錄套件
請參考 `Muse_Sticky_v2.9.35_AllInOne_Windows_FlashKit/README_ZH_TW.txt`：
1. 複製 `muse.env.example` 為 `muse.env` 並填入您的 Wi-Fi 與 Muse SDK 設定。
2. 執行 `OneClick_Flash_Sticky_v2.9.35.bat`（或 `python flash_sticky_tui.py`）完成燒錄。

## 贊助與支持

如果這個專案對您有幫助，歡迎請我喝杯咖啡支持持續開發！

[![Buy Me A Coffee](https://img.shields.io/badge/Buy%20Me%20A%20Coffee-Support%20taurus.lhw-FFDD00?style=for-the-badge&logo=buy-me-a-coffee&logoColor=black)](https://buymeacoffee.com/taurus.lhw)

> 贊助連結：https://buymeacoffee.com/taurus.lhw
