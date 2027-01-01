# Muse_Sticky (v2.9.103) — reTerminal Sticky Firmware

[![CodeCraft Hub](https://img.shields.io/badge/CodeCraft%20Hub-Muse__Sticky-blue)](https://codecraft.seeed.cc/hub/view-application/14295-muse_sticky)
[![Buy Me A Coffee](https://img.shields.io/badge/Buy%20Me%20A%20Coffee-taurus.lhw-FFDD00?style=flat&logo=buy-me-a-coffee&logoColor=black)](https://buymeacoffee.com/taurus.lhw)
[![Release](https://img.shields.io/badge/Release-v2.9.103-green)](https://github.com/taurus-agent-hw/-reterminal-sticky-muse/releases/tag/v2.9.103)
[![License: AGPL v3](https://img.shields.io/badge/License-AGPL%20v3-blue.svg)](LICENSE)

Single-board, slimmed, and security-hardened **Muse Gadget SDK** firmware tailored exclusively for the **Seeed Studio reTerminal Sticky** (ESP32-S3, 32 MB Flash DIO 80 MHz, 8 MB Octal PSRAM, 3.97" 800×480 SSD1677 e-paper, GT911 touch, PCF8563 RTC, SHT40, BQ27220).

> **繁體中文說明**：請參閱 [README_ZH_TW.md](README_ZH_TW.md)｜**Release Notes**：[RELEASE_NOTES_v2.9.103.md](RELEASE_NOTES_v2.9.103.md)
>
> **Previous public GitHub baseline**: [`taurus-agent-hw/-reterminal-sticky-muse`](https://github.com/taurus-agent-hw/-reterminal-sticky-muse) (`v2.9.94`).
>
> **⚠️ DO NOT FLASH**: **`v2.9.77`**, **`v2.9.83`**, and the mislabeled `v2.9.42base` builds (`pdca348`/`pdca366`/`pdca369`) must not be flashed.

## What's New in v2.9.103

- **Toolchain & Memory Verification**: Built with **ESP-IDF v6.0.3** (`Dec 25 2026 08:59:56`). `muse-gadget.bin` is **`4,001,792 B` (`0x3d1000`)**, `IRAM=101,376 B` (`seg2+seg4`), `DRAM=40,384 B` (`seg1`), `flash_mode=DIO 80 MHz 32MB`. Verified on both **`3D8250`** and **`192288`** (`tunnel_up`, `hatch.state: "Connected"`, `link.state: "Online"`, `hb min=48–57 KB`, steady DMA `95–96 KB`).
- **Flash Offset Safety**: `flash_manifest.json` locks `ota_data_initial.bin` to **`0x15000`** (never `0xd000`, which would overwrite NVS).
- **Dynamic Stocks Watchlist v2 (`v2.9.102–v2.9.103`)**: Up to 20 dynamic symbols (`add/remove/clear/replace`, `tab/order/visible/note`, 4-per-page pagination, legacy compatibility layer removed).
- **Zhuyin IME `B227–B233` Integration**: Synced `sticky_keyboard.h`, `taurus_phrase_dict.h`, and `taurus_viterbi_ime.h` (sorted binary search `kAssoc2Sorted`, expanded AI/ops/HW phrase keys, packed fast paths, layout guards, and preserved Muse extensions).
- **Toolbox & Music Utilities (`v2.9.96–v2.9.101`)**: Added `muse_eink_tuner.{cpp,h}` (16 kHz PDM mic YIN guitar tuner, 60 chord diagrams, metronome), `muse_eink_ha_core.h`, `muse_eink_reader_core.h`, `muse_guitar_core.h`, `muse_frame_cache.h`, `muse_photo_clock_core.h`, and UTF-8 / Stocks 16 KB fallback fixes.
- **Note on `link.register` Size**: Current payload is **`6,326 / 8,192 B`** (77.2%, `1,866 B` headroom remaining). Keep future schema additions under `8,192 B`.

## Changelog Digest (`v2.9.61` → `v2.9.103`)

Summary of key milestones since the previous public GitHub releases (`v2.9.94` / `v2.9.61`):

| Version Range | Key Functional & Architectural Updates |
| --- | --- |
| **v2.9.103** *(Latest)* | Consolidated release with `flash_manifest.json`, dynamic stocks watchlist v2, Zhuyin IME `B233`, toolbox core headers, and dual-device verification (`3D8250` & `192288`). |
| **v2.9.102** | Clean dynamic stocks watchlist v2 (max 20, `add/remove/clear/replace`, `tab/order/visible/note`, 4-per-page pagination, zero legacy compat). |
| **v2.9.96 – v2.9.101** | Live 16 kHz PDM mic YIN guitar tuner, 60 chord diagrams, metronome, sleep style setting, `TB03–TB08` toolbox refactors, Zhuyin IME `B227–B232`, and refreshed `esp_app_desc_t` + `0x15000` flash offset fix. |
| **v2.9.95 (`v2994base`)** | Rebuilt on real `v2.9.94` ReleaseReady base (`pdca373–pdca378`), replacing the invalid `v2.9.42base` (`pdca369`) build. |
| **v2.9.94** *(Prev. GitHub)* | Single-board slimming (-40.3%, 217 obsolete/non-Sticky files removed), zero unsafe C APIs (0/0/0/0/0), `pdca317` BT modem sleep, `pdca312` concentric arc Wi-Fi badge, `pdca315` dual power-save modes; `muse-gadget.bin` reduced by 128 KB (`0x3a1000`, 48% free). |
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

Download prebuilt binaries from [Releases (`v2.9.103`)](https://github.com/taurus-agent-hw/-reterminal-sticky-muse/releases/tag/v2.9.103) (`muse-gadget-v2.9.103-bin.zip`).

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

## v2.9.103 Binary Checksums

| File | Offset | Size (B) | SHA-256 |
| --- | --- | ---: | --- |
| `muse-gadget-v2.9.103-bin.zip` | — | 2,614,053 | `8cf1c93e3fd3d3cec0fca01902370052e94e7e143a9bc666c98a6bef30bf9dc7` |
| `muse-gadget.bin` | `0x20000` | 4,001,792 | `5a9cc1fdc3ab6868461fbceb5c69c6412b4d41d18715f9c76bcd163e976e8758` |
| `bootloader.bin` | `0x0` | 21,312 | `f3a4c6a8a7a4bafd58d7f8ab0eeb11138e5f36d0aa01fd9ac9968749e6886a36` |
| `partition-table.bin` | `0x8000` | 3,072 | `7d25daed99ba5facf3fa4d8e863d4a2e7c29ffa6bf934ad2dd78c67ce6f4c779` |
| `ota_data_initial.bin` | `0x15000` | 8,192 | `7d2c7ac4888bfd75cd5f56e8d61f69595121183afc81556c876732fd3782c62f` |

## Companion Module: Sticky Zhuyin IME

- **Latest (`v2.9.33-B233`)**: [`taurus-agent-hw/sticky-zhuyin-ime`](https://github.com/taurus-agent-hw/sticky-zhuyin-ime) (`sticky-zhuyin-ime-v2.9.33-B233_FullPatched.zip`) — synced with `Muse_Sticky v2.9.103`.

## License

- **GitHub Repository Root (`taurus-agent-hw/-reterminal-sticky-muse`)**: **GNU AGPL-3.0** (`LICENSE`).
- **Upstream `esp32/` Muse Gadget SDK**: **Apache-2.0** (see upstream Meta Platforms copyright headers in source files).
- **Companion `sticky-zhuyin-ime` Module**: **MIT**.

---

## Support & Dev Log / 贊助與開發隨筆

[![Buy Me A Coffee](https://img.shields.io/badge/Buy%20Me%20A%20Coffee-Support%20taurus.lhw-FFDD00?style=for-the-badge&logo=buy-me-a-coffee&logoColor=black)](https://buymeacoffee.com/taurus.lhw)

- 繁體中文（方格子 vocus）：[把像素風 Muse 養進桌面電子紙：從一句玩笑話到破百次迭代的 Vibe Coding](https://vocus.cc/article/6b24009ffd897800010f229c)
- Bilingual EN/ZH（Substack）：[Bringing Pixel Muse to My Desk: Over 100 Vibe Coding Iterations Later](https://taurusliang.substack.com/p/bringing-pixel-muse-to-my-desk-over)
