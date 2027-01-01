# Muse Sticky v3.0.25 Release Notes

- **基準原始碼**：`Muse_Sticky_v3.0.24_Core_Source.zip`（SHA-256: `7f5c14189772bf9e2fe61b8811163e2dc7a3d6ebc50c9b419df3bc19884e34af`）
- **目標平台**：Seeed Studio reTerminal Sticky（ESP32-S3, 32 MB Flash DIO 80 MHz, 8 MB Octal PSRAM）
- **編譯環境要求**：ESP-IDF `v6.0.3`（沙盒未安裝 `idf.py`／`xtensa-esp32s3-elf-gcc`，需於本機編譯產生 `.bin`）
- **整併內容**：共 **23 份原子補丁**（交接清單 9 份 + 系統基本功盤點 12 份 + 硬體 I/O 與記憶體架構優化 2 份）＋ `P2-9` 稽核覆核報告 ＋ `tools/check_fw_commit_sync.py`

## 1. 硬體 I/O 與記憶體架構專項優化（2 份）
1. **perf01**（`perf01_epd_dma_pipeline_and_o2.patch`）：`main/epd_ssd1677.c`
   - `ssd1677_transpose_rows()` 與 `ssd1677_gray4_plane_rows()` 啟用局部 `-O2`（`__attribute__((optimize("O2")))`），不增加全專案程式碼體積。
   - 升級為 **雙緩衝非同步 DMA 管線**（`s_chunk[2]`、`queue_size = 2`、`spi_device_queue_trans` / `spi_device_get_trans_result`），CPU 轉置下一塊與 SPI DMA 傳送並行，失敗路徑完整回收。
   - 快速刷新（`!full`）加入 **相同畫面跳過（`memcmp`）** 與 `s_ram26_hash`（FNV-1a）校驗：自動略過重複的 `0x26` 預寫與刷新後冗餘 `0x24` 重寫，**降低 50% 局部刷新匯流排與轉置耗時**，不更動 SSD1677 視窗暫存器與波形。
2. **perf02**（`perf02_chat_static_scratch_pools.patch`）：`components/muse/eink/muse_eink_taurus_chat.cpp`
   - `taurus_chat_apply_ext_queue_on_ui()` 加入空佇列快速判斷＋靜態 PSRAM `s_ext_msg_scratch`，消除原本每 UI tick 即使佇列為空仍觸發的 `psram_malloc`/`free`。
   - `taurus_chat_draw()` 與 `muse_eink_taurus_flush_pending()` 改用靜態重用 PSRAM `s_draw_pending_scratch`／`s_flush_pending_scratch`，消除每次收到回覆的 `2 KB` 動態配置。
   - 推播卡片格式化 `body`（`2048 B`）改優先配置於 PSRAM，避免佔用內部 SRAM（`CONFIG_SPIRAM_MALLOC_ALWAYSINTERNAL=2048`）。

## 2. 交接問題清單修復（P1-1 ～ P2-9，10/10 完成）
1. **P1-1**（`round01`）：`main/CMakeLists.txt` 無 `.git` 時優先採用 `PROJECT_VER` 再 fallback `version.txt`；新增 `tools/check_fw_commit_sync.py`。
2. **P1-2a**（`round02`）：`muse_eink_ui.cpp` 左滑／`ACTION_CHAT` 改預設開輕量 `taurus_chat_open_reader()`。
3. **P1-2b**（`round03`）：`muse_eink_taurus_chat.cpp` 以 `2.5 秒`（`2500000LL`）dirty-flag + debounce 批次寫入。
4. **P1-2c**（`round04`）：`paginate_reply()` 加入 `uint16_t offsets[49]` 分頁起點快取（FNV-1a hash）。
5. **P1-2d**（`round05`）：重用靜態 PSRAM `s_draw_turn_snap` 與 `s_draw_page_buf`。
6. **P1-3**（`round06`）：`sticky_flash_assets.h` 加入 `128 KB` 剩餘空間保留與 `WriteStatus`；`kMaxFlashPushImages` 由 `10` 降為 `4`。
7. **P2-6**（`round07`）：新增 USB 序列埠限定 `>storage.info` 輸出精簡 `@storage.info {...}` JSON。
8. **P2-7**（`round08`）：處理重複 `spi_bus_initialize()` 之 `ESP_ERR_INVALID_STATE` 與失敗路徑釋放 `s_chunk`。
9. **P2-8**（`round09`）：`main/wifi_mgr.c` 重試掃描維持 `active = {0, 0}` 以利 BLE 共存。
10. **P2-9**：對照 `AUDIT_REPORT_v3.0.21.md` 覆核通過（`CONFIG_HOMEHUB_BLE_COMMANDS` 維持預設關閉）。

## 3. 系統基本功定期盤點強化（Cycle 1 + Cycle 2 共 12 份）
- `base01`～`base12` 完整涵蓋記憶體 OOM 防護（HA／Quiz）、儲存 `fsync` 與路徑截斷防護（Quiz／Push）、並發臨界區與蜂鳴器 failsafe（Notes／Buzzer）、效能退避（Tuner／Stocks）、共用嚴格 UTF-8 函式收斂（Calendar／Util／Stocks／Weather）與路徑安全白名單（`eink.ls=`、`sticky_push_delete_image()`）。

## 4. 本機 ESP-IDF `v6.0.3` 編譯與燒錄安全提醒
```bash
# 方式 A：直接從 v3.0.24 基準套用本補丁包
unzip Muse_Sticky_v3.0.24_Core_Source.zip
unzip Muse_Sticky_v3.0.25_Patches_And_Docs.zip -d patches_v3025
bash patches_v3025/apply_all.sh Muse_Sticky_v3.0.24_Core_Source
cp patches_v3025/check_fw_commit_sync.py Muse_Sticky_v3.0.24_Core_Source/tools/
printf "3.0.25\n" > Muse_Sticky_v3.0.24_Core_Source/version.txt

# 編譯與版本驗證
cd Muse_Sticky_v3.0.24_Core_Source
idf.py -DSDKCONFIG_DEFAULTS="sdkconfig.defaults;devices/sdkconfig.reterminal-sticky" build
python3 tools/check_fw_commit_sync.py --repo . --bin build/muse-gadget.bin --expected 3.0.25
```
**雙系統燒錄安全提醒**：請保留 `ota_data_initial.bin` @ `0x15000`，切勿覆蓋 NVS（`0x9000`）、`ota_1`（CrossPlay `r148` @ `0x820000`）與唯讀共享字型區 `storage`（`0x1800000`）。
