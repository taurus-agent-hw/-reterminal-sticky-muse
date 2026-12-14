# Muse_Sticky — reTerminal Sticky × Muse AI 隨身助理 (v2.9.54)

[![CodeCraft Hub](https://img.shields.io/badge/CodeCraft%20Hub-Muse__Sticky-blue)](https://codecraft.seeed.cc/hub/view-application/14295-muse_sticky)
[![Buy Me A Coffee](https://img.shields.io/badge/Buy%20Me%20A%20Coffee-taurus.lhw-FFDD00?style=flat&logo=buy-me-a-coffee&logoColor=black)](https://buymeacoffee.com/taurus.lhw)

專為 **Seeed Studio reTerminal Sticky**（ESP32-S3 + 3.97 吋 800×480 四灰階電子紙）打造的繁體中文 **Muse AI 隨身助理** 韌體與雙系統燒錄套件，整合 **Muse Gadget SDK** 語音／文字雙向通道、**McBopomofo Viterbi** 離線整句注音輸入法、**GPIO 48 PWM 蜂鳴器**與高對比低殘影的隨身工具箱。

## v2.9.54 更新重點（含 v2.9.46–v2.9.54 累積修訂）

* **雙向通道修復與 `link.register` 精簡（A27 + A28）**
  * 精簡指令說明與參數描述，在保留完整控制能力下將 `link.register` 壓縮至 **`6,545 B`**（遠低於 `8,192 B` 上限），徹底消除組包失敗造成的 `Muse → 裝置` 單向離線問題。
  * 移除 `muse_ui_image_size()` 對 `s_ready` 的開機競態相依；新增 `SESSION_REGISTER_BUILD_FAILED` 60 秒退避與 `WARN` 級關鍵連線／`Proxy-Status` 診斷日誌。
* **資安隔離與緊湊回傳（v2.9.54）**
  * 關閉 `CONFIG_HOMEHUB_NET_FORWARD`（移除 `net.forward` 埠轉發通道）；`device.discover` 預設關閉（`disabled_by_policy`），需顯式透過 `settings.set {"lan_discover":true}` 才允許區網掃描。
  * `sensors.history` / `history.list` / `dict.list` / `files.list` 預設回傳緊湊 CSV（並保留 `format="json"` 向下相容），大幅降低 LLM Token 消耗。
* **介面、詞庫與雙機同步（B24 + B25 + v2.9.54）**
  * **詞庫安全遷移與共池**：首次開機自動將 Raw Flash（`0x1820000` / `0x1D00000`）注音與 Viterbi 詞庫遷移至 LittleFS `/storage`，Chat 與 Toolbox 單例共用 `1.34 MB` PSRAM 詞庫與 `taurus_ime` NVS 學習紀錄。
  * **注音與手寫強化**：支援大千一聲空白鍵留於組字列整句解碼、`MruEntry` `key[32]/word[48]` 並注入 Viterbi DP 加分、`findBaseId()` 二分搜尋；手寫層標題列新增「自動／中文／英數」切換鈕以支援 1–2 畫漢字辨識。
  * **操作體驗與雙機同步**：`quick_reply.set` 即時重繪、`display.clear` 徹底關閉各子頁面回首頁、`dict.import/clear` 熱重載、`backup.import` 還原詞庫與歷史，並新增 `history.import` 跨裝置去重合併。

## 核心功能

* **Muse AI 語音與文字雙模對話**
  * 長按右側 AI 鍵進行最高 60 秒 PDM 語音提問（支援靜音 3 秒自動送出）。
  * 內建 22px 思源黑體繁中字型與 Unifont 後備渲染，支援長文分頁閱讀與 `/storage` LittleFS + SD 卡對話雙備援。
* **離線智慧繁中注音／英文／手寫輸入（[`sticky-zhuyin-ime`](https://github.com/taurus-agent-hw/sticky-zhuyin-ime)）**
  * 整合 McBopomofo 52,000 詞庫與 18,000 筆前字 Bigram 消歧，支援整句 Viterbi 解碼、無聲調模糊輸入與 2–4 字聲母簡拼。
* **隨身工具箱與標準 2-OS 雙系統（`ota_0` Muse 8 MB + `ota_1` CrossPlay 7 MB）**
  * 天氣（IP 自動定位／SHT40 室內溫濕度）、台美股市、行事曆、便利貼、番茄鐘，以及原生繁中益智遊戲與 CrossPlay R148 雙系統一鍵切換。

## 介面預覽

| 對話與閱讀介面 | 系統狀態與設定 | 直向／橫向輸入法 | 益智遊戲與雙系統 |
| :---: | :---: | :---: | :---: |
| ![UI Preview](assets/Taurus_Muse_v21_Upgraded_UI_Preview.png) | ![System Screens](assets/Taurus_Muse_System_Screens_Sim.png) | ![Keyboard Sim](assets/Taurus_Muse_UI_Sim_Portrait_Landscape.png) | ![Games DualBoot](assets/Taurus_Muse_v22_Games_DualBoot_Preview.png) |

## 快速開始（Windows / Linux 燒錄套件）

請至 [Releases (`v2.9.54`)](https://github.com/taurus-agent-hw/-reterminal-sticky-muse/releases/tag/v2.9.54) 下載對應壓縮包：

### 方式一：一鍵預編譯燒錄（FlashKit，推薦）
* **同代 `v2.9.42+` 快速升級**：僅需下載 `Muse_Sticky_v2.9.54_AllInOne_Windows_FlashKit_PartA.zip`。
* **新機或完整雙系統重刷（含 CrossPlay R148）**：請同時下載 `Muse_Sticky_v2.9.54_AllInOne_Windows_FlashKit_PartA.zip` 與 `Muse_Sticky_v2.9.47_AllInOne_Windows_FlashKit_PartB_CrossPlay.zip` 並合併解壓至同一資料夾。
1. 複製 `muse.env.example` 為 `muse.env` 並填入您的 Wi-Fi 與 Muse SDK Token（`mgst_...`）。
2. 執行 `OneClick_Flash_Sticky_v2.9.54.bat`（或 `python flash_sticky_tui.py`）依選單完成燒錄。

### 方式二：本機編譯套件（BuildKit）
若需自行以 `ESP-IDF v6.0.3`（或 Docker `espressif/idf:v6.0.3`）編譯，請下載 `Muse_Sticky_v2.9.54_Windows_OneClick_BuildKit_Part1~3.zip` 合併解壓後執行 `Build_and_Flash_reTerminal_Sticky.bat`。

### 核心檔案 SHA-256（`v2.9.54`）
* `muse-gadget.bin`（`3,674,112 bytes`）：`cbcaa8982dca1c47b801d6ac4eec98193f03d804569d1e4905c9d7c82752e914`
* `bootloader.bin`（`20,208 bytes`）：`18cf8ac6101b7ea17a99b016962e4de657855fcf922c84114daa49706e1f62fe`
* `partition-table.bin`（`3,072 bytes`）：`7d25daed99ba5facf3fa4d8e863d4a2e7c29ffa6bf934ad2dd78c67ce6f4c779`
* `ota_data_initial.bin`（`8,192 bytes`）：`7d2c7ac4888bfd75cd5f56e8d61f69595121183afc81556c876732fd3782c62f`

## 贊助與支持

如果這個專案對您有幫助，歡迎請我喝杯咖啡支持持續開發！

[![Buy Me A Coffee](https://img.shields.io/badge/Buy%20Me%20A%20Coffee-Support%20taurus.lhw-FFDD00?style=for-the-badge&logo=buy-me-a-coffee&logoColor=black)](https://buymeacoffee.com/taurus.lhw)
