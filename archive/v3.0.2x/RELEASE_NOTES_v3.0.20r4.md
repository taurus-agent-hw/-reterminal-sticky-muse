Muse Sticky v3.0.20r4 (built as 3.0.20+nogit, ESP-IDF v6.0.3)
Changes over v3.0.20r3:
1. Unified FreeType Vector Font Engine & Shared Chinese+English Typography (`FtFont` + NotoSansTC):
   - `managed_components/freeink-sdk/CMakeLists.txt` (`patches/freeink_sdk_freetype.patch`) + `CMakeLists.txt`: enabled FreeType (`FtFont.cpp`, `ft_*.c`, `FREEINK_FONT_ENABLE_CFF=1`, `FREEINK_FONT_ENABLE_AUTOHINT=1`).
   - `components/muse/eink/fonts/sticky_cjk.otf` (2,760,824 B, 10,258 glyphs derived from SIL OFL 1.1 NotoSansTC-Regular.otf): covers Traditional Chinese (Big5 L1 + UI + Zhuyin/Viterbi dictionaries + Quiz), Bopomofo, ASCII, Latin-1, and geometric symbols (PUA excluded so `symbols.ttf` icons stay intact).
   - `components/muse/eink/muse_eink_fonts.cpp` + `components/muse/CMakeLists.txt`: added PSRAM-cached `CachedFtFont` + unified `FontChain` (`s_cjk_ft -> s_symbols -> s_montserrat -> s_cjk`) with 4x4 Bayer ordered dithering and crisp native vector scaling (`draw_text_sized`), eliminating 1-bit scaled bitmap jaggies across Quiz, Home Assistant (`muse_eink_ui.cpp`), Zhuyin IME, Toolbox, Weather, Settings, and Tuner.
   - Added runtime shared font lookup across `/sdcard/fonts/`, `/sdcard/.fonts/`, `/sdcard/muse/fonts/`, `/storage/fonts/`, and embedded XIP flash fallback.
2. Guitar Tuner Live Mic Arbitration, AGC & Hardware PDM Calibration:
   - `components/muse/muse_voice.h/.c` + `components/muse/muse_audio.c`: added exclusive mic pause (`muse_voice_set_mic_paused`) triggered automatically via `muse_audio_mic_gain_override(db >= 0)` so `voice_task` `idle_capture()` stops stealing alternate I2S PDM DMA frames (`7766.6 Hz` -> true `15999.9 Hz`) and never powers down the mic during Tuner capture; fixed `ensure_open()` on `mic_init` boards.
   - `components/muse/eink/muse_eink_tuner.cpp`: moved `ESP_LOGW` out of `portENTER_CRITICAL(&s_pitch_mux)` (eliminating spinlock `abort()` panic), replaced `+30 dB` clipping with adaptive `0..24 dB` AGC, fixed `50`-hop PDM sample rate calibration (`cal_hops == 51`), reset smoothing across `>2` semitone jumps, and increased `stop_mic()` join timeout to 1200 ms.
3. Sticky Notes Canvas & UX Upgrades (`muse_eink_notes.cpp`):
   - Expanded stroke capacity `256 -> 2048` (`"NIN2"` format with full `"NINK"` backward compatibility), added online collinear segment merging, hidden counter until >=85% full, `[復原]` Undo, `[畫筆/橡皮]` Eraser, 3 brush sizes `[●細/●中/●粗]`, 3 paper guides `[空白/橫線/點陣]` persisted in NVS, and proportional Portrait<->Landscape scaling.
4. Console Storage Inspection (`muse_input.c`, `muse_eink_ui.cpp`, `muse_eink_util.h`):
   - Added `>eink.ls=<dir>` for `/sdcard*` and `/storage*` (used to verify `/sdcard/fonts/NotoSansTC/NotoSansTC-Regular.otf` shared storage).
5. Verification Summary:
   - ESP-IDF v6.0.3 build cleanly under 7 MB partition cap (`0x5e1000` = 6,164,480 B, 16% free).
   - Host selftests passed: `verify_quiz_op_v2.py --selftest --tree` (`SELFTEST OK: id=kid1, n=2`), `verify_stocks_op_v2.py --selftest` (`STOCKS_OP_V2_ACCEPTANCE_PASS (5/5)`).
   - Live Guitar Tuner speaker test (`sr=15999.9 Hz`, 0 panics): `E4 329.63 Hz -> 329.63 Hz (-0.1..+0.1c, conf=1.00)`, `B3 246.94 Hz -> 247.0 Hz (+0.2..+1.0c, conf=1.00)`, `G3_harm 196.00 Hz -> 196.00 Hz (-0.1c, conf=0.99)`, `A4 440.00 Hz -> 440.1 Hz (+0.4c, conf=1.00)`, `D3 146.83 Hz -> 146.76 Hz (-0.2c, conf=0.93)`.
   - Live 50-point hardware UI & stability test: `49/50 PASS`, `fatal=0` (`43_ime` rendered cleanly on screen; Quiz, HA, Notes, Tuner, Settings, and Zhuyin/EN/HW/Sym IME visually inspected).
