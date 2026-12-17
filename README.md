# Muse_Sticky — reTerminal Sticky × Muse AI 隨身助理 (v2.9.61)

[![CodeCraft Hub](https://img.shields.io/badge/CodeCraft%20Hub-Muse__Sticky-blue)](https://codecraft.seeed.cc/hub/view-application/14295-muse_sticky)
[![Buy Me A Coffee](https://img.shields.io/badge/Buy%20Me%20A%20Coffee-taurus.lhw-FFDD00?style=flat&logo=buy-me-a-coffee&logoColor=black)](https://buymeacoffee.com/taurus.lhw)
[![Release](https://img.shields.io/badge/Release-v2.9.61-green)](https://github.com/taurus-agent-hw/-reterminal-sticky-muse/releases/tag/v2.9.61)

專為 **Seeed Studio reTerminal Sticky**（ESP32-S3 + 3.97 吋 800×480 四灰階電子紙）打造的繁體中文 **Muse AI 隨身助理** 韌體與一鍵燒錄套件。結合 **Muse Gadget SDK** 語音對話與遠端控制指令、**McBopomofo Viterbi** 離線智慧整句注音輸入法、**GPIO 48 PWM 蜂鳴器**、推圖相簿與低殘影局部刷新工具箱。

---

## v2.9.61 最新更新重點（79-Patch：A30–A69, B27–B65）

* **錄音防誤觸與取消不送出（`A69` + `B65`）**
  * 新增 `muse_voice_cancel_note()`，可在錄音期間直接中止錄音、釋放緩衝區且不送出音訊。
  * 在 `MUSE_MODE_LISTENING` 錄音畫面底部停靠列加入兩個大按鈕：**「取消」**（`ACTION_CANCEL_REC`）與 **「送出」**（`ACTION_SEND_REC`）。
* **`ha.op` 極致壓縮 CSV 省 Token（`A69`）**
  * 將 `ha.op` 清單回傳改為精簡 CSV 格式（`i,k,n,o,p,K`），去除重複 JSON 鍵名，大幅降低每次查詢的 LLM Token 消耗。
  * 補齊 `main/guide.md` 的 `ha.op` 說明與 CSV 欄位提示（`1,711 / 2,048` B 上限內）。
* **涵蓋 v2.9.60 完整修正（`A68` + `B64`）**
  * **電量與深睡天氣修正（`A68`）**：修正 `BATTERY 30 s -1` 快取問題（改為 2 秒重試與 `電量計讀取中` 狀態對齊），並為深睡戶外天氣新增 NVS Flash 後備（`sticky_wx/summary`）。
  * **動態定位精度升級（`B64`）**：保留動態自動定位，升級多層回退（`ipwho.is` → `geojs.io` → OpenStreetMap Nominatim 反向地理編碼至鄉鎮市區級），並對齊橫向日月弧線。
* **累積核心強化（v2.9.54 – v2.9.59）**
  * 關閉 `CONFIG_HOMEHUB_NET_FORWARD`、`device.discover` 預設策略鎖、`quick_reply.set` / `display.clear` / `dict.import` / `history.import` 實測修補。
  * 雙電源 DFS、極簡日期與日間桌曆排版、深睡羅馬數字整點顯示、室內溫濕度與戶外天氣分組顯示。

---

## 核心功能

* **Muse AI 語音與文字雙模對話**
  * 長按右側 AI 鍵（或首頁上滑）進行最高 60 秒 PDM 語音提問，支援底部「取消／送出」大按鈕與靜音自動送出。
  * 內建 22px 思源黑體繁中字型與 Unifont 後備渲染，支援長文分頁閱讀與 `/storage` LittleFS + SD 卡對話雙備援。
* **離線智慧繁中注音／英文鍵盤（StickyKeyboard）**
  * 整合 McBopomofo 52,000 詞庫與 18,000 筆前字 Bigram 消歧，支援整句 Viterbi 解碼、無聲調模糊輸入（`fuzzy_tone`）、2–4 字聲母簡拼與可調候選字數（3–9）。
  * 動態 PSRAM 載入／釋放機制，並於 NVS 自動學習常用中文詞與英文／股票代號（受 `learning` 旗標閘控）。
* **隨身工具箱與標準 2-OS 雙系統（`ota_0` Muse 8 MB + `ota_1` CrossPlay 7 MB）**
  * 天氣（鄉鎮市區級動態定位／SHT40 室內溫濕度）、台美股市、行事曆、便利貼、番茄鐘、推圖相簿、Home Assistant 控制，以及原生繁中四子棋／五子棋（AI／雙人／ESP-NOW）與 CrossPlay 雙系統一鍵切換。

---

## 介面預覽

### 實機展示（Seeed reTerminal Sticky 3.97" 四灰階電子紙）

<p align="center">
  <img src="assets/Muse_Sticky_Real_Device_Showcase.jpg" alt="Muse Sticky v2.9.61 實機展示" width="360">
</p>

### 模擬器功能總覽

| 對話與閱讀介面 | 系統狀態與設定 | 直向／橫向輸入法 | 益智遊戲與雙系統 |
| :---: | :---: | :---: | :---: |
| ![UI Preview](assets/Taurus_Muse_v21_Upgraded_UI_Preview.png) | ![System Screens](assets/Taurus_Muse_System_Screens_Sim.png) | ![Keyboard Sim](assets/Taurus_Muse_UI_Sim_Portrait_Landscape.png) | ![Games DualBoot](assets/Taurus_Muse_v22_Games_DualBoot_Preview.png) |

---

## 快速開始

### 方式一：透過 CodeCraft Hub 線上燒錄（推薦）
前往 [CodeCraft Hub — Muse_Sticky](https://codecraft.seeed.cc/hub/view-application/14295-muse_sticky)，連接 reTerminal Sticky 並輸入您的 Muse SDK Token（`mgst_...`）即可一鍵線上燒錄。

### 方式二：Windows 本機燒錄套件（GitHub Releases）
請至 [Releases (`v2.9.61`)](https://github.com/taurus-agent-hw/-reterminal-sticky-muse/releases/tag/v2.9.61) 下載：
* **分段燒錄包**：`muse-gadget-v2.9.61-79patch-bin.zip`（含 `bootloader.bin`、`partition-table.bin`、`ota_data_initial.bin`、`muse-gadget.bin` 與預設 `921600` baud 批次檔 `flash_reterminal_sticky.bat`）
* **單檔全區燒錄包（`0x0`）**：`Muse_Sticky_v2.9.61_79patch_FullMerged_Bin.zip`

```bat
flash_reterminal_sticky.bat COM5 921600
```
（選用更高速率可改為 `1500000` 或 `2000000`；本韌體未硬編碼 `CONFIG_GADGET_SDK_TOKEN`，燒錄後請透過序列埠主控台或 menuconfig 設定。）

---

## v2.9.61 韌體校驗資訊（SHA-256）

編譯環境：**ESP-IDF v6.0.3**（`xtensa-esp-elf esp-15.2.0_20251204`）｜內嵌版號：`2.9.61+nogit`｜App 分區剩餘：**49%**

* `muse-gadget.bin`（`3,739,648` B @ `0x20000`）：`7a30c22af8b9f0499a52d95d3aac9c40764349d6bb1b60a182b2ab636c5b3e32`
* `Muse_Sticky_v2.9.61_79patch_FullMerged.bin`（`3,870,720` B @ `0x0`）：`243325129c1d8826fe1d59c59e50cd288e4ccf96ed75407c3c8040daa33c8884`
* `bootloader/bootloader.bin`（`20,208` B @ `0x0`）：`d03e951f577fcd02ebbc83d52bc4a3af910b37812afc3a69976de89b6209eb11`
* `partition_table/partition-table.bin`（`3,072` B @ `0x8000`）：`7d25daed99ba5facf3fa4d8e863d4a2e7c29ffa6bf934ad2dd78c67ce6f4c779`
* `ota_data_initial.bin`（`8,192` B @ `0x15000`）：`7d2c7ac4888bfd75cd5f56e8d61f69595121183afc81556c876732fd3782c62f`

---

## 贊助與支持

如果這個專案對您有幫助，歡迎請我喝杯咖啡支持持續開發！

[![Buy Me A Coffee](https://img.shields.io/badge/Buy%20Me%20A%20Coffee-Support%20taurus.lhw-FFDD00?style=for-the-badge&logo=buy-me-a-coffee&logoColor=black)](https://buymeacoffee.com/taurus.lhw)

---

## 開發故事與實測隨筆 / Story & Dev Log
- 繁體中文（方格子 vocus）：[把像素風 Muse 養進桌面電子紙：從一句玩笑話到破百次迭代的 Vibe Coding](https://vocus.cc/article/6b24009ffd897800010f229c)
- Bilingual EN/ZH（Substack）：[Bringing Pixel Muse to My Desk: Over 100 Vibe Coding Iterations Later](https://taurusliang.substack.com/p/bringing-pixel-muse-to-my-desk-over)
- License: GNU AGPL v3.0
