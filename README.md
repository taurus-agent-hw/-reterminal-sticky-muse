# Muse_Sticky (v3.0.53) — reTerminal Sticky Firmware

[![CodeCraft Hub](https://img.shields.io/badge/CodeCraft%20Hub-Muse__Sticky-blue)](https://codecraft.seeed.cc/hub/view-application/14295-muse_sticky)
[![Buy Me A Coffee](https://img.shields.io/badge/Buy%20Me%20A%20Coffee-taurus.lhw-FFDD00?style=flat&logo=buy-me-a-coffee&logoColor=black)](https://buymeacoffee.com/taurus.lhw)
[![Release](https://img.shields.io/badge/Release-v3.0.53-green)](https://github.com/taurus-agent-hw/-reterminal-sticky-muse/releases/tag/v3.0.53)
[![License: AGPL v3](https://img.shields.io/badge/License-AGPL%20v3-blue.svg)](LICENSE)

Single-board, slimmed, security-hardened, and FreeType-powered **Muse Gadget SDK** firmware tailored exclusively for the **Seeed Studio reTerminal Sticky** (ESP32-S3, 32 MB Flash DIO 80 MHz, 8 MB Octal PSRAM, 3.97" 800×480 SSD1677 4-gray e-paper, GT911 touch, PCF8563 RTC, SHT40, BQ27220, PDM mic, microSD).

> **繁體中文說明**：請參閱 [README_ZH_TW.md](README_ZH_TW.md)｜**Release Notes**：[RELEASE_NOTES_v3.0.53.md](RELEASE_NOTES_v3.0.53.md)｜**Changelog**：[esp32/CHANGELOG.md](esp32/CHANGELOG.md)
>
> **Legacy Versions & FlashKits**: Archived under [`archive/v2.9.x/`](archive/v2.9.x/) and [`archive/v3.0.2x/`](archive/v3.0.2x/).
>
> **⚠️ DO NOT FLASH**: **`v2.9.77`**, **`v2.9.83`**, and mislabeled `v2.9.42base` builds (`pdca348`/`pdca366`/`pdca369`).

## What's New in v3.0.53

- **Toolchain & App Slot**: Built with **ESP-IDF v6.0.3** (`Dec 31 2026 18:48:47`). `muse-gadget.bin` is **`6,230,016 B` (`0x5f1000`, 15% free in `0x700000`)**, `esp_app_desc_t` version **`3.0.53+nogit`**.
- **Wall-Clock Aligned Deep Sleep & Nighttime Policy (`v3.0.53`)**:
  - Daytime (`07:00–22:59`) push-wake intervals (`15 / 30 / 60 min`) align to wall-clock marks (`:00 / :15 / :30 / :45`).
  - Nighttime (`23:00–06:59`) updates only the hourly Roman numeral clock at `HH:00:02` with zero Wi-Fi connection.
  - `sticky_deep_sleep_clock_boot()` now refreshes the clock *before* evaluating daytime Wi-Fi push sync, eliminating missed hourly ticks.
- **7-Page Plain-Language Settings Reorganization (`v3.0.53`)**:
  - Top-level categories: **網路與帳號**, **畫面與外觀**, **睡眠與省電**, **聲音與勿擾**, **鍵盤與輸入**, **環境與感測器**, **電池與系統**.
  - Merged scheduled network mode and battery wake interval into a single **深眠定時收推播** selector (`關閉(最省電)` / `每 15 分(白天)` / `每 30 分(白天)` / `每 60 分(白天)`), with `僅深眠時生效` hints when `僅淺睡(不斷線)` is active.
  - Removed duplicate `清除歷史紀錄` on the Settings home screen and moved buzzer/DND into `聲音與勿擾`.
- **Battery-Eco Standby Fix (`v3.0.52`) & Push/Chat Isolation (`v3.0.51`)**:
  - Temporarily elevates PM tier from `0` to `1` (`ESP_PM_NO_LIGHT_SLEEP`) during battery Stage 1 standby refreshes with a `refresh_ms < 15` partial-refresh guard (`board_reterminal_sticky_eink.cpp`).
  - Completely isolates pushed cards from chat slots (`is_push`), unifies Markdown rendering (`muse_eink_md.h` incl. `H1–H3`, `**bold**`, `*italic*`, `***bold+italic***`, nested bullets/numbered lists, `> quote`, `---`, `` `code` ``, `~~strike~~`, `[link](url)`), adds `fit_line()` kinsoku punctuation rules, upgrades remaining `strncpy()` calls to `strlcpy()` (`0/0/0/0/0` unsafe C APIs), adds a CMake `FATAL_ERROR` guard for `sticky_cjk.otf`, and moves `noise_control.cpp` `desc[1536]` to heap (`-1,536 B` stack peak).
- **Verified on Dual Devices**: `MuseGadget-Disp-3D8250` (`v3.0.53+nogit`, `hatch: Connected`, `link: Online`, LittleFS `mounted=true`, FreeType CFF enabled).

## Real-Device Screenshots (`eink.snap`, 480×800 / 800×480)

### Hardware Photo

<p align="center">
  <img src="assets/Muse_Sticky_Real_Device_Showcase.jpg" alt="Muse Sticky Real Device Showcase" width="320">
</p>

### Live E-Paper Captures (`v3.0.53`, FreeType `NotoSansTC` Vector Font)

| Home (`v3.0.53`) | 2027 Happy New Year Push Image | Toolbox (12 Apps) | 7-Page Settings (`v3.0.53`) |
| :---: | :---: | :---: | :---: |
| ![Home v3.0.53](assets/screens/sticky_home_v3053.png) | ![2027 Happy New Year](assets/screens/sticky_2027_newyear.png) | ![Toolbox v3.0.53](assets/screens/sticky_toolbox_v3053.png) | ![Settings v3.0.53](assets/screens/sticky_settings_v3053.png) |

| Markdown & Push History | Portrait Zhuyin IME | Games Center (6 Games) | Quiz (`今日小挑戰`) |
| :---: | :---: | :---: | :---: |
| ![Markdown History](assets/screens/sticky_markdown_history.png) | ![Zhuyin IME Portrait](assets/screens/sticky_chat_ime_portrait_v3053.png) | ![Games Center](assets/screens/sticky_games_v3053.png) | ![Quiz](assets/screens/sticky_quiz_v3053.png) |

| Sticky Notes (4 Cards) | Stocks (`1/2`) | Stocks (`2/2` & Add) | Home Assistant (2×2) |
| :---: | :---: | :---: | :---: |
| ![Sticky Notes](assets/screens/sticky_notes_v3053.png) | ![Stocks p1](assets/screens/sticky_stocks.png) | ![Stocks p2](assets/screens/sticky_stocks_p2.png) | ![Home Assistant](assets/screens/sticky_home_assistant.png) |

<p align="center">
  <img src="assets/screens/sticky_calendar_landscape.png" alt="Landscape Lunar Calendar" width="640"><br>
  <sub>Landscape Lunar Calendar (800×480, solar terms, holidays, SHT40 temp/humidity)</sub>
</p>

> *Note: All 13 screenshots above are live `eink.snap` captures directly from reTerminal Sticky hardware (`sticky_settings_v3053.png` has home Wi-Fi SSID & LAN IP redacted). Earlier simulator files remain untouched under `assets/` only for CodeCraft Hub (`codecraft-app.json`) compatibility.*

## Key Milestones (`v2.9.61` → `v3.0.53`)

| Version | Highlights |
| --- | --- |
| **v3.0.53** *(Latest)* | Wall-clock aligned deep-sleep wakeups, nighttime hourly Roman clock (zero Wi-Fi), 7-page plain-language Settings reorganization. |
| **v3.0.51 – v3.0.52** | Battery-Eco Stage 1 `NO_LIGHT_SLEEP` refresh guard, push/chat history slot isolation, unified Markdown with nested lists, `fit_line()` kinsoku guard, `strlcpy` hardening (`0/0/0/0/0`), `desc[1536]` heap move. |
| **v3.0.46 – v3.0.50** | Immediate SD archival for `display.text`, unified RAM/SD history index, `sd_worker` Dekker `seq_cst` barrier, `TCH7` commit-before-clear dirty flag, Stage 1 SHT40 5-min sampling & hourly weather update. |
| **v3.0.32 – v3.0.45** | Restored FreeType CFF (`FREEINK_FONT_ENABLE_CFF=1`), `owner_data.c` LittleFS safety guard, device-side Markdown subset renderer (`muse_eink_md.h`), UX-2 inline `.g4` push image viewer, dual-slot `TCH7` codec, `muse_nvs_store` secret mirror guard. |
| **v3.0.21 – v3.0.24** | Split-partition LittleFS on `"apps"` (`0x1000000`) protecting raw `"storage"` (`0x1800000`), Stocks/Quiz multi-page pagination & 2×2 landscape options, FreeType `sticky_cjk.otf` vector engine, PDM tuner arbitration. |
| **v2.9.94 – v2.9.103** | Single-board slimming (-40.3%), `0x15000` `ota_data` safety lock, Zhuyin IME `B233`, YIN guitar tuner, concentric arc Wi-Fi badge, BT modem sleep. |
| **v2.9.61** *(Baseline)* | Initial public 79-patch baseline. |

## Flashing (`460800` / `921600` baud)

Download prebuilt binaries from [Releases (`v3.0.53`)](https://github.com/taurus-agent-hw/-reterminal-sticky-muse/releases/tag/v3.0.53) (`muse-gadget-v3.0.53-bin.zip`).

### Recommended: Safe 2-File USB Upgrade (preserves NVS / Wi-Fi / HA / pairing / `ota_1` / `chat_hist` / `apps` / `storage`)
```bash
python -m esptool --chip esp32s3 -p <COM_PORT> -b 460800 --before default-reset --after hard-reset \
  write-flash --flash-mode dio --flash-freq 80m --flash-size keep \
  0x15000 ota_data_initial.bin \
  0x20000 muse-gadget.bin
```

### App-Only Upgrade (same partition table & `ota_0` already active)
```bash
python -m esptool --chip esp32s3 -p <COM_PORT> -b 921600 --before default-reset --after hard-reset \
  write-flash --flash-mode dio --flash-freq 80m --flash-size keep \
  0x20000 muse-gadget.bin
```

### Full Flash (blank or first-time setup — `ota_data_initial.bin` MUST be at `0x15000`)
```bash
python -m esptool --chip esp32s3 -p <COM_PORT> -b 460800 --before default-reset --after hard-reset \
  write-flash --flash-mode dio --flash-freq 80m --flash-size keep \
  0x0 bootloader.bin 0x8000 partition-table.bin 0x15000 ota_data_initial.bin 0x17000 phy_init_data.bin 0x20000 muse-gadget.bin
```

## Build from Source (ESP-IDF v6.0.3)

```bash
cd esp32
IDF_TARGET=esp32s3 idf.py -DPROJECT_VER=3.0.53 \
  -DSDKCONFIG_DEFAULTS="sdkconfig.defaults;sdkconfig.sticky;devices/sdkconfig.reterminal-sticky" reconfigure
patch -p1 -N -d managed_components/freeink-sdk < patches/freeink_sdk_freetype.patch
IDF_TARGET=esp32s3 idf.py -DPROJECT_VER=3.0.53 \
  -DSDKCONFIG_DEFAULTS="sdkconfig.defaults;sdkconfig.sticky;devices/sdkconfig.reterminal-sticky" build
```

- Set your SDK token via `>sdk_token=mgst_...` over serial (obtain from [gadgets.muse.ai](https://gadgets.muse.ai/settings/sdk-tokens)).
- Prebuilt release binaries use the shared development signing key (`dev_signing_key.pem`, no eFuse blown). For production HTTPS OTA, build locally with your private key (`CONFIG_HOMEHUB_DEV_BUILD=n`).

## v3.0.53 Binary Checksums ([SHA256SUMS_v3.0.53.txt](SHA256SUMS_v3.0.53.txt))

| File | Offset | Size (B) | SHA-256 |
| --- | --- | ---: | --- |
| `muse-gadget-v3.0.53-bin.zip` | — | 4,740,417 | `00828ad9788ff43bd8652e014bbce28950eb819664a50e87cb6205218512fec0` |
| `Muse_Sticky_v3.0.53_Core_Source_Lite.zip` | — | 3,782,535 | `cef5973e6fe45fb242d02520126b579f17c80dc471951cce4c2c4a2a1dbd6c58` |
| `bootloader.bin` | `0x0` | 20,208 | `3194da02860724149042ebe91d609d9cc652fb3299246bec3a28924c41d18e16` |
| `partition-table.bin` | `0x8000` | 3,072 | `7d25daed99ba5facf3fa4d8e863d4a2e7c29ffa6bf934ad2dd78c67ce6f4c779` |
| `ota_data_initial.bin` | `0x15000` | 8,192 | `7d2c7ac4888bfd75cd5f56e8d61f69595121183afc81556c876732fd3782c62f` |
| `phy_init_data.bin` | `0x17000` | 144 | `6ab5d4967e217525a869b23b4a6cb737bed91ca56d793d58474d168464eec1dd` |
| `muse-gadget.bin` | `0x20000` | 6,230,016 | `2572abfb6f0d32abcacd2c7cb52f3db4ded0bc44b618a4123c54932ff9d58591` |

## Repository Layout

- `esp32/` — Active ESP-IDF `v6.0.3` firmware source (`version.txt = 3.0.53`, `CHANGELOG.md`, `devices/guides/reterminal-sticky.md`).
- `assets/screens/` — Real device `eink.snap` captures (Home, Markdown, Stocks, HA, Landscape Calendar).
- `archive/v2.9.x/` — Archived legacy `v2.9.x` FlashKit, patches, and release notes.
- `archive/v3.0.2x/` — Archived `v3.0.20–v3.0.25` release notes and audit reports.

## Companion Module: Sticky Zhuyin IME

- [`taurus-agent-hw/sticky-zhuyin-ime`](https://github.com/taurus-agent-hw/sticky-zhuyin-ime) — Zhuyin IME engine synced with `Muse_Sticky`.

## License

- **Repository Root**: **GNU AGPL-3.0** (`LICENSE`).
- **Upstream `esp32/` Muse Gadget SDK**: **Apache-2.0**.
- **Embedded `sticky_cjk.otf`**: Derived from `Noto Sans TC` (**SIL OFL 1.1**).
- **Companion `sticky-zhuyin-ime`**: **MIT**.

---

## Support & Dev Log / 贊助與開發隨筆

[![Buy Me A Coffee](https://img.shields.io/badge/Buy%20Me%20A%20Coffee-Support%20taurus.lhw-FFDD00?style=for-the-badge&logo=buy-me-a-coffee&logoColor=black)](https://buymeacoffee.com/taurus.lhw)

- 繁體中文（方格子 vocus）：[把像素風 Muse 養進桌面電子紙：從一句玩笑話到破百次迭代的 Vibe Coding](https://vocus.cc/article/6b24009ffd897800010f229c)
- Bilingual EN/ZH（Substack）：[Bringing Pixel Muse to My Desk: Over 100 Vibe Coding Iterations Later](https://taurusliang.substack.com/p/bringing-pixel-muse-to-my-desk-over)
