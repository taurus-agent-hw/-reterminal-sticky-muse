# Muse Sticky v3.0.21 完整盤查與評估報告

- **審查時間**：2026-12-27 21:30 (+08:00)
- **雲端來源**：`Muse_Gadget_SDK_reTerminal_Sticky_TaurusIME` (`1jWVZ8VzT0rtrp22Ha6gQM9uPoU7pTc0I`)
- **本機審查目錄**：`/home/liang/docker/muse_audit_v3021/`
- **舊版封存狀態**：
  - 本機 `/home/liang/docker/` 原有 **53 個舊版 `muse_*` 目錄**（含 `muse_audit_v3012`、`muse_v22_flash`～`muse_v29103`）已全數無損封存至 `/home/liang/docker/_archive_muse_old/`（核實無任何運行中 Docker 容器掛載）。
  - 雲端 `3.0.20r4` 及更早版本已位於 `_Old_Archive`；惟雲端根目錄之獨立 `verify_stocks_op_v2.py`（`2026-12-25`）仍為舊版 `v2.9.103` 合約，落後於 `v3.0.21` 包內 `tools/verify_stocks_op_v2.py`。

---

## 一、總體結論

**不可直接推送至公開 GitHub，亦不建議作為最終正式版量產刷寫**；但在既有裝置（非空白 Flash）上以預編譯 `muse-gadget-v3.0.21-bin.zip` 單機試用（點按鈕操作、不依賴滑動手勢與關畫面遠端 `stocks.op refresh`）**可正常開機運作且 FreeType 顯示與基礎穩定度大幅優於 v3.0.12**。

- **檔案校驗**：`SHA256SUMS.txt` 5 檔雜湊 **5/5 通過**；預編譯 5 個 `.bin` 分區映像與 `RELEASE_NOTES_v3.0.21.md` 逐位元吻合；`verify_quiz_op_v2.py` **5/5 PASS**、`verify_stocks_op_v2.py --selftest` **5/5 PASS**；`kAssoc2Sorted` 436 筆排序 100% 正確。
- **問題總數**：**5 項 P0（阻斷公開發布／建置／新機啟動／核心互動）**、**16 項 P1**、**12 項 P2**。

---

## 二、v3.0.12 既有 12 項問題修復核實

| v3.0.12 編號 | 問題摘要 | v3.0.21 狀態 | 備註 |
|---|---|---|---|
| P0-1 | `muse_eink_quiz.cpp` 9 處未宣告先呼叫 | **已修復** | L275-279 已補前置宣告 |
| P0-2 | Quiz `Phase::List` 觸控被吞／`Done` 無法回清單 | **部分修復** | `List` 觸控已修；`quiz.op start` 開啟時 `s_bank_count==0` 仍無法回清單（見 P1-7） |
| P0-3 | Stocks 32KB 洩漏／worker 空轉／`op=refresh` 失效 | **回歸失敗** | 32KB 洩漏與退場已修，但 `op=refresh` 持鎖重入 `ensure_worker()` **必然自死鎖**（見 P0-4） |
| P0-4 | 誤啟用 `CONFIG_MUSE_HATCH_COMPACT_BUFFERS=y` | **已修復** | `devices/sdkconfig.reterminal-sticky:100` 已停用 |
| P1-1 | Tuner 收音中切換弦位／模式／A4 未同步 atomic | **已修復** | 全數同步 `.store()`，惟引入新 PDM/BLE 仲裁問題（見 P1-9, P1-10） |
| P1-2 | Quiz 隨機題序續做重洗與重複加分 | **部分修復** | 題序 `O\|...` 已持久化，但 `FeedbackOk` 退出續做仍可無限刷分（見 P1-5） |
| P1-3 | Quiz 靜態 `.bss` 41.3 KB | **已修復** | `s_items`/`s_banks`/`tmp_items` 已移入 `EXT_RAM_BSS_ATTR` |
| P1-4 | `link.register` 逼近 8,192 B 上限 | **預設安全／特定設定必爆** | 預設 Sticky 6,309 B（安全），但開 `BLE_COMMANDS=y` 達 **10,576 B**（見 P1-16） |
| P1-5 | `write_otadata_direct()` 缺 CRC32／ABORTED 且重複 | **已修復** | 已抽共用 `muse_eink_otadata.h` |
| P2-1 | Quiz 斷行 OOB／漏刪 `.hist`／`start` 漏計時快照／無鎖寫 `s_q_bottom_y` | **3/4 已修復** | 僅剩 `s_q_bottom_y` 仍於鎖外寫入（同在 `ui_task` 無跨核競爭） |
| P2-2 | 獨立包 `sticky-zhuyin-ime` 未同步 Core 修補 | **未修復** | `sticky-zhuyin-ime-v3.5.zip` 全數 7 份 header 落後，且 `sticky_flash_assets.h` 會毀損 LittleFS（見 P1-3） |
| P2-3 | 打包結構／版本字串／寫死路徑過期 | **部分修復** | `verify_quiz_op_v2.py` 路徑與 README 已修；仍留 `fw_ver="v3.0.19"`、`reterminal-sticky.md` 過期與 `esp32/` 結構不符 |

---

## 三、P0 問題清單（5 項，阻斷公開發佈／建置／新機啟動／核心功能）

1. **[P0-1] 乾淨原始碼無法建置：`freeink-sdk` 改為本地不存在路徑且含 UTF-8 BOM**
   - 位置：`components/muse/idf_component.yml:1,9-10`、`dependencies.lock:96-101`
   - 原因：原 v3.0.12 為 `git: https://github.com/Free-Ink/freeink-sdk.git`（commit `2c047df7792cedece1191503793f18f5d8f1c695`），v3.0.21 改寫為 `path: "../../managed_components/freeink-sdk"` 且檔頭帶 UTF-8 BOM (`\xEF\xBB\xBF`)；但 `managed_components/` 被 `.gitignore` 與 zip 排除，任何乾淨環境執行 `idf.py reconfigure` 必敗。
   - 修復：還原 `git:` + `version:` 並移除 UTF-8 BOM 與 `dependencies.lock` 本地路徑（或改為 git submodule / vendor）。

2. **[P0-2] 全新或 `erase-flash` 裝置的 `/storage` LittleFS 永久無法掛載**
   - 位置：`components/muse/eink/taurus/sticky_flash_assets.h:207-236`
   - 原因：`conf.format_if_mount_failed = false`，掛載失敗時僅在偵測到舊版 `SZHY`/`TME2` raw magic 才允許格式化；全新出廠或全擦除後全為 `0xFF` 的 Flash 因 `hasLegacyRaw == false` 永久拒絕格式化，且全專案無其他格式化入口，導致手繪便利貼、推圖相簿、休眠壁紙、無 SD 測驗與備份全數永久失效。
   - 修復：參考 `main/avatar_files.c:42-51`，在 `err == ESP_FAIL` 時檢查前 1–2 sector 是否全 `0xFF` 空白，空白或 `hasLegacyRaw` 才允許格式化。

3. **[P0-3] 實體 GT911 觸控不送 `is_move=true`，v3.0.21 所有新滑動翻頁在實機 100% 死碼並誤觸點擊／長按**
   - 位置：`components/muse/eink/muse_eink_ui.cpp:253-271`、`muse_eink_quiz.cpp:1409-1441`、`muse_eink_stocks.cpp:1860-1891`、`muse_eink_toolbox.cpp:721-745`
   - 原因：實機 `touch_sample()` 僅於手寫模式（`s_in_ink_atomic`）或對話長按（`s_want_hold_atomic`）才發 `is_move=true`；但 Quiz、Stocks、Toolbox 與推圖相簿皆僅於 `if (is_move)` 設 `s_press_moved`/`s_drag_moved` 並據此判定滑動。實機手指滑動全程 0 筆 `is_move`，不只無法翻頁，放手座標還會直接誤觸該處點擊（甚至長按刪除／編輯）。自動化測試因 `>eink.touch` 人工補發 4 筆 `is_move=true`（`muse_eink_ui.cpp:337-346`）而漏測。
   - 修復：在 `!down` 放開分支直接以 `dx = x - s_press_x, dy = y - s_press_y` 判斷滑動（`s_press_moved || abs(dx) >= 60 || abs(dy) >= 60`）。

4. **[P0-4] `stocks.op` `op="refresh"` 非遞迴 mutex 自死鎖，關畫面遠端更新 100% 失效**
   - 位置：`components/muse/eink/muse_eink_stocks.cpp:1203-1214, 2179-2184, 2251-2261`、`muse_eink_util.h:79`
   - 原因：`muse_eink_stocks_patch_json()` 持有非遞迴 `s_mtx` 後直接呼叫 `ensure_worker()`，後者重入 `xSemaphoreTake(s_mtx, 200ms)` 必然逾時 200 ms 失敗，永遠不建 `fetch_worker_task`，卻仍回傳 `{"ok":true,"refresh_queued":true}`。
   - 修復：拆出 `ensure_worker_locked()`（在已持鎖下直接建 task）或於釋放 `s_mtx` 後再呼叫 `ensure_worker()`。

5. **[P0-5] 公開發布文件與測試包外洩個人隱私、硬體序號與內網資訊**
   - 位置：`RELEASE_NOTES_v3.0.21.md:39-42`（含 Core zip 內複本）、`v3.0.21_full_test_screenshots.zip` 內 `v3021_full_test_report.json`（L4, L12-49, L115-803）與 `37_settings_home_tc.png` / `19_weather_portrait.png` / `42_chat_reader_portrait.png`
   - 內容：實機 MAC `1c:29:04:3d:82:50`（及縮寫 `3D8250`）、個人 Wi-Fi SSID `L.H.`、區網 IP `192.168.0.114`、全部 8 組居家 HA 實體（含 Dyson 序號 `fan.dyson_9hr_tw_uja0900a` 與 3 組 Yeelight MAC 後綴）、所在地 `板橋區`、Windows 路徑 `d:\APP\Sticky\3.0.20\...`。
   - 修復：推上 GitHub 前全面脫敏 `RELEASE_NOTES_v3.0.21.md`，且切勿公開上傳未脫敏之 `v3.0.21_full_test_screenshots.zip`（註：預編譯 `muse-gadget.bin` 確認無上述個人資訊）。

---

## 四、P1 問題清單（16 項）

### A. 封裝、文件與獨立包同步（3 項）
1. **[P1-1] 預編譯包 `flash_args` 路徑不符＋`SHA256SUMS.txt` 格式錯誤**：`bin/muse-gadget-v3.0.21-bin/flash_args` 寫 `bootloader/bootloader.bin` 與 `partition_table/partition-table.bin`，與平鋪 zip 不符導致 `esptool @flash_args` 必敗；`bin/.../SHA256SUMS.txt` 檔名尾端多出 `(0x0)` 等文字，實測 `sha256sum -c` 5/5 失敗。
2. **[P1-2] `freeink_sdk_freetype.patch` 套用陷阱、權限與授權缺漏**：patch 全檔 CRLF，且 `git -C managed_components/freeink-sdk apply` 在外層為 git repo 時會誤將 `CMakeLists.txt` 套到專案根目錄；`tools/*.sh` 缺 `+x` 權限；README 宣稱 AGPL-3.0 卻無 `LICENSE` 全文，`components/muse/eink/fonts/README.md` 亦漏列 `sticky_cjk.otf`；zip 拔除 `esp32/` 前綴與 `tools/verify_commit.sh:56` 衝突。
3. **[P1-3] `sticky-zhuyin-ime-v3.5.zip` 全數 7 份 header 嚴重過期且含 LittleFS 毀損風險**：`sticky_flash_assets.h` 仍為舊版 raw 分區直寫（會覆寫毀損 v3.0.21 LittleFS `/storage`）；`taurus_viterbi_ime.h`、`sticky_keyboard.h`、`taurus_phrase_dict.h`、`sticky_text_sanitizer.h`、`sticky_handwriting.h`、`sticky_perf_engine.h` 均缺多項 OOB／UTF-8／64-bit 溢位安全修補。

### B. 股市、測驗與 AI 指引（5 項）
4. **[P1-4] Stocks 背景預抓阻塞當頁重繪與手動刷新 15–40+ 秒**（`muse_eink_stocks.cpp:1078-1183`）：當前子頁 4 檔抓完後未設 `s_dirty` 與更新狀態，便直接串行預抓同分頁剩餘最多 16 檔，期間畫面持續卡在「載入中...／更新中...」且鎖死更新鈕。
5. **[P1-5] Quiz `FeedbackOk`／`FeedbackReveal` 退出續做可重複刷分或偷看答案重答**（`muse_eink_quiz.cpp:782-787, 1662-1682`）：答對當下即 `s_score++`/`s_stars++` 存檔但不遞增 `s_cur` 且不存 `s_phase`，離開續做回到同題可反覆答對刷出 `6/5` 分。
6. **[P1-6] Quiz 長按刪除確認 5 秒逾時未重繪且誤觸翻頁／單頁卡死殘留**（`muse_eink_quiz.cpp:1478-1528, 1688-1691`）：`quiz_tick()` 未監控 `s_del_confirm_until_us`；第 6 秒點擊視覺上仍在的確認／取消鈕，多頁會誤觸翻頁、單頁不重繪致確認條永久殘留。
7. **[P1-7] `quiz.op start` 於 `Phase::List` 不切題目頁，且未重掃 `scan_banks_sd()`**（`muse_eink_quiz.cpp:1448-1464, 1791-1835, 1873-1897`）：已載入同 `id` 並停於 `Phase::List` 時，遠端 `quiz.op start` 會打開清單頁卻開始答題計時；未重掃導致由 RPC 開啟無法點 `<` 回清單、作答後回清單顯示舊狀態、遠端 `clear` 殘留幽靈卡片。
8. **[P1-8] `devices/guides/reterminal-sticky.md:21` 所載 `quiz.op` CSV 格式與實作完全衝突**：指引寫 `QUIZ|id|title` + `Q|stem|A|B|C|D|ans|exp`，但實作強制 `id|title|n` + 7 欄無前綴格式，AI 依 `device.guide` 呼叫 `quiz.op load` 100% 失敗。

### C. 音訊、蜂鳴器與深眠（4 項）
9. **[P1-9] `muse_audio_mic_gain_override()` 混用 BLE 增益與 Tuner 獨佔暫停**（`muse_audio.c:348-352, 454-461`、`main/mg_glue.c:89-101`）：BLE 主機設定麥克風增益即觸發 `s_mic_paused = true`，整段 BLE 連線癱瘓喚醒詞／pre-roll 並阻止休眠與關閉 codec；關閉 Tuner 則反過來洗掉 BLE 增益。
10. **[P1-10] Tuner `stop_mic()` 1200ms 逾時與 PTT/BLE 收音併發讀取 I2S**（`muse_eink_tuner.cpp:173-181, 332-343`、`muse_voice.c:775, 2494, 2668, 2908`）：`muse_audio_read` 最長可阻塞 1–5 秒，逾時解除 `s_mic_paused` 後與 `voice_task` 無鎖併發 `i2s_channel_read`；且 AI 鍵／BLE `mg_turn()` 未置位 `in_call`/`wifi_busy`，Tuner 不會主動退讓。
11. **[P1-11] 蜂鳴器 LEDC generation guard 競態可導致永久長鳴**（`muse_sticky_push.cpp:126-129, 270, 301, 326, 348`）：`esp_timer_stop` 置於 `s_bz_ledc_mtx` 外且 `esp_timer_start_once` 未驗回傳值，`buzzer_timer_cb` 早到直接 `return` 不重設 timer，併發觸發時可能永遠不關 duty。
12. **[P1-12] 每小時深眠時鐘早醒時整小時跳過**（`muse_eink_ui.cpp:3625-3634`、`sticky_env_rtc.c:483-496`）：RC 慢時脈早醒（如 `14:59:42`）因小時未變誤傳 `&prev`（`min=0`）回深眠計算再睡 3558s；且 `sec_to_next < 15` 直接 `+3600s` 同樣跳過整小時。

### D. 記憶體安全、UI、字型與協定（4 項）
13. **[P1-13] Notes 關中斷臨界區內配置記憶體＋24KB 拷貝、無鎖初始化競態與旋轉不可逆縮圖**（`muse_eink_notes.cpp:88-97, 214-225, 512-535, 1004`）：`portENTER_CRITICAL` 內呼叫 `psram_malloc`/`malloc`、24KB `memcpy` 與 8192× `lroundf`；`load_nvs()`/`ensure_segs()` 無鎖（最壞洩漏 98 KB PSRAM）；直↔橫旋轉觸碰一次即把舊筆跡永久縮為 `0.55×`（來回一趟剩 `0.33×` 且筆粗不縮）。
14. **[P1-14] Weather PSRAM stack 任務入口呼叫 `load_loc_nvs()`**（`muse_eink_weather.cpp:621-624, 842`）：`wx_fetch` 堆疊位於 PSRAM，若 `s_loc_loaded == false` 執行 `nvs_open` 讀 SPI Flash 會觸發 ESP32-S3 cache-disabled panic。
15. **[P1-15] `muse_eink_taurus_chat.cpp` 跨執行緒競態與 `/storage/push_img/*` 外洩**（`L1203-1248, 2892-2895, 3180-3255`）：`ensure_init()` 無鎖且 RPC 執行緒初始化 UI 鍵盤並直寫 UI 狀態；`history_clear` 未重設檢視狀態且漏刪推圖檔。
16. **[P1-16] 雜項高風險缺陷彙整**：
    - `muse_eink_fonts.cpp:164,189`：`CachedFtFont::rasterize` 快取缺字未清零 `e.advance`，`advance()` 未檢 `e.missing` 回傳前字元殘留寬度。
    - `muse_eink_ui.cpp:305-329, 4008-4014`：`eink.touch` 在等待旋轉前即截斷座標；`eink.snap` 取 `s_fb_mtx` 逾時仍無鎖拷貝 FB。
    - `muse_eink_games.cpp:2645-2689`：ESP-NOW `2048`/`Minesweeper`/`Memory` 漏 `opp == s_turn` 回合守衛。
    - `main/noise_control.cpp:2632`：`link.register` 預設 Sticky 為 **6,309 B**（含極限 metadata 6,470 B、開 `net.forward` 6,544 B，均安全），但若啟用 `CONFIG_HOMEHUB_BLE_COMMANDS=y` 將增至 **10,576 B** 突破 `8,192 B` 硬上限導致永久斷線。

---

## 五、P2 問題與視覺／測試報告鑑識摘要

- **程式碼／設定 P2**：
  1. `muse_eink_ui.cpp:3976` 殘留 `atoi(cmd + 12)`（與 Release Notes 宣稱 0 命中不符）；`eink.ls=` 未過濾 `..`。
  2. `muse_sticky_push.cpp:2236` 版本 fallback 仍為 `"v3.0.19"`；`devices/guides/reterminal-sticky.md:1` 標題亦停在 `v3.0.19`。
  3. `muse_eink_ui.cpp:3573` 深眠 `ds_sync_mode == 0`（「靜默聯網(無觸控)」）僅印 log 屬空實作；`main/main.c:108-111` 喚醒時 GPIO46 栓鎖脈衝早於 `sticky_release_sleep_holds()` 被 pad hold 遮蔽。
  4. `sdkconfig.sticky` 與 `devices/sdkconfig.reterminal-sticky` 漂移（後者漏 `CONFIG_FREERTOS_TASK_CREATE_ALLOW_EXT_MEM=y`）；`CONFIG_MUSE_CJK_HD_16=y` 為無效死設定。
  5. `muse_eink_quiz.cpp`：SD 唯讀/建目錄失敗時 `make_path()` 未同步 fallback 至 `/storage/quiz`；`quiz_screen()` 堆疊佔 ~4.8 KB；`quiz.op start` 漏更新 `s_has_result_cache`、暫離未結算 `s_q_start_us`。
  6. `muse_eink_stocks.cpp`：`s_detail_id` / `s_fetch_task` 非 atomic 競態；`op="replace"` 未防 `id` 歸零／重複且空陣列可繞過 `confirm=true`；`.TW→.TWO` 首抓漏查中文名。
  7. `muse_eink_notes.cpp`：文字模式切回空白底紋重開機被 `.ink` 舊頭覆蓋；繪圖中關閉漏存檔。
  8. `muse_eink_tuner.cpp`：`cal_hops` 讀取失敗未重置恐致 `eff_sr` 漂移；`s_pitch_mux` 臨界區包含 `powf`/`log2f`；`muse_eink_settings.cpp:1646` 捲動軸夾限晚於當幀繪製；`muse_eink_otadata.h` include 寫在匿名 namespace 內；`muse_eink_ha.cpp:760` worker 退場 `s_fetching` 小競態。
- **視覺細節（實機截圖核對）**：
  - `30_ha_p1_portrait.png`（`muse_eink_ha.cpp:1566,1569`）：家電大字標籤（檯燈／客廳／房間／餐廳）仍呼叫 16×16 放大函式 `draw_cjk_scaled_centered()` 呈現鋸齒，未改用 FreeType `draw_text_centered_sized()`。
  - `01_home_portrait.png`（`muse_eink_ui.cpp:1237-1239`）：日落後 `17:13` 文字與左側月亮圖示微重疊。
  - `28_calendar_landscape.png`（`muse_eink_calendar.cpp:648-654`）：橫向右側標題單行塞入農曆導致截斷（`農曆冬月...`），且節氣小字貼近日期數字。
- **測試報告 `v3021_full_test_report.json` 異常鑑識**：
  - `#43_ime_zhuyin_tai2_portrait` 失敗（`settings=None`）：首次開啟 IME 同步載入 1.75 MB 字典卡住 `serial_task` 最長 3 秒排空等待致 `>eink.info` 回應逾時，截圖本身畫面正常。
  - 2 筆 `esp-tls select() timeout`（407s / 432s）：精準對應 Step 30/32 開啟 HA 時測試網段連不到該機原 NVS 內 HA 主機（2.5s 逾時後正確退避），非程式錯誤。
  - `E (1796) spi_common: SPI bus already initialized.`：因 `board_reterminal_sticky.c` 先以帶 MISO 初始化 SPI2 供 SD 使用、隨後 FreeInk 重複呼叫 `spi_bus_initialize()` 並忽略 `ESP_ERR_INVALID_STATE` 所致，屬良性訊息。
