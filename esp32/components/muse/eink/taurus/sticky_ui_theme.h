#pragma once
#include <cstdint>

namespace sticky_ui_theme {
static constexpr uint8_t G3 = 0;  // Pure Black
static constexpr uint8_t G2 = 1;  // Dark Gray
static constexpr uint8_t G1 = 2;  // Light Gray
static constexpr uint8_t G0 = 3;  // Pure White

// Semantic aliases (safe under 1-bit FAST_REFRESH waveform)
static constexpr uint8_t FG_PRIMARY = G3;
static constexpr uint8_t BG_PRIMARY = G0;
static constexpr uint8_t HINT_TEXT = G2;
static constexpr uint8_t GRID_LINE_FAST = G3;
}  // namespace sticky_ui_theme
