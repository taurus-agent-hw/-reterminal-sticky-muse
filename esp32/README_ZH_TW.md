# Muse_Sticky (v3.0.53) — reTerminal Sticky 韌體

專為 **Seeed Studio reTerminal Sticky**（ESP32-S3、32 MB Flash DIO 80 MHz、8 MB Octal PSRAM、3.97" 800×480 SSD1677 電子紙、GT911 觸控、PCF8563 RTC、SHT40、BQ27220）調校之單板精簡、安全強化與統一向量字型版 **Muse Gadget SDK** 韌體。

> **English README**：Please refer to [README.md](README.md).
> **完整版次比較與變更紀錄**：請參閱 [CHANGELOG.md](CHANGELOG.md) 與 [../RELEASE_NOTES_v3.0.53.md](../RELEASE_NOTES_v3.0.53.md)。
>
> **先前公開 GitHub 基準版本**：[`taurus-agent-hw/-reterminal-sticky-muse`](https://github.com/taurus-agent-hw/-reterminal-sticky-muse)（`v2.9.61`，79-Patch）。
>
> **⚠️ 禁刷警示**：**`v2.9.77`** 與 **`v2.9.83`** 已知有 OOM 問題，請勿刷寫。

---

## v3.0.53 最新更新（自 v3.0.21 以來重點）

- **牆鐘對齊深眠與夜間策略（`v3.0.53`）**：白天定時收推播對齊 `:00/:15/:30/:45` 並先繪製時鐘再判斷連網同步；夜間（`23:00–06:59`）僅整點零 Wi-Fi 更新羅馬時鐘。
- **7 頁白話設定重整（`v3.0.53`）**：7 大分類、整合 `深眠定時收推播`、`僅深眠時生效` 提示。
- **待機穩定與推播隔離（`v3.0.51–v3.0.52`）**：電池待機刷新暫持 `NO_LIGHT_SLEEP`、`refresh_ms < 15` 防護、推播／聊天訊息槽隔離（`is_push`）、統一 Markdown 子集渲染（含巢狀清單）、`fit_line()` 避頭尾禁則、全面 `strlcpy`（`0/0/0/0/0`）、`sticky_cjk.otf` 缺檔 `FATAL_ERROR` 與 `desc[1536]` 移至 heap。

### 既有基礎（`v3.0.21`）

### 1. 股票與測驗介面及跨頁操作修訂（`v3.0.21`）
- **股市頁面（`muse_eink_stocks.cpp`）**：
  - 修復多頁子分頁（`◀ 1/N ▶`）觸控分界錯位問題：重構 `compute_subpage_nav()`，為 `◀` 上頁與 `▶` 下頁提供獨立 `46 px` 寬點擊區，並新增左右滑動換頁手勢。
  - 新增頂部標題列常駐 `+` 鈕（全域上限 `20` 檔內隨時可新增，解決分頁剛好滿 `4/8/12/16` 檔時找不到 `+ 新增自選股` 的盲區）。
  - 狀態列左側與分頁標籤導入 `fit_utf8_sized()` 限寬截字防重疊，卡片與詳情頁改用 `draw_text_sized()` 抗鋸齒繪製，詳情頁支援顯示 `note` 備註；背景工作者在閒置時會預抓同分頁其餘待載入個股。
- **測驗頁面（`muse_eink_quiz.cpp`）**：
  - 挑戰包清單擴充至 `kMaxBanks = 24`（PSRAM + ID 排序），直向每頁 `5` 筆、橫向每頁 `3` 筆，補齊 `< 上頁 | 第 p/N 頁 | 下頁 >` 底部翻頁列與左右滑動切換；新增長按卡片刪除確認流程與作答中按返回退回清單功能。
  - 題幹支援動態多級縮字與折行（直向最多 8 行、橫向最多 6 行），解決長題幹截斷問題；橫向 3–4 選項改為 **2×2 網格**大按鈕並支援雙行自動縮字；結算星星擴充至最多 `20` 顆（雙排顯示）。
- **跨頁一致體驗（P2）**：
  - 設定頁長清單右側補上比例捲動軸；推圖相簿補上左右滑動翻頁；便利貼純文字區自動調降字級防長文裁切；行事曆備忘標題顯示 `(n/20)` 容量與滿額提示。

### 2. 統一 FreeType 向量字型、吉他調音仲裁與便利貼手繪引擎（`v3.0.20r4` 整合）
- **統一中英文 FreeType 向量引擎（`FtFont` + `NotoSansTC`）**：啟用 FreeType CFF/Autohint（`patches/freeink_sdk_freetype.patch`），內嵌 `sticky_cjk.otf`（`2,760,824 B`、`10,258` 字形，衍生自 SIL OFL 1.1 `NotoSansTC-Regular.otf`），結合 PSRAM `CachedFtFont` 與 4×4 Bayer 有序抖動；支援 `/sdcard/fonts/`、`/storage/fonts/` 執行期探索與共用。
- **吉他調音即時 PDM 麥克風仲裁**：`voice_task` 待命擷取自動暫停，解決 PDM 取樣率減半（`7766.6 Hz → 15999.9 Hz`）與電源衝突；將 `ESP_LOGW` 移出臨界區、修正 `50`-hop 校準與 `0..24 dB` 自適應 AGC。
- **便利貼升級（`muse_eink_notes.cpp`）**：手繪線段擴充至 `2048` 筆（`"NIN2"` 格式向下相容 `"NINK"`）、線上共線合併、`[復原]` Undo、`[畫筆/橡皮]`、3 段筆刷與 3 種 NVS 記憶底紋（空白／橫線／點陣），直／橫向等比例映射。

### 3. 穩定性、深眠與注音輸入法 v3.1 底層整併（`v3.0.19 – v3.0.20r3`）
- **深眠時鐘與低功耗電源隔離**：`sticky_env_rtc.c` 將 GT911 RST 與蜂鳴器納入 `kOffRails` 隔離維持低電位；修正深眠羅馬時鐘局部刷屏參數與 RTC `>ds.info` 診斷。
- **並發與資料原子性**：`muse_eink_taurus_chat.cpp` 導入 `TCH6` CRC32 歷史紀錄、`ui_task` 外部更新佇列、`>eink.touch` 狀態同步鎖定；`muse_sticky_push.cpp` 全面改用 `fsync` + `.tmp/.bak` 原子替換；`muse_eink_stocks.cpp` 台股優先走 Yahoo 5m（失敗才回退 TWSE 並設 6 小時 TLS 退避）。

---

## 從原始碼建置（ESP-IDF v6.0.3）

請務必指定 ESP32-S3 與 Sticky 32 MB 預設組態，確保分區與 `partitions_muse_sticky_32mb.csv`（`partition-table @ 0x8000`、`otadata @ 0x15000`、32 MB DIO Flash、Octal PSRAM）一致：

```bash
# 方式 A：下載 / clone 原始碼後先套用 FreeType 補丁，再直接使用 idf.py 建置（預設讀取 version.txt = 3.0.21）
IDF_TARGET=esp32s3 idf.py -DPROJECT_VER=3.0.53 -DSDKCONFIG_DEFAULTS="sdkconfig.defaults;sdkconfig.sticky;devices/sdkconfig.reterminal-sticky" reconfigure
patch -p1 -N -d managed_components/freeink-sdk < patches/freeink_sdk_freetype.patch
IDF_TARGET=esp32s3 idf.py -DPROJECT_VER=3.0.53 -DSDKCONFIG_DEFAULTS="sdkconfig.defaults;sdkconfig.sticky;devices/sdkconfig.reterminal-sticky" build

# 方式 B：使用輔助腳本
./tools/board.sh reterminal-sticky build
```

- **說明**：外網開發請先參閱 [cmake/signing_key.cmake](cmake/signing_key.cmake) 與 `.gitignore`（`*.env`、`muse.env`、`.sdk-token` 已排除）；`dev_signing_key.pem` 為上游公開共用開發測試金鑰，正式商業量產請設 `CONFIG_HOMEHUB_DEV_BUILD=n` 並使用私有金鑰。

## 燒錄方式（`921600` / `1500000` baud）

### 僅更新主程式（同分區表升級，保留 Wi-Fi / 配對 / HA 設定）
```bash
python -m esptool --chip esp32s3 -p <COM_PORT> -b 921600 --before default-reset --after hard-reset write-flash --flash-mode dio --flash-size keep --flash-freq 80m 0x20000 muse-gadget.bin
```

### 完整分區燒錄（新機／跨大版升級建議，不抹除 `0x9000` NVS 設定）
> 特別注意：`otadata` 必須燒錄於 **`0x15000`**（切勿使用舊版 8 MB 分區表之 `0x17000`）。

```bash
python -m esptool --chip esp32s3 -p <COM_PORT> -b 921600 --before default-reset --after hard-reset write-flash --flash-mode dio --flash-size keep --flash-freq 80m 0x0 bootloader.bin 0x8000 partition-table.bin 0x15000 ota_data_initial.bin 0x17000 phy_init_data.bin 0x20000 muse-gadget.bin
```

## 授權條款

- **GitHub 儲存庫根目錄**：**GNU AGPL-3.0**（[licenses/](licenses/)）。
- **上游 `esp32/` Muse Gadget SDK**：**Apache-2.0**。
- **字型資產**：`sticky_cjk.otf` 衍生自 **SIL OFL 1.1** 授權之 `Noto Sans TC`（`NotoSansTC-Regular.otf`）。
