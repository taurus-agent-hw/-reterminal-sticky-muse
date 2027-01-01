# Muse_Sticky (v3.0.53) — reTerminal Sticky Firmware

Single-board, security-hardened, FreeType-powered **Muse Gadget SDK** firmware tailored exclusively for the **Seeed Studio reTerminal Sticky** (ESP32-S3, 32 MB Flash DIO 80 MHz, 8 MB Octal PSRAM, 3.97" 800×480 SSD1677 e-paper, GT911 touch, PCF8563 RTC, SHT40, BQ27220).

> **繁體中文說明**：請參閱 [README_ZH_TW.md](README_ZH_TW.md)。
> **Version History & Release Notes**: See [CHANGELOG.md](CHANGELOG.md) and [../RELEASE_NOTES_v3.0.53.md](../RELEASE_NOTES_v3.0.53.md).
>
> **Previous public GitHub baseline**: [`taurus-agent-hw/-reterminal-sticky-muse`](https://github.com/taurus-agent-hw/-reterminal-sticky-muse) (`v2.9.61`, 79-Patch).
>
> **⚠️ DO NOT FLASH**: **`v2.9.77`** and **`v2.9.83`** have known OOM issues and must not be flashed.

---

## What's New in v3.0.53 (vs v3.0.21)

- **Wall-Clock Deep Sleep & Nighttime Policy (`v3.0.53`)**: Daytime push wake slots (`15 / 30 / 60 min`) align to `:00/:15/:30/:45` and refresh the clock before full-boot sync; nighttime (`23:00–06:59`) updates only the hourly Roman numeral clock with zero Wi-Fi.
- **7-Page Plain-Language Settings (`v3.0.53`)**: Reorganized into 7 categories with unified `深眠定時收推播` and `僅深眠時生效` hints.
- **Standby Stability & Push/Chat Isolation (`v3.0.51–v3.0.52`)**: `NO_LIGHT_SLEEP` guard during battery standby refreshes, `refresh_ms < 15` partial-refresh safeguard, push/chat history slot isolation (`is_push`), unified Markdown subset renderer (`muse_eink_md.h` incl. nested lists), `fit_line()` kinsoku guard, `strlcpy` hardening (`0/0/0/0/0`), `sticky_cjk.otf` `FATAL_ERROR` guard, and `desc[1536]` moved to heap.

### Earlier Foundation (`v3.0.21`)

### 1. Stocks & Quiz Multi-Page Navigation and Overflow Fixes (`v3.0.21`)
- **Stocks Watchlist (`muse_eink_stocks.cpp`)**:
  - Fixed sub-page `◀ 1/N ▶` touch hitboxes (`compute_subpage_nav()`): dedicated `46 px` touch targets for `◀` Prev and `▶` Next plus horizontal swipe gestures (`>= 60 px`).
  - Added an always-available header `+` button (`s_item_count < 20`), eliminating the dead-end where adding a 5th/9th/13th/17th stock became impossible whenever a tab held an exact multiple of 4 items.
  - Added width-safe UTF-8 truncation (`fit_utf8_sized()`) for status bar messages, tab names, and stock names; upgraded cards and detail view to crisp FreeType `draw_text_sized()`; rendered `st.note` in Detail view; added idle background pre-fetch for off-page tickers in the active tab.
- **Quiz App (`muse_eink_quiz.cpp`)**:
  - Expanded bank capacity to `kMaxBanks = 24` (PSRAM, deterministic ID sort) with full pagination (`5` per page portrait, `3` per page landscape), `< 上頁 | 第 p/N 頁 | 下頁 >` footer controls, horizontal swipe, long-press delete confirmation, and Back-to-List navigation from active quizzes.
  - Dynamic multi-tier question font sizing (up to 8 portrait / 6 landscape lines, eliminating silent clipping on 120-char questions), **2×2 landscape grid** for 3–4 options, automatic 2-line wrapping for long options & answer reveals, and up to `20` stars in two rows on the completion screen.
- **Cross-App UX Consistency (`v3.0.21`)**:
  - Vertical proportional scrollbar on overflow Settings pages (`muse_eink_settings.cpp`), horizontal swipe pagination in Push Album (`muse_eink_toolbox.cpp`), auto-downsizing text display in Notes (`muse_eink_notes.cpp`), and `(n/20)` quota feedback on Calendar memo edits (`muse_eink_calendar.cpp`).

### 2. Unified FreeType Vector Font Engine, Tuner Arbitration & Sticky Notes Upgrade (`v3.0.20r4`)
- Enabled FreeType (`FtFont`, CFF, autohinting via `patches/freeink_sdk_freetype.patch`) with embedded `sticky_cjk.otf` (`2,760,824 B`, `10,258` glyphs derived from SIL OFL 1.1 `NotoSansTC-Regular.otf`), PSRAM `CachedFtFont`, 4×4 Bayer dithering, and `/sdcard/fonts` + `/storage/fonts` discovery.
- Guitar Tuner exclusive PDM mic pause (`muse_voice_set_mic_paused`) fixing half-rate DMA contention (`7766.6 Hz → 15999.9 Hz`), spinlock log panic fix, accurate `50`-hop sample-rate calibration, and `0..24 dB` AGC.
- Sticky Notes expanded from `256 → 2048` ink segments (`"NIN2"` + backward-compatible `"NINK"`), online collinear merging, Undo, Eraser, 3 brush sizes, and 3 persisted background guides.

### 3. Deep-Sleep, Concurrency & Storage Integrity (`v3.0.19 – v3.0.20r3`)
- Hardware pin isolation (`GPIO41` / `GPIO48`) during RTC deep sleep (`sticky_env_rtc.c`) and `>ds.info` diagnostics; Yahoo 5m primary + 6h TWSE TLS backoff in Stocks; `TCH6` CRC32 chat history, `ui_task` serialized RPC updates, atomic `fsync` + `.tmp/.bak` writes in `muse_sticky_push.cpp`, and `apply_orientation()` clip-rect reset.

---

## Flashing (`921600` / `1500000` baud)

### App-Only Upgrade (same partition layout; preserves NVS / Wi-Fi / pairing / HA)
```bash
python -m esptool --chip esp32s3 -p <COM_PORT> -b 921600 --before default-reset --after hard-reset write-flash --flash-mode dio --flash-size keep --flash-freq 80m 0x20000 muse-gadget.bin
```

### Multi-Partition Flash (recommended when upgrading older `v2.9.x` / `v3.0.1` units; preserves `0x9000` NVS)
> Note: `ota_data_initial.bin` MUST be flashed at **`0x15000`** (never `0x17000` from 8 MB tables).

```bash
python -m esptool --chip esp32s3 -p <COM_PORT> -b 921600 --before default-reset --after hard-reset write-flash --flash-mode dio --flash-size keep --flash-freq 80m 0x0 bootloader.bin 0x8000 partition-table.bin 0x15000 ota_data_initial.bin 0x17000 phy_init_data.bin 0x20000 muse-gadget.bin
```

## Build from Source (ESP-IDF v6.0.3)

```bash
# After cloning from GitHub, populate managed_components once, apply FreeType patch, then build:
IDF_TARGET=esp32s3 idf.py -DPROJECT_VER=3.0.53 -DSDKCONFIG_DEFAULTS="sdkconfig.defaults;sdkconfig.sticky;devices/sdkconfig.reterminal-sticky" reconfigure
patch -p1 -N -d managed_components/freeink-sdk < patches/freeink_sdk_freetype.patch
IDF_TARGET=esp32s3 idf.py -DPROJECT_VER=3.0.53 -DSDKCONFIG_DEFAULTS="sdkconfig.defaults;sdkconfig.sticky;devices/sdkconfig.reterminal-sticky" build
```

- `dev_signing_key.pem` is the upstream shared development test key ([cmake/signing_key.cmake](cmake/signing_key.cmake)). For production releases set `CONFIG_HOMEHUB_DEV_BUILD=n` with a private signing key. `.gitignore` excludes `*.env`, `muse.env`, and `.sdk-token`.

## License

- **Repository Root**: **GNU AGPL-3.0** (`licenses/`).
- **Upstream `esp32/` Muse Gadget SDK**: **Apache-2.0**.
- **`sticky_cjk.otf`**: Derived from `Noto Sans TC` under **SIL Open Font License 1.1**.
