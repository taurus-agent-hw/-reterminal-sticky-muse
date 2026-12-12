=== v2.9.45 更新重點 (2026-12-12) ===
1. 重構為標準乾淨 2-OS 分區架構（ota_0 Muse + ota_1 CrossPlay）：
   - 修正舊版分區表缺少 ota_1 導致 ESP-IDF Bootloader 運算 (ota_seq-1)%2 永遠無法跳轉 ota_2 的結構性問題。
   - 將 0x820000 (7 MB) 正式定義為 ota_1，保留 0x20000 (8 MB) 為 ota_0，零冗餘佔位分區。
   - 同步更新 muse_eink_toolbox.cpp 與 muse_eink_games.cpp 改為切換 ESP_PARTITION_SUBTYPE_APP_OTA_1。
   - 燒錄工具 [2] 保留設定升級雙系統同步重置 otadata (0x15000) 確保乾淨啟動。
2. 韌體資訊：muse-gadget.bin (3,477,504 bytes / SHA-256: fa6b1377a9fc2634c0a9baee8a89b3fd948aaac20198f7f16903f9a8d7bdf9b1)

=== v2.9.41 更新重點 (2026-12-12) ===
1. 修復電子書 CrossPlay (ota_2) 跳轉問題：
   - 修正 write_otadata_direct() 之 ota_seq 計算邏輯，依實際 OTA 分區數 (ota_0 / ota_2 共 2 個) 設定 ota_seq = 2，並以 0xFF 初始化 otadata 結構。
   - Toolbox 新增 ota_2 檢查提示：若尚未燒錄電子書，畫面將顯示 4 秒提示「ota_2 未燒錄電子書，請選 [2] 雙系統升級」。
2. 修復 Taurus Chat 文字輸入介面反黑問題：
   - 移除 muse_eink_taurus_chat.cpp 中 6 處強制 FULL_REFRESH (note_partial_refresh(true))，改為局部快刷，維持全域每 30 次自動清殘影節奏。
3. 韌體資訊：muse-gadget.bin (3,477,504 bytes / SHA-256: 4bf2d239d8653479ef52cfbce6defb2d7f762393106e543558fd4a3d798ab0c1)

Muse_Sticky v2.9.45 更新摘要（電池電量平滑與低壓保護強化）
- 修正電量百分比跳躍：於 read_power() 加入 EMA 平滑濾波（0.75/0.25）與未插電防反彈、單次輪詢變動限幅（電池 <=1%、USB <=2%）。
- 新增低電量軟體關機保護：設定 .battery_shutdown_mv = 3300 mV，在硬體 Brownout 觸發前安全關機，避免殘餘電量誤判與突然斷電。
- 遊戲中心與對戰體驗強化：大廳右上角顯示電量（<=15% 顯示「低電 X%」）；對戰中偵測未插電且電壓 <=3450 mV 時每 30 秒提示「電量偏低，建議插電或結束對戰」；收到 ESP-NOW 封包時同步刷新閒置計時避免連線中誤休眠。
- muse-gadget.bin：3477504 bytes | SHA-256：59cc24aefae2164450fb6c78f458bc61bb208c52ff3187e67e4a267f55412afc

Muse Sticky v2.9.45 (Seeed reTerminal Sticky) 一鍵燒錄包
============================================================
muse-gadget.bin 大小: 3,477,504 bytes
muse-gadget.bin SHA-256: 65f07c4697ea24472f198d26e05b7009393adf83365dbfe59d55184fd4f2fb3d

v2.9.45 更新重點（基於 ESP-IDF v6.0.3 整合編譯）：
1. 遊戲介面防誤觸與極大化優化（muse_eink_games.cpp）：
   - 移除底部 52px 工具列，改為右上角「•••」展開選單，釋放 64px 棋盤視覺空間並根除邊緣誤觸
   - 採用 Touch-Up 放開確認與「開新局／切換模式」二次點擊防呆機制
2. 悔棋次數限制與雙方同意協議：
   - 人機對戰（VsAi）每局 3 次悔棋（2048 達成 512/1024 可獲獎勵）；雙人／連線模式每方限 2 次
   - 雙人同機彈窗同意、Nearby 連線透過 ESP-NOW UNDO_REQ/UNDO_RSP（12 秒逾時自動拒絕）
3. ESP-NOW 連線穩定度與斷線自動重連：
   - 新增每 2.5 秒 PING/PONG 心跳、8.5 秒斷線偵測自動重連（BEACON/JOIN）與 MOVE_ACK 重送去重機制
4. 各遊戲個別體驗升級：
   - 連線配對/重連狀態彈窗、四子棋／五子棋先點預覽再確認、2048 橫向左右分欄與階梯對比度、
     踩地雷長按（>=450ms）插旗、海戰棋中央交接按鈕、記憶配對低殘影純白雙框卡背
5. 延續 v2.9.38 核心修復：
   - 電子書 CrossPlay (ota_2) 寫入 otadata 直接開機、Wi-Fi SNTP 自動對時與 PCF8563 RTC 回寫、
     NOAA 日出日落弧線、設定頁動態版本號顯示與全螢幕／工具選單局部刷新抑制

燒錄方式：
- 雙擊「OneClick_Flash_Sticky_v2.9.45.bat」依畫面指示選擇 COM Port 即可。
