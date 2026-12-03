#pragma once

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>

namespace NAMRig {
namespace EngineMode {

// Audio interface instrument-input headroom calibration (0 dBFS -> dBu).
// Matched against each NAM capture's input_level_dbu metadata so guitars hit
// pedals and amp captures at true hardware voltage regardless of interface gain.
inline constexpr float kDefaultInputCalibrationDbu = 12.0f;
inline constexpr float kMinInputCalibrationDbu = 0.0f;
inline constexpr float kMaxInputCalibrationDbu = 24.0f;

// Runtime A/B toggleable DSP sound-quality upgrades (all 4 enabled by default).
// Exposed in the standalone NAM Workstation menu for instant click-free A/B auditioning
// against the legacy reference implementations.
enum UpgradeFlags : uint32_t {
  kUpgradeSpaceReverbAndRoom = 1u << 0,  // #1: Quad-LFO 32-tap Plate tank + 120 Hz HPF + True-Stereo Room
  kUpgradeCompressors        = 1u << 1,  // #2: Ripple-suppressed dB Compressors + click-free pre-comp bypass
  kUpgradeAnalogStages       = 1u << 2,  // #3: Midpoint ADAA Overdrive + ADAA/de-cramped Power, Iron & Pocket Tightener
  kUpgradeCabMasterAndDither = 1u << 3,  // #4: Body-weighted Cab Align + 4x True-Peak Headroom + 24-bit TPDF Dither
  kUpgradeAll                = (1u << 4) - 1u,
};
inline constexpr uint32_t kDefaultUpgradesMask = kUpgradeAll;

inline std::atomic<float>& inputCalibrationDbuStorage() noexcept {
  static std::atomic<float> dbu{kDefaultInputCalibrationDbu};
  return dbu;
}

inline std::atomic<float>& requestedCalibrationDbuStorage() noexcept {
  static std::atomic<float> requestedDbu{kDefaultInputCalibrationDbu};
  return requestedDbu;
}

inline std::atomic<uint32_t>& upgradesMaskStorage() noexcept {
  static std::atomic<uint32_t> mask{kDefaultUpgradesMask};
  return mask;
}

inline std::atomic<uint32_t>& requestedUpgradesMaskStorage() noexcept {
  static std::atomic<uint32_t> requestedMask{kDefaultUpgradesMask};
  return requestedMask;
}

inline float inputCalibrationDbu() noexcept {
  return inputCalibrationDbuStorage().load(std::memory_order_relaxed);
}

inline float requestedInputCalibrationDbu() noexcept {
  return requestedCalibrationDbuStorage().load(std::memory_order_relaxed);
}

inline uint32_t upgradesMask() noexcept {
  return upgradesMaskStorage().load(std::memory_order_relaxed);
}

inline uint32_t requestedUpgradesMask() noexcept {
  return requestedUpgradesMaskStorage().load(std::memory_order_relaxed);
}

inline bool hasUpgrade(uint32_t flag) noexcept {
  return (upgradesMask() & flag) != 0u;
}

inline bool hasRequestedUpgrade(uint32_t flag) noexcept {
  return (requestedUpgradesMask() & flag) != 0u;
}

// Immediate setters (for unit tests and startup before audio runs).
inline void setInputCalibrationDbu(float dbu) noexcept {
  const float clamped = std::isfinite(dbu)
      ? std::clamp(dbu, kMinInputCalibrationDbu, kMaxInputCalibrationDbu)
      : kDefaultInputCalibrationDbu;
  requestedCalibrationDbuStorage().store(clamped, std::memory_order_relaxed);
  inputCalibrationDbuStorage().store(clamped, std::memory_order_relaxed);
}

inline void setUpgradesMask(uint32_t mask) noexcept {
  const uint32_t clamped = mask & kUpgradeAll;
  requestedUpgradesMaskStorage().store(clamped, std::memory_order_relaxed);
  upgradesMaskStorage().store(clamped, std::memory_order_relaxed);
}

// Click-safe runtime requests from UI: audio thread fades out, commits at
// silence via commitRequested(), and fades back in.
inline void requestInputCalibrationDbu(float dbu) noexcept {
  const float clamped = std::isfinite(dbu)
      ? std::clamp(dbu, kMinInputCalibrationDbu, kMaxInputCalibrationDbu)
      : kDefaultInputCalibrationDbu;
  requestedCalibrationDbuStorage().store(clamped, std::memory_order_relaxed);
}

inline void requestUpgradesMask(uint32_t mask) noexcept {
  requestedUpgradesMaskStorage().store(mask & kUpgradeAll, std::memory_order_relaxed);
}

inline void commitRequested() noexcept {
  inputCalibrationDbuStorage().store(
      requestedCalibrationDbuStorage().load(std::memory_order_relaxed),
      std::memory_order_relaxed);
  upgradesMaskStorage().store(
      requestedUpgradesMaskStorage().load(std::memory_order_relaxed),
      std::memory_order_relaxed);
}

}  // namespace EngineMode
}  // namespace NAMRig
