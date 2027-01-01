#pragma once
// Ported from Taurus Sticky v2.0 R179 (sticky_guitar_tool.h) into native Muse Sticky.
// Pure C++17 Guitar Coach DSP & music-theory core (zero Arduino/UI deps):
//   - YIN single-note pitch detector (16 kHz mono int16_t PCM)
//   - Tuning presets (Standard E, Drop D, Half-Step Eb)
//   - 12-Key x 5-Quality Chord shapes (open + CAGED E/A-form barre) & Capo transpose
//   - Piezo buzzer octave-lift compensation (< 220 Hz)

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>

namespace muse_guitar {

static constexpr int kStringMidi[6] = {40, 45, 50, 55, 59, 64};  // E2 A2 D3 G3 B3 E4
static constexpr const char* kStringLabels[6] = {"E2", "A2", "D3", "G3", "B3", "E4"};

struct TuningPreset {
    const char* name;
    int midi[6];
    const char* labels[6];
};

static constexpr int kNumTuningPresets = 3;
static constexpr TuningPreset kTuningPresets[kNumTuningPresets] = {
    {"標準 E",    {40, 45, 50, 55, 59, 64}, {"E2",  "A2",  "D3",  "G3",  "B3",  "E4"}},
    {"Drop D",    {38, 45, 50, 55, 59, 64}, {"D2",  "A2",  "D3",  "G3",  "B3",  "E4"}},
    {"降半音 Eb", {39, 44, 49, 54, 58, 63}, {"Eb2", "Ab2", "Db3", "Gb3", "Bb3", "Eb4"}},
};

inline uint32_t compensateBuzzerFreq(float freqHz) {
    if (freqHz < 40.0f) return 0u;
    while (freqHz < 220.0f) freqHz *= 2.0f;
    return static_cast<uint32_t>(freqHz + 0.5f);
}

inline float midiToFreq(int midi, float a4RefHz = 440.0f) {
    if (!std::isfinite(a4RefHz) || a4RefHz <= 1.0f) a4RefHz = 440.0f;
    return a4RefHz * powf(2.0f, static_cast<float>(midi - 69) / 12.0f);
}

inline const char* rootName(int rootIdx) {
    static constexpr const char* kRoots[12] = {"C", "C#", "D", "Eb", "E", "F", "F#", "G", "Ab", "A", "Bb", "B"};
    return kRoots[((rootIdx % 12) + 12) % 12];
}

inline const char* qualityName(int qIdx) {
    static constexpr const char* kQual[5] = {"", "m", "7", "m7", "sus4"};
    return kQual[(qIdx >= 0 && qIdx < 5) ? qIdx : 0];
}

inline void midiNoteName(int midi, char* out, size_t outSz) {
    if (!out || outSz == 0u) return;
    const int pc = ((midi % 12) + 12) % 12;
    const int oct = (midi / 12) - 1;
    snprintf(out, outSz, "%s%d", rootName(pc), oct);
}

inline float centsFromTarget(float freqHz, int targetMidi, float a4RefHz = 440.0f) {
    if (!std::isfinite(freqHz) || freqHz <= 1.0f) return 0.0f;
    const float targetHz = midiToFreq(targetMidi, a4RefHz);
    if (!std::isfinite(targetHz) || targetHz <= 1.0f) return 0.0f;
    return 1200.0f * log2f(freqHz / targetHz);
}

inline int nearestStringInPreset(int midiNote, int presetIdx) {
    const int p = (presetIdx >= 0 && presetIdx < kNumTuningPresets) ? presetIdx : 0;
    int bestStr = 0;
    int bestDist = 999;
    for (int s = 0; s < 6; ++s) {
        const int dist = std::abs(midiNote - kTuningPresets[p].midi[s]);
        if (dist < bestDist) {
            bestDist = dist;
            bestStr = s;
        }
    }
    return bestStr;
}

inline void formatTransposedChord(char* out, size_t outSz, int rootIdx, int qualIdx, int capoFret) {
    if (!out || outSz == 0u) return;
    snprintf(out, outSz, "%s%s", rootName(rootIdx + capoFret), qualityName(qualIdx));
}

inline void formatChordTones(char* out, size_t outSz, int rootIdx, int qualIdx) {
    if (!out || outSz == 0u) return;
    static constexpr int kIntv[5][4] = {
        {0, 4, 7, -1},   // Maj
        {0, 3, 7, -1},   // m
        {0, 4, 7, 10},   // 7
        {0, 3, 7, 10},   // m7
        {0, 5, 7, -1},   // sus4
    };
    const int q = (qualIdx >= 0 && qualIdx < 5) ? qualIdx : 0;
    size_t pos = 0;
    out[0] = '\0';
    for (int i = 0; i < 4 && kIntv[q][i] >= 0; ++i) {
        if (i > 0 && pos + 2 < outSz) {
            out[pos++] = '-';
            out[pos] = '\0';
        }
        const char* nm = rootName(rootIdx + kIntv[q][i]);
        const int n = snprintf(out + pos, outSz - pos, "%s", nm);
        if (n > 0) pos += static_cast<size_t>(std::min<int>(n, static_cast<int>(outSz - pos - 1)));
    }
}

struct ChordShape {
    // frets[0..5] = low E .. high E.
    // -1 = muted (X), 0 = open (O), 1..5 = fret relative to baseFret (inclusive).
    int8_t frets[6];
    uint8_t baseFret;
};

// Returns accurate playable guitar shape (open shapes for common chords,
// E-form / A-form movable barre shapes for all other roots).
inline ChordShape lookupChordShape(int rootIdx, int qualIdx, int capoFret = 0) {
    const int r = ((rootIdx + capoFret) % 12 + 12) % 12;
    const int q = (qualIdx >= 0 && qualIdx < 5) ? qualIdx : 0;

    // Open-position shortcuts (baseFret = 1)
    if (q == 0) {  // Maj
        if (r == 0)  return {{-1, 3, 2, 0, 1, 0}, 1};  // C
        if (r == 2)  return {{-1, -1, 0, 2, 3, 2}, 1}; // D
        if (r == 4)  return {{0, 2, 2, 1, 0, 0}, 1};   // E
        if (r == 7)  return {{3, 2, 0, 0, 0, 3}, 1};   // G
        if (r == 9)  return {{-1, 0, 2, 2, 2, 0}, 1};  // A
    } else if (q == 1) {  // m
        if (r == 2)  return {{-1, -1, 0, 2, 3, 1}, 1}; // Dm
        if (r == 4)  return {{0, 2, 2, 0, 0, 0}, 1};   // Em
        if (r == 9)  return {{-1, 0, 2, 2, 1, 0}, 1};  // Am
    } else if (q == 2) {  // 7
        if (r == 0)  return {{-1, 3, 2, 3, 1, 0}, 1};  // C7
        if (r == 2)  return {{-1, -1, 0, 2, 1, 2}, 1}; // D7
        if (r == 4)  return {{0, 2, 0, 1, 0, 0}, 1};   // E7
        if (r == 7)  return {{3, 2, 0, 0, 0, 1}, 1};   // G7
        if (r == 9)  return {{-1, 0, 2, 0, 2, 0}, 1};  // A7
        if (r == 11) return {{-1, 2, 1, 2, 0, 2}, 1};  // B7
    } else if (q == 3) {  // m7
        if (r == 2)  return {{-1, -1, 0, 2, 1, 1}, 1}; // Dm7
        if (r == 4)  return {{0, 2, 0, 0, 0, 0}, 1};   // Em7
        if (r == 9)  return {{-1, 0, 2, 0, 1, 0}, 1};  // Am7
    } else if (q == 4) {  // sus4
        if (r == 2)  return {{-1, -1, 0, 2, 3, 3}, 1}; // Dsus4
        if (r == 4)  return {{0, 2, 2, 2, 0, 0}, 1};   // Esus4
        if (r == 9)  return {{-1, 0, 2, 2, 3, 0}, 1};  // Asus4
    }

    // Choose lower fret between E-form (root on 6th string = E=4) and A-form (root on 5th string = A=9)
    const int eFret = (r - 4 + 12) % 12;
    const int aFret = (r - 9 + 12) % 12;
    const bool useAForm = (aFret >= 1 && (eFret == 0 || aFret < eFret));

    if (useAForm) {
        const uint8_t bf = static_cast<uint8_t>(aFret);
        if (q == 0) return {{-1, 1, 3, 3, 3, 1}, bf};  // Maj
        if (q == 1) return {{-1, 1, 3, 3, 2, 1}, bf};  // m
        if (q == 2) return {{-1, 1, 3, 1, 3, 1}, bf};  // 7
        if (q == 3) return {{-1, 1, 3, 1, 2, 1}, bf};  // m7
        return {{-1, 1, 3, 3, 4, 1}, bf};              // sus4
    } else {
        const uint8_t bf = static_cast<uint8_t>(eFret == 0 ? 1 : eFret);
        if (q == 0) return {{1, 3, 3, 2, 1, 1}, bf};   // Maj
        if (q == 1) return {{1, 3, 3, 1, 1, 1}, bf};   // m
        if (q == 2) return {{1, 3, 1, 2, 1, 1}, bf};   // 7
        if (q == 3) return {{1, 3, 1, 1, 1, 1}, bf};   // m7
        return {{1, 3, 3, 3, 1, 1}, bf};               // sus4
    }
}

struct PitchResult {
    bool valid = false;
    float freqHz = 0.0f;
    float confidence = 0.0f;
    int midiNote = 0;
    float cents = 0.0f;
    int nearestString = -1;
};

// Lightweight YIN pitch detector for 16 kHz mono int16_t PCM buffers (1024..2048 samples).
inline PitchResult detectPitchYin(const int16_t* pcm, int nSamples, float sampleRate = 16000.0f,
                                  float a4RefHz = 440.0f, float threshold = 0.16f) {
    PitchResult res{};
    if (!pcm || nSamples < 512 || !std::isfinite(sampleRate) || sampleRate < 4000.0f) return res;
    if (!std::isfinite(a4RefHz) || a4RefHz <= 1.0f) a4RefHz = 440.0f;
    const float effThresh = std::isfinite(threshold) ? std::clamp(threshold, 0.05f, 0.35f) : 0.16f;
    const int tauMin = std::max(8, static_cast<int>(sampleRate / 1000.0f));  // ~1000 Hz
    const int tauMax = std::min(nSamples / 2, static_cast<int>(sampleRate / 62.0f));  // ~62 Hz (covers Drop D D2=73.4 Hz)
    if (tauMax <= tauMin + 2) return res;

    // Quick RMS energy gate
    float energy = 0.0f;
    for (int i = 0; i < nSamples; ++i) {
        const float s = static_cast<float>(pcm[i]) / 32768.0f;
        energy += s * s;
    }
    const float rms = sqrtf(energy / static_cast<float>(nSamples));
    if (rms < 0.005f) return res;

    static constexpr int kMaxTau = 320;
    const int effMax = std::min(tauMax, kMaxTau - 1);
    static float cmndf[kMaxTau]; /* P0-11: move 1,280 B off 4-6 KB task stack (caller: tuner_mic_task only) */
    cmndf[0] = 1.0f;
    float runningSum = 0.0f;

    const int W = nSamples - effMax;
    for (int tau = 1; tau <= effMax; ++tau) {
        float diffSum = 0.0f;
        for (int i = 0; i < W; ++i) {
            const float diff = static_cast<float>(pcm[i]) - static_cast<float>(pcm[i + tau]);
            diffSum += diff * diff;
        }
        runningSum += diffSum;
        cmndf[tau] = (runningSum > 1e-9f) ? (diffSum * static_cast<float>(tau) / runningSum) : 1.0f;
    }

    int bestTau = -1;
    int globalTau = -1;
    float globalMin = 1.0f;
    for (int tau = tauMin; tau < effMax; ++tau) {
        if (cmndf[tau] < globalMin) {
            globalMin = cmndf[tau];
            globalTau = tau;
        }
        if (bestTau < 0 && cmndf[tau] < effThresh) {
            while (tau + 1 < effMax && cmndf[tau + 1] < cmndf[tau]) ++tau;
            bestTau = tau;
            break;
        }
    }
    // Global minimum fallback for quiet/rich low strings (E2/D2) where fundamental slightly exceeds threshold
    if (bestTau < 0) {
        if (globalTau >= tauMin && globalMin < 0.24f) {
            bestTau = globalTau;
        } else {
            return res;
        }
    }

    // Parabolic interpolation with safe shift clamping to prevent flat-trough spikes
    float betterTau = static_cast<float>(bestTau);
    if (bestTau > 1 && bestTau < effMax - 1) {
        const float s0 = cmndf[bestTau - 1];
        const float s1 = cmndf[bestTau];
        const float s2 = cmndf[bestTau + 1];
        const float denom = 2.0f * (2.0f * s1 - s2 - s0);
        if (fabsf(denom) > 1e-6f) {
            const float delta = std::clamp((s2 - s0) / denom, -0.5f, 0.5f);
            betterTau += delta;
        }
    }
    if (!std::isfinite(betterTau) || betterTau < static_cast<float>(tauMin) * 0.5f) return res;
    res.freqHz = sampleRate / betterTau;
    if (!std::isfinite(res.freqHz) || res.freqHz <= 1.0f) return res;
    res.confidence = std::max(0.0f, std::min(1.0f, 1.0f - cmndf[bestTau]));
    const float midiF = 69.0f + 12.0f * log2f(res.freqHz / a4RefHz);
    if (!std::isfinite(midiF)) return res;
    res.midiNote = static_cast<int>(lroundf(midiF));
    res.cents = (midiF - static_cast<float>(res.midiNote)) * 100.0f;
    res.valid = true;
    res.nearestString = nearestStringInPreset(res.midiNote, 0);
    return res;
}

}  // namespace muse_guitar
