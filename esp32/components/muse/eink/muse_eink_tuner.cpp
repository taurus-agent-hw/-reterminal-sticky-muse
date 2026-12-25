/* Muse Native Guitar Tuner (Live YIN Mic) / Chord Coach (Fretboard Diagrams)
 * / Metronome App for Seeed reTerminal Sticky
 * (ESP32-S3, 480x800 / 800x480 FreeInk E-Ink).
 *
 * Uses zero persistent heap allocations during capture and drives:
 *   - Shared PDM microphone (16 kHz mono) via muse_audio_read() in a dedicated task
 *   - Shared piezo buzzer (GPIO 48 / LEDC_TIMER_1) via sticky_buzzer_tone()
 */
#include "muse_eink_tuner.h"
extern "C" {
#include "muse_audio.h"
#include "muse_voice.h"
}
#include "muse_sticky_push.h"
#include "taurus/muse_guitar_core.h"

#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

namespace muse_eink {
namespace {

static constexpr int kHeaderH = 62;
static constexpr int kTabH = 42;
static constexpr int kYinWin = 1024;
static constexpr int kYinHop = MUSE_AUDIO_CHUNK;  // 320 samples (20 ms)
static constexpr int64_t kMicHoldUs = 1500000LL;  // Hold last pitch 1.5 s
static constexpr int64_t kUiMinIntervalUs = 350000LL;  // Throttle e-ink updates

static bool s_open = false;
static int s_tab = 0;            // 0 = Live Tuner, 1 = Chords, 2 = Photo Clock
static int s_string_idx = 0;     // 0..5
static int s_preset_idx = 0;     // 0 = Standard E, 1 = Drop D, 2 = Eb
static int s_a4_idx = 0;         // 0 = 440, 1 = 442, 2 = 432
static bool s_auto_string = true;
static const float kA4Refs[3] = {440.0f, 442.0f, 432.0f};

// Live YIN microphone state
static TaskHandle_t s_mic_task = nullptr;
static volatile bool s_mic_want = false;
static volatile bool s_mic_running = false;
static portMUX_TYPE s_pitch_mux = portMUX_INITIALIZER_UNLOCKED;

struct LivePitch {
    bool has_signal = false;
    bool valid = false;
    float freq_hz = 0.0f;
    float cents = 0.0f;
    float conf = 0.0f;
    float dbfs = -100.0f;
    int midi = 0;
    int target_str = 0;
    int64_t last_valid_us = 0;
};

static LivePitch s_live;
static LivePitch s_drawn;
static int64_t s_last_draw_us = 0;
static bool s_mic_paused_for_voice = false;

// Chord transposer state
static int s_root_idx = 0;       // 0..11 (C..B)
static int s_qual_idx = 0;       // 0..4 (Maj, m, 7, m7, sus4)
static int s_capo = 0;           // 0..7
static bool s_arp_active = false;
static int s_arp_step = 0;
static int64_t s_arp_next_us = 0;

// Metronome state
static bool s_metro_on = false;
static int s_metro_bpm = 90;         // 40..240
static int s_metro_sig_idx = 0;      // 0=4/4, 1=3/4, 2=6/8
static int s_metro_beat = 0;
static int64_t s_metro_next_us = 0;
static int s_metro_drawn_beat = -1;
static int metro_beats_per_bar(void) { return (s_metro_sig_idx == 1) ? 3 : (s_metro_sig_idx == 2) ? 6 : 4; }
static const char *metro_sig_label(void) { return (s_metro_sig_idx == 1) ? "3/4" : (s_metro_sig_idx == 2) ? "6/8" : "4/4"; }

static char s_status[72] = {};

static float median3(float a, float b, float c)
{
    if (a > b) std::swap(a, b);
    if (b > c) std::swap(b, c);
    if (a > b) std::swap(a, b);
    return b;
}

static void tuner_mic_task(void *arg)
{
    (void)arg;
    static int16_t s_win[kYinWin];
    static int16_t s_hop[kYinHop];
    memset(s_win, 0, sizeof(s_win));

    float f_hist[3] = {0.0f, 0.0f, 0.0f};
    int f_count = 0;
    float smooth_cents = 0.0f;
    bool smooth_init = false;

    const bool was_resting = muse_voice_resting();
    if (was_resting) {
        muse_audio_power(true);
    }
    s_mic_running = true;

    while (s_mic_want && s_open && s_tab == 0) {
        if (muse_voice_in_call() || muse_voice_wifi_busy()) {
            s_mic_paused_for_voice = true;
            break;
        }
        if (muse_audio_read(s_hop, kYinHop) != ESP_OK) {
            vTaskDelay(pdMS_TO_TICKS(20));
            continue;
        }

        // Slide 1024-sample window
        memmove(s_win, s_win + kYinHop, (kYinWin - kYinHop) * sizeof(int16_t));
        memcpy(s_win + (kYinWin - kYinHop), s_hop, kYinHop * sizeof(int16_t));

        const float db = muse_audio_dbfs(s_hop, kYinHop);
        const int a4_idx = std::clamp(s_a4_idx, 0, (int)(sizeof(kA4Refs) / sizeof(kA4Refs[0])) - 1);
        const float a4 = kA4Refs[a4_idx];
        const int preset_count = (int)(sizeof(muse_guitar::kTuningPresets) / sizeof(muse_guitar::kTuningPresets[0]));
        const int preset = std::clamp(s_preset_idx, 0, preset_count - 1);
        const bool auto_str = s_auto_string;
        const int locked_str = std::clamp(s_string_idx, 0, 5);

        const muse_guitar::PitchResult r =
            muse_guitar::detectPitchYin(s_win, kYinWin, (float)MUSE_AUDIO_RATE, a4, 0.16f);
        const int64_t now = esp_timer_get_time();

        portENTER_CRITICAL(&s_pitch_mux);
        s_live.dbfs = db;
        s_live.has_signal = (db > -48.0f);
        if (r.valid && std::isfinite(r.freqHz) && r.freqHz >= 62.0f && r.freqHz <= 460.0f) {
            f_hist[f_count % 3] = r.freqHz;
            ++f_count;
            const float med_hz = (f_count >= 3) ? median3(f_hist[0], f_hist[1], f_hist[2]) : r.freqHz;
            const int near_str = std::clamp(
                auto_str ? muse_guitar::nearestStringInPreset(r.midiNote, preset) : locked_str,
                0, 5);
            const int target_midi = muse_guitar::kTuningPresets[preset].midi[near_str];
            const float raw_cents = muse_guitar::centsFromTarget(med_hz, target_midi, a4);
            if (std::isfinite(raw_cents)) {
                if (!smooth_init || !std::isfinite(smooth_cents)) {
                    smooth_cents = raw_cents;
                    smooth_init = true;
                } else {
                    smooth_cents = smooth_cents * 0.65f + raw_cents * 0.35f;
                }
                s_live.valid = true;
                s_live.freq_hz = med_hz;
                s_live.cents = std::clamp(smooth_cents, -99.0f, 99.0f);
                s_live.conf = r.confidence;
                s_live.midi = r.midiNote;
                s_live.target_str = near_str;
                s_live.last_valid_us = now;
            }
        } else if (now >= s_live.last_valid_us && (now - s_live.last_valid_us) > kMicHoldUs) {
            s_live.valid = false;
            smooth_init = false;
            f_count = 0;
        }
        portEXIT_CRITICAL(&s_pitch_mux);
    }

    if (was_resting && !muse_voice_in_call() && !muse_voice_wifi_busy()) {
        muse_audio_power(false);
    }
    s_mic_running = false;
    s_mic_want = false;
    s_mic_task = nullptr;
    vTaskDelete(nullptr);
}

static void start_mic(void)
{
    if (s_mic_running || s_mic_task) return;
    if (muse_voice_in_call() || muse_voice_wifi_busy()) {
        snprintf(s_status, sizeof(s_status), "語音使用中，稍後再開啟麥克風");
        return;
    }
    s_mic_paused_for_voice = false;
    s_mic_want = true;
    portENTER_CRITICAL(&s_pitch_mux);
    s_live = LivePitch{};
    portEXIT_CRITICAL(&s_pitch_mux);
    const BaseType_t ok = xTaskCreate(tuner_mic_task, "tuner_mic", 4096, nullptr, 3, &s_mic_task);
    if (ok != pdPASS) {
        s_mic_want = false;
        s_mic_task = nullptr;
        snprintf(s_status, sizeof(s_status), "麥克風啟動失敗");
    } else {
        snprintf(s_status, sizeof(s_status), "麥克風已開啟，請撥動琴弦");
    }
}

static void stop_mic(void)
{
    s_mic_want = false;
    for (int i = 0; i < 40 && s_mic_task != nullptr; ++i) {
        vTaskDelay(pdMS_TO_TICKS(10));
    }
    portENTER_CRITICAL(&s_pitch_mux);
    s_live = LivePitch{};
    portEXIT_CRITICAL(&s_pitch_mux);
}

static void play_string_ref(int idx)
{
    if (idx < 0 || idx > 5) return;
    const auto &preset = muse_guitar::kTuningPresets[s_preset_idx];
    const float a4 = kA4Refs[s_a4_idx];
    const float raw_hz = muse_guitar::midiToFreq(preset.midi[idx], a4);
    const uint32_t out_hz = muse_guitar::compensateBuzzerFreq(raw_hz);
    sticky_buzzer_tone((int)out_hz, 650, 90, true);
    if (out_hz != (uint32_t)(raw_hz + 0.5f)) {
        snprintf(s_status, sizeof(s_status), "%s %.1f Hz (升八度 %lu Hz)",
                 preset.labels[idx], raw_hz, (unsigned long)out_hz);
    } else {
        snprintf(s_status, sizeof(s_status), "%s %.1f Hz",
                 preset.labels[idx], raw_hz);
    }
}

static void start_chord_arp(void)
{
    s_arp_active = true;
    s_arp_step = 0;
    s_arp_next_us = esp_timer_get_time();
}

static void draw_back_header(freeink::ui::DisplayTarget *t, int W)
{
    t->line(freeink::ui::Point{34, 20}, freeink::ui::Point{20, 31}, 2, Paint::solid(Color::Black));
    t->line(freeink::ui::Point{20, 31}, freeink::ui::Point{34, 42}, 2, Paint::solid(Color::Black));
    t->fill(Rect{22, 30, 24, 3}, Paint::solid(Color::Black));
    draw_text_centered(W / 2, 14, FONT_M28, "吉他調音與工具");
    t->line(freeink::ui::Point{(int16_t)(W - 44), 21}, freeink::ui::Point{(int16_t)(W - 24), 41}, 2, Paint::solid(Color::Black));
    t->line(freeink::ui::Point{(int16_t)(W - 24), 21}, freeink::ui::Point{(int16_t)(W - 44), 41}, 2, Paint::solid(Color::Black));
    t->fill(Rect{0, (int16_t)kHeaderH, (int16_t)W, 2}, Paint::solid(Color::Black));
}

static void draw_tabs(freeink::ui::DisplayTarget *t, int W)
{
    static const char *const kTabs[3] = {"即時調音", "和弦移調", "節拍器"};
    const int tw = W / 3;
    const int ty = kHeaderH + 2;
    for (int i = 0; i < 3; ++i) {
        const int tx = i * tw;
        if (s_tab == i) {
            t->fill(Rect{(int16_t)tx, (int16_t)ty, (int16_t)tw, (int16_t)kTabH}, Paint::solid(Color::Black));
            draw_text_centered(tx + tw / 2, ty + 10, FONT_M20, kTabs[i], Color::White);
        } else {
            t->fill(Rect{(int16_t)tx, (int16_t)ty, (int16_t)tw, (int16_t)kTabH}, Paint::solid(Color::White));
            draw_text_centered(tx + tw / 2, ty + 10, FONT_M20, kTabs[i]);
        }
        if (i > 0) {
            t->fill(Rect{(int16_t)tx, (int16_t)ty, 1, (int16_t)kTabH}, Paint::solid(Color::Black));
        }
    }
    t->fill(Rect{0, (int16_t)(ty + kTabH), (int16_t)W, 2}, Paint::solid(Color::Black));
}

static void draw_tuner_tab(freeink::ui::DisplayTarget *t, int W, int H)
{
    const bool land = (W > H);
    const auto &preset = muse_guitar::kTuningPresets[s_preset_idx];
    const float a4 = kA4Refs[s_a4_idx];

    LivePitch snap;
    portENTER_CRITICAL(&s_pitch_mux);
    snap = s_live;
    portEXIT_CRITICAL(&s_pitch_mux);
    s_drawn = snap;

    const int active_str = (s_mic_running && snap.valid && s_auto_string) ? snap.target_str : s_string_idx;
    const float target_hz = muse_guitar::midiToFreq(preset.midi[active_str], a4);

    // Main pitch display card
    const int top = kHeaderH + kTabH + 10;
    const int card_x = 18;
    const int card_w = W - 36;
    const int card_h = land ? 148 : 226;
    t->stroke(Rect{(int16_t)card_x, (int16_t)top, (int16_t)card_w, (int16_t)card_h},
              Paint::solid(Color::Black), 2, 10);

    // Top row inside card: live mic badge + signal bar
    if (s_mic_running) {
        t->fill(Rect{(int16_t)(card_x + 12), (int16_t)(top + 10), 108, 26}, Paint::solid(Color::Black));
        draw_text_centered(card_x + 66, top + 14, FONT_M16, "● MIC 收音中", Color::White);
    } else {
        t->stroke(Rect{(int16_t)(card_x + 12), (int16_t)(top + 10), 108, 26}, Paint::solid(Color::DarkGray), 1, 6);
        draw_text_centered(card_x + 66, top + 14, FONT_M16, "待機模式");
    }

    // Signal level meter bar (dBFS -56..-10 mapped to 0..100%)
    const int lvl_w = land ? 140 : 120;
    const int lvl_h = 12;
    const int lvl_x = card_x + card_w - lvl_w - 14;
    const int lvl_y = top + 17;
    t->stroke(Rect{(int16_t)lvl_x, (int16_t)lvl_y, (int16_t)lvl_w, (int16_t)lvl_h}, Paint::solid(Color::Black), 1, 3);
    if (s_mic_running) {
        const float norm = std::clamp((snap.dbfs + 56.0f) / 44.0f, 0.0f, 1.0f);
        const int fill_w = (int)(norm * (lvl_w - 4));
        if (fill_w > 0) {
            t->fill(Rect{(int16_t)(lvl_x + 2), (int16_t)(lvl_y + 2), (int16_t)fill_w, (int16_t)(lvl_h - 4)},
                    Paint::solid(Color::Black));
        }
    }

    // Big note + frequency + coaching hint
    const bool in_tune = (s_mic_running && snap.valid && fabsf(snap.cents) <= 5.0f);
    char big_note[16];
    snprintf(big_note, sizeof(big_note), "%s", preset.labels[active_str]);
    draw_text_centered(W / 2, top + (land ? 30 : 48), FONT_M44, big_note);

    char freq_line[72];
    if (s_mic_running && snap.valid) {
        char det_nm[16];
        muse_guitar::midiNoteName(snap.midi, det_nm, sizeof(det_nm));
        snprintf(freq_line, sizeof(freq_line), "%.1f Hz (偵測 %s)  |  %+.0f cents",
                 snap.freq_hz, det_nm, snap.cents);
    } else if (s_mic_running) {
        snprintf(freq_line, sizeof(freq_line), "目標 %.1f Hz  |  等待撥弦...", target_hz);
    } else {
        const uint32_t out_hz = muse_guitar::compensateBuzzerFreq(target_hz);
        if (out_hz != (uint32_t)(target_hz + 0.5f)) {
            snprintf(freq_line, sizeof(freq_line), "目標 %.1f Hz  |  蜂鳴升八度 %lu Hz",
                     target_hz, (unsigned long)out_hz);
        } else {
            snprintf(freq_line, sizeof(freq_line), "目標 %.1f Hz  |  點擊下方開啟麥克風", target_hz);
        }
    }
    draw_text_centered(W / 2, top + (land ? 80 : 108), FONT_M16, freq_line);

    // Visual Pitch Meter Bar (-50c .. +50c) with live pointer needle
    const int bar_x = card_x + 28;
    const int bar_w = card_w - 56;
    const int bar_y = top + card_h - (land ? 32 : 56);
    const int cx = bar_x + bar_w / 2;
    const int zone_half = std::max(10, bar_w / 20);  // ±5 cents bracket

    // In-tune center zone
    if (in_tune) {
        t->fill(Rect{(int16_t)(cx - zone_half), (int16_t)(bar_y - 10), (int16_t)(zone_half * 2), 20},
                Paint::solid(Color::Black));
    } else {
        t->stroke(Rect{(int16_t)(cx - zone_half), (int16_t)(bar_y - 9), (int16_t)(zone_half * 2), 18},
                  Paint::solid(Color::Black), 2, 3);
    }
    // Baseline & ticks
    t->fill(Rect{(int16_t)bar_x, (int16_t)(bar_y - 1), (int16_t)bar_w, 3}, Paint::solid(Color::DarkGray));
    for (int i = -5; i <= 5; ++i) {
        const int tx = cx + (i * bar_w) / 10;
        const int th = (i == 0) ? 20 : (std::abs(i) == 5 ? 14 : 8);
        t->fill(Rect{(int16_t)(tx - 1), (int16_t)(bar_y - th / 2), (int16_t)(i == 0 ? 3 : 2), (int16_t)th},
                Paint::solid(Color::Black));
    }
    draw_text_centered(bar_x, bar_y + 12, FONT_M16, "-50c");
    draw_text_centered(bar_x + bar_w, bar_y + 12, FONT_M16, "+50c");

    // Live needle indicator
    if (s_mic_running && snap.valid) {
        const float clamped_c = std::clamp(snap.cents, -50.0f, 50.0f);
        const int nx = cx + (int)(clamped_c * (bar_w / 2) / 50.0f);
        // Triangular needle pointing down to meter + vertical stem
        for (int row = 0; row < 10; ++row) {
            const int half = 10 - row;
            t->fill(Rect{(int16_t)(nx - half), (int16_t)(bar_y - 22 + row), (int16_t)(half * 2 + 1), 1},
                    Paint::solid(Color::Black));
        }
        t->fill(Rect{(int16_t)(nx - 2), (int16_t)(bar_y - 12), 5, 24}, Paint::solid(Color::Black));
    }

    // Coaching label below bar
    if (!land) {
        const char *hint = "請點選「開啟麥克風」進行即時調音";
        if (s_mic_running && !snap.valid) {
            hint = "準備就緒，請單獨撥動一根琴弦";
        } else if (s_mic_running && in_tune) {
            hint = "● 準音 ✓ 音高剛剛好！";
        } else if (s_mic_running && snap.cents < -5.0f) {
            hint = "▲ 偏低 — 請慢慢轉緊弦鈕";
        } else if (s_mic_running && snap.cents > 5.0f) {
            hint = "▼ 偏高 — 請稍微放鬆弦鈕";
        }
        draw_text_centered(W / 2, top + card_h - 26, FONT_M16, hint);
    }

    // 6-String Grid
    const int cols = land ? 6 : 3;
    const int gap = 10;
    const int grid_top = top + card_h + (land ? 12 : 18);
    const int btn_w = (W - 36 - (cols - 1) * gap) / cols;
    const int btn_h = land ? 64 : 76;
    for (int i = 0; i < 6; ++i) {
        const int r = i / cols;
        const int c = i % cols;
        const int bx = 18 + c * (btn_w + gap);
        const int by = grid_top + r * (btn_h + gap);
        const bool sel = (i == active_str);
        char hz_s[16];
        snprintf(hz_s, sizeof(hz_s), "%.0f Hz", muse_guitar::midiToFreq(preset.midi[i], a4));
        if (sel) {
            t->fill(Rect{(int16_t)bx, (int16_t)by, (int16_t)btn_w, (int16_t)btn_h}, Paint::solid(Color::Black));
            draw_text_centered(bx + btn_w / 2, by + (land ? 10 : 14), FONT_M28, preset.labels[i], Color::White);
            draw_text_centered(bx + btn_w / 2, by + btn_h - 24, FONT_M16, hz_s, Color::White);
        } else {
            t->stroke(Rect{(int16_t)bx, (int16_t)by, (int16_t)btn_w, (int16_t)btn_h}, Paint::solid(Color::Black), 2, 8);
            draw_text_centered(bx + btn_w / 2, by + (land ? 10 : 14), FONT_M28, preset.labels[i]);
            draw_text_centered(bx + btn_w / 2, by + btn_h - 24, FONT_M16, hz_s);
        }
    }

    // Mode chip row: Auto/Lock | Preset | A4 Ref
    const int rows = land ? 1 : 2;
    const int chip_y = grid_top + rows * (btn_h + gap) + (land ? 8 : 14);
    const int chip_h = 40;
    const int chip_w = (W - 36 - 2 * 10) / 3;
    char a4_lbl[20];
    snprintf(a4_lbl, sizeof(a4_lbl), "A4=%.0f", a4);
    const char *chips[3] = {
        s_auto_string ? "自動認弦" : "鎖定弦位",
        preset.name,
        a4_lbl
    };
    for (int i = 0; i < 3; ++i) {
        const int bx = 18 + i * (chip_w + 10);
        t->stroke(Rect{(int16_t)bx, (int16_t)chip_y, (int16_t)chip_w, (int16_t)chip_h},
                  Paint::solid(Color::Black), 2, 8);
        draw_text_centered(bx + chip_w / 2, chip_y + 10, FONT_M16, chips[i]);
    }

    // Bottom action row: Mic Toggle | Play Ref | Stop Sound
    const int act_h = 56;
    const int act_y = H - act_h - 18;
    const int act_w = (W - 36 - 2 * 10) / 3;
    const char *act_labels[3] = {
        s_mic_running ? "停止麥克風" : "開啟麥克風",
        "播放參考音",
        "停止聲音"
    };
    for (int b = 0; b < 3; ++b) {
        const int bx = 18 + b * (act_w + 10);
        if (b == 0) {
            t->fill(Rect{(int16_t)bx, (int16_t)act_y, (int16_t)act_w, (int16_t)act_h}, Paint::solid(Color::Black));
            draw_text_centered(bx + act_w / 2, act_y + 16, FONT_M20, act_labels[b], Color::White);
        } else {
            t->stroke(Rect{(int16_t)bx, (int16_t)act_y, (int16_t)act_w, (int16_t)act_h}, Paint::solid(Color::Black), 2, 8);
            draw_text_centered(bx + act_w / 2, act_y + 16, FONT_M20, act_labels[b]);
        }
    }

    if (s_status[0]) {
        draw_text_centered(W / 2, act_y - 26, FONT_M16, s_status);
    }
}

static void draw_chord_diagram(freeink::ui::DisplayTarget *t, int x, int y, int w, int h,
                               const muse_guitar::ChordShape &shape)
{
    const int pad_x = 24;
    const int top_m = 26;
    const int grid_w = w - pad_x * 2;
    const int grid_h = h - top_m - 12;
    const int str_gap = grid_w / 5;
    const int fret_gap = grid_h / 5;
    const int gx = x + pad_x;
    const int gy = y + top_m;

    // Nut or baseFret indicator
    if (shape.baseFret == 1) {
        t->fill(Rect{(int16_t)gx, (int16_t)gy, (int16_t)(str_gap * 5 + 2), 5}, Paint::solid(Color::Black));
    } else {
        char bf_s[12];
        snprintf(bf_s, sizeof(bf_s), "%ufr", (unsigned)shape.baseFret);
        draw_text(x + 2, gy + fret_gap / 2 - 8, FONT_M16, bf_s);
        t->fill(Rect{(int16_t)gx, (int16_t)gy, (int16_t)(str_gap * 5 + 1), 2}, Paint::solid(Color::Black));
    }

    // Horizontal fret lines
    for (int f = 1; f <= 5; ++f) {
        const int fy = gy + f * fret_gap;
        t->fill(Rect{(int16_t)gx, (int16_t)fy, (int16_t)(str_gap * 5 + 1), 1}, Paint::solid(Color::DarkGray));
    }
    // Vertical string lines
    for (int s = 0; s < 6; ++s) {
        const int sx = gx + s * str_gap;
        t->fill(Rect{(int16_t)sx, (int16_t)gy, (int16_t)(s < 2 ? 2 : 1), (int16_t)(fret_gap * 5)},
                Paint::solid(Color::Black));
    }

    // Open/Muted markers + finger dots
    const int dot_r = std::max(5, std::min(str_gap, fret_gap) / 3);
    for (int s = 0; s < 6; ++s) {
        const int sx = gx + s * str_gap;
        const int8_t fr = shape.frets[s];
        if (fr < 0) {
            draw_text_centered(sx, y + 4, FONT_M16, "X");
        } else if (fr == 0) {
            draw_text_centered(sx, y + 4, FONT_M16, "O");
        } else if (fr >= 1 && fr <= 5) {
            const int fy = gy + (fr - 1) * fret_gap + fret_gap / 2;
            t->fill(Rect{(int16_t)(sx - dot_r), (int16_t)(fy - dot_r),
                         (int16_t)(dot_r * 2 + 1), (int16_t)(dot_r * 2 + 1)},
                    Paint::solid(Color::Black));
        }
    }
}

static void draw_chords_tab(freeink::ui::DisplayTarget *t, int W, int H)
{
    const int top = kHeaderH + kTabH + 10;
    const bool land = (W > H);

    char chord_name[24];
    char tones[32];
    muse_guitar::formatTransposedChord(chord_name, sizeof(chord_name), s_root_idx, s_qual_idx, s_capo);
    muse_guitar::formatChordTones(tones, sizeof(tones), s_root_idx + s_capo, s_qual_idx);
    const muse_guitar::ChordShape shape = muse_guitar::lookupChordShape(s_root_idx, s_qual_idx, s_capo);

    // Top card: Chord name + tones + real 6-string fretboard diagram
    const int card_h = land ? 148 : 228;
    t->stroke(Rect{18, (int16_t)top, (int16_t)(W - 36), (int16_t)card_h}, Paint::solid(Color::Black), 2, 10);

    const int diag_w = land ? 168 : 196;
    const int diag_h = card_h - 14;
    const int text_cx = 18 + (W - 36 - diag_w) / 2;
    draw_text_centered(text_cx, top + (land ? 24 : 52), FONT_M44, chord_name);

    char sub1[64], sub2[48];
    snprintf(sub1, sizeof(sub1), "組成音：%s", tones);
    snprintf(sub2, sizeof(sub2), "Capo +%d  |  %u格起", s_capo, (unsigned)shape.baseFret);
    draw_text_centered(text_cx, top + (land ? 82 : 116), FONT_M16, sub1);
    draw_text_centered(text_cx, top + (land ? 108 : 144), FONT_M16, sub2);

    draw_chord_diagram(t, W - 18 - diag_w - 8, top + 7, diag_w, diag_h, shape);

    // 12 Roots grid
    const int r_cols = 6;
    const int r_gap = 8;
    const int r_top = top + card_h + (land ? 12 : 18);
    const int r_w = (W - 36 - (r_cols - 1) * r_gap) / r_cols;
    const int r_h = land ? 42 : 58;
    for (int i = 0; i < 12; ++i) {
        const int r = i / r_cols;
        const int c = i % r_cols;
        const int bx = 18 + c * (r_w + r_gap);
        const int by = r_top + r * (r_h + r_gap);
        if (i == s_root_idx) {
            t->fill(Rect{(int16_t)bx, (int16_t)by, (int16_t)r_w, (int16_t)r_h}, Paint::solid(Color::Black));
            draw_text_centered(bx + r_w / 2, by + (r_h - 20) / 2, FONT_M20, muse_guitar::rootName(i), Color::White);
        } else {
            t->stroke(Rect{(int16_t)bx, (int16_t)by, (int16_t)r_w, (int16_t)r_h}, Paint::solid(Color::Black), 2, 6);
            draw_text_centered(bx + r_w / 2, by + (r_h - 20) / 2, FONT_M20, muse_guitar::rootName(i));
        }
    }

    // 5 Qualities row
    static const char *const kQualLabels[5] = {"Maj", "m", "7", "m7", "sus4"};
    const int q_top = r_top + 2 * (r_h + r_gap) + (land ? 10 : 14);
    const int q_w = (W - 36 - 4 * r_gap) / 5;
    const int q_h = land ? 42 : 54;
    for (int i = 0; i < 5; ++i) {
        const int bx = 18 + i * (q_w + r_gap);
        if (i == s_qual_idx) {
            t->fill(Rect{(int16_t)bx, (int16_t)q_top, (int16_t)q_w, (int16_t)q_h}, Paint::solid(Color::Black));
            draw_text_centered(bx + q_w / 2, q_top + (q_h - 20) / 2, FONT_M20, kQualLabels[i], Color::White);
        } else {
            t->stroke(Rect{(int16_t)bx, (int16_t)q_top, (int16_t)q_w, (int16_t)q_h}, Paint::solid(Color::Black), 2, 6);
            draw_text_centered(bx + q_w / 2, q_top + (q_h - 20) / 2, FONT_M20, kQualLabels[i]);
        }
    }

    // Bottom actions: Capo - | Capo + | Play Arpeggio
    const int act_h = 56;
    const int act_y = H - act_h - 18;
    const int act_w = (W - 36 - 2 * 10) / 3;
    const char *labels[3] = {"Capo -", "Capo +", "試聽分解音"};
    for (int b = 0; b < 3; ++b) {
        const int bx = 18 + b * (act_w + 10);
        if (b == 2) {
            t->fill(Rect{(int16_t)bx, (int16_t)act_y, (int16_t)act_w, (int16_t)act_h}, Paint::solid(Color::Black));
            draw_text_centered(bx + act_w / 2, act_y + 16, FONT_M20, labels[b], Color::White);
        } else {
            t->stroke(Rect{(int16_t)bx, (int16_t)act_y, (int16_t)act_w, (int16_t)act_h}, Paint::solid(Color::Black), 2, 8);
            draw_text_centered(bx + act_w / 2, act_y + 16, FONT_M20, labels[b]);
        }
    }
}

static void draw_metronome_tab(freeink::ui::DisplayTarget *t, int W, int H)
{
    const bool land = (W > H);
    const int top = kHeaderH + kTabH + 14;
    const int beats = metro_beats_per_bar();
    s_metro_drawn_beat = s_metro_beat;

    // Big BPM display card
    const int card_h = land ? 128 : 196;
    t->stroke(Rect{18, (int16_t)top, (int16_t)(W - 36), (int16_t)card_h},
              Paint::solid(Color::Black), 2, 10);

    char bpm_s[24];
    snprintf(bpm_s, sizeof(bpm_s), "%d", s_metro_bpm);
    draw_text_centered(W / 2, top + (land ? 12 : 24), FONT_M44, bpm_s);

    char sub[48];
    snprintf(sub, sizeof(sub), "BPM  |  拍號 %s  |  %s", metro_sig_label(),
             s_metro_on ? "● 節拍進行中" : "已停止");
    draw_text_centered(W / 2, top + (land ? 64 : 88), FONT_M16, sub);

    // Beat indicator blocks
    const int bgap = 10;
    const int total_bw = W - 96;
    const int bw = (total_bw - (beats - 1) * bgap) / beats;
    const int bh = land ? 26 : 36;
    const int by = top + card_h - bh - (land ? 14 : 26);
    for (int i = 0; i < beats; ++i) {
        const int bx = 48 + i * (bw + bgap);
        const bool active = s_metro_on && (i == s_metro_beat);
        if (active) {
            t->fill(Rect{(int16_t)bx, (int16_t)by, (int16_t)bw, (int16_t)bh},
                    Paint::solid(Color::Black));
            char n_s[8];
            snprintf(n_s, sizeof(n_s), "%d", i + 1);
            draw_text_centered(bx + bw / 2, by + (bh - 16) / 2, FONT_M16, n_s, Color::White);
        } else {
            t->stroke(Rect{(int16_t)bx, (int16_t)by, (int16_t)bw, (int16_t)bh},
                      Paint::solid(Color::Black), (i == 0 ? 3 : 1), 6);
            char n_s[8];
            snprintf(n_s, sizeof(n_s), "%d", i + 1);
            draw_text_centered(bx + bw / 2, by + (bh - 16) / 2, FONT_M16, n_s);
        }
    }

    // Fine/coarse BPM buttons: -10 | -1 | +1 | +10
    const int r1_y = top + card_h + (land ? 14 : 22);
    const int r1_h = land ? 48 : 58;
    const int r1_w = (W - 36 - 3 * 10) / 4;
    static const char *const kAdj[4] = {"-10", "-1", "+1", "+10"};
    for (int i = 0; i < 4; ++i) {
        const int bx = 18 + i * (r1_w + 10);
        t->stroke(Rect{(int16_t)bx, (int16_t)r1_y, (int16_t)r1_w, (int16_t)r1_h},
                  Paint::solid(Color::Black), 2, 8);
        draw_text_centered(bx + r1_w / 2, r1_y + (r1_h - 20) / 2, FONT_M20, kAdj[i]);
    }

    // Quick style presets: 60 慢板 | 90 民謠 | 120 流行 | 150 搖滾
    const int r2_y = r1_y + r1_h + (land ? 12 : 16);
    const int r2_h = land ? 44 : 52;
    static const int kPresets[4] = {60, 90, 120, 150};
    static const char *const kPLbl[4] = {"60 慢板", "90 民謠", "120 流行", "150 搖滾"};
    for (int i = 0; i < 4; ++i) {
        const int bx = 18 + i * (r1_w + 10);
        const bool sel = (s_metro_bpm == kPresets[i]);
        if (sel) {
            t->fill(Rect{(int16_t)bx, (int16_t)r2_y, (int16_t)r1_w, (int16_t)r2_h}, Paint::solid(Color::Black));
            draw_text_centered(bx + r1_w / 2, r2_y + (r2_h - 16) / 2, FONT_M16, kPLbl[i], Color::White);
        } else {
            t->stroke(Rect{(int16_t)bx, (int16_t)r2_y, (int16_t)r1_w, (int16_t)r2_h}, Paint::solid(Color::Black), 2, 8);
            draw_text_centered(bx + r1_w / 2, r2_y + (r2_h - 16) / 2, FONT_M16, kPLbl[i]);
        }
    }

    // Bottom actions: Start/Stop | Time Signature
    const int act_h = 56;
    const int act_y = H - act_h - 18;
    const int act_w = (W - 36 - 12) / 2;
    t->fill(Rect{18, (int16_t)act_y, (int16_t)act_w, (int16_t)act_h}, Paint::solid(Color::Black));
    draw_text_centered(18 + act_w / 2, act_y + 16, FONT_M20, s_metro_on ? "停止節拍器" : "開始節拍器", Color::White);

    char sig_btn[32];
    snprintf(sig_btn, sizeof(sig_btn), "拍號：%s", metro_sig_label());
    t->stroke(Rect{(int16_t)(18 + act_w + 12), (int16_t)act_y, (int16_t)act_w, (int16_t)act_h},
              Paint::solid(Color::Black), 2, 8);
    draw_text_centered(18 + act_w + 12 + act_w / 2, act_y + 16, FONT_M20, sig_btn);
}

}  // namespace

void tuner_open(void)
{
    s_open = true;
    s_arp_active = false;
    s_mic_paused_for_voice = false;
    s_status[0] = '\0';
    navigation_changed();
    request_draw();
}

void tuner_close(void)
{
    if (!s_open) return;
    s_open = false;
    s_arp_active = false;
    s_metro_on = false;
    stop_mic();
    sticky_buzzer_stop();
    navigation_changed();
    request_draw();
}

bool tuner_is_open(void) { return s_open; }

void tuner_screen(Screen &frame)
{
    (void)frame;
    auto *t = target();
    if (!t) return;
    const int W = g_w, H = g_h;
    t->fill(Rect{0, 0, (int16_t)W, (int16_t)H}, Paint::solid(Color::White));
    draw_back_header(t, W);
    draw_tabs(t, W);
    if (s_tab == 0) {
        draw_tuner_tab(t, W, H);
    } else if (s_tab == 1) {
        draw_chords_tab(t, W, H);
    } else {
        draw_metronome_tab(t, W, H);
    }
    s_last_draw_us = esp_timer_get_time();
}

bool tuner_touch(int16_t x, int16_t y, bool down, bool is_move, int64_t now_us)
{
    (void)now_us;
    if (!s_open || !down || is_move) return s_open;
    const int W = g_w, H = g_h;
    const bool land = (W > H);

    // Header back / close
    if (y <= kHeaderH + 8 && (x <= 120 || x >= W - 96)) {
        tuner_close();
        return true;
    }

    // Tab bar
    if (y > kHeaderH && y <= kHeaderH + kTabH + 4) {
        const int idx = std::clamp((int)(x * 3 / std::max(1, W)), 0, 2);
        if (idx != s_tab) {
            if (s_tab == 0) stop_mic();
            s_tab = idx;
            s_arp_active = false;
            s_metro_on = false;
            sticky_buzzer_stop();
            request_draw();
        }
        return true;
    }

    if (s_tab == 0) {
        const int top = kHeaderH + kTabH + 10;
        const int card_h = land ? 148 : 226;
        const int cols = land ? 6 : 3;
        const int gap = 10;
        const int grid_top = top + card_h + (land ? 12 : 18);
        const int btn_w = (W - 36 - (cols - 1) * gap) / cols;
        const int btn_h = land ? 64 : 76;
        for (int i = 0; i < 6; ++i) {
            const int r = i / cols;
            const int c = i % cols;
            const int bx = 18 + c * (btn_w + gap);
            const int by = grid_top + r * (btn_h + gap);
            if (x >= bx && x <= bx + btn_w && y >= by && y <= by + btn_h) {
                s_string_idx = i;
                if (!s_mic_running) {
                    play_string_ref(i);
                } else {
                    s_auto_string = false;
                    snprintf(s_status, sizeof(s_status), "已鎖定 %s 弦",
                             muse_guitar::kTuningPresets[s_preset_idx].labels[i]);
                }
                request_draw();
                return true;
            }
        }

        // Mode chip row
        const int rows = land ? 1 : 2;
        const int chip_y = grid_top + rows * (btn_h + gap) + (land ? 8 : 14);
        const int chip_h = 40;
        const int chip_w = (W - 36 - 2 * 10) / 3;
        if (y >= chip_y - 4 && y <= chip_y + chip_h + 4) {
            const int c = (x < 18 + chip_w + 5) ? 0 : (x < 18 + 2 * chip_w + 15) ? 1 : 2;
            if (c == 0) {
                s_auto_string = !s_auto_string;
                snprintf(s_status, sizeof(s_status), s_auto_string ? "已切換為自動認弦" : "已鎖定目前弦位");
            } else if (c == 1) {
                s_preset_idx = (s_preset_idx + 1) % muse_guitar::kNumTuningPresets;
                snprintf(s_status, sizeof(s_status), "調音模式：%s",
                         muse_guitar::kTuningPresets[s_preset_idx].name);
            } else {
                s_a4_idx = (s_a4_idx + 1) % 3;
                snprintf(s_status, sizeof(s_status), "基準音高 A4 = %.0f Hz", kA4Refs[s_a4_idx]);
            }
            request_draw();
            return true;
        }

        // Bottom actions: Mic Toggle | Play Ref | Stop Sound
        const int act_h = 56;
        const int act_y = H - act_h - 18;
        const int act_w = (W - 36 - 2 * 10) / 3;
        if (y >= act_y - 6 && y <= act_y + act_h + 6) {
            const int b = (x < 18 + act_w + 5) ? 0 : (x < 18 + 2 * act_w + 15) ? 1 : 2;
            if (b == 0) {
                if (s_mic_running) {
                    stop_mic();
                    snprintf(s_status, sizeof(s_status), "已停止麥克風");
                } else {
                    sticky_buzzer_stop();
                    start_mic();
                }
            } else if (b == 1) {
                if (s_mic_running) stop_mic();
                play_string_ref(s_string_idx);
            } else {
                sticky_buzzer_stop();
                snprintf(s_status, sizeof(s_status), "已停止播放");
            }
            request_draw();
            return true;
        }
        return true;
    }

    if (s_tab == 1) {
        const int top = kHeaderH + kTabH + 10;
        const int card_h = land ? 148 : 228;
        const int r_cols = 6;
        const int r_gap = 8;
        const int r_top = top + card_h + (land ? 12 : 18);
        const int r_w = (W - 36 - (r_cols - 1) * r_gap) / r_cols;
        const int r_h = land ? 42 : 58;
        for (int i = 0; i < 12; ++i) {
            const int r = i / r_cols;
            const int c = i % r_cols;
            const int bx = 18 + c * (r_w + r_gap);
            const int by = r_top + r * (r_h + r_gap);
            if (x >= bx && x <= bx + r_w && y >= by && y <= by + r_h) {
                s_root_idx = i;
                request_draw();
                return true;
            }
        }
        const int q_top = r_top + 2 * (r_h + r_gap) + (land ? 10 : 14);
        const int q_w = (W - 36 - 4 * r_gap) / 5;
        const int q_h = land ? 42 : 54;
        if (y >= q_top && y <= q_top + q_h) {
            const int idx = std::clamp((int)((x - 18) / std::max(1, q_w + r_gap)), 0, 4);
            s_qual_idx = idx;
            request_draw();
            return true;
        }
        const int act_h = 56;
        const int act_y = H - act_h - 18;
        const int act_w = (W - 36 - 2 * 10) / 3;
        if (y >= act_y - 6 && y <= act_y + act_h + 6) {
            const int b = (x < 18 + act_w + 5) ? 0 : (x < 18 + 2 * act_w + 15) ? 1 : 2;
            if (b == 0) {
                if (s_capo > 0) --s_capo;
            } else if (b == 1) {
                if (s_capo < 7) ++s_capo;
            } else {
                start_chord_arp();
            }
            request_draw();
            return true;
        }
        return true;
    }

    // Tab 2: Metronome controls
    const int top = kHeaderH + kTabH + 14;
    const int card_h = land ? 128 : 196;
    const int r1_y = top + card_h + (land ? 14 : 22);
    const int r1_h = land ? 48 : 58;
    const int r1_w = (W - 36 - 3 * 10) / 4;
    if (y >= r1_y - 4 && y <= r1_y + r1_h + 4) {
        const int idx = std::clamp((int)((x - 18) / std::max(1, r1_w + 10)), 0, 3);
        static const int kDelta[4] = {-10, -1, 1, 10};
        s_metro_bpm = std::clamp(s_metro_bpm + kDelta[idx], 40, 240);
        request_draw();
        return true;
    }
    const int r2_y = r1_y + r1_h + (land ? 12 : 16);
    const int r2_h = land ? 44 : 52;
    if (y >= r2_y - 4 && y <= r2_y + r2_h + 4) {
        const int idx = std::clamp((int)((x - 18) / std::max(1, r1_w + 10)), 0, 3);
        static const int kPresets[4] = {60, 90, 120, 150};
        s_metro_bpm = kPresets[idx];
        request_draw();
        return true;
    }
    const int act_h = 56;
    const int act_y = H - act_h - 18;
    const int act_w = (W - 36 - 12) / 2;
    if (y >= act_y - 6 && y <= act_y + act_h + 6) {
        if (x < 18 + act_w + 6) {
            s_metro_on = !s_metro_on;
            if (s_metro_on) {
                s_metro_beat = 0;
                s_metro_next_us = esp_timer_get_time();
            } else {
                sticky_buzzer_stop();
            }
        } else {
            s_metro_sig_idx = (s_metro_sig_idx + 1) % 3;
            s_metro_beat = 0;
        }
        request_draw();
        return true;
    }
    return true;
}

bool tuner_tick(void)
{
    if (!s_open) return false;
    const int64_t now = esp_timer_get_time();

    // Metronome tick (accent on beat 0)
    if (s_tab == 2 && s_metro_on && now >= s_metro_next_us) {
        const bool accent = (s_metro_beat == 0);
        sticky_buzzer_tone(accent ? 1200 : 800, accent ? 35 : 25, accent ? 95 : 75, true);
        const int64_t interval_us = (int64_t)(60000000LL / std::max(40, s_metro_bpm));
        s_metro_next_us = now + interval_us;
        const int next_beat = (s_metro_beat + 1) % metro_beats_per_bar();
        const bool redraw = (s_metro_beat != s_metro_drawn_beat) && (now - s_last_draw_us >= 250000LL);
        s_metro_beat = next_beat;
        if (redraw) return true;
    }

    // Chord arpeggiator
    if (s_arp_active && now >= s_arp_next_us) {
        static constexpr int kIntv[5][4] = {
            {0, 4, 7, -1},
            {0, 3, 7, -1},
            {0, 4, 7, 10},
            {0, 3, 7, 10},
            {0, 5, 7, -1},
        };
        const int q = (s_qual_idx >= 0 && s_qual_idx < 5) ? s_qual_idx : 0;
        if (s_arp_step >= 4 || kIntv[q][s_arp_step] < 0) {
            s_arp_active = false;
        } else {
            const int midi = 48 + ((s_root_idx + s_capo) % 12) + kIntv[q][s_arp_step];
            const float hz = muse_guitar::midiToFreq(midi, kA4Refs[s_a4_idx]);
            sticky_buzzer_tone((int)muse_guitar::compensateBuzzerFreq(hz), 210, 85, true);
            ++s_arp_step;
            s_arp_next_us = now + 240000LL;
        }
    }

    if (s_mic_paused_for_voice) {
        s_mic_paused_for_voice = false;
        snprintf(s_status, sizeof(s_status), "語音已接管，麥克風自動暫停");
        return true;
    }

    // Dirty-gated live pitch UI refresh on Tab 0
    if (s_tab == 0 && s_mic_running && (now - s_last_draw_us) >= kUiMinIntervalUs) {
        LivePitch snap;
        portENTER_CRITICAL(&s_pitch_mux);
        snap = s_live;
        portEXIT_CRITICAL(&s_pitch_mux);

        const bool sig_changed = (snap.valid != s_drawn.valid);
        const bool note_changed = (snap.valid && (snap.midi != s_drawn.midi || snap.target_str != s_drawn.target_str));
        const bool cents_changed = (snap.valid && fabsf(snap.cents - s_drawn.cents) >= 2.0f);
        const bool lvl_changed = (fabsf(snap.dbfs - s_drawn.dbfs) >= 6.0f);
        if (sig_changed || note_changed || cents_changed || lvl_changed) {
            return true;
        }
    }
    return false;
}

}  // namespace muse_eink
