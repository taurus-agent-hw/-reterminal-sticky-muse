========================================================================
Muse Sticky v2.9.35 All-In-One Windows 燒錄套件 (體驗全面優化版)
SHA-256 (bins/muse-gadget.bin):
  1458138b6e2ab31b58923d142b0b1ccf451bd0613c1ef7ab1a40568a7f08d2a4
========================================================================

[v2.9.35 更新重點]
1. 切換頁面改為快速局部刷新 (FAST_REFRESH)：
   - 取消進出工具箱、對話、設定與各工具時的強制全黑閃爍，保留每 30 次自動清殘影。
2. 天氣工具重構 (Taurus 時鐘首頁風格 + 自動定位 + 每 2 小時預報)：
   - 移除固定 6 城市切換列；預設透過 Wi-Fi/IP 自動定位當地，點擊頂端城市名稱
     可用 StickyKeyboard 自訂任何城市（自動地理編碼並儲存於 NVS）。
   - 加入 Taurus 時鐘首頁配置（大字時鐘 + 日期週幾 + 室內 SHT40 溫濕度），
     以及「每 2 小時預報」（未來 6 個 2 小時時段）與未來 3 日預報。
3. 股市工具升級（原「台美股」正名為「股市」）：
   - 新增台股中文名稱自動查詢（內建常見台美股對照 + TWSE/TPEx 即時中文股名查詢）。
   - 分頁標籤與個股代號改為「長按 (>=550ms)」才進入編輯，避免誤觸。
   - 「單點」個股改為開啟詳細看盤頁（昨收/最高/最低/大張走勢圖/即時更新）。
4. 全工具統一向量返回與功能圖示：
   - 天氣、遊戲等所有工具全面改為 2px 純向量返回與更新圖示，徹底告別缺字框。
5. 對話介面與鍵盤符號優化：
   - 修正鍵盤底部地球圖示為真圓形經緯線向量繪製。
   - 放大對話頂端工具列高度與返回、歷史、麥克風、垃圾桶圖示尺寸。

========================================================================
Muse Sticky v2.9.34 All-In-One Windows 燒錄套件 (Toolbox 智慧鍵盤全面升級)
SHA-256 (bins/muse-gadget.bin):
  84b10b2d35cbf8ee985271e2434be18becde5049b43cab4384367e581404e32d
========================================================================

[v2.9.34 更新重點]
1. 工具箱全面整合 StickyKeyboard (McBopomofo Viterbi + ContextLearner)：
   - 統一透過共用彈窗控制器 (ToolboxKbdModal) 呼叫新版注音/英文鍵盤。
   - 開啟時動態載入 PSRAM 詞庫、關閉時立即釋放資源，並共用 NVS 詞庫學習記錄。
   - 移除缺字豆腐框 (▯返回)，改以 2px 純向量圖示 (返回/確認/編輯/垃圾桶/新增) 繪製。
2. 四大工具完成改版：
   - 便利貼 (Notes)：支援自訂便條標題與純文字筆記模式 (NVS b0..b3, m0..m3 持久化)，
     可於手繪塗鴉與文字模式間切換，並保留 6 個快速印章。
   - 台美股 (Stocks)：以新版 StickyKeyboard 取代舊版固定按鍵盤，預設英文層，
     內建 .TW / .TWO / ^ / 2330 / 0050 / NVDA 快速標籤與代號學習。
   - 行事曆 (Calendar)：支援點擊日期編輯個人備忘錄 (YYYYMMDD -> 文字，最多 20 筆存於
     NVS sticky_cal)，月曆格顯示備忘圓點提示與向量編輯/返回圖示。
   - 番茄鐘 (Pomodoro)：點擊進度環內狀態區即可用鍵盤設定目前專注任務名稱
     (存於 NVS sticky_pomo "task")，並將返回按鈕改為向量圖示。

====================================================================
Muse Sticky v2.9.33 (2026-12-10) 更新說明
====================================================================
1. 純電子紙向量圖示化介面（最小化文字，消除缺字框）：
   - 工具箱：以 Crisp 2px 向量左箭頭取代缺字「▯返回」，移除 5 個空格「+」佔位符，頁尾簡化為「Muse v2.9.33」。
   - Taurus 對話頂欄與送出鍵：返回、歷史紀錄（時鐘+數字）、語音（麥克風）、清除（垃圾桶）、送出（紙飛機箭頭）全面改為高對比向量圖示。
   - 鍵盤功能鍵：退格鍵（五邊形向量退格）、確認鍵（邊框勾選圖示 ✓ / 粗句點）、收合鍵（純向下箭頭）、語言切換（地球圖示＋單字標籤 注/A/#/筆）。
2. Muse 情境式快速提示詞與引導：
   - 待機畫面「READY」改為中文引導「點下方指令、按麥克風或輸入提問」。
   - 待機快速鍵：今日行程 / 重要未讀 / 台美股況 / 幫我記：（前綴提示詞點選後自動帶入輸入框，不直接送出）。
   - 回覆後追問鍵：精簡一點 / 加到待辦 / 下一步？ / 翻成中文。
   - 支援 SD 卡自訂提示詞覆寫：/sdcard/sticky/quick_prompts.txt（最多 4 組）。

muse-gadget.bin: 3,411,968 bytes | SHA-256: 1c20da7a0c80a20d13d294f861456b0286ad7f596afb832726a3852794211464

=== v2.9.32 更新重點 (Muse 8MB 單槽 ota_0 + 輸入法全面補強版) ===
1. 【3~4 字高頻聲母簡拼】擴充支援 2~4 字聲母簡拼（如 ㄒㄒㄋ→謝謝你、ㄇㄨㄊ→沒問題、ㄉㄧㄒ→等一下、ㄅㄏㄧㄙ→不好意思、ㄒㄕㄌ→行事曆、ㄅㄨㄎ/ㄅㄨㄔ→幫我查 等），大幅減少電子紙按鍵次數。
2. 【英文／代號學習＋長詞 NVS 記憶】學習庫擴容至 48 組，送出訊息時自動學習 2~3 字中文詞與 2~12 字英文專有名詞／股票代號（如 Sticky、Muse、2330）；切換英文鍵盤輸入前綴時自動跳出已學習詞彙一鍵補全。
3. 【整句前段點選保留尾音節】使用 Viterbi 整句組字時，若點選較短的候選詞（如單字或雙字詞），會自動上屏該前段並保留後方剩餘未組字音節，不必整句重打。
4. 【跨句開頭上下文提示】輸入框為空時，第 1 個字即會參考 Muse 上一句回覆尾字脈絡進行 Bigram 消歧與聯想；鍵盤收合／切閱讀器／離開聊天頁時維持立即釋放 ~1.5 MB PSRAM。
5. 【承襲 v2.9.31 全部功能】SD 卡無限量對話自動歸檔（`/sdcard/sticky/chats/YYYY-MM.md`）、8 MB 單槽 `ota_0`、共用 `storage` 52,000 詞 McBopomofo 整句詞庫、免聲調模糊與第一候選底線＋空白鍵直出。

檔案校驗 (SHA-256):
- bins/muse-gadget.bin: 6ab7d3ea5a0901c07f03eb1c2bbdf9912e2bae7c24d94ee7035845a8688e13a8 (3,411,968 bytes)
- bins/partition-table.bin: b985e28ab8b59aec259a256a324037301eb2ba50211d835f7e496c2a3bbe3c65 (3,072 bytes)
- bins/taurus_ime_v2.bin.xz: bfd7a0b0adaaa2b54bd7ae877fdc8d37f6cbb5eb904c1e81f97bac53fb21942c (413,816 bytes)
- bins/crossplay_r148_ota2.bin.xz: 56208389968a13e2d8a45041696314eb6f1c460f08253bc7c8fb0cd736aba6df (3,583,864 bytes)

=== v2.9.31 更新重點 (Muse 8MB 單槽 ota_0 + SD 卡無限量對話歸檔) ===
1. 【SD 卡無限量聊天記錄自動歸檔】當 Sticky 插有 microSD 卡時，會在換輪對話或關閉聊天頁時自動將已完成對話附加寫入 `/sdcard/sticky/chats/YYYY-MM.md`（NTP 對時前為 `archive.md`），附帶完整時間戳記與 Markdown 格式，容量僅受限於 SD 卡大小、不佔用內建 Flash，且寫入時機避開打字與刷屏，完全不卡頓。
2. 【共用鍵盤資料內建於 storage，免手動複製 SD 卡】`sticky_zhuyin_dict.bin`、`sticky_cjk_tc_mirror.bin` 與 52,000 詞 McBopomofo 整句詞庫 `taurus_ime_v2.bin` 皆透過一鍵刷機直接寫入雙系統共用 8 MB `storage` 分區；若日後需自訂更大詞庫，亦可放至 `/sdcard/sticky/` 優先覆蓋。
3. 【承襲 v2.9.30 全部功能】8 MB 單槽 `ota_0`（保留 `ota_2` CrossPlay 與資料分區原位址）、McBopomofo Viterbi 整句組字、第一候選底線＋空白鍵直出、全鍵盤免聲調模糊輸入與前字 Bigram 同音字排序。

檔案校驗 (SHA-256):
- bins/muse-gadget.bin: 1ce5e783881e5f65e33711ecd2debe29981be56abd907021978ff976080ca11b (3,411,968 bytes)
- bins/partition-table.bin: b985e28ab8b59aec259a256a324037301eb2ba50211d835f7e496c2a3bbe3c65 (3,072 bytes)
- bins/taurus_ime_v2.bin.xz: bfd7a0b0adaaa2b54bd7ae877fdc8d37f6cbb5eb904c1e81f97bac53fb21942c (413,816 bytes)
- bins/crossplay_r148_ota2.bin.xz: 56208389968a13e2d8a45041696314eb6f1c460f08253bc7c8fb0cd736aba6df (3,583,864 bytes)

=== v2.9.30 更新重點 (Muse 8MB 單槽 ota_0 + CrossPlay R148 ota_2 + 共用 McBopomofo 整句引擎) ===
1. 【合併 ota_0 + ota_1 為單一 8 MB Muse 分區】將原本雙 OTA 槽合併為單一 8 MB `ota_0`（0x20000~0x820000，剩餘 54% 空間），同時完整保留 `ota_2` CrossPlay（0x820000, 7 MB）與所有 NVS / Wi-Fi / 對話歷史 / `storage` 資料分區於原位址不偏移。
2. 【McBopomofo 離線裁剪詞庫進駐共用 storage 分區】從 McBopomofo 開源詞頻資料離線編譯 52,000 筆高頻詞＋18,000 筆前字 Bigram（`taurus_ime_v2.bin`，1.28 MB），燒錄至雙系統共用 `storage`（0x1D00000 / offset 0x500000），亦支援 SD 卡 `/sdcard/sticky/taurus_ime_v2.bin` 優先覆蓋；開鍵盤才一次預載進 PSRAM、關閉即釋放，打字期間零 SD 卡 I/O 不卡頓。
3. 【Viterbi 整句組字 ＋ 第一候選底線 ＋ 空白鍵直出】支援連續輸入整句注音自動依詞頻切分詞組，第一候選詞加底線提示，按空白鍵或確認鍵直接整句上屏。
4. 【全鍵盤免聲調模糊輸入 ＋ 前字 N-gram 同音字排序】支援省略聲調連續輸入（依注音聲母/介音/韻母結構自動切分音節），並結合前字 Bigram 上下文自動重排「再/在、的/得/地」等同音字順序。
5. 【承襲 v2.9.29 全部功能】輸入框右側獨立送出鍵、Android 風格滑動與展開多行選字、雙字聲母簡拼、語音帶入微調、按鍵即時反黑與長按退格快刪、主畫面回覆區放大。

檔案校驗 (SHA-256):
- bins/muse-gadget.bin: 28104289b658794dc67be93961f2e3477a1d16bf1d76c39d30816f78a509669a (3,411,968 bytes)
- bins/partition-table.bin: b985e28ab8b59aec259a256a324037301eb2ba50211d835f7e496c2a3bbe3c65 (3,072 bytes)
- bins/taurus_ime_v2.bin.xz: bfd7a0b0adaaa2b54bd7ae877fdc8d37f6cbb5eb904c1e81f97bac53fb21942c (413,816 bytes, 解壓後 1,338,541 bytes)
- bins/crossplay_r148_ota2.bin.xz: 56208389968a13e2d8a45041696314eb6f1c460f08253bc7c8fb0cd736aba6df (3,583,864 bytes)

=== v2.9.29 更新重點 (Muse ota_0 + CrossPlay R148) ===
1. 【輸入框右側獨立「送出」鍵】將「送出」鍵由鍵盤右下角移至輸入框最右側（有輸入文字才啟用），鍵盤右下角改回純「確認／標點（。/.）」，避免誤觸送出。
2. 【Android 風格選字優化】加高候選字列（直向 58px / 橫向 52px）、支援候選字列與展開面板左右滑動換頁，並可一鍵展開「多行大格選字面板」。
3. 【本機雙字聲母簡拼 ＋ SD 卡擴充詞庫】支援雙字聲母簡拼（如 ㄊㄐ 猜出高頻雙字詞），並支援從 SD 卡自動讀取 `/sdcard/sticky/taurus_phrases.txt` 與 `/sdcard/sticky/sticky_zhuyin_dict.bin` 擴充繁中詞庫（無 SD 卡時自動退回內建精簡詞庫）。
4. 【動態 PSRAM 載入／釋放 ＋ 對話情境學習】開啟鍵盤時才於 PSRAM 載入詞庫與索引，關閉即釋放；自動從 Muse 回覆對話與點選紀錄學習常用詞彙並動態置頂（NVS 持久化）。
5. 【語音＋鍵盤混合微調】支援於鍵盤快捷列點選「帶入語音」或點擊「我: ...」對話列，將語音辨識文字帶入輸入框修改後再送出。
6. 【按鍵即時反黑回饋 ＋ 長按退格快刪】按下按鍵立即局部反黑提示，長按退格鍵（>=450ms）可高速連續清除錯誤注音／詞彙。
7. 【主畫面回覆區放大】Muse 顯示回覆或思考中時，暫時收合頂部大時鐘與吉祥物佔位，擴大內文顯示行數並加上頁碼與「點此看全文 >」提示。

檔案校驗 (SHA-256):
- bins/muse-gadget.bin: 5e55c641d36b64fb20fd22e5e14944b2e815f0f3d7c9e23c690d9824ece36bbc (3,411,968 bytes)
- bins/crossplay_r148_ota2.bin.xz: 56208389968a13e2d8a45041696314eb6f1c460f08253bc7c8fb0cd736aba6df (3,583,864 bytes)

=== v2.9.28 更新重點 (Muse ota_0 + CrossPlay R148) ===
1. 【單次語音錄音放寬至 60 秒】將單次語音提問上限由 15 秒放寬至 60 秒（傳輸緩衝同步擴充至 65 秒），可完整說完長問題或工作筆記。
2. 【靜音停 3 秒自動送出】錄音時動態追蹤環境底噪，只要偵測到已開始說話且後續連續靜音達 3 秒，即自動結束錄音並送出（搭配 Taurus 聊天頁「語音」按鈕時點一次即可說完自動送出，中途放開按鍵亦會立刻送出）。
3. 【承襲 v2.9.27 全部功能】保留 USB 插電常駐推播同步、6 KB 長文完整分頁閱讀（最多 48 頁）與 CrossPlay R148（共享 SPI2 SD 卡修復）。

檔案校驗 (SHA-256):
- bins/muse-gadget.bin: 712bfe2e47d82b94bc98cdcee8555ab1d5e597b4f62f29bb5551fcfd69c859c4 (3,346,432 bytes)
- bins/crossplay_r148_ota2.bin.xz: 56208389968a13e2d8a45041696314eb6f1c460f08253bc7c8fb0cd736aba6df (3,583,864 bytes)

=== v2.9.28 更新重點 (Muse ota_0 + CrossPlay R148) ===
1. 【插電常駐同步推播】當 Sticky 插上 USB 供電時，Muse (ota_0) 會保持 WebSocket 訂閱連線常駐，不再於閒置 10 分鐘後斷線；無論是排程定時任務、Heartbeat 主動提醒，或網頁/手機端產生的助理訊息，都會自動喚醒並同步顯示在 Sticky 螢幕上（免觸發語音播報，並儲存至「主動推播 / 排程」對話紀錄）。
2. 【長文完整顯示與自動分頁】將 Sticky 主畫面字幕緩衝 (`MUSE_CAPTION_MAX`) 由 400 B 擴增至 1600 B、Session 全文緩衝 (`TEXT_MAX` / `CAPTION_TEXT`) 擴增至 8 KB / 6 KB，並將 Taurus 閱讀器單則回覆上限提升至 6 KB（支援最多 48 頁自動分頁與 `chat_hist` 舊版紀錄自動無痛升級），解決長回覆被截斷的問題。
3. 【雙系統搭配】沿用 CrossPlay R148 (`ota_2`)，保留共享 SPI2 SD 卡修復（`EP_PWR_EN=47` / `EPD_CS=15` 供電與訊號時序）。

檔案校驗 (SHA-256):
- bins/muse-gadget.bin: 13c55afa919b00cb4bfcae4d8612cd6190083d5ba9279ef9386ef8d853aa9ea4 (3,346,432 bytes)
- bins/crossplay_r148_ota2.bin.xz: 56208389968a13e2d8a45041696314eb6f1c460f08253bc7c8fb0cd736aba6df (3,583,864 bytes)

====================================================================
  Seeed Studio reTerminal Sticky 雙系統整合刷機套件
  Muse v2.9.23 (ota_0) + CrossPlay R148 繁中整合版 (ota_2)
  封裝版本：v2.9.32
====================================================================

【v2.9.28 重要修復重點 (CrossPlay R148)】
1. 修復 CrossPlay (ota_2) 無法偵測／掛載 microSD 卡：
   - `SDCardManager.cpp` 共用 SPI 匯流排分支改以
     `SdSpiConfig(SD_CS, SHARED_SPI | USER_SPI_BEGIN, attemptFreq, &SPI)`
     啟動 `SdFat`，避免 `SdFat` 內部重呼預設 `SPI.begin()` 覆蓋 Sticky
     自訂腳位（SCK=13 / MISO=12 / MOSI=14 / CS=8），並與共用同一組
     SPI2 的 SSD1677 電子紙安全共存。
   - 改以 `SPI.begin(13, 12, 14, -1)` 搭配 `GPIO_PULLUP_ONLY` 上拉 MISO
     （不破壞 SPI GPIO Matrix），並將 Sticky 時脈階梯調整為
     `20MHz -> 10MHz -> 4MHz` 搭配電源重啟重試，大幅提升各廠牌 SD 卡相容性。
2. 修復 CrossPlay 介面未切換為繁體中文：
   - 修正 `src/main.cpp` 開機語系檢查時序：`sdFontSystem.hasCjkFallback()`
     原先在 `setupDisplayAndFonts()`（呼叫 `sdFontSystem.begin(renderer)`）
     之前就被提前執行，導致永遠回傳 `false` 而強制退回英文 (`EN`)。
   - 現改於 `setupDisplayAndFonts()` 載入 Flash 內建 `NotoSansCJK-TC`
     字型（`storage@0x1860000`）後再驗證 CJK 回退字型並同步套用
     `Language::ZH_TW`，開機即呈現完整繁體中文介面（無須依賴 SD 卡字型）。
3. 完整保留 v2.9.23 Muse (ota_0) 所有已驗證修復（工具箱雙向切換 CrossPlay、
   藍牙重配對 Wi-Fi 掃描修復、`muse.env` 序列埠寫入與 120 KB 剩餘 DIRAM）。

【快速升級步驟 (Windows)】
1. 解壓縮本 ZIP 至純英文路徑資料夾，將您的 `muse.env` 放於同資料夾。
2. 雙擊執行 `OneClick_Flash_Sticky_v2.9.32.bat`：
   - 已有 v2.9.23 可直接選 **[2] 保留設定升級雙系統**，即保留現有 Wi-Fi 與
     Token 並更新 CrossPlay R148 與共用繁中字型。

【32MB 統一分區燒錄位址與實測 SHA-256 校驗】
- 0x0000000  bootloader.bin               (20,208 B)
  SHA256: 52a3dd9c6727b33017234ff9b6b4ae1bf1fbc5cbda0d14e5173e2e9927490c94
- 0x0008000  partition-table.bin          (3,072 B)
  SHA256: 4d57cd5e41048eb6787c99517822dc893e9e048f67923b2a1de303ee37270b6b
- 0x0015000  ota_data_initial.bin         (8,192 B)
  SHA256: 7d2c7ac4888bfd75cd5f56e8d61f69595121183afc81556c876732fd3782c62f
- 0x0017000  phy_init_data.bin            (144 B)
  SHA256: 6ab5d4967e217525a869b23b4a6cb737bed91ca56d793d58474d168464eec1dd
- 0x0020000  muse-gadget.bin (ota_0)      (3,346,432 B, RSA Signed)
  SHA256: 6891437b0b93c99c19a4c262415b27d7bf23a36d0e0bd7da530f8a5b448b714a
- 0x0820000  crossplay_r148_ota2.bin      (6,537,568 B raw / 3,583,828 B .xz, ESP32-S3 Image)
  SHA256 (raw): 83add0f8783531ca512f63837873da9ebe060e91e12350fdb94969b2a5c5de34
  SHA256 (.xz): 5785d55f9c8ed69ae2f5f903a7cabf25eb52299bea73e9a2f4aaad843bed4205
- 0x1820000  sticky_zhuyin_dict.bin       (79,780 B)
  SHA256: 08b92d25204643f72285c8eb3c2185dfa448882a431dd2b734bd503213f79533
- 0x1860000  sticky_cjk_tc_mirror.bin     (1,347,404 B raw / 1,005,004 B .xz)
  SHA256 (raw): b192fb65df69e766f12bdd187f9bc2b4e7d3a45a40758512f26e1f832343ac3c
  SHA256 (.xz): 0755993bb763e5cdbaf5c8407f7e32f873b11243249075a7ff171f81312afd6c

【v2.9.28 (CrossPlay R148) 修訂重點】
- 修復共享 SPI2 匯流排衝突：電子紙螢幕（SCK=13, MOSI=14, CS=15）初始化時，FreeInkDisplay / EpdBus 原先傳入 spiMiso=-1 與 coCs=-1，導致 GPIO12 (SD MISO) 從 SPI2 解綁、SD_CS (GPIO8) 未於螢幕傳輸期間拉高，造成開機後 microSD 卡無法讀取書籍列表。
- 現已完整保留共享 MISO (GPIO12 + 內部上拉)、於所有螢幕 SPI 交易自動鎖定 SD_CS=HIGH，並在螢幕與字體初始化完成後自動複驗並掛載 SD 卡，徹底恢復 SD 卡電子書讀取。
- crossplay_r148_ota2.bin (解壓後 6,537,840 B) SHA-256: a6c487fb82c53bc4dea02e1025d36e6f21c27b6daa55003221a68fe827c58808
- crossplay_r148_ota2.bin.xz (3,584,256 B) SHA-256: 56208389968a13e2d8a45041696314eb6f1c460f08253bc7c8fb0cd736aba6df
