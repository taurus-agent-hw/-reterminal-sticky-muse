/*
 * Reconstructed header for noise_core (excluded by upstream secret-filter during backup).
 * Provides volatile-backed Zeroize() and RAII SecretArray<kSize> matching noise_core API.
 */
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

#include <xplat/noise/core/Span.h>

namespace musegadgets::noise::core {

inline void Zeroize(ByteSpan bytes) noexcept {
  if (bytes.data() == nullptr || bytes.size() == 0) {
    return;
  }
  volatile uint8_t* p = bytes.data();
  for (size_t i = 0; i < bytes.size(); ++i) {
    p[i] = 0;
  }
}

template <size_t kSize>
class SecretArray {
 public:
  SecretArray() noexcept = default;
  ~SecretArray() noexcept {
    Zeroize(span());
  }

  SecretArray(const SecretArray&) = delete;
  SecretArray& operator=(const SecretArray&) = delete;
  SecretArray(SecretArray&&) = delete;
  SecretArray& operator=(SecretArray&&) = delete;

  [[nodiscard]] uint8_t* data() noexcept {
    return bytes_.data();
  }

  [[nodiscard]] const uint8_t* data() const noexcept {
    return bytes_.data();
  }

  [[nodiscard]] constexpr size_t size() const noexcept {
    return bytes_.size();
  }

  [[nodiscard]] ByteSpan span() noexcept {
    return ByteSpan(bytes_);
  }

  [[nodiscard]] ConstByteSpan span() const noexcept {
    return ConstByteSpan(bytes_);
  }

  [[nodiscard]] uint8_t& operator[](size_t index) noexcept {
    return bytes_[index];
  }

  [[nodiscard]] const uint8_t& operator[](size_t index) const noexcept {
    return bytes_[index];
  }

  void zeroize() noexcept {
    Zeroize(span());
  }

 private:
  std::array<uint8_t, kSize> bytes_{};
};

} // namespace musegadgets::noise::core
