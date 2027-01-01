# Muse Sticky v3.0.21 Release Notes (reTerminal Sticky)

- **Version**: `3.0.21` (ESP-IDF v6.0.3, ESP32-S3, 32 MB Flash DIO 80 MHz, 8 MB Octal PSRAM)
- **Target Board**: Seeed Studio reTerminal Sticky (`480x800` Portrait / `800x480` Landscape SSD1677 e-paper)

---

## 與舊版本核心差異比較（v2.9.103 / v3.0.1 / v3.0.19 / v3.0.20r4 → v3.0.21）

| 比較項目 | v2.9.103 / v3.0.1 (舊版) | v3.0.19 – v3.0.20r4 (過渡與基礎升級) | **v3.0.21 (本版完整修復與優化)** |
| --- | --- | --- | --- |
| **版號與編譯基準** | `2.9.103` / `3.0.1`，早期點陣與單次測試基準 | `3.0.19` / `3.0.20+nogit` | 正式版 **`3.0.21`**（`version.txt` 同步，可直推 GitHub Tag `v3.0.21`） |
| **中英文字型引擎** | `16x16` / `22px` 固定點陣放大，有明顯鋸齒與跳動 | `r4` 導入 FreeType `FtFont` + 內嵌 `sticky_cjk.otf`（`NotoSansTC`）+ Bayer 4×4 抖動 | 全面統一股票／測驗／設定／便利貼呼叫共用 `fit_utf8_sized()` 與 `count_wrapped_sized()`，消除裁切與字距衝突 |
| **股票頁面超頁與操作** | 固定顯示、曾有 `00631L`/`TWSE` 卡死及狀態文字碰撞；滿 4 檔後無本機新增鈕 | 切換 Yahoo 5m 主抓＋6h TLS 退避、加入 `◀ 1/N ▶` 子分頁顯示但 **`◀` 觸控分界錯位反跳** | 修復 `compute_subpage_nav()` 點擊準確切換 + **左右滑動翻子頁**；頂部新增常駐 **`+` 按鈕**（滿 4/8/12/16 檔仍可新增至 20 檔）；狀態列／公司名不撞框；支援預抓同分頁股價及顯示備註 `note` |
| **測驗頁面超頁與排版** | `quiz.op` v1/v2 初版，曾有題庫清單無翻頁、長題幹截斷與小字問題 | 放大基本字型；清單仍無翻頁（直向 5 筆／橫向 3 筆直接截斷） | 題庫擴充 `24` 份排序、新增 `< 上頁 / 下頁 >` 與滑動翻頁、**長按刪除確認**、返回清單頁；題幹自動降字至 `20/18 px` 不截斷 120 字；橫向改 **2×2 大按鈕**（防 `31 px` 過扁）與雙行自動折行；結算支援 `20` 顆雙排星星 |
| **吉他調音（麥克風與音準）** | PDM 麥克風未與語音互斥（實測 `~7.7 kHz` 錯頻）且臨界區紀錄觸發當機風險 | `r4` 導入 `muse_voice_set_mic_paused()` 實現 `15999.9 Hz` 獨佔與自適應 AGC | 完整納入 `r4` PDM 仲裁、臨界區崩潰修復、`50`-hop 校準與 `1200 ms` 安全停止 |
| **便利貼畫布與持久化** | 僅存 `256` 段於 RAM（重啟遺失） | `r4` 擴充至 `2048` 段 `"NIN2"` 格式持久化、Undo、橡皮、3 筆刷、3 底紋 | 保留 `"NIN2"` 手繪能力，純文字頁再補 `26→20→16 px` **長文自動降字級防截斷** |
| **設定 / 相簿 / 行事曆** | 長設定頁無捲動位置指示；切方向偶發 `480×480` 裁切；相簿僅點擊翻頁 | `r3` 修復 `apply_orientation()` 裁切與 `>eink.touch` 同步 | 設定頁新增**右側比例捲動軸**；推圖相簿新增**左右滑動翻頁**；行事曆備忘顯示 `(n/20)` 容量與滿額 cover 警告 |
| **深眠與安全原子性** | `102 KB` 對話清紀錄堆疊風險、`HA UAF`、`SZHY` magic 誤寫、USB 深眠接腳未隔離 | `r2–r3` 完成 GPIO41/48 隔離、`TCH6` CRC32、`.tmp/.bak` + `fsync` 原子寫入 | 承襲全部 P0/P1 安全修復，不安全舊 C API（`strcpy`/`strcat`/`sprintf`/`gets`/`atoi`）掃描為 0 |

---

## v3.0.21 分區映像與校驗資訊（`build-v3021`，ESP-IDF v6.0.3）

> 特別注意：`ota_data_initial.bin` 必須燒錄於 **`0x15000`**；若從 `v2.9.x`／`v3.0.1` 等舊版升級，請一併燒錄完整 5 個分區映像（會保留 `0x9000` NVS 個人設定、Wi-Fi、配對金鑰與 HA 槽位）。

| 燒錄位移 | 檔名 | 大小 (B) | SHA-256 |
| --- | --- | ---: | --- |
| `0x0` | `bootloader.bin` | 20,208 | `92a314b5f25e678f002db9eae986e88d69bdce397553ee065a385a7f36f13e61` |
| `0x8000` | `partition-table.bin` | 3,072 | `7d25daed99ba5facf3fa4d8e863d4a2e7c29ffa6bf934ad2dd78c67ce6f4c779` |
| `0x15000` | `ota_data_initial.bin` | 8,192 | `7d2c7ac4888bfd75cd5f56e8d61f69595121183afc81556c876732fd3782c62f` |
| `0x17000` | `phy_init_data.bin` | 144 | `6ab5d4967e217525a869b23b4a6cb737bed91ca56d793d58474d168464eec1dd` |
| `0x20000` | `muse-gadget.bin` | 6,164,480 | `c6517e5db6afcb1708ba97239aa032a0d2d6e3d9966a667056509f96fc2069a4` |

---

## 實機與主機端測試驗證摘要

- **第二台實機無痛升級測試（原版 `2.9.103` → 升至 `3.0.21`）**：
  - 保留原機 NVS 後冷開機正常，回報 `@version 3.0.21`、`wifi_up`、`tunnel_up` 及全部 8 個 HA 實體；於無 `/sdcard/fonts` 的環境下成功自動使用內嵌 `sticky_cjk.otf` 清晰顯示繁中與注音候選字。
  - **50 點自動化實機 UI／IME 回歸測試**：`passed=49, failed=1, fatal=0, errs=7`（唯一 `#43` 為 `>eink.info` 序列埠時序回傳 `settings=None`，實際截圖 `43_ime_zhuyin_tai2_portrait.png` 畫面顯示完全正常；`0` 次當機／WDT）。
- **專項互動測試（`COM3` 實機預驗）**：
  - 股市 3 子分頁 `1/3 ↔ 2/3 ↔ 3/3`（`▶` / `◀` 精準點擊＋滿 4 檔頂部 `+` 鈕＋背景預抓）`6/6 PASS`。
  - 測驗清單多頁切換（橫向 `第 1/2 頁 ↔ 第 2/2 頁`＋手勢滑動＋返回清單＋橫向 2×2 選項）與設定比例捲動軸 `14/14 PASS`。
- **主機端自動化回歸檢查**：
  - `tools/verify_quiz_op_v2.py --tree ...`：**ALL 5/5 QUIZ.OP V2 CHECKS PASSED**。
  - `tools/verify_stocks_op_v2.py --selftest`：**STOCKS_OP_V2_ACCEPTANCE_PASS (5/5)**。

## 上傳 GitHub 前快速檢查清單

1. 已確認原始碼壓縮檔排除 `build-*/`、`sdkconfig`、`managed_components/`、`*.log`、`*.orig`、`__pycache__/`、`*.env`、`.sdk-token`。
2. 保留 `patches/freeink_sdk_freetype.patch`（下載依賴後執行 `git -C managed_components/freeink-sdk apply ../../patches/freeink_sdk_freetype.patch` 即可啟用 FreeType）。
3. 可直接建立 Tag `v3.0.21` 並附上本頁作為 GitHub Release Notes（依 `cmake/version.cmake` 規則，無前綴之 `v3.0.21` Tag 對應 Sticky 版號 `3.0.21`）。
