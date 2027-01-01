#pragma once
/* Unified Touch Gesture Recognizer for Muse Sticky E-Ink sub-apps.
 * Pure C++ header-only state machine (no ESP-IDF dependency) for host testing.
 * Standardizes Tap (<14 px move on release), Swipe (>=36 px), and Long-Press (>=550 ms).
 */
#include <cstdint>
#include <cstdlib>

namespace muse_eink_gesture {

enum class GestureKind : uint8_t {
    None = 0,
    Tap,
    LongPress,
    SwipeLeft,
    SwipeRight,
    SwipeUp,
    SwipeDown,
};

struct GestureEvent {
    GestureKind kind = GestureKind::None;
    int16_t x = 0;
    int16_t y = 0;
    int16_t start_x = 0;
    int16_t start_y = 0;
    int16_t dx = 0;
    int16_t dy = 0;
};

class GestureRecognizer {
public:
    static constexpr int16_t kTapMaxMovePx = 14;
    static constexpr int16_t kSwipeMinPx = 36;
    static constexpr int64_t kLongPressUs = 550000LL;

    void reset() {
        active_ = false;
        moved_ = false;
        long_fired_ = false;
        x0_ = y0_ = last_x_ = last_y_ = 0;
        down_us_ = 0;
    }

    GestureEvent feed(int16_t x, int16_t y, bool down, bool is_move, int64_t now_us) {
        GestureEvent ev{};
        if (down && !is_move) {
            active_ = true;
            moved_ = false;
            long_fired_ = false;
            x0_ = last_x_ = x;
            y0_ = last_y_ = y;
            down_us_ = now_us;
            return ev;
        }
        if (down && is_move) {
            if (!active_) {
                active_ = true;
                moved_ = false;
                long_fired_ = false;
                x0_ = last_x_ = x;
                y0_ = last_y_ = y;
                down_us_ = now_us;
                return ev;
            }
            last_x_ = x;
            last_y_ = y;
            const int16_t dx = static_cast<int16_t>(x - x0_);
            const int16_t dy = static_cast<int16_t>(y - y0_);
            if (std::abs(dx) >= kTapMaxMovePx || std::abs(dy) >= kTapMaxMovePx) {
                moved_ = true;
            } else if (!moved_ && !long_fired_ && (now_us - down_us_) >= kLongPressUs) {
                long_fired_ = true;
                ev.kind = GestureKind::LongPress;
                ev.x = x;
                ev.y = y;
                ev.start_x = x0_;
                ev.start_y = y0_;
                ev.dx = dx;
                ev.dy = dy;
            }
            return ev;
        }
        if (!down && active_) {
            active_ = false;
            const int16_t rx = (x != 0 || y != 0) ? x : last_x_;
            const int16_t ry = (x != 0 || y != 0) ? y : last_y_;
            const int16_t dx = static_cast<int16_t>(rx - x0_);
            const int16_t dy = static_cast<int16_t>(ry - y0_);
            ev.x = rx;
            ev.y = ry;
            ev.start_x = x0_;
            ev.start_y = y0_;
            ev.dx = dx;
            ev.dy = dy;
            if (long_fired_) {
                ev.kind = GestureKind::None;
                return ev;
            }
            const int adx = std::abs(dx);
            const int ady = std::abs(dy);
            if (adx >= kSwipeMinPx && adx >= ady) {
                ev.kind = (dx < 0) ? GestureKind::SwipeLeft : GestureKind::SwipeRight;
            } else if (ady >= kSwipeMinPx && ady > adx) {
                ev.kind = (dy < 0) ? GestureKind::SwipeUp : GestureKind::SwipeDown;
            } else if (!moved_ && adx < kTapMaxMovePx && ady < kTapMaxMovePx) {
                ev.kind = ((now_us - down_us_) >= kLongPressUs) ? GestureKind::LongPress : GestureKind::Tap;
            }
            return ev;
        }
        return ev;
    }

    bool active() const { return active_; }

private:
    bool active_ = false;
    bool moved_ = false;
    bool long_fired_ = false;
    int16_t x0_ = 0;
    int16_t y0_ = 0;
    int16_t last_x_ = 0;
    int16_t last_y_ = 0;
    int64_t down_us_ = 0;
};

}  // namespace muse_eink_gesture
