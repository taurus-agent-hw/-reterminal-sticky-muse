#pragma once
#include <algorithm>
#include <cstdint>

#if defined(ESP_PLATFORM) && __has_include(<esp_heap_caps.h>)
#include <esp_heap_caps.h>
#define STICKY_HAS_ESP_HEAP 1
#else
#define STICKY_HAS_ESP_HEAP 0
#endif

namespace sticky_perf {

struct DirtyRect {
  int16_t x = 0;
  int16_t y = 0;
  int16_t w = 0;
  int16_t h = 0;
  bool valid = false;
};

class DirtyRectTracker {
 public:
  void reset() {
    minX_ = minY_ = maxX_ = maxY_ = 0;
    dirty_ = false;
  }

  bool isDirty() const { return dirty_; }

  void invalidate(int x, int y, int w, int h, int maxW = 800, int maxH = 480) {
    if (w <= 0 || h <= 0 || maxW <= 0 || maxH <= 0) return;
    const int64_t x0_64 = std::max<int64_t>(0, std::min<int64_t>(maxW, x));
    const int64_t y0_64 = std::max<int64_t>(0, std::min<int64_t>(maxH, y));
    const int64_t x1_64 = std::max<int64_t>(0, std::min<int64_t>(maxW, static_cast<int64_t>(x) + w));
    const int64_t y1_64 = std::max<int64_t>(0, std::min<int64_t>(maxH, static_cast<int64_t>(y) + h));
    const int x0 = static_cast<int>(x0_64);
    const int y0 = static_cast<int>(y0_64);
    const int x1 = static_cast<int>(x1_64);
    const int y1 = static_cast<int>(y1_64);
    if (x1 <= x0 || y1 <= y0) return;
    if (!dirty_) {
      minX_ = x0;
      minY_ = y0;
      maxX_ = x1;
      maxY_ = y1;
      dirty_ = true;
    } else {
      minX_ = std::min(minX_, x0);
      minY_ = std::min(minY_, y0);
      maxX_ = std::max(maxX_, x1);
      maxY_ = std::max(maxY_, y1);
    }
  }

  DirtyRect alignedRect(int maxW = 800, int maxH = 480, bool alignY = false) const {
    DirtyRect r{};
    if (!dirty_ || maxW <= 0 || maxH <= 0) return r;
    const int ax0 = std::max(0, (minX_ / 8) * 8);
    const int ax1 = std::min(maxW, ((maxX_ + 7) / 8) * 8);
    const int ay0 = alignY ? std::max(0, (minY_ / 8) * 8) : std::max(0, minY_);
    const int ay1 = alignY ? std::min(maxH, ((maxY_ + 7) / 8) * 8) : std::min(maxH, maxY_);
    r.x = static_cast<int16_t>(ax0);
    r.y = static_cast<int16_t>(ay0);
    r.w = static_cast<int16_t>(std::max(0, ax1 - ax0));
    r.h = static_cast<int16_t>(std::max(0, ay1 - ay0));
    r.valid = (r.w > 0 && r.h > 0);
    return r;
  }

  DirtyRect consume(int maxW = 800, int maxH = 480, bool alignY = false) {
    DirtyRect r = alignedRect(maxW, maxH, alignY);
    reset();
    return r;
  }

 private:
  int minX_ = 0, minY_ = 0, maxX_ = 0, maxY_ = 0;
  bool dirty_ = false;
};


/**
 * Partial-First EPD refresh scheduler with de-ghosting throttle.
 * Prioritizes fast partial updates (FAST_REFRESH) for UI responsiveness and
 * only triggers full black-flash de-ghosting every kDeghostThreshold cycles.
 */
class PartialRefreshScheduler {
 public:
  explicit constexpr PartialRefreshScheduler(uint16_t deghostThreshold = 24u)
      : threshold_(deghostThreshold < 4u ? 4u : deghostThreshold) {}

  bool shouldUseFullRefresh(bool isColdBoot, bool isSystemSwitch, bool userForceClear, bool typingActive = false) {
    if (isColdBoot || isSystemSwitch || userForceClear || (!typingActive && partialCount_ >= threshold_)) {
      partialCount_ = 0u;
      return true;
    }
    ++partialCount_;
    return false;
  }

  bool shouldUseFullRefreshWeighted(bool forceClean, bool typingActive, uint16_t weight = 1u) {
    if (weight == 0u) weight = 1u;
    if (forceClean || (!typingActive && partialCount_ >= threshold_)) {
      partialCount_ = 0u;
      return true;
    }
    const uint32_t next = static_cast<uint32_t>(partialCount_) + static_cast<uint32_t>(weight);
    partialCount_ = (next > 65535u) ? 65535u : static_cast<uint16_t>(next);
    return false;
  }

  void addWeight(uint16_t weight) {
    const uint32_t next = static_cast<uint32_t>(partialCount_) + static_cast<uint32_t>(weight);
    partialCount_ = (next > 65535u) ? 65535u : static_cast<uint16_t>(next);
  }

  void reset() { partialCount_ = 0u; }
  uint16_t partialCount() const { return partialCount_; }
  uint16_t threshold() const { return threshold_; }

 private:
  uint16_t threshold_;
  uint16_t partialCount_ = 0u;
};

}  // namespace sticky_perf
