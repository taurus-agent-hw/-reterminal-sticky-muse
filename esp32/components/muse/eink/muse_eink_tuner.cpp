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

#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstring>

namespace muse_eink {
namespace {

static const char *TAG = "tuner";

static constexpr int kHeaderH = 62;
static constexpr int kTabH = 42;
static constexpr int kYinWin = 1024;
static constexpr int kYinHop = MUSE_AUDIO_CHUNK;  // 320 samples (20 ms)
static constexpr int64_t kMicHoldUs = 1500000LL;  // Hold last pitch 1.5 s
static constexpr int64_t kUiMinIntervalUs = 250000LL;  // Snappier e-ink pitch updates

static std::atomic<bool> s_open{false};
static std::atomic<int> s_tab{0}; // 0 = Live Tuner, 1 = Chords, 2 = Photo Clock
static int s_string_idx = 0;     // 0..5
static int s_preset_idx = 0;     // 0 = Standard E, 1 = Drop D, 2 = Eb
static int s_a4_idx = 0;         // 0 = 440, 1 = 442, 2 = 432
static bool s_auto_string = true;
static const float kA4Refs[3] = {440.0f, 442.0f, 432.0f};

// Live YIN microphone state
static std::atomic<TaskHandle_t> s_mic_task{nullptr};
static std::atomic<bool> s_mic_alive{false};
static std::atomic<bool> s_mic_want{false};
static std::atomic<bool> s_mic_running{false};
static std::atomic<int> s_a4_idx_atomic{0};
static std::atomic<int> s_preset_idx_atomic{0};
static std::atomic<int> s_string_idx_atomic{0};
static std::atomic<bool> s_auto_string_atomic{true};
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
static std::atomic<bool> s_mic_paused_for_voice{false};

// Chord transposer state
static int s_root_idx = 0;       // 0..11 (C..B)
static int s_qual_idx = 0;       // 0..4 (Maj, m, 7, m7, sus4)
static int s_capo = 0;           // 0..7
static bool s_arp_active = false;
static int s_arp_step = 0;
static int64_t s_arp_next_us = 0;

// Metronome state (P1-14: hardware esp_timer keeps audio ticks jitter-free during SPI redraws)
static std::atomic<bool> s_metro_on{false};
static std::atomic<int> s_metro_bpm{90};         // 40..240
static std::atomic<int> s_metro_sig_idx{0};      // 0=4/4, 1=3/4, 2=6/8
static std::atomic<int> s_metro_beat{0};
static int64_t s_metro_next_us = 0;
static int s_metro_drawn_beat = -1;
static esp_timer_handle_t s_metro_timer = nullptr;
static int metro_beats_per_bar(void) {
    int si = s_metro_sig_idx.load(std::memory_order_relaxed);
    return (si == 1) ? 3 : (si == 2) ? 6 : 4;
}
static const char *metro_sig_label(void) {
    int si = s_metro_sig_idx.load(std::memory_order_relaxed);
    return (si == 1) ? "3/4" : (si == 2) ? "6/8" : "4/4";
}

static void metro_timer_cb(void *)
{
    if (!s_metro_on.load(std::memory_order_acquire) || !s_open.load(std::memory_order_relaxed) ||
        s_tab.load(std::memory_order_relaxed) != 2) {
        return;
    }
    const int beat = s_metro_beat.load(std::memory_order_relaxed);
    const bool accent = (beat == 0);
    sticky_buzzer_tone(accent ? 1320 : 880, accent ? 28 : 20, accent ? 95 : 75, false);
    s_metro_beat.store((beat + 1) % metro_beats_per_bar(), std::memory_order_relaxed);
}

static void metro_reschedule_timer(void)
{
    if (!s_metro_timer) {
        esp_timer_create_args_t ta{};
        ta.callback = metro_timer_cb;
        ta.name = "tuner_metro";
        esp_timer_create(&ta, &s_metro_timer);
    }
    if (!s_metro_timer) return;
    esp_timer_stop(s_metro_timer);
    if (s_metro_on.load(std::memory_order_acquire)) {
        const uint64_t period_us = (uint64_t)(60000000ULL / (uint64_t)std::max(40, s_metro_bpm.load(std::memory_order_relaxed)));
        esp_timer_start_periodic(s_metro_timer, period_us);
    }
}

static void metro_stop_all(void)
{
    s_metro_on.store(false, std::memory_order_release);
    if (s_metro_timer) esp_timer_stop(s_metro_timer);
}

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
    int prev_midi = 0;

    int prev_gain_override = muse_audio_mic_gain_override_db();
    int agc_db = 12;
    muse_audio_set_mic_exclusive(true);
    muse_audio_mic_gain_override(agc_db);
    int64_t last_agc_us = esp_timer_get_time();
    int64_t last_quiet_us = last_agc_us;
    int64_t last_log_us = 0;

    int cal_hops = -3; /* discard first 3 hops for DMA/HPF settle */
    int read_fail_streak = 0;
    int64_t cal_t0_us = 0;
    float eff_sr = (float)MUSE_AUDIO_RATE;

    muse_audio_power(true);
    vTaskDelay(pdMS_TO_TICKS(30));
    s_mic_running.store(true, std::memory_order_release);

    while (s_mic_want.load(std::memory_order_acquire) && s_open.load(std::memory_order_relaxed) && s_tab.load(std::memory_order_relaxed) == 0) {
        if (muse_voice_in_call() || muse_voice_wifi_busy() || muse_voice_in_client_capture()) {
            s_mic_paused_for_voice = true;
            break;
        }
        if (muse_audio_read(s_hop, kYinHop) != ESP_OK) {
            if (cal_hops < 51) {
                cal_hops = -3;
                cal_t0_us = 0;
            }
            if (read_fail_streak < 100) ++read_fail_streak;
            if (read_fail_streak == 1 || (read_fail_streak % 8) == 0) {
                muse_audio_power(true);
            }
            const uint32_t delay_ms = (read_fail_streak <= 2) ? 20u : (read_fail_streak <= 5) ? 50u : (read_fail_streak <= 10) ? 100u : 250u;
            vTaskDelay(pdMS_TO_TICKS(delay_ms));
            continue;
        }
        read_fail_streak = 0;
        const int64_t now = esp_timer_get_time();
        if (cal_hops < 51) {
            if (cal_hops == 0) cal_t0_us = now;
            ++cal_hops;
            if (cal_hops == 51 && cal_t0_us > 0 && now > cal_t0_us) {
                const float dt_s = (float)(now - cal_t0_us) / 1000000.0f;
                const float meas_sr = (50.0f * (float)kYinHop) / dt_s;
                if (meas_sr >= 14500.0f && meas_sr <= 17500.0f) {
                    eff_sr = meas_sr;
                }
                ESP_LOGW(TAG, "tuner pdm: gain=%ddB measured_sr=%.1fHz eff_sr=%.1fHz", agc_db, meas_sr, eff_sr);
            }
        }

        int peak = 0;
        for (int i = 0; i < kYinHop; ++i) {
            const int a = s_hop[i] < 0 ? -(int)s_hop[i] : (int)s_hop[i];
            if (a > peak) peak = a;
        }

        // Slide 1024-sample window
        memmove(s_win, s_win + kYinHop, (kYinWin - kYinHop) * sizeof(int16_t));
        memcpy(s_win + (kYinWin - kYinHop), s_hop, kYinHop * sizeof(int16_t));

        const float db = muse_audio_dbfs(s_hop, kYinHop);
        if (peak >= 30000 && agc_db > 0 && (now - last_agc_us) >= 160000LL) {
            agc_db = std::max(0, agc_db - 6);
            muse_audio_mic_gain_override(agc_db);
            last_agc_us = now;
            last_quiet_us = now;
        } else if (db > -44.0f) {
            last_quiet_us = now;
        } else if ((now - last_quiet_us) >= 700000LL && agc_db < 24 && (now - last_agc_us) >= 700000LL) {
            agc_db = std::min(24, agc_db + 6);
            muse_audio_mic_gain_override(agc_db);
            last_agc_us = now;
            last_quiet_us = now;
        }

        const int a4_idx = std::clamp(s_a4_idx_atomic.load(std::memory_order_relaxed), 0, (int)(sizeof(kA4Refs) / sizeof(kA4Refs[0])) - 1);
        const float a4 = kA4Refs[a4_idx];
        const int preset_count = (int)(sizeof(muse_guitar::kTuningPresets) / sizeof(muse_guitar::kTuningPresets[0]));
        const int preset = std::clamp(s_preset_idx_atomic.load(std::memory_order_relaxed), 0, preset_count - 1);
        const bool auto_str = s_auto_string_atomic.load(std::memory_order_relaxed);
        const int locked_str = std::clamp(s_string_idx_atomic.load(std::memory_order_relaxed), 0, 5);

        const muse_guitar::PitchResult r =
            muse_guitar::detectPitchYin(s_win, kYinWin, eff_sr, a4, 0.16f);

        bool do_log = false;
        float log_med = 0.0f;
        float log_cents = 0.0f;

        /* Compute median3 & centsFromTarget (log2f/powf) OUTSIDE portENTER_CRITICAL (v3.0.22 P2-3). */
        bool pitch_ok = false;
        float med_hz = 0.0f;
        int near_str = 0;
        float new_cents = 0.0f;
        if (r.valid && std::isfinite(r.freqHz) && r.freqHz >= 62.0f && r.freqHz <= 460.0f) {
            if (prev_midi == 0 || std::abs(r.midiNote - prev_midi) > 2) {
                f_count = 0;
                smooth_init = false;
            }
            prev_midi = r.midiNote;
            f_hist[f_count % 3] = r.freqHz;
            ++f_count;
            med_hz = (f_count >= 3) ? median3(f_hist[0], f_hist[1], f_hist[2]) : r.freqHz;
            near_str = std::clamp(
                auto_str ? muse_guitar::nearestStringInPreset(r.midiNote, preset) : locked_str,
                0, 5);
            const int target_midi = muse_guitar::kTuningPresets[preset].midi[near_str];
            const float raw_cents = muse_guitar::centsFromTarget(med_hz, target_midi, a4);
            if (std::isfinite(raw_cents)) {
                if (!smooth_init || !std::isfinite(smooth_cents)) {
                    smooth_cents = raw_cents;
                    smooth_init = true;
                } else {
                    smooth_cents = smooth_cents * 0.45f + raw_cents * 0.55f;
                }
                new_cents = std::clamp(smooth_cents, -99.0f, 99.0f);
                pitch_ok = true;
                if ((now - last_log_us) >= 600000LL) {
                    last_log_us = now;
                    do_log = true;
                    log_med = med_hz;
                    log_cents = smooth_cents;
                }
            }
        }

        portENTER_CRITICAL(&s_pitch_mux);
        s_live.dbfs = db;
        s_live.has_signal = (db > -48.0f);
        if (pitch_ok) {
            s_live.valid = true;
            s_live.freq_hz = med_hz;
            s_live.cents = new_cents;
            s_live.conf = r.confidence;
            s_live.midi = r.midiNote;
            s_live.target_str = near_str;
            s_live.last_valid_us = now;
        } else if (now >= s_live.last_valid_us && (now - s_live.last_valid_us) > kMicHoldUs) {
            s_live.valid = false;
            smooth_init = false;
            f_count = 0;
            prev_midi = 0;
        }
        portEXIT_CRITICAL(&s_pitch_mux);

        if (do_log) {
            ESP_LOGW(TAG, "tuner lock: gain=%ddB db=%.1f peak=%d raw=%.2f med=%.2f c=%+.1f conf=%.2f sr=%.1f",
                     agc_db, db, peak, r.freqHz, log_med, log_cents, r.confidence, eff_sr);
        }
    }

    muse_audio_mic_gain_override(prev_gain_override);
    muse_audio_set_mic_exclusive(false);
    s_mic_running.store(false, std::memory_order_release);
    s_mic_want.store(false, std::memory_order_release);
    s_mic_task.store(nullptr, std::memory_order_release);
    s_mic_alive.store(false, std::memory_order_release);
    vTaskDelete(nullptr);
}

static void start_mic(void)
{
    if (s_mic_running.load(std::memory_order_acquire) || s_mic_alive.load(std::memory_order_acquire)) return;
    if (muse_voice_in_call() || muse_voice_wifi_busy() || muse_voice_in_client_capture()) {
        snprintf(s_status, sizeof(s_status), "語音使用中，稍後再開啟麥克風");
        return;
    }
    s_mic_paused_for_voice = false;
    s_a4_idx_atomic.store(s_a4_idx, std::memory_order_relaxed);
    s_preset_idx_atomic.store(s_preset_idx, std::memory_order_relaxed);
    s_string_idx_atomic.store(s_string_idx, std::memory_order_relaxed);
    s_auto_string_atomic.store(s_auto_string, std::memory_order_relaxed);
    s_mic_want.store(true, std::memory_order_release);
    portENTER_CRITICAL(&s_pitch_mux);
    s_live = LivePitch{};
    portEXIT_CRITICAL(&s_pitch_mux);
    s_mic_alive.store(true, std::memory_order_release);
    TaskHandle_t created = nullptr;
    const BaseType_t ok = xTaskCreate(tuner_mic_task, "tuner_mic", 6144, nullptr, 3, &created);
    if (ok != pdPASS) {
        s_mic_want.store(false, std::memory_order_release);
        s_mic_task.store(nullptr, std::memory_order_release);
        s_mic_alive.store(false, std::memory_order_release);
        snprintf(s_status, sizeof(s_status), "麥克風啟動失敗");
    } else {
        if (s_mic_alive.load(std::memory_order_acquire)) {
            TaskHandle_t expected = nullptr;
            s_mic_task.compare_exchange_strong(expected, created, std::memory_order_release);
        }
        snprintf(s_status, sizeof(s_status), "麥克風已開啟，請撥動琴弦");
    }
}

static void stop_mic(void)
{
    s_mic_want.store(false, std::memory_order_release);
    for (int i = 0; i < 150 && s_mic_alive.load(std::memory_order_acquire); ++i) {
        vTaskDelay(pdMS_TO_TICKS(10));
    }
    /* Only release exclusive mic if task already exited (otherwise task releases it on exit, preventing concurrent I2S reads). */
    if (!s_mic_alive.load(std::memory_order_acquire)) {
        muse_audio_set_mic_exclusive(false);
    }
    portENTER_CRITICAL(&s_pitch_mux);
    s_live = LivePitch{};
    portEXIT_CRITICAL(&s_pitch_mux);
}

static void play_string_ref(int idx)
{
    if (idx < 0 || idx > 5) return;
    const int p_idx = std::clamp(s_preset_idx, 0, muse_guitar::kNumTuningPresets - 1);
    const int a_idx = std::clamp(s_a4_idx, 0, 2);
    const auto &preset = muse_guitar::kTuningPresets[p_idx];
    const float a4 = kA4Refs[a_idx];
    const float raw_hz = muse_guitar::midiToFreq(preset.midi[idx], a4);
    const uint32_t out_hz = muse_guitar::compensateBuzzerFreq(raw_hz);
    sticky_buzzer_tone((int)out_hz, 650, 90, false);
    if (out_hz != (uint32_t)(raw_hz + 0.5f)) {
        snprintf(s_status, sizeof(s_status), "%s %.1f Hz (升八度 %lu Hz)",
                 preset.labels[idx], raw_hz, (unsigned long)out_hz);
    } else {
        snprintf(s_status, sizeof(s_status), "%s %.1f Hz",
                 preset.labels[idx], raw_hz);
    }
}

static void trigger_arp_step(int64_t now)
{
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
        return;
    }
    const int a_idx = std::clamp(s_a4_idx, 0, 2);
    const int root = ((s_root_idx + s_capo) % 12 + 12) % 12;
    const int midi = 48 + root + kIntv[q][s_arp_step];
    const float hz = muse_guitar::midiToFreq(midi, kA4Refs[a_idx]);
    sticky_buzzer_tone((int)muse_guitar::compensateBuzzerFreq(hz), 165, 85, false);
    ++s_arp_step;
    s_arp_next_us += 205000LL;
    if (s_arp_next_us < now - 100000LL) {
        s_arp_next_us = now + 205000LL;
    }
}

static void start_chord_arp(void)
{
    const int64_t now = esp_timer_get_time();
    s_arp_active = true;
    s_arp_step = 0;
    s_arp_next_us = now;
    trigger_arp_step(now);
}

static void draw_back_header(freeink::ui::DisplayTarget *t, int W)
{
    t->line(freeink::ui::Point{34, 20}, freeink::ui::Point{20, 31}, 2, Paint::solid(Color::Black));
    t->line(freeink::ui::Point{20, 31}, freeink::ui::Point{34, 42}, 2, Paint::solid(Color::Black));
    t->fill(Rect{22, 30, 24, 3}, Paint::solid(Color::Black));
    draw_text_centered(W / 2, 14, FONT_M28, "吉他調音與工具");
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
    const int p_idx = std::clamp(s_preset_idx, 0, muse_guitar::kNumTuningPresets - 1);
    const int a_idx = std::clamp(s_a4_idx, 0, 2);
    const auto &preset = muse_guitar::kTuningPresets[p_idx];
    const float a4 = kA4Refs[a_idx];

    LivePitch snap;
    portENTER_CRITICAL(&s_pitch_mux);
    snap = s_live;
    portEXIT_CRITICAL(&s_pitch_mux);
    s_drawn = snap;

    const int active_str = (s_mic_running && snap.valid && s_auto_string) ? snap.target_str : s_string_idx;
    const float target_hz = muse_guitar::midiToFreq(preset.midi[active_str], a4);

    // Main pitch display area (frameless divider-line design matching Home/Pomodoro)
    const int top = kHeaderH + kTabH + (land ? 6 : 10);
    const int card_x = 18;
    const int card_w = W - 36;
    const int card_h = land ? 132 : 236;

    // Top row: live mic status text + signal bar (minimal borders)
    if (s_mic_running) {
        t->fill(Rect{(int16_t)card_x, (int16_t)(top + 6), 116, 28}, Paint::solid(Color::Black));
        draw_text_centered(card_x + 58, top + 11, FONT_M16, "● 收音中", Color::White);
    } else {
        draw_text(card_x + 4, top + 11, FONT_M16, "待機模式");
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

    // Hero note using FONT_M84 (slot 6) / FONT_M36 (slot 7) — FONT_M44 (slot 8) fell back to 8px
    const bool in_tune = (s_mic_running && snap.valid && fabsf(snap.cents) <= 5.0f);
    char big_note[16];
    snprintf(big_note, sizeof(big_note), "%s", preset.labels[active_str]);
    draw_text_centered(W / 2, top + (land ? 16 : 38), land ? FONT_M36 : FONT_M84, big_note, Color::Black, land ? 1 : 2);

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
    draw_text_centered(W / 2, top + (land ? 64 : 126), FONT_M16, freq_line);

    // Visual Pitch Meter Bar (-50c .. +50c) with live pointer needle
    const int bar_x = card_x + 28;
    const int bar_w = card_w - 56;
    const int bar_y = top + card_h - (land ? 24 : 56);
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
    draw_text_centered(bar_x, bar_y + (land ? 10 : 12), FONT_M16, "-50c");
    draw_text_centered(bar_x + bar_w, bar_y + (land ? 10 : 12), FONT_M16, "+50c");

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

    // Coaching label below bar + subtle bottom divider (no heavy outer box)
    if (!land) {
        const char *hint = "點選下方「開啟麥克風」開始調音";
        if (s_mic_running && !snap.valid) {
            hint = "準備就緒，請單獨撥動一根琴弦";
        } else if (s_mic_running && in_tune) {
            hint = "● 準音 ✓ 音高剛剛好";
        } else if (s_mic_running && snap.cents < -5.0f) {
            hint = "▲ 偏低 — 請慢慢轉緊弦鈕";
        } else if (s_mic_running && snap.cents > 5.0f) {
            hint = "▼ 偏高 — 請稍微放鬆弦鈕";
        }
        draw_text_centered(W / 2, top + card_h - 28, FONT_M16, hint);
    }
    t->fill(Rect{(int16_t)card_x, (int16_t)(top + card_h), (int16_t)card_w, 1}, Paint::solid(Color::DarkGray));

    // 6-String Grid
    const int cols = land ? 6 : 3;
    const int gap = 10;
    const int grid_top = top + card_h + (land ? 8 : 18);
    const int btn_w = (W - 36 - (cols - 1) * gap) / cols;
    const int btn_h = land ? 54 : 76;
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
            draw_text_centered(bx + btn_w / 2, by + (land ? 6 : 14), FONT_M28, preset.labels[i], Color::White);
            draw_text_centered(bx + btn_w / 2, by + btn_h - (land ? 20 : 24), FONT_M16, hz_s, Color::White);
        } else {
            t->stroke(Rect{(int16_t)bx, (int16_t)by, (int16_t)btn_w, (int16_t)btn_h}, Paint::solid(Color::DarkGray), 1, 6);
            draw_text_centered(bx + btn_w / 2, by + (land ? 6 : 14), FONT_M28, preset.labels[i]);
            draw_text_centered(bx + btn_w / 2, by + btn_h - (land ? 20 : 24), FONT_M16, hz_s);
        }
    }

    // Mode chip row: Auto/Lock | Preset | A4 Ref
    const int rows = land ? 1 : 2;
    const int chip_y = grid_top + rows * (btn_h + gap) + (land ? 4 : 14);
    const int chip_h = land ? 34 : 40;
    const int chip_w = (W - 36 - 2 * 10) / 3;
    char a4_lbl[20];
    snprintf(a4_lbl, sizeof(a4_lbl), "A4=%.0f", a4);
    const char *chips[3] = {
        s_auto_string ? "● 自動認弦" : "鎖定弦位",
        preset.name,
        a4_lbl
    };
    for (int i = 0; i < 3; ++i) {
        const int bx = 18 + i * (chip_w + 10);
        t->fill(Rect{(int16_t)(bx + 12), (int16_t)(chip_y + chip_h - 1), (int16_t)(chip_w - 24), 1},
                Paint::solid(Color::DarkGray));
        draw_text_centered(bx + chip_w / 2, chip_y + (land ? 7 : 10), FONT_M16, chips[i]);
    }

    // Bottom action row: Mic Toggle | Play Ref | Stop Sound
    const int act_h = land ? 46 : 56;
    const int act_y = H - act_h - (land ? 12 : 18);
    const int act_w = (W - 36 - 2 * 10) / 3;
    const char *act_labels[3] = {
        s_mic_running ? "停止麥克風" : "開啟麥克風",
        "播放參考音",
        "停止聲音"
    };
    for (int b = 0; b < 3; ++b) {
        const int bx = 18 + b * (act_w + 10);
        const int ty_off = (act_h - 22) / 2;
        if (b == 0) {
            t->fill(Rect{(int16_t)bx, (int16_t)act_y, (int16_t)act_w, (int16_t)act_h}, Paint::solid(Color::Black));
            draw_text_centered(bx + act_w / 2, act_y + ty_off, FONT_M20, act_labels[b], Color::White);
        } else {
            t->stroke(Rect{(int16_t)bx, (int16_t)act_y, (int16_t)act_w, (int16_t)act_h}, Paint::solid(Color::DarkGray), 1, 6);
            draw_text_centered(bx + act_w / 2, act_y + ty_off, FONT_M20, act_labels[b]);
        }
    }

    if (s_status[0]) {
        const int sy = std::max(chip_y + chip_h + 4, act_y - (land ? 22 : 26));
        draw_text_centered(W / 2, sy, FONT_M16, s_status);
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

    // Geometric Open (O) / Muted (X) markers above nut (consistent baseline across fonts)
    const int mk_y = y + 12;
    const int mk_r = 5;
    auto fill_disc = [&](int cx, int cy, int r) {
        for (int dy = -r; dy <= r; ++dy) {
            const int dx = (int)sqrtf((float)(r * r - dy * dy));
            t->fill(Rect{(int16_t)(cx - dx), (int16_t)(cy + dy),
                         (int16_t)(dx * 2 + 1), 1}, Paint::solid(Color::Black));
        }
    };
    for (int s = 0; s < 6; ++s) {
        const int sx = gx + s * str_gap;
        const int8_t fr = shape.frets[s];
        if (fr < 0) {
            t->line(freeink::ui::Point{(int16_t)(sx - mk_r), (int16_t)(mk_y - mk_r)},
                    freeink::ui::Point{(int16_t)(sx + mk_r), (int16_t)(mk_y + mk_r)}, 2, Paint::solid(Color::DarkGray));
            t->line(freeink::ui::Point{(int16_t)(sx + mk_r), (int16_t)(mk_y - mk_r)},
                    freeink::ui::Point{(int16_t)(sx - mk_r), (int16_t)(mk_y + mk_r)}, 2, Paint::solid(Color::DarkGray));
        } else if (fr == 0) {
            t->stroke(Rect{(int16_t)(sx - mk_r), (int16_t)(mk_y - mk_r),
                           (int16_t)(mk_r * 2 + 1), (int16_t)(mk_r * 2 + 1)},
                      Paint::solid(Color::Black), 2, (int16_t)mk_r);
        }
    }

    // Automatic barre bar on fret 1 when >= 3 strings press fret 1 with no open/muted gap inside
    const int dot_r = std::max(6, std::min(str_gap, fret_gap) / 3);
    int barre_l = -1, barre_r = -1, barre_cnt = 0;
    for (int s = 0; s < 6; ++s) {
        if (shape.frets[s] == 1) {
            if (barre_l < 0) barre_l = s;
            barre_r = s;
            ++barre_cnt;
        }
    }
    bool draw_barre = (barre_cnt >= 2 && (barre_r - barre_l) >= 2);
    if (draw_barre) {
        for (int s = barre_l; s <= barre_r; ++s) {
            if (shape.frets[s] <= 0) { draw_barre = false; break; }
        }
    }
    if (draw_barre) {
        const int bx0 = gx + barre_l * str_gap;
        const int bx1 = gx + barre_r * str_gap;
        const int fy = gy + fret_gap / 2;
        fill_disc(bx0, fy, dot_r);
        fill_disc(bx1, fy, dot_r);
        t->fill(Rect{(int16_t)bx0, (int16_t)(fy - dot_r),
                     (int16_t)(bx1 - bx0 + 1), (int16_t)(dot_r * 2 + 1)},
                Paint::solid(Color::Black));
    }

    // Round finger dots
    for (int s = 0; s < 6; ++s) {
        const int8_t fr = shape.frets[s];
        if (fr < 1 || fr > 5) continue;
        if (draw_barre && fr == 1 && s >= barre_l && s <= barre_r) continue;
        const int sx = gx + s * str_gap;
        const int fy = gy + (fr - 1) * fret_gap + fret_gap / 2;
        fill_disc(sx, fy, dot_r);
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

    // Top chord area (frameless divider-line design matching Home/Pomodoro)
    const int card_h = land ? 148 : 228;
    const int diag_w = land ? 168 : 196;
    const int diag_h = card_h - 14;
    const int text_cx = 18 + (W - 36 - diag_w) / 2;
    const bool long_name = (strlen(chord_name) >= 4);
    draw_text_centered(text_cx, top + (land ? 24 : (long_name ? 52 : 28)),
                       (land || long_name) ? FONT_M36 : FONT_M84, chord_name, Color::Black,
                       (land || long_name) ? 1 : 2);

    char sub1[64], sub2[48];
    snprintf(sub1, sizeof(sub1), "組成音：%s", tones);
    snprintf(sub2, sizeof(sub2), "Capo +%d  ·  %u 格起", s_capo, (unsigned)shape.baseFret);
    draw_text_centered(text_cx, top + (land ? 80 : 124), FONT_M16, sub1);
    draw_text_centered(text_cx, top + (land ? 108 : 154), FONT_M16, sub2);

    draw_chord_diagram(t, W - 18 - diag_w - 8, top + 7, diag_w, diag_h, shape);
    t->fill(Rect{18, (int16_t)(top + card_h), (int16_t)(W - 36), 1}, Paint::solid(Color::DarkGray));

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
            t->stroke(Rect{(int16_t)bx, (int16_t)by, (int16_t)r_w, (int16_t)r_h}, Paint::solid(Color::DarkGray), 1, 6);
            draw_text_centered(bx + r_w / 2, by + (r_h - 20) / 2, FONT_M20, muse_guitar::rootName(i));
        }
    }

    // 5 Qualities row (clamp above bottom action row in landscape to prevent overlap)
    static const char *const kQualLabels[5] = {"Maj", "m", "7", "m7", "sus4"};
    const int act_h = land ? 46 : 56;
    const int act_y = H - act_h - (land ? 12 : 18);
    int q_top = r_top + 2 * (r_h + r_gap) + (land ? 8 : 14);
    const int q_w = (W - 36 - 4 * r_gap) / 5;
    const int q_h = land ? 38 : 54;
    if (q_top + q_h + 8 > act_y) q_top = std::max(r_top, act_y - q_h - 8);
    for (int i = 0; i < 5; ++i) {
        const int bx = 18 + i * (q_w + r_gap);
        if (i == s_qual_idx) {
            t->fill(Rect{(int16_t)bx, (int16_t)q_top, (int16_t)q_w, (int16_t)q_h}, Paint::solid(Color::Black));
            draw_text_centered(bx + q_w / 2, q_top + (q_h - 20) / 2, FONT_M20, kQualLabels[i], Color::White);
        } else {
            t->stroke(Rect{(int16_t)bx, (int16_t)q_top, (int16_t)q_w, (int16_t)q_h}, Paint::solid(Color::DarkGray), 1, 6);
            draw_text_centered(bx + q_w / 2, q_top + (q_h - 20) / 2, FONT_M20, kQualLabels[i]);
        }
    }

    // Bottom actions: Capo - | Capo + | Play Arpeggio
    const int act_w = (W - 36 - 2 * 10) / 3;
    const char *labels[3] = {"Capo -", "Capo +", "試聽分解音"};
    for (int b = 0; b < 3; ++b) {
        const int bx = 18 + b * (act_w + 10);
        if (b == 2) {
            t->fill(Rect{(int16_t)bx, (int16_t)act_y, (int16_t)act_w, (int16_t)act_h}, Paint::solid(Color::Black));
            draw_text_centered(bx + act_w / 2, act_y + 16, FONT_M20, labels[b], Color::White);
        } else {
            t->stroke(Rect{(int16_t)bx, (int16_t)act_y, (int16_t)act_w, (int16_t)act_h}, Paint::solid(Color::DarkGray), 1, 6);
            draw_text_centered(bx + act_w / 2, act_y + 16, FONT_M20, labels[b]);
        }
    }
}

static void draw_metronome_tab(freeink::ui::DisplayTarget *t, int W, int H)
{
    const bool land = (W > H);
    const int top = kHeaderH + kTabH + 14;
    const int beats = metro_beats_per_bar();
    const int cur_bpm = s_metro_bpm.load(std::memory_order_relaxed);
    const bool m_on = s_metro_on.load(std::memory_order_acquire);
    const int m_beat = s_metro_beat.load(std::memory_order_relaxed);
    s_metro_drawn_beat = m_beat;

    // Big BPM display area (frameless divider-line design matching Home/Pomodoro)
    const int card_h = land ? 132 : 204;

    char bpm_s[24];
    snprintf(bpm_s, sizeof(bpm_s), "%d", cur_bpm);
    draw_text_centered(W / 2, top + (land ? 12 : 14), land ? FONT_M36 : FONT_M84, bpm_s, Color::Black, land ? 1 : 2);

    char sub[48];
    snprintf(sub, sizeof(sub), "BPM  ·  拍號 %s  ·  %s", metro_sig_label(),
             m_on ? "● 進行中" : "已停止");
    draw_text_centered(W / 2, top + (land ? 62 : 104), FONT_M16, sub);

    // Beat indicator blocks
    const int bgap = 10;
    const int total_bw = W - 96;
    const int bw = (total_bw - (beats - 1) * bgap) / beats;
    const int bh = land ? 26 : 36;
    const int by = top + card_h - bh - (land ? 14 : 26);
    for (int i = 0; i < beats; ++i) {
        const int bx = 48 + i * (bw + bgap);
        const bool active = m_on && (i == m_beat);
        if (active) {
            t->fill(Rect{(int16_t)bx, (int16_t)by, (int16_t)bw, (int16_t)bh},
                    Paint::solid(Color::Black));
            char n_s[8];
            snprintf(n_s, sizeof(n_s), "%d", i + 1);
            draw_text_centered(bx + bw / 2, by + (bh - 16) / 2, FONT_M16, n_s, Color::White);
        } else {
            t->stroke(Rect{(int16_t)bx, (int16_t)by, (int16_t)bw, (int16_t)bh},
                      Paint::solid(i == 0 ? Color::Black : Color::DarkGray), (i == 0 ? 2 : 1), 6);
            char n_s[8];
            snprintf(n_s, sizeof(n_s), "%d", i + 1);
            draw_text_centered(bx + bw / 2, by + (bh - 16) / 2, FONT_M16, n_s);
        }
    }

    t->fill(Rect{18, (int16_t)(top + card_h), (int16_t)(W - 36), 1}, Paint::solid(Color::DarkGray));

    // Fine/coarse BPM buttons: -10 | -1 | +1 | +10
    const int r1_y = top + card_h + (land ? 14 : 22);
    const int r1_h = land ? 48 : 58;
    const int r1_w = (W - 36 - 3 * 10) / 4;
    static const char *const kAdj[4] = {"-10", "-1", "+1", "+10"};
    for (int i = 0; i < 4; ++i) {
        const int bx = 18 + i * (r1_w + 10);
        t->stroke(Rect{(int16_t)bx, (int16_t)r1_y, (int16_t)r1_w, (int16_t)r1_h},
                  Paint::solid(Color::DarkGray), 1, 6);
        draw_text_centered(bx + r1_w / 2, r1_y + (r1_h - 20) / 2, FONT_M20, kAdj[i]);
    }

    // Quick style presets (stacked BPM + CJK label to avoid mixed baseline step)
    const int r2_y = r1_y + r1_h + (land ? 12 : 16);
    const int r2_h = land ? 52 : 64;
    static const int kPresets[4] = {60, 90, 120, 150};
    static const char *const kPNum[4] = {"60", "90", "120", "150"};
    static const char *const kPName[4] = {"慢板", "民謠", "流行", "搖滾"};
    for (int i = 0; i < 4; ++i) {
        const int bx = 18 + i * (r1_w + 10);
        const bool sel = (cur_bpm == kPresets[i]);
        const Color fg = sel ? Color::White : Color::Black;
        if (sel) {
            t->fill(Rect{(int16_t)bx, (int16_t)r2_y, (int16_t)r1_w, (int16_t)r2_h}, Paint::solid(Color::Black));
        } else {
            t->stroke(Rect{(int16_t)bx, (int16_t)r2_y, (int16_t)r1_w, (int16_t)r2_h}, Paint::solid(Color::DarkGray), 1, 6);
        }
        draw_text_centered(bx + r1_w / 2, r2_y + (land ? 5 : 8), FONT_M20, kPNum[i], fg);
        draw_text_centered(bx + r1_w / 2, r2_y + r2_h - (land ? 22 : 26), FONT_M16, kPName[i], fg);
    }

    // Bottom actions: Start/Stop | Time Signature
    const int act_h = 56;
    const int act_y = H - act_h - 18;
    const int act_w = (W - 36 - 12) / 2;
    t->fill(Rect{18, (int16_t)act_y, (int16_t)act_w, (int16_t)act_h}, Paint::solid(Color::Black));
    draw_text_centered(18 + act_w / 2, act_y + 16, FONT_M20, m_on ? "停止節拍器" : "開始節拍器", Color::White);

    char sig_btn[32];
    snprintf(sig_btn, sizeof(sig_btn), "拍號：%s", metro_sig_label());
    t->stroke(Rect{(int16_t)(18 + act_w + 12), (int16_t)act_y, (int16_t)act_w, (int16_t)act_h},
              Paint::solid(Color::DarkGray), 1, 6);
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
    metro_stop_all();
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

    // Header back (NEW-UX-7: unified single left back arrow, removed duplicate top-right X)
    if (y <= kHeaderH + 8 && x <= 120) {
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
            metro_stop_all();
            sticky_buzzer_stop();
            request_draw();
        }
        return true;
    }

    if (s_tab == 0) {
        const int top = kHeaderH + kTabH + (land ? 6 : 10);
        const int card_h = land ? 132 : 236;
        const int cols = land ? 6 : 3;
        const int gap = 10;
        const int grid_top = top + card_h + (land ? 8 : 18);
        const int btn_w = (W - 36 - (cols - 1) * gap) / cols;
        const int btn_h = land ? 54 : 76;
        for (int i = 0; i < 6; ++i) {
            const int r = i / cols;
            const int c = i % cols;
            const int bx = 18 + c * (btn_w + gap);
            const int by = grid_top + r * (btn_h + gap);
            if (x >= bx && x <= bx + btn_w && y >= by && y <= by + btn_h) {
                const bool same_str = (s_string_idx == i);
                s_string_idx = i;
                s_string_idx_atomic.store(s_string_idx, std::memory_order_relaxed);
                if (!s_mic_running) {
                    play_string_ref(i);
                    if (same_str) return true;  // Instant replay without redundant e-ink redraw
                } else {
                    s_auto_string = false;
                    s_auto_string_atomic.store(false, std::memory_order_relaxed);
                    const int p_idx = std::clamp(s_preset_idx, 0, muse_guitar::kNumTuningPresets - 1);
                    snprintf(s_status, sizeof(s_status), "已鎖定 %s 弦",
                             muse_guitar::kTuningPresets[p_idx].labels[i]);
                }
                request_draw();
                return true;
            }
        }

        // Mode chip row
        const int rows = land ? 1 : 2;
        const int chip_y = grid_top + rows * (btn_h + gap) + (land ? 4 : 14);
        const int chip_h = land ? 34 : 40;
        const int chip_w = (W - 36 - 2 * 10) / 3;
        if (x >= 18 && x <= W - 18 && y >= chip_y - 4 && y <= chip_y + chip_h + 4) {
            const int c = (x < 18 + chip_w + 5) ? 0 : (x < 18 + 2 * chip_w + 15) ? 1 : 2;
            if (c == 0) {
                s_auto_string = !s_auto_string;
                s_auto_string_atomic.store(s_auto_string, std::memory_order_relaxed);
                snprintf(s_status, sizeof(s_status), s_auto_string ? "已切換為自動認弦" : "已鎖定目前弦位");
            } else if (c == 1) {
                s_preset_idx = (s_preset_idx + 1) % muse_guitar::kNumTuningPresets;
                s_preset_idx_atomic.store(s_preset_idx, std::memory_order_relaxed);
                snprintf(s_status, sizeof(s_status), "調音模式：%s",
                         muse_guitar::kTuningPresets[s_preset_idx].name);
            } else {
                s_a4_idx = (s_a4_idx + 1) % 3;
                s_a4_idx_atomic.store(s_a4_idx, std::memory_order_relaxed);
                snprintf(s_status, sizeof(s_status), "基準音高 A4 = %.0f Hz", kA4Refs[s_a4_idx]);
            }
            request_draw();
            return true;
        }

        // Bottom actions: Mic Toggle | Play Ref | Stop Sound
        const int act_h = land ? 46 : 56;
        const int act_y = H - act_h - (land ? 12 : 18);
        const int act_w = (W - 36 - 2 * 10) / 3;
        if (x >= 18 && x <= W - 18 && y >= act_y - 6 && y <= act_y + act_h + 6) {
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
                if (s_arp_active) {
                    s_arp_active = false;
                    sticky_buzzer_stop();
                }
                s_root_idx = i;
                request_draw();
                return true;
            }
        }
        const int act_h = land ? 46 : 56;
        const int act_y = H - act_h - (land ? 12 : 18);
        int q_top = r_top + 2 * (r_h + r_gap) + (land ? 8 : 14);
        const int q_w = (W - 36 - 4 * r_gap) / 5;
        const int q_h = land ? 38 : 54;
        if (q_top + q_h + 8 > act_y) q_top = std::max(r_top, act_y - q_h - 8);
        if (x >= 18 && x <= W - 18 && y >= q_top && y <= q_top + q_h) {
            if (s_arp_active) {
                s_arp_active = false;
                sticky_buzzer_stop();
            }
            const int idx = std::clamp((int)((x - 18) / std::max(1, q_w + r_gap)), 0, 4);
            s_qual_idx = idx;
            request_draw();
            return true;
        }
        const int act_w = (W - 36 - 2 * 10) / 3;
        if (x >= 18 && x <= W - 18 && y >= act_y - 4 && y <= act_y + act_h + 6) {
            const int b = (x < 18 + act_w + 5) ? 0 : (x < 18 + 2 * act_w + 15) ? 1 : 2;
            if (b == 0) {
                if (s_arp_active) { s_arp_active = false; sticky_buzzer_stop(); }
                if (s_capo > 0) --s_capo;
            } else if (b == 1) {
                if (s_arp_active) { s_arp_active = false; sticky_buzzer_stop(); }
                if (s_capo < 7) ++s_capo;
            } else {
                start_chord_arp();
                return true;  // Keep buzzer arpeggio responsive without full e-ink refresh
            }
            request_draw();
            return true;
        }
        return true;
    }

    // Tab 2: Metronome controls
    const int top = kHeaderH + kTabH + 14;
    const int card_h = land ? 132 : 204;
    const int r1_y = top + card_h + (land ? 14 : 22);
    const int r1_h = land ? 48 : 58;
    const int r1_w = (W - 36 - 3 * 10) / 4;
    if (x >= 18 && x <= W - 18 && y >= r1_y - 4 && y <= r1_y + r1_h + 4) {
        const int idx = std::clamp((int)((x - 18) / std::max(1, r1_w + 10)), 0, 3);
        static const int kDelta[4] = {-10, -1, 1, 10};
        s_metro_bpm.store(std::clamp(s_metro_bpm.load(std::memory_order_relaxed) + kDelta[idx], 40, 240),
                          std::memory_order_relaxed);
        if (s_metro_on.load(std::memory_order_acquire)) metro_reschedule_timer();
        request_draw();
        return true;
    }
    const int r2_y = r1_y + r1_h + (land ? 12 : 16);
    const int r2_h = land ? 52 : 64;
    if (x >= 18 && x <= W - 18 && y >= r2_y - 4 && y <= r2_y + r2_h + 4) {
        const int idx = std::clamp((int)((x - 18) / std::max(1, r1_w + 10)), 0, 3);
        static const int kPresets[4] = {60, 90, 120, 150};
        s_metro_bpm.store(kPresets[idx], std::memory_order_relaxed);
        if (s_metro_on.load(std::memory_order_acquire)) metro_reschedule_timer();
        request_draw();
        return true;
    }
    const int act_h = 56;
    const int act_y = H - act_h - 18;
    const int act_w = (W - 36 - 12) / 2;
    if (x >= 18 && x <= W - 18 && y >= act_y - 6 && y <= act_y + act_h + 6) {
        if (x < 18 + act_w + 6) {
            const bool next_on = !s_metro_on.load(std::memory_order_acquire);
            s_metro_on.store(next_on, std::memory_order_release);
            if (next_on) {
                s_metro_beat.store(0, std::memory_order_relaxed);
                metro_timer_cb(nullptr);  // Immediate beat 1 accent
                metro_reschedule_timer();
            } else {
                metro_stop_all();
                sticky_buzzer_stop();
            }
        } else {
            s_metro_sig_idx.store((s_metro_sig_idx.load(std::memory_order_relaxed) + 1) % 3,
                                  std::memory_order_relaxed);
            s_metro_beat.store(0, std::memory_order_relaxed);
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

    // Metronome audio is driven by hardware esp_timer (metro_timer_cb) for zero e-ink SPI jitter.
    (void)s_metro_next_us;

    // Chord arpeggiator (uses phase-locked helper)
    if (s_arp_active && now >= s_arp_next_us) {
        trigger_arp_step(now);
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
