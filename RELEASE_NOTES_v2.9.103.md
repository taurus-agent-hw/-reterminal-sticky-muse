# Release Notes — Muse_Sticky v2.9.103

- **Release Tag**: `v2.9.103`
- **Build**: `ESP-IDF v6.0.3` (`Dec 25 2026 08:59:56`, `DIO 80 MHz`, `32 MB`)
- **App Binary**: `muse-gadget.bin` (`4,001,792 B`, `IRAM=101,376 B`, `DRAM=40,384 B`)
- **Package**: `muse-gadget-v2.9.103-bin.zip` (`2,614,053 B`, SHA-256 `8cf1c93e3fd3d3cec0fca01902370052e94e7e143a9bc666c98a6bef30bf9dc7`)

## Highlights

- **Verified Flash Manifest (`flash_manifest.json`)**: Locks `ota_data_initial.bin` offset to **`0x15000`** (never `0xd000`, which overwrites NVS).
- **Dynamic Stocks Watchlist v2 (`v2.9.102–v2.9.103`)**: Up to 20 symbols (`add/remove/clear/replace`, `tab/order/visible/note`, 4-per-page pagination, legacy compatibility layer removed).
- **Zhuyin IME `B227–B233` Sync**: Updated `sticky_keyboard.h`, `taurus_phrase_dict.h`, and `taurus_viterbi_ime.h` (sorted binary search `kAssoc2Sorted`, expanded AI/ops/HW phrase keys, packed fast paths, layout guards, preserved Muse extensions).
- **Toolbox & Music Utilities (`v2.9.96–v2.9.101`)**: `muse_eink_tuner.{cpp,h}` (16 kHz PDM mic YIN guitar tuner, 60 chord diagrams, metronome), `muse_eink_ha_core.h`, `muse_eink_reader_core.h`, `muse_guitar_core.h`, `muse_frame_cache.h`, `muse_photo_clock_core.h`.

## Dual-Device Hardware Verification (`2026-12-25`)

Both devices flashed cleanly at `921600` baud (`0x15000` + `0x20000`, preserving NVS & `ota_1`), zero `502` / OOM / asserts:

| Device | MAC | `boot` DMA | `session_up` DMA | Steady `hb` DMA / min | `link.register` | State |
| --- | --- | --- | --- | --- | --- | --- |
| `MuseGadget-3D8250` | `1c:29:04:3d:82:50` | `228,087 B` | `78,975 B` | `95 KB / 57 KB` | `6,326 / 8,192 B` | `Connected` / `Online` (`tunnel_up`) |
| `MuseGadget-192288` | `c4:9e:7e:19:22:88` | `228,087 B` | `81,075 B` | `96 KB / 48 KB` | `6,326 / 8,192 B` | `Connected` / `Online` (`tunnel_up`) |

All 8 2-character Home Assistant slots (`檯燈/客廳/房間/餐廳/風扇/音響/相框/模式`) verified intact via `@env_status`.

## Notes

- **Do not flash** `v2.9.77`, `v2.9.83`, or mislabeled `v2.9.42base` packages (`pdca348`/`pdca366`/`pdca369`).
- `link.register` payload is currently `6,326 / 8,192 B` (77.2%, `1,866 B` headroom).

## Checksums

| File | Offset | Size (B) | SHA-256 |
| --- | --- | ---: | --- |
| `muse-gadget-v2.9.103-bin.zip` | — | 2,614,053 | `8cf1c93e3fd3d3cec0fca01902370052e94e7e143a9bc666c98a6bef30bf9dc7` |
| `muse-gadget.bin` | `0x20000` | 4,001,792 | `5a9cc1fdc3ab6868461fbceb5c69c6412b4d41d18715f9c76bcd163e976e8758` |
| `bootloader.bin` | `0x0` | 21,312 | `f3a4c6a8a7a4bafd58d7f8ab0eeb11138e5f36d0aa01fd9ac9968749e6886a36` |
| `partition-table.bin` | `0x8000` | 3,072 | `7d25daed99ba5facf3fa4d8e863d4a2e7c29ffa6bf934ad2dd78c67ce6f4c779` |
| `ota_data_initial.bin` | `0x15000` | 8,192 | `7d2c7ac4888bfd75cd5f56e8d61f69595121183afc81556c876732fd3782c62f` |
