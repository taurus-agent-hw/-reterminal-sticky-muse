<!--
Copyright (c) Meta Platforms, Inc. and affiliates.
Licensed under the Apache License, Version 2.0 (the "License");
you may not use this file except in compliance with the License.
http://www.apache.org/licenses/LICENSE-2.0
-->
# Muse Gadget

ESP32 board running Muse Gadget SDK firmware over Wi-Fi. Use only listed commands.

## Capabilities
- `device.discover`: LAN scan (up to 90s; disabled by default unless `lan_discover=true`). Reuse recent results.
- `display.*`: Draw text/cards/images on screen; `display.show_animation` returns to status page.
- `sensors.read`: Room temperature & humidity readings.
- `ble.*`: Scan and talk to one nearby BLE device at a time when requested.
- `device.health` / `device.status`: Battery, USB power, and network state.
- `history.op`: `action=list|read|mark_read|delete|clear|export|import` (`id`, `source`, `limit`, `offset`, `format`, `items`).
- `files.op`: `action=list|write|read|delete|mkdir` (`dir`, `path`, `data_b64`, `offset`, `length`, `limit`, `append`, `sha256`).
- `dict.op`: `action=list|export|import|clear` (`data`, `path`, `mode=merge|replace`, `limit`, `offset`).
- `audio.play`: `action=beep|tone|stop` (`pattern`, `freq_hz`, `duration_ms`, `volume`).
- `ha.op`: `action=list|control` (`target`, `op`, `pct`, `kelvin`); `list` returns compact CSV `i,k,n,o,p,K`.

## Status
| Light | Screen | Meaning |
|---|---|---|
| Green | Connected | Online |
| Yellow blink | Reconnecting | Reconnecting |
| Red blink | Error | Error |
| Other | Other | Booting or needs app setup |

## Recovery & Limits
- Unplug/replug if unresponsive; hold button 5s (while muted/idle) to clear pairing & Wi-Fi.
- No shell access; commands require an active connection.
