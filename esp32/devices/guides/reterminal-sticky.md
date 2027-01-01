# Seeed reTerminal Sticky (Muse Sticky v3.0.53)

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
- `ha.op`: `action=list|control` (`target=0..7|entity|label`, `op=on|off|toggle|set`, `pct`, `kelvin=1700..6500`); `list` returns compact CSV `i,k,n,o,p,K`.
- `stocks.op`: `action=ls|patch`; `op=add|remove|clear|replace|tab|page|refresh` (`tab=0..2`, `id`, `s`, `n`, `note`, `label`, `order`, `visible`, `confirm=true`, `items`).
- `notes.op`: `action=ls|get|patch` (`id=0..3`, `op=set|add|del|chk|clr`, `t`, `m=T|I`, `b`, `v`, `line`, `force`, `open`, `r`).
- `quiz.op`: `action=load|start|status|result|clear` (`data` CSV header `id|title|n[|v=1|s=1|who=...]` + 7-col rows `q|o1|o2|o3|o4|ans|hint`, `ans=0..3` **0-based** e.g. `0`=option 1, `id`, `confirm=true`).
- `pomo.ctrl`: `op=status|start|pause|stop|reset|set` (`mode=0..2`, `min=1..180`, `task`).
- Core: `device.status`, `device.health`, `device.discover` (policy-gated), `storage.info`, `sensors.read`, `net.status`.

## Controls & Limits
- AI btn (GPIO4): talk/wake. Up/Down (GPIO5/6): flip pages, pin wallpaper, or return home.
- Active Wi-Fi required; Deep Sleep Clock is offline. Piezo buzzer only (no speaker). `muse_apps` WASM is not supported on E-Ink.

## display.text Markdown Subset (`body` <= 2KB)
Plain text without symbols renders unchanged; unclosed/unknown syntax prints literally. History stores raw Markdown and re-renders on replay.
| Syntax | Effect |
| --- | --- |
| `# text` / `## text` | H1 (`28px` bold) / H2 (`20px` bold) |
| `**text**` | Bold (double-strike) |
| `*text*` | Italic (rendered as DarkGray + subtle underline; no italic CJK font) |
| `- text` / `1. text` | Bullet dot / numbered list with indent |
| `> text` | Blockquote (left bar + indent + DarkGray) |
| `---` | Horizontal divider |
| `` `text` `` | Inline code (`16px` light-gray pill) |
| `~~text~~` | Strikethrough |

Example: `# 標題\n**粗體**和*斜體*混排\n- 項目一\n> 引言\n---\n普通文字`
`history.op` push-image items render cached `.g4` directly (UX-2) with text fallback if missing.
