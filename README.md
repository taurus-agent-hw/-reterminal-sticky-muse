# Muse_Sticky (v2.9.94) — reTerminal Sticky Firmware

[![CodeCraft Hub](https://img.shields.io/badge/CodeCraft%20Hub-Muse__Sticky-blue)](https://codecraft.seeed.cc/hub/view-application/14295-muse_sticky)
[![Buy Me A Coffee](https://img.shields.io/badge/Buy%20Me%20A%20Coffee-taurus.lhw-FFDD00?style=flat&logo=buy-me-a-coffee&logoColor=black)](https://buymeacoffee.com/taurus.lhw)
[![Release](https://img.shields.io/badge/Release-v2.9.94-green)](https://github.com/taurus-agent-hw/-reterminal-sticky-muse/releases/tag/v2.9.94)
[![License: AGPL v3](https://img.shields.io/badge/License-AGPL%20v3-blue.svg)](LICENSE)

Single-board, slimmed, and security-hardened **Muse Gadget SDK** firmware tailored exclusively for the **Seeed Studio reTerminal Sticky** (ESP32-S3, 32 MB Flash DIO 80 MHz, 8 MB Octal PSRAM, 3.97" 800×480 SSD1677 e-paper, GT911 touch, PCF8563 RTC, SHT40, BQ27220).

> **繁體中文說明**：請參閱 [README_ZH_TW.md](README_ZH_TW.md)｜**Release Notes**：[RELEASE_NOTES_v2.9.94.md](RELEASE_NOTES_v2.9.94.md)
>
> **Previous public GitHub baseline**: [`taurus-agent-hw/-reterminal-sticky-muse`](https://github.com/taurus-agent-hw/-reterminal-sticky-muse) (`v2.9.61`, 79-Patch).
>
> **⚠️ DO NOT FLASH**: **`v2.9.77`** and **`v2.9.83`** have known OOM issues and must not be flashed.

## What's New in v2.9.94

- **Toolchain & Memory Gate**: Built with **ESP-IDF v6.0.3** (`xtensa-esp-elf/esp-15.2.0_20251204`). `muse-gadget.bin` is **`3,805,184 B` (`0x3a1000`)**, leaving **`48%` (`0x35f000`) free** in the `0x700000` app slot (**128 KB smaller** than `v2.9.93`). Memory gate **PASS** (`flash_mode=DIO`, `IRAM_seg4=93,700 B`, `DRAM_seg1=0x3fc9ba00`).
- **Single-Board Slimming (-40.3%)**: Pruned 211 obsolete/non-Sticky files (`34.41 MB → 20.55 MB`) plus 6 unreferenced non-Sticky partition/sdkconfig files (`partitions_c3_oled_042.csv`, `partitions_cyd_4mb.csv`, `partitions_mosaico_vibe2.csv`, `partitions_opengnd_sku01.csv`, `partitions_waveshare_c6_lcd_147.csv`, `sdkconfig.defaults.esp32c61`). Retained **Chinese + English fonts only** (CJK 16 / HD 16 / HD 22 + Latin) and preserved `esp32/components/muse_apps/` for future expansion.
- **Zero Unsafe C APIs**: Replaced all `strcpy`, `strcat`, `sprintf`, and `atoi` calls across `main/` and `components/muse/` with bounded equivalents (`strlcpy`, `snprintf`, `strtol`, `strtoul`). Verified **0/0/0/0/0** unsafe calls (the single `gets(` regex hit is a prose comment in `muse_app_view.h:36`).
- **Power & UI Fixes**: Includes `pdca317` (`CONFIG_BT_CTRL_MODEM_SLEEP=y`, `MODE_1`, `CONFIG_ESP_WIFI_SLP_IRAM_OPT=n`), `pdca312` concentric arc Wi-Fi badge (`draw_wifi_badge`), and `pdca315` dual power-save settings (`每小時(極致省電)` / `靜默聯網(無觸控)`).
- **Security Note on `dev_signing_key.pem`**: Verified intentionally committed upstream public shared development key referenced by `sdkconfig.defaults` (`SHARED DEV KEY checked into the repo`). Do **not** replace it with production keys; `.gitignore` now also excludes `*.env`, `muse.env`, and `.sdk-token`.

## Changelog Digest (`v2.9.61` → `v2.9.94`)

Summary of key milestones since the previous public GitHub release (`v2.9.61`, 79-Patch):

| Version Range | Key Functional & Architectural Updates |
| --- | --- |
| **v2.9.94** *(Latest)* | Single-board slimming (-40.3%, 217 obsolete/non-Sticky files removed), zero unsafe C APIs (0/0/0/0/0), `pdca317` BT modem sleep, `pdca312` concentric arc Wi-Fi badge, `pdca315` dual power-save modes; `muse-gadget.bin` reduced by 128 KB (`0x3a1000`, 48% free). |
| **v2.9.91 – v2.9.93** | Concentric arc Wi-Fi status icon (`draw_wifi_badge`), dual-mode deep-sleep clock & silent Wi-Fi wake power optimization, hourly ultra-low-power setting, and consolidated PDCA #306–#315 regressions. |
| **v2.9.88 – v2.9.90** | Restored A96 calendar UI (`v2.9.90`), dynamic color-temperature bar & camera preview, 8-slot serial layout, and removal of legacy photo-frame branch (`v2.9.88`). |
| **v2.9.84 – v2.9.87** | Critical OOM boot-loop fix (`v2.9.84`), P0 stability & P1 HA generalization (`v2.9.85`), NVS key / Pomodoro & Stocks mutex / offline draw fixes (`v2.9.86`), and HA 2×2 two-page 8-slot configurable layout with dynamic `input_select`, fan `preset_modes`, and `media_stop` button (`v2.9.87`). |
| **v2.9.83 / v2.9.77** | 🚫 **DO NOT FLASH** — Known OOM issues (superseded by `v2.9.84+` / `v2.9.78+`). |
| **v2.9.78 – v2.9.82** | Low-memory OOM fix (`v2.9.78`), batch sync PDCA #271–#284 (`v2.9.79`), shared stroke widget & near-real-time handwriting refresh (`v2.9.80`). |
| **v2.9.71 – v2.9.76** | Shared vector icon library, extra-large 2-char HA labels & anti-fade home refresh (`v2.9.71`), HA partial refresh & widened Muse buttons (`v2.9.72`), customizable 4+1 voice quick-guide buttons with NVS persistence (`v2.9.73`), and maximized voice quick-guide overlay (`v2.9.74`). |
| **v2.9.66 – v2.9.70** | Shared calendar component refactor (`v2.9.67`), shared touch-wake reset fix (`v2.9.68`), DMA/Wi-Fi/LWIP cache tuning & unified HA gauge icon (`v2.9.69`), and ESP-IDF v6.0.3 build baseline (`v2.9.70`). |
| **v2.9.62 – v2.9.65** | 16 px Noto Sans TC unified Traditional Chinese font, SD Zhuyin dictionary one-click sync package, and progressive patch consolidation (95 → 103 patches). |
| **v2.9.61** *(Prev. GitHub)* | Baseline public release (79-Patch: `A30–A69, B27–B65`) on [`taurus-agent-hw/-reterminal-sticky-muse`](https://github.com/taurus-agent-hw/-reterminal-sticky-muse). |

## Hardware & UI Preview

### Real-Device Showcase (Seeed reTerminal Sticky 3.97" 4-Grayscale E-Paper)

<p align="center">
  <img src="assets/Muse_Sticky_Real_Device_Showcase.jpg" alt="Muse Sticky Real Device Showcase" width="360">
</p>

### Simulator UI Overview

| Chat & Reader | System Status & Settings | Portrait / Landscape IME | Games & Dual-Boot |
| :---: | :---: | :---: | :---: |
| ![UI Preview](assets/Taurus_Muse_v21_Upgraded_UI_Preview.png) | ![System Screens](assets/Taurus_Muse_System_Screens_Sim.png) | ![Keyboard Sim](assets/Taurus_Muse_UI_Sim_Portrait_Landscape.png) | ![Games DualBoot](assets/Taurus_Muse_v22_Games_DualBoot_Preview.png) |

## Flashing (`921600` baud default)

Download prebuilt binaries from [Releases (`v2.9.94`)](https://github.com/taurus-agent-hw/-reterminal-sticky-muse/releases/tag/v2.9.94) (`muse-gadget-v2.9.94-bin.zip`).

### Recommended: App-Only Flash (preserves NVS / Wi-Fi / pairing)
```bash
python -m esptool --chip esp32s3 -p <COM_PORT> -b 921600 --before default-reset --after hard-reset write-flash --flash-mode dio --flash-size keep --flash-freq 80m 0x20000 muse-gadget.bin
```

### Full Flash (blank or first-time setup)
```bash
python -m esptool --chip esp32s3 -p <COM_PORT> -b 921600 --before default-reset --after hard-reset write-flash --flash-mode dio --flash-size keep --flash-freq 80m 0x0 bootloader.bin 0x8000 partition-table.bin 0x15000 ota_data_initial.bin 0x17000 phy_init_data.bin 0x20000 muse-gadget.bin
```

## Build from Source (ESP-IDF v6.0.3)

```bash
cd esp32
idf.py set-target esp32s3
idf.py build
```

Set your own SDK token via `idf.py menuconfig` or over serial (`>sdk_token=mgst_...`). Obtain an SDK token from [gadgets.muse.ai](https://gadgets.muse.ai/settings/sdk-tokens).

## v2.9.94 Binary Checksums

| File | Offset | Size (B) | SHA-256 |
| --- | --- | ---: | --- |
| `muse-gadget-v2.9.94-bin.zip` | — | 2,516,996 | `b78726cd68379e9ab1bac23b4fb071969e06e4629ca67c76943b41ed36f10584` |
| `muse-gadget.bin` | `0x20000` | 3,805,184 | `66de6a00ba127b3b803a69f994a15ef4869e8e35873487f422f229d9d30fe050` |
| `bootloader.bin` | `0x0` | 20,208 | `9808cfdd2620ae01cc307e62c9c72b531f94f012f0d03c3d56cafaa8f6f62339` |
| `partition-table.bin` | `0x8000` | 3,072 | `7d25daed99ba5facf3fa4d8e863d4a2e7c29ffa6bf934ad2dd78c67ce6f4c779` |
| `ota_data_initial.bin` | `0x15000` | 8,192 | `7d2c7ac4888bfd75cd5f56e8d61f69595121183afc81556c876732fd3782c62f` |
| `phy_init_data.bin` | `0x17000` | 144 | `6ab5d4967e217525a869b23b4a6cb737bed91ca56d793d58474d168464eec1dd` |

## Companion Module: Sticky Zhuyin IME

- **Release-Ready (`v2.9.33-B167-pdca321`)**: `sticky-zhuyin-ime-v2.9.33-B167_PDCA318_321_ReleaseReady.zip` — integrates `pdca318` (ZWS/keycap sanitizer), `pdca320` (`canEraseWithinRegion()` Flash erase boundary guard), and `pdca321` (Traditional Chinese Kinsoku line-break rules), with `__pycache__/*.pyc` cleaned.

## License

- **GitHub Repository Root (`taurus-agent-hw/-reterminal-sticky-muse`)**: **GNU AGPL-3.0** (`LICENSE`).
- **Upstream `esp32/` Muse Gadget SDK**: **Apache-2.0** (see upstream Meta Platforms copyright headers in source files).
- **Companion `sticky-zhuyin-ime` Module**: **MIT**.

---

## Support & Dev Log / 贊助與開發隨筆

[![Buy Me A Coffee](https://img.shields.io/badge/Buy%20Me%20A%20Coffee-Support%20taurus.lhw-FFDD00?style=for-the-badge&logo=buy-me-a-coffee&logoColor=black)](https://buymeacoffee.com/taurus.lhw)

- 繁體中文（方格子 vocus）：[把像素風 Muse 養進桌面電子紙：從一句玩笑話到破百次迭代的 Vibe Coding](https://vocus.cc/article/6b24009ffd897800010f229c)
- Bilingual EN/ZH（Substack）：[Bringing Pixel Muse to My Desk: Over 100 Vibe Coding Iterations Later](https://taurusliang.substack.com/p/bringing-pixel-muse-to-my-desk-over)
