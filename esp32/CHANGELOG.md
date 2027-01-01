## v3.0.50 (2026-12-31)
- **Chat History Reply Fix**: Prevent `history_update_latest_reply()` and `apply_ext_chat_msg_on_ui()` from dropping replies matching the stale `s_last_captured_reply` when the latest history turn has an empty `reply_text`; clear `s_last_captured_reply` on `history_push_user()`.
- **Toolbox Footer Cleanup**: Removed the redundant bottom-left `切換系統` legend dot and label from page 1 of Toolbox (`muse_eink_toolbox.cpp`).
- **Deep-Sleep Roman Clock Refresh Guard**: Retry `FULL_REFRESH` once if Stage 1→2 sleep transition completes abnormally fast (`< 200 ms`), and add `150 ms` settle after `draw()` plus `50 ms` after `s_display.deepSleep()` before cutting `PIN_EP_PWR_EN`.

## v3.0.49 (2026-12-30)
- **Stage 1 Standby SHT40 Sampling**: Sample SHT40 immediately before screen redraw and keep a 5-minute background sensor log (`tm_min % 5 == 0`), eliminating redundant 10-second USB and 1-minute battery standby I2C polls.
- **Stage 1 Hourly Weather Update**: Trigger `weather_tick()` at the top of the hour (`tm_min == 0`) during Stage 1 light standby (`s_dark`) and refresh the sleep screen once async weather data arrives (up to 60 s wait window).
- **Maintainability (Audit Cycle 29, Dim 5)**: Deduplicated `draw_vec_refresh()` across `muse_eink_ha.cpp`, `muse_eink_stocks.cpp`, and `muse_eink_weather.cpp` into `muse_eink_priv.h` with null-target guard; removed stray `muse_sd_worker.cpp.orig`.

# Changelog — Muse_Sticky (reTerminal Sticky)

## v3.0.48 (2026-12-30)
- **Standby hourly Roman clock (`muse_eink_ui.cpp`)**: In Stage 1 light standby when `ds_style==1` and `ds_clock_cadence==0`, skip mid-hour per-minute redraws and only perform a clean refresh at `tm_min == 0`.
- **Deep-sleep hourly Roman clock (`muse_eink_ui.cpp`)**: Gate `temp_changed` and `batt_changed` on `per_min &&` so hourly mode strictly redraws only on hour/day rollover instead of reacting to mid-hour temperature or battery drift.

## v3.0.47 (2026-12-30)
- **Line wrap (`muse_eink_ui.cpp`)**: Update `fit_line()` to record break candidates after CJK/fullwidth UTF-8 characters (`step >= 3`), fixing orphaned ASCII words (e.g. `Markdown` alone on a line) in mixed CJK+English history text.
- **Chat/History (`muse_eink_taurus_chat.cpp`)**: Align copy-handler SD index (`s_hist_view_idx`, matching `draw()`), include `sd_chat_idx_count()` in `taurus_chat_handle_key()`, sync `s_last_captured_reply`/`s_last_sent` on `display.text`, and archive pushed text immediately via `sd_archive_latest_if_ready()`.
- **Dim 4 (`board_reterminal_sticky_eink.cpp`)**: Log `ESP_LOGW` and schedule a clean retry if `FULL_REFRESH` returns abnormally fast (`< 200 ms`) (Cycle 28).

## v3.0.46 (2026-12-30)
- **Dim 1 (`muse_sd_worker.cpp`)**: Release queue `s_q` and allow retry when `xTaskCreatePinnedToCore()` fails (Cycle 25).
- **Dim 2 (`muse_eink_taurus_chat.cpp`)**: Clear `s_hist_dirty` / `s_hist_dirty_since_us` only after `TCH7` commit header write succeeds, with debounce backoff retry on failure (Cycle 26).
- **Dim 3 (`muse_sd_worker.cpp`)**: Add Dekker `std::memory_order_seq_cst` barrier between `sd_worker_task()` and `muse_sd_worker_quiesce()` to prevent cross-core TOCTOU races before SD unmount or deep sleep (Cycle 27).

## v3.0.45 (2026-12-30)

- **P1 Fixes**: `N-01` (erase both TCH7 Ping-Pong slots, reset generation/active_slot, and remove SD chat index on clear), `N-02` (persist `src`/`lay`/`seq`/`img` in SD `chat.jsonl` with 16 KB line cap and legacy inference), `N-03` (wire `muse_sd_worker_resume()` on sleep abort and wake).
- **Security & Build Hygiene**: Applied `cycle24_dim6_nvs_secret_mirror_guard.patch` (exclude sensitive credential keys from `ms_comm` mirror, `secure_zero` stack buffers, reject overlong NVS keys), removed stray `muse_eink_toolbox.cpp.orig`, removed obsolete `CONFIG_MUSE_CJK_HD_16=y` from `sdkconfig.sticky`.
- **Stability & UX**: `R-01` (`initStreamFile()` recursive mutex), `N-04` (photo-frame clock `ds_style==2` per-minute tick), `N-05` (clear expired toast during `s_dark`), `N-07` (guard `taurus_chat_close()` against SD index wrapping into RAM ring), `N-08` (align `kb_cand` UI cycle to `3–8`).

## v3.0.25 (2026-12-28)
- 彙整 **23 份原子補丁**：交接清單 9 份（P1-1 ～ P2-9 全部完成）＋系統基本功盤點 12 份（Cycle 1 & 2）＋硬體 I/O 與記憶體架構專項優化 2 份（`perf01` EPD 雙緩衝非同步 DMA 管線／`-O2` 轉置／快刷冗餘寫入略過、`perf02` 對話靜態 PSRAM 暫存池消除每 tick 配置）。
- 新增 `tools/check_fw_commit_sync.py` 驗證無 `.git` 環境之 `PROJECT_VER`／`MUSE_GIT_COMMIT` 同步。
- 本沙盒無 ESP-IDF `v6.0.3` 工具鏈，僅交付完整補丁包與已整併原始碼，需於本機編譯產生 `.bin`。

All notable firmware releases and comparisons from the `v2.9.61` GitHub baseline and `v2.9.103` field units through **`v3.0.24`**.

---

## [v3.0.24] — 2026-12-28

### Fixed
- **Split-Partition Safe Storage (`sticky_flash_assets.h`, `muse_sticky_push.cpp`)**: Mounted LittleFS `/storage` on the unused `"apps"` partition (`2 MB @ 0x1000000`) and kept `"storage"` (`8 MB @ 0x1800000`) strictly read-only raw, preventing LittleFS formatting/writes from corrupting CrossPlay r148's raw `1AFT` CJK font (`0x1860000`, CRC32 `0x57917d36`).
- **Asset Safety**: Verified dual-boot `ota_1` (`CrossPlay r148 @ 0x820000`), `sticky_zhuyin_dict.bin` (`0x1820000`), `sticky_cjk_tc_mirror.bin` (`0x1860000`), and `taurus_ime_v2.bin` (`0x1d00000`) remain intact after cold boot and `APPS_IS_LITTLEFS=True` / `STORAGE_IS_LITTLEFS=False`.

---

## [v3.0.23] — 2026-12-27

### Fixed
- **Deep Sleep, Wake & Power-Saving**: Resolved dual `esp_pm_configure()` CPU-lock bug, `ds_sleeping_banner` masking in sub-apps/Settings, landscape wake orientation bug, `GPIO9==1` wake race, missing BQ27220 `0x06` battery temperature read (`sticky_bq27220.h`), `ds_mode`/`ds_sync_mode` label mismatches, missing GPIO2/3/18 isolation & SD unmount, and 1 s idle wakes (`board_reterminal_sticky.c`, `sticky_env_rtc.h/.c`, `muse_input.h/.c`, `muse_eink_ui.cpp`).

---

## [v3.0.22] — 2026-12-27

### Fixed
- **v3.0.21 Audit Remediation**: Addressed P0/P1/P2 findings from `AUDIT_REPORT_v3.0.21.md` (FreeInk dependency/build metadata, Stocks/Quiz/Notes/Calendar/Settings/Tuner/Weather/Games/HA/Chat hardening and `stocks.op` / `quiz.op` fixes).

---

## [v3.0.21] — 2026-12-27

### Added
- **Stocks (`muse_eink_stocks.cpp`)**: Header `+` quick-add icon (accessible even on full 4-slot sub-pages when total count < 20), horizontal swipe sub-page navigation, background pre-fetch for off-page tickers in the active tab, and Detail view `st.note` display.
- **Quiz (`muse_eink_quiz.cpp`)**: Full Bank List pagination (`kMaxBanks = 24`, sorted IDs, 5/page portrait, 3/page landscape) with footer `< 上頁 | 第 p/N 頁 | 下頁 >` controls and horizontal swipe; long-press bank deletion confirmation (`[取消刪除 / 確認刪除]`); Back-to-List navigation during quizzes; adaptive multi-tier question font sizing (portrait up to 8 lines, landscape up to 6 lines); landscape **2×2 grid** options with 2-line wrapping; completion screen supporting up to `20` stars across 2 rows.
- **Shared Typography Helpers (`muse_eink_priv.h`, `muse_eink_fonts.cpp`)**: `line_height_sized()`, `fit_utf8_sized()`, `count_wrapped_sized()`, and unified `wrap_sized_impl()`.
- **Settings / Album / Notes / Calendar**: Proportional right-edge scrollbar in overflowing Settings pages; horizontal swipe pagination in Push Album; auto-downsizing text rendering in Notes (`26→20→16 px`); Calendar memo `(n/20)` / overwrite-oldest prompt and auto-shrinking memo wrap.

### Fixed
- **Stocks Sub-Page `<` Hitbox Bug**: `compute_subpage_nav()` aligns `◀` / `▶` touch boxes with drawn triangle positions (`◀` no longer jumps forward).
- **Stocks Full-Tab Add Lockout**: Removing dependency on having `< 4` visible cards on the active page to show an add trigger.
- **Stocks & Quiz Text Collisions**: Width-clamped status bar strings, tab labels, card company names, Quiz list titles, option buttons, and answer-reveal footers.
- **Quiz Landscape Row Drop**: Fixed `bcnt >= 5` row height jump (`78 → 82 px`) that previously dropped landscape list capacity from 4 down to 3 cards with no pagination.

---

## [v3.0.20r4] — 2026-12-27

### Added & Fixed
- **Unified FreeType Vector Font Engine (`FtFont` + `NotoSansTC`)**: Enabled CFF & autohinting in `freeink-sdk` (`patches/freeink_sdk_freetype.patch`), embedded `sticky_cjk.otf` (`2,760,824 B`, `10,258` glyphs), PSRAM glyph cache `CachedFtFont` + 4×4 Bayer dithering, and `/sdcard/fonts` + `/storage/fonts` discovery + `>eink.ls=`.
- **Guitar Tuner PDM Arbitration & Calibration (`muse_voice.c`, `muse_audio.c`, `muse_eink_tuner.cpp`)**: Exclusive pause of `voice_task` `idle_capture()` during tuner mic use (`7766.6 Hz → 15999.9 Hz`), fixed `ensure_open()`, moved `ESP_LOGW` out of `portENTER_CRITICAL`, fixed `50`-hop rate measurement (`cal_hops == 51`), adaptive `0..24 dB` AGC, `1200 ms` task join wait.
- **Sticky Notes Upgrades (`muse_eink_notes.cpp`)**: `256 → 2048` ink strokes (`"NIN2"` format + `"NINK"` read compat), online collinear merge, Undo (`[復原]`), Eraser (`[畫筆/橡皮]`), 3 brush thicknesses, 3 NVS paper guides, proportional Portrait↔Landscape coordinate mapping.

---

## [v3.0.20r3] — 2026-12-26

### Fixed
- **Concurrency & Atomicity**: Thread-safe `muse_clock_get()`, ESP-NOW strict MAC/turn/undo guards (`muse_eink_games.cpp`), atomic `fsync` + `.tmp/.bak` file replacements & LEDC generation guard (`muse_sticky_push.cpp`).
- **IME & USB Test Sync**: `TCH6` CRC32 history, `ui_task` queued external mutations, `Viterbi` header bounds checks, `>eink.touch` `s_touch_processing` + navigation sync fixing dropped keystrokes and Settings→orientation clipping.

---

## [v3.0.20 / v3.0.20r2] — 2026-12-26

### Fixed
- **Deep Sleep & Pin Isolation**: Moved GT911 RST (`GPIO41`) and buzzer (`GPIO48`) to `kOffRails` (`OUTPUT LOW` + `gpio_hold_en`), fixed `setCustomLUT(false)` NULL deref on wake, added `>ds.info` RTC diagnostics.
- **Network & NVS Safety**: Offloaded Weather NVS saves from PSRAM stack to internal-RAM `ui_task`; Stocks TW switched primary to Yahoo Finance 5m with 6-hour backoff on `mis.twse.com.tw`.

---

## [v3.0.19] — 2026-12-25

### Added & Fixed
- Added `quiz.op` & `stocks.op` v2 RPCs; unified 32 MB Sticky `sdkconfig` defaults; fixed `taurus_viterbi_ime.h` / `sticky_keyboard.h` OOB issues, `SZHY` dict magic, 102 KB stack allocation in chat clear, HA `cam_gray` UAF, and BQ27220 battery read retries.

---

## [v3.0.1] / [v2.9.94 – v2.9.103] / [v2.9.61]
- **`v2.9.103`** *(Field baseline on secondary device prior to v3.0.21)*: Pre-`eink.touch`/`eink.snap`, pre-`quiz.op` v2, bitmap CJK 16/22 fonts, legacy 256-seg RAM Notes, unpaginated Stocks/Quiz edges.
- **`v2.9.94`**: Single-board slimming (-40.3%), zero unsafe C APIs, BT modem sleep, Wi-Fi arc badge.
- **`v2.9.61`**: Previous public GitHub baseline (`taurus-agent-hw/-reterminal-sticky-muse`).
