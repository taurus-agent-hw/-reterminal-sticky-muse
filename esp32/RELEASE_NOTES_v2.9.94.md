# Muse_Sticky v2.9.94 Release Notes

**Release Date**: 2026-12-22
**Target Hardware**: Seeed Studio reTerminal Sticky (ESP32-S3, 32 MB Flash DIO 80 MHz, 8 MB Octal PSRAM)
**Toolchain**: ESP-IDF v6.0.3 (`xtensa-esp-elf/esp-15.2.0_20251204`)
**Previous Public GitHub Release**: [`taurus-agent-hw/-reterminal-sticky-muse`](https://github.com/taurus-agent-hw/-reterminal-sticky-muse) (`v2.9.61`, 79-Patch)

> **⚠️ DO NOT FLASH**: `v2.9.77` and `v2.9.83` (known OOM).

## Highlights
- **Smaller Binary & More Headroom**: `muse-gadget.bin` reduced to `3,805,184 B` (`0x3a1000`, `48%` free in `0x700000` slot) — **128 KB smaller** than `v2.9.93`. Memory gate **PASS**.
- **Source Slimming (-40.3%)**: Deleted 211 obsolete/non-Sticky files (`34.41 MB → 20.55 MB`) plus 6 unreferenced non-Sticky partition/sdkconfig files. Kept Chinese + English fonts only and preserved `components/muse_apps/`.
- **Security & Code Quality (`PDCA #325`)**: Upgraded 4 `strncpy` calls in `main/noise_control.cpp` to NULL-safe `strlcpy`. Note: prebuilt `muse-gadget.bin` was compiled before `PDCA #325`.
- **Prior Baseline Audit**: **0/0/0/0/0** unsafe C APIs (`strcpy`/`strcat`/`sprintf`/`atoi`/`gets`) across `main/` and `components/muse/`. `.env` / `.sdk-token` / `muse.env` ignored in `.gitignore`. `0` hardcoded secrets, `0` isolation leaks.
- **Stocks Muse API (`PDCA #327`)**: Added tab rename (`op: "tab"`), page switch (`op: "page"`), public-site refresh (`op: "refresh"`), and cached quote readout (`p`/`d`/`pct`/`cur`/`v`/`src`) to `stocks.ls` / `stocks.patch`. Primary quote data remains TWSE MIS / Yahoo Finance / Finnhub.
- **Power & UI Regressions**: Includes `pdca317` BT modem sleep, `pdca312` concentric arc Wi-Fi icon, and `pdca315` dual power-save settings (`每小時(極致省電)` / `靜默聯網(無觸控)`).
- **Companion `sticky-zhuyin-ime` (`v2.9.33-B170-pdca324`)**: Integrated `pdca318` (ZWS/keycap sanitizer), `pdca320` (`canEraseWithinRegion()`), `pdca321` (Traditional Chinese Kinsoku), and cleaned `__pycache__/*.pyc`.

## Summary of Changes Since `v2.9.61`
- **v2.9.91 – v2.9.94**: Single-board slimming (-40.3%), zero unsafe C APIs, BT modem sleep (`pdca317`), concentric arc Wi-Fi badge (`pdca312`), dual power-save settings (`pdca315`), 128 KB smaller binary (`0x3a1000`, 48% free).
- **v2.9.88 – v2.9.90**: Restored A96 calendar UI, dynamic color-temperature bar & camera preview, 8-slot serial layout, legacy photo-frame removal.
- **v2.9.84 – v2.9.87**: Critical OOM boot-loop fix (`v2.9.84`), P0 stability & P1 HA generalization, NVS/mutex/offline draw fixes, HA 2×2 two-page 8-slot configurable layout with dynamic `input_select`, fan `preset_modes`, and `media_stop`.
- **v2.9.78 – v2.9.82**: Low-memory OOM fix, batch sync PDCA #271–#284, shared stroke widget & near-real-time handwriting refresh. *(Avoid `v2.9.77` & `v2.9.83` — known OOM.)*
- **v2.9.71 – v2.9.76**: Shared vector icons, large 2-char HA labels, anti-fade home refresh, customizable 4+1 voice quick-guide buttons with NVS persistence & maximized panel.
- **v2.9.66 – v2.9.70**: Shared calendar component, touch-wake reset fix, DMA/Wi-Fi/LWIP cache tuning, ESP-IDF v6.0.3 build baseline.
- **v2.9.62 – v2.9.65**: 16 px Noto Sans TC unified font & SD Zhuyin dictionary one-click sync package (95 → 103 patches).

## Flashing (Default `921600` baud)
- App-only (preserves NVS):
  `python -m esptool --chip esp32s3 -p <COM_PORT> -b 921600 --before default-reset --after hard-reset write-flash --flash-mode dio --flash-size keep --flash-freq 80m 0x20000 muse-gadget.bin`
- Full flash:
  `python -m esptool --chip esp32s3 -p <COM_PORT> -b 921600 --before default-reset --after hard-reset write-flash --flash-mode dio --flash-size keep --flash-freq 80m 0x0 bootloader.bin 0x8000 partition-table.bin 0x15000 ota_data_initial.bin 0x17000 phy_init_data.bin 0x20000 muse-gadget.bin`

## License
- **GitHub Repository Root (`taurus-agent-hw/-reterminal-sticky-muse`)**: GNU AGPL-3.0 (`LICENSE`).
- **Upstream `esp32/` Muse Gadget SDK**: Apache-2.0.
- **Companion `sticky-zhuyin-ime`**: MIT.
