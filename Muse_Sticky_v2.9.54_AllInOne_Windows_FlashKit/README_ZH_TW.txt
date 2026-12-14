Muse Sticky v2.9.54 (Seeed reTerminal Sticky) 一鍵燒錄包
============================================================
編譯環境：ESP-IDF v6.0.3 (xtensa-esp32s3-elf 15.2.0) | CONFIG_MUSE_STICKY_SD=y
預設燒錄速率：921600 baud（可設環境變數 STICKY_FLASH_BAUD 調整）

【韌體檔案與 SHA-256 校驗（v2.9.54 實編產出）】
- muse-gadget.bin      : 3,674,112 bytes | SHA-256: cbcaa8982dca1c47b801d6ac4eec98193f03d804569d1e4905c9d7c82752e914
- bootloader.bin       : 20,208 bytes | SHA-256: 18cf8ac6101b7ea17a99b016962e4de657855fcf922c84114daa49706e1f62fe
- partition-table.bin  : 3,072 bytes | SHA-256: 7d25daed99ba5facf3fa4d8e863d4a2e7c29ffa6bf934ad2dd78c67ce6f4c779
- ota_data_initial.bin : 8,192 bytes | SHA-256: 7d2c7ac4888bfd75cd5f56e8d61f69595121183afc81556c876732fd3782c62f

【v2.9.54 穩定性、資安隔離與雙機同步更新重點】
1. 資安隔離強化（預設關閉區網敏感指令）：
   - 關閉 CONFIG_HOMEHUB_NET_FORWARD（移除 net.forward 埠轉發通道）。
   - device.discover 加上預設關閉策略鎖（disabled_by_policy），需顯式透過 settings.set {"lan_discover":true} 才允許掃描。
2. 介面與指令實測修補：
   - quick_reply.set：Chat 快捷列改優先讀取 NVS "sticky_qr" 並於設定後即時刷新重繪。
   - display.clear：補齊關閉聊天室、設定頁、下拉選單與所有工具箱頁面，徹底清回首頁。
   - dict.import / dict.clear：統一對齊 NVS "taurus_ime" 命名空間並即時熱重載 ContextLearner。
   - 動態版號對齊：main/CMakeLists.txt 無 .git 時改讀 version.txt（v2.9.54）；backup.export 改讀 esp_app_get_description()->version。
3. 雙機協作同步強化：
   - backup.import 補齊還原 dict 與 history；新增 history.import 指令（依時間戳與推播 ID 去重合併跨裝置紀錄）。

【燒錄方式】
1. 同代 v2.9.42+ 升級：解壓後雙擊「OneClick_Flash_Sticky_v2.9.54.bat」選 [3] 快速僅升級 Muse v2.9.54。
2. 新機／完整雙系統：搭配 PartB_CrossPlay.zip 執行批次檔選 [1] 或 [2]。

- 極致省 Token：sensors.history / history.list / dict.list / files.list 預設改回傳緊湊 CSV 字串（支援 format="json" 向下相容）。
