# Seeed reTerminal Sticky (Muse Sticky v2.9.66)

3.97" 480x800 4-gray E-Ink gadget (ESP32-S3, 32MB Flash, 8MB PSRAM, touch, PDM mic, GPIO48 buzzer, SHT40, microSD) with Zhuyin IME & local history.

## Commands
- `display.text`: UTF-8 CJK text (`body`<=2KB, `title`, `layout=message|card|big`, `priority=normal|urgent`, `id`, `ts`).
- `display.card`: Card (`kind=weather|calendar|reminder|message|countdown`, `fields`, `id`, `ts`).
- `display.draw_url` / `display.draw_file`: 480x800 baseline RGB JPEG (no progressive/gray) or RGB565. `display.show_animation` restores status.
- `display.ctrl`: `action=refresh|show_file|slideshow_start|slideshow_stop|clear` (`mode=full|fast`, `path`, `dir`, `interval_s`, `shuffle`).
- `history.op`: `action=list|read|mark_read|delete|clear|export|import` (`id`, `source`, `limit`, `offset`, `format`, `items`).
- `files.op`: `action=list|write|read|delete|mkdir` (`dir`, `path`, `data_b64`, `offset`, `length`, `limit`, `append`, `sha256`).
- `dict.op`: `action=list|export|import|clear` (`data`, `path`, `mode=merge|replace`, `limit`, `offset`).
- `config.op`: `action=settings_get|settings_set|qr_get|qr_set|keyboard` (`keys`, `dnd`, `sleep_timeout_s`, `wakeup_interval_min`, `buzzer_muted`, `items`, `candidate_count=3..9`, `fuzzy_tone`, `learning`).
- `device.ctrl`: `action=find|time|reboot|sleep|log|selftest` (`seconds`, `ts`, `delay_s`, `confirm=true`, `lines`, `level=I|W|E`).
- `backup.op`: `action=export|import` (`path`). `sensors.op`: `action=history|config` (`hours`, `interval_s`, `alert_temp`, `alert_humidity`).
- `audio.play`: `action=beep|tone|stop` (`pattern`, `freq_hz`, `duration_ms`, `volume`). `voice.configure`: `buzzer_muted`.
- `ha.op`: `action=list|control` (`target`, `op=on|off|toggle|set`, `pct`, `kelvin=1700..6500`); `list` returns compact CSV `i,k,n,o,p,K`.
- Core: `device.status`, `device.health`, `device.discover` (policy-gated), `storage.info`, `sensors.read`, `net.status`.

## Controls & Limits
- AI btn (GPIO4): talk/wake. Up/Down (GPIO5/6): flip pages, pin wallpaper, or return home.
- Active Wi-Fi required; Deep Sleep Clock is offline. Piezo buzzer only (no speaker).
