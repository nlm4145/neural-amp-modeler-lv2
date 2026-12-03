#import <Cocoa/Cocoa.h>
#import <AudioToolbox/AudioToolbox.h>
#import <AudioUnit/AudioUnit.h>
#import <CoreAudio/CoreAudio.h>
#include <os/workgroup.h>
#include <mach/mach_time.h>

#include <lv2/atom/atom.h>
#include <lv2/atom/util.h>
#include <lv2/buf-size/buf-size.h>
#include <lv2/core/lv2.h>
#include <lv2/log/log.h>
#include <lv2/options/options.h>
#include <lv2/ui/ui.h>
#include <lv2/urid/urid.h>
#include <lv2/worker/worker.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdarg>
#include <cstdlib>
#include <cstdio>
#include <cstring>
#include <deque>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

#include "nam_rig_plugin.h"
#include "amp_engine_mode.h"
#include "headphone_monitor.h"
#include "cabinet_worker.h"
#include "polyphase_worker.h"
#include "rack_controls.h"
#include "standalone_controls.h"
#include "standalone_worker.h"
#include "oversample_modes.h"
#import "rig_standalone_profiler.h"
#import "rig_local_server.h"
#import "rig_ai_copilot.h"
#import "rig_riff_recorder.h"
#import "rig_riff_renderer.h"

extern "C" const LV2UI_Descriptor* lv2ui_descriptor(uint32_t index);
extern void copyActiveRigStagePaths(std::array<std::string, 6>& outPaths);
extern void navigateToSignalChainTargetInActiveRig(NSInteger stage, NSString* moduleKey);

@interface StandaloneAnimatedAmpView : NSView
@property(nonatomic, assign) double phase;
@property(nonatomic, assign) float signalLevel;
@end

@implementation StandaloneAnimatedAmpView {
  NSImage* _baseImage;
}

- (instancetype)initWithFrame:(NSRect)frame {
  if ((self = [super initWithFrame:frame])) {
    NSString* path = [[NSBundle mainBundle] pathForResource:@"NAMWorkstation" ofType:@"png"];
    if (path) {
      _baseImage = [[NSImage alloc] initWithContentsOfFile:path];
    }
    if (!_baseImage) {
      _baseImage = [NSImage imageNamed:@"NAMWorkstation"];
    }
  }
  return self;
}

- (void)drawRect:(NSRect)dirtyRect {
  (void)dirtyRect;
  const NSRect b = self.bounds;
  if (b.size.width <= 0.0 || b.size.height <= 0.0) return;

  if (_baseImage) {
    [_baseImage drawInRect:b
                  fromRect:NSZeroRect
                 operation:NSCompositingOperationSourceOver
                  fraction:1.0];
  }

  [NSGraphicsContext saveGraphicsState];
  [[NSGraphicsContext currentContext] setCompositingOperation:NSCompositingOperationPlusLighter];

  const CGFloat w = b.size.width;
  const CGFloat h = b.size.height;
  const double p = _phase;
  const CGFloat sig = std::max(0.0f, std::min(1.0f, _signalLevel));

  // 1. Four animated glowing vacuum tubes inside the upper grille cage.
  const CGFloat tubeUs[4] = {0.362, 0.453, 0.545, 0.637};
  for (int i = 0; i < 4; ++i) {
    const double wave = 0.5 + 0.5 * std::sin(p * 3.2 + i * 1.15);
    const double flicker = 0.5 + 0.5 * std::sin(p * 7.8 + i * 2.3);
    const CGFloat intensity = std::min<CGFloat>(1.0, 0.28 + 0.34 * wave + 0.12 * flicker + 0.55 * sig);

    const CGFloat cx = b.origin.x + w * tubeUs[i];
    const CGFloat cy = b.origin.y + h * 0.655;
    const CGFloat tw = w * 0.068;
    const CGFloat th = h * 0.145;

    // Outer warm amber tube envelope aura
    NSRect outerRect = NSMakeRect(cx - tw * 0.65, cy - th * 0.55, tw * 1.3, th * 1.1);
    NSBezierPath* outerGlow = [NSBezierPath bezierPathWithOvalInRect:outerRect];
    [[NSColor colorWithSRGBRed:1.00 green:0.42 blue:0.06 alpha:(0.22 * intensity)] setFill];
    [outerGlow fill];

    // Inner bright orange-gold filament core
    NSRect coreRect = NSMakeRect(cx - tw * 0.36, cy - th * 0.42, tw * 0.72, th * 0.84);
    NSBezierPath* coreGlow = [NSBezierPath bezierPathWithOvalInRect:coreRect];
    [[NSColor colorWithSRGBRed:1.00 green:0.68 blue:0.20 alpha:(0.32 * intensity)] setFill];
    [coreGlow fill];

    // Top & bottom cathode heater hotspots
    const CGFloat hotR = w * 0.018 * (0.85 + 0.35 * intensity);
    NSRect botHot = NSMakeRect(cx - hotR, b.origin.y + h * 0.602 - hotR * 0.7, hotR * 2.0, hotR * 1.4);
    NSRect topHot = NSMakeRect(cx - hotR * 0.85, b.origin.y + h * 0.698 - hotR * 0.6, hotR * 1.7, hotR * 1.2);
    [[NSColor colorWithSRGBRed:1.00 green:0.88 blue:0.52 alpha:(0.55 * intensity)] setFill];
    [[NSBezierPath bezierPathWithOvalInRect:botHot] fill];
    [[NSBezierPath bezierPathWithOvalInRect:topHot] fill];
  }

  // 2. Pulsing electric cyan power jewel light on the left of the faceplate.
  {
    const double jewelWave = 0.5 + 0.5 * std::sin(p * 2.4);
    const CGFloat jAlpha = std::min<CGFloat>(1.0, 0.24 + 0.28 * jewelWave + 0.35 * sig);
    const CGFloat jx = b.origin.x + w * 0.256;
    const CGFloat jy = b.origin.y + h * 0.463;
    const CGFloat jr = w * (0.042 + 0.012 * jewelWave + 0.015 * sig);
    NSRect haloRect = NSMakeRect(jx - jr, jy - jr, jr * 2.0, jr * 2.0);
    [[NSColor colorWithSRGBRed:0.10 green:0.86 blue:1.00 alpha:jAlpha] setFill];
    [[NSBezierPath bezierPathWithOvalInRect:haloRect] fill];
  }

  // 3. Subtle speaker cone acoustic energy rings in the lower 2x12 cabinet.
  {
    const double conePulse = 0.5 + 0.5 * std::sin(p * 4.5);
    const CGFloat coneAlpha = 0.06 + 0.08 * conePulse + 0.28 * sig;
    const CGFloat coneXs[2] = {0.34, 0.66};
    for (int c = 0; c < 2; ++c) {
      const CGFloat sx = b.origin.x + w * coneXs[c];
      const CGFloat sy = b.origin.y + h * 0.245;
      const CGFloat sr = w * (0.075 + 0.025 * conePulse + 0.035 * sig);
      NSRect ringRect = NSMakeRect(sx - sr, sy - sr, sr * 2.0, sr * 2.0);
      NSBezierPath* ring = [NSBezierPath bezierPathWithOvalInRect:ringRect];
      ring.lineWidth = std::max<CGFloat>(1.0, w * 0.012);
      [[NSColor colorWithSRGBRed:1.00 green:0.55 blue:0.18 alpha:coneAlpha] setStroke];
      [ring stroke];
    }
  }

  [NSGraphicsContext restoreGraphicsState];
}
@end

namespace {

constexpr uint32_t kMaxFrames = 4096;
constexpr uint32_t kMaxInputChannels = 16;
constexpr size_t kAtomBufferSize = 16384;
constexpr size_t kMessageSize = 2048;
constexpr size_t kMessageCount = 512;
constexpr CGFloat kToolbarStripHeight = 28.0;
constexpr CGFloat kAudioPopupWidth = 236.0;

struct CoreAudioDeviceInfo {
  AudioDeviceID deviceID = kAudioObjectUnknown;
  std::string uid;
  std::string name;
  uint32_t inputChannels = 0;
  uint32_t outputChannels = 0;
  std::vector<std::string> inputChannelNames;
  std::vector<std::string> outputChannelNames;
  std::vector<double> supportedRates;
  uint32_t minBufferSize = 32;
  uint32_t maxBufferSize = 4096;
};

static std::string cfStringToStd(CFStringRef cf) {
  if (!cf) return {};
  NSString* ns = (__bridge NSString*)cf;
  const char* utf8 = [ns UTF8String];
  return utf8 ? std::string(utf8) : std::string();
}

static AudioDeviceID defaultAudioDeviceID(bool isInput) {
  AudioDeviceID device = kAudioObjectUnknown;
  UInt32 size = sizeof(device);
  AudioObjectPropertyAddress address{
      isInput ? kAudioHardwarePropertyDefaultInputDevice
              : kAudioHardwarePropertyDefaultOutputDevice,
      kAudioObjectPropertyScopeGlobal,
      kAudioObjectPropertyElementMain};
  if (AudioObjectGetPropertyData(kAudioObjectSystemObject, &address, 0, nullptr,
                                 &size, &device) != noErr) {
    return kAudioObjectUnknown;
  }
  return device;
}

static uint32_t countDeviceChannels(AudioDeviceID device, AudioObjectPropertyScope scope) {
  if (device == kAudioObjectUnknown) return 0;
  AudioObjectPropertyAddress address{kAudioDevicePropertyStreamConfiguration,
                                     scope,
                                     kAudioObjectPropertyElementMain};
  UInt32 size = 0;
  if (AudioObjectGetPropertyDataSize(device, &address, 0, nullptr, &size) != noErr ||
      size < sizeof(UInt32)) {
    return 0;
  }
  std::vector<uint8_t> storage(size, 0);
  auto* bufferList = reinterpret_cast<AudioBufferList*>(storage.data());
  if (AudioObjectGetPropertyData(device, &address, 0, nullptr, &size, bufferList) != noErr) {
    return 0;
  }
  uint32_t total = 0;
  for (UInt32 i = 0; i < bufferList->mNumberBuffers; ++i) {
    total += bufferList->mBuffers[i].mNumberChannels;
  }
  return total;
}

static std::string queryDeviceStringProperty(AudioDeviceID device,
                                             AudioObjectPropertySelector selector,
                                             AudioObjectPropertyScope scope = kAudioObjectPropertyScopeGlobal,
                                             AudioObjectPropertyElement element = kAudioObjectPropertyElementMain) {
  if (device == kAudioObjectUnknown) return {};
  AudioObjectPropertyAddress address{selector, scope, element};
  CFStringRef strRef = nullptr;
  UInt32 size = sizeof(strRef);
  if (AudioObjectGetPropertyData(device, &address, 0, nullptr, &size, &strRef) != noErr || !strRef) {
    return {};
  }
  std::string out = cfStringToStd(strRef);
  CFRelease(strRef);
  return out;
}

static double queryDeviceNominalSampleRate(AudioDeviceID device) {
  if (device == kAudioObjectUnknown) return 0.0;
  Float64 rate = 0.0;
  UInt32 size = sizeof(rate);
  AudioObjectPropertyAddress address{kAudioDevicePropertyNominalSampleRate,
                                     kAudioObjectPropertyScopeGlobal,
                                     kAudioObjectPropertyElementMain};
  if (AudioObjectGetPropertyData(device, &address, 0, nullptr, &size, &rate) != noErr) {
    return 0.0;
  }
  return static_cast<double>(rate);
}

static uint32_t queryDeviceBufferFrameSize(AudioDeviceID device, AudioObjectPropertyScope scope) {
  if (device == kAudioObjectUnknown) return 0;
  UInt32 frames = 0;
  UInt32 size = sizeof(frames);
  AudioObjectPropertyAddress address{kAudioDevicePropertyBufferFrameSize,
                                     scope,
                                     kAudioObjectPropertyElementMain};
  if (AudioObjectGetPropertyData(device, &address, 0, nullptr, &size, &frames) == noErr && frames > 0) {
    return frames;
  }
  address.mScope = kAudioObjectPropertyScopeGlobal;
  if (AudioObjectGetPropertyData(device, &address, 0, nullptr, &size, &frames) == noErr && frames > 0) {
    return frames;
  }
  return 0;
}

static void applyDeviceSampleRateAndBufferSize(AudioDeviceID device,
                                               AudioObjectPropertyScope scope,
                                               double targetRate,
                                               uint32_t targetBufferFrames) {
  if (device == kAudioObjectUnknown) return;

  if (targetRate > 0.0) {
    Float64 currentRate = queryDeviceNominalSampleRate(device);
    if (std::fabs(currentRate - targetRate) > 1.0) {
      AudioObjectPropertyAddress rangeAddr{kAudioDevicePropertyAvailableNominalSampleRates,
                                           kAudioObjectPropertyScopeGlobal,
                                           kAudioObjectPropertyElementMain};
      UInt32 rangeSize = 0;
      bool supported = true;
      if (AudioObjectGetPropertyDataSize(device, &rangeAddr, 0, nullptr, &rangeSize) == noErr &&
          rangeSize >= sizeof(AudioValueRange)) {
        std::vector<AudioValueRange> ranges(rangeSize / sizeof(AudioValueRange));
        if (AudioObjectGetPropertyData(device, &rangeAddr, 0, nullptr, &rangeSize, ranges.data()) == noErr) {
          supported = false;
          for (const auto& r : ranges) {
            if (targetRate >= r.mMinimum - 1.0 && targetRate <= r.mMaximum + 1.0) {
              supported = true;
              break;
            }
          }
        }
      }
      if (supported) {
        Float64 desired = static_cast<Float64>(targetRate);
        AudioObjectPropertyAddress rateAddr{kAudioDevicePropertyNominalSampleRate,
                                            kAudioObjectPropertyScopeGlobal,
                                            kAudioObjectPropertyElementMain};
        AudioObjectSetPropertyData(device, &rateAddr, 0, nullptr, sizeof(desired), &desired);
      }
    }
  }

  if (targetBufferFrames > 0) {
    UInt32 desiredFrames = targetBufferFrames;
    AudioObjectPropertyAddress rangeAddr{kAudioDevicePropertyBufferFrameSizeRange,
                                         scope,
                                         kAudioObjectPropertyElementMain};
    AudioValueRange range{};
    UInt32 rangeSize = sizeof(range);
    if (AudioObjectGetPropertyData(device, &rangeAddr, 0, nullptr, &rangeSize, &range) != noErr) {
      rangeAddr.mScope = kAudioObjectPropertyScopeGlobal;
      AudioObjectGetPropertyData(device, &rangeAddr, 0, nullptr, &rangeSize, &range);
    }
    if (range.mMaximum >= range.mMinimum && range.mMaximum > 0) {
      const uint32_t minF = static_cast<uint32_t>( std::max(16.0, range.mMinimum));
      const uint32_t maxF = static_cast<uint32_t>( std::min<double>(kMaxFrames, range.mMaximum));
      desiredFrames = std::max(minF, std::min(maxF, desiredFrames));
    }
    AudioObjectPropertyAddress bufAddr{kAudioDevicePropertyBufferFrameSize,
                                       scope,
                                       kAudioObjectPropertyElementMain};
    if (AudioObjectSetPropertyData(device, &bufAddr, 0, nullptr,
                                   sizeof(desiredFrames), &desiredFrames) != noErr) {
      bufAddr.mScope = kAudioObjectPropertyScopeGlobal;
      AudioObjectSetPropertyData(device, &bufAddr, 0, nullptr,
                                 sizeof(desiredFrames), &desiredFrames);
    }
  }
}

static std::vector<CoreAudioDeviceInfo> enumerateAudioDevices() {
  std::vector<CoreAudioDeviceInfo> result;
  AudioObjectPropertyAddress address{kAudioHardwarePropertyDevices,
                                     kAudioObjectPropertyScopeGlobal,
                                     kAudioObjectPropertyElementMain};
  UInt32 size = 0;
  if (AudioObjectGetPropertyDataSize(kAudioObjectSystemObject, &address, 0, nullptr, &size) != noErr ||
      size < sizeof(AudioDeviceID)) {
    return result;
  }
  std::vector<AudioDeviceID> ids(size / sizeof(AudioDeviceID));
  if (AudioObjectGetPropertyData(kAudioObjectSystemObject, &address, 0, nullptr, &size, ids.data()) != noErr) {
    return result;
  }

  const double kStandardRates[] = {44100.0, 48000.0, 88200.0, 96000.0, 176400.0, 192000.0};

  for (AudioDeviceID id : ids) {
    CoreAudioDeviceInfo info;
    info.deviceID = id;
    info.uid = queryDeviceStringProperty(id, kAudioDevicePropertyDeviceUID);
    info.name = queryDeviceStringProperty(id, kAudioObjectPropertyName);
    if (info.uid.empty() || info.name.empty()) continue;

    info.inputChannels = countDeviceChannels(id, kAudioObjectPropertyScopeInput);
    info.outputChannels = countDeviceChannels(id, kAudioObjectPropertyScopeOutput);
    if (info.inputChannels == 0 && info.outputChannels == 0) continue;

    const uint32_t chLimit = std::min<uint32_t>(info.inputChannels, kMaxInputChannels);
    for (uint32_t ch = 1; ch <= chLimit; ++ch) {
      std::string chName = queryDeviceStringProperty(
          id, kAudioObjectPropertyElementName, kAudioObjectPropertyScopeInput, ch);
      if (!chName.empty()) {
        info.inputChannelNames.push_back("Input " + std::to_string(ch) + " (" + chName + ")");
      } else {
        info.inputChannelNames.push_back("Input " + std::to_string(ch));
      }
    }

    const uint32_t outChLimit = std::min<uint32_t>(info.outputChannels, kMaxInputChannels);
    for (uint32_t ch = 1; ch <= outChLimit; ++ch) {
      std::string chName = queryDeviceStringProperty(
          id, kAudioObjectPropertyElementName, kAudioObjectPropertyScopeOutput, ch);
      if (!chName.empty()) {
        info.outputChannelNames.push_back("Output " + std::to_string(ch) + " (" + chName + ")");
      } else {
        info.outputChannelNames.push_back("Output " + std::to_string(ch));
      }
    }

    AudioObjectPropertyAddress rateAddr{kAudioDevicePropertyAvailableNominalSampleRates,
                                        kAudioObjectPropertyScopeGlobal,
                                        kAudioObjectPropertyElementMain};
    UInt32 rateSize = 0;
    if (AudioObjectGetPropertyDataSize(id, &rateAddr, 0, nullptr, &rateSize) == noErr &&
        rateSize >= sizeof(AudioValueRange)) {
      std::vector<AudioValueRange> ranges(rateSize / sizeof(AudioValueRange));
      if (AudioObjectGetPropertyData(id, &rateAddr, 0, nullptr, &rateSize, ranges.data()) == noErr) {
        for (double stdRate : kStandardRates) {
          for (const auto& r : ranges) {
            if (stdRate >= r.mMinimum - 1.0 && stdRate <= r.mMaximum + 1.0) {
              info.supportedRates.push_back(stdRate);
              break;
            }
          }
        }
      }
    }
    if (info.supportedRates.empty()) {
      info.supportedRates = {44100.0, 48000.0, 88200.0, 96000.0};
    }

    AudioObjectPropertyAddress rangeAddr{kAudioDevicePropertyBufferFrameSizeRange,
                                         kAudioObjectPropertyScopeGlobal,
                                         kAudioObjectPropertyElementMain};
    AudioValueRange bufRange{};
    UInt32 bufRangeSize = sizeof(bufRange);
    if (AudioObjectGetPropertyData(id, &rangeAddr, 0, nullptr, &bufRangeSize, &bufRange) == noErr &&
        bufRange.mMaximum > 0) {
      info.minBufferSize = static_cast<uint32_t>(std::max(16.0, bufRange.mMinimum));
      info.maxBufferSize = static_cast<uint32_t>(std::min<double>(kMaxFrames, bufRange.mMaximum));
    }

    result.push_back(std::move(info));
  }
  return result;
}

// Lock-free single-producer/single-consumer ring buffer for bridging separate
// CoreAudio input and output hardware devices (e.g. Focusrite input -> MacBook Pro Speakers output).
class AudioSampleRing {
 public:
  void clear() noexcept {
    read_.store(0, std::memory_order_relaxed);
    write_.store(0, std::memory_order_relaxed);
    primed_ = false;
    lastSample_ = 0.0f;
    samples_.fill(0.0f);
  }

  void push(const float* src, uint32_t count) noexcept {
    if (!src || count == 0) return;
    uint64_t w = write_.load(std::memory_order_relaxed);
    const uint64_t r = read_.load(std::memory_order_acquire);
    if (w - r + count > kCapacity) {
      // Drop oldest unread samples if the ring is full.
      read_.store(w + count - kCapacity, std::memory_order_release);
    }
    for (uint32_t i = 0; i < count; ++i) {
      samples_[(w + i) & kMask] = src[i];
    }
    write_.store(w + count, std::memory_order_release);
  }

  void pop(float* dst, uint32_t count, uint32_t maxQueuedFrames) noexcept {
    if (!dst || count == 0) return;
    uint64_t r = read_.load(std::memory_order_relaxed);
    const uint64_t w = write_.load(std::memory_order_acquire);
    uint64_t avail = (w >= r) ? (w - r) : 0;

    // Prime only a single callback block on startup to keep round-trip latency minimal,
    // and avoid resetting primed_ on transient underruns so single-sample clock
    // jitter never silences subsequent callbacks.
    const uint64_t primeThreshold = static_cast<uint64_t>(count);
    if (!primed_) {
      if (avail < primeThreshold) {
        for (uint32_t i = 0; i < count; ++i) {
          lastSample_ *= 0.9f;
          dst[i] = lastSample_;
        }
        return;
      }
      primed_ = true;
      r = w - primeThreshold;
      avail = primeThreshold;
    }

    // Prevent latency build-up when input and output devices run on independent clocks.
    const uint64_t cap = std::max<uint64_t>(maxQueuedFrames, static_cast<uint64_t>(count) * 4);
    const uint64_t slipTarget = static_cast<uint64_t>(count) * 2;
    bool slipped = false;
    if (avail > cap) {
      r = w - slipTarget;
      avail = slipTarget;
      slipped = true;
    }

    if (avail >= count) {
      for (uint32_t i = 0; i < count; ++i) {
        dst[i] = samples_[(r + i) & kMask];
      }
      if (slipped) {
        const uint32_t fadeLen = std::min<uint32_t>(count, 32);
        for (uint32_t i = 0; i < fadeLen; ++i) {
          const float alpha = static_cast<float>(i + 1) / static_cast<float>(fadeLen + 1);
          dst[i] = lastSample_ + alpha * (dst[i] - lastSample_);
        }
      }
      lastSample_ = dst[count - 1];
      read_.store(r + count, std::memory_order_release);
    } else {
      for (uint32_t i = 0; i < static_cast<uint32_t>(avail); ++i) {
        dst[i] = samples_[(r + i) & kMask];
        lastSample_ = dst[i];
      }
      for (uint32_t i = static_cast<uint32_t>(avail); i < count; ++i) {
        lastSample_ *= 0.9f;
        dst[i] = lastSample_;
      }
      read_.store(r + avail, std::memory_order_release);
    }
  }

 private:
  static constexpr uint64_t kCapacity = 32768;
  static constexpr uint64_t kMask = kCapacity - 1;
  std::array<float, kCapacity> samples_{};
  std::atomic<uint64_t> read_{0};
  std::atomic<uint64_t> write_{0};
  bool primed_ = false;
  float lastSample_ = 0.0f;
};

struct FixedMessage {
  uint32_t size = 0;
  uint32_t format = 0;
  std::array<uint8_t, kMessageSize> bytes{};
};

// Lock-free SPSC ring buffer for streaming mono DI or stereo output audio to disk.
template <uint32_t kChannels>
class SampleRecordRing {
 public:
  SampleRecordRing() : samples_(kCapacityFrames * kChannels, 0.0f) {}

  void clear() noexcept {
    read_.store(0, std::memory_order_relaxed);
    write_.store(0, std::memory_order_relaxed);
  }

  uint32_t push(const float* ch0, const float* ch1, uint32_t frames) noexcept {
    if ((!ch0 && !ch1) || frames == 0) return 0;
    const uint64_t w = write_.load(std::memory_order_relaxed);
    const uint64_t r = read_.load(std::memory_order_acquire);
    const uint64_t used = (w >= r) ? (w - r) : 0;
    if (used >= kCapacityFrames) return 0;
    const uint32_t count = static_cast<uint32_t>(
        std::min<uint64_t>(frames, kCapacityFrames - used));
    for (uint32_t i = 0; i < count; ++i) {
      const float s0 = (ch0 && std::isfinite(ch0[i])) ? ch0[i] : 0.0f;
      const size_t idx = static_cast<size_t>((w + i) & kMask) * kChannels;
      samples_[idx] = s0;
      if constexpr (kChannels == 2) {
        const float s1 = ch1 ? (std::isfinite(ch1[i]) ? ch1[i] : 0.0f) : s0;
        samples_[idx + 1] = s1;
      }
    }
    write_.store(w + count, std::memory_order_release);
    return count;
  }

  uint32_t popChunk(float* dstInterleaved, uint32_t maxFrames) noexcept {
    if (!dstInterleaved || maxFrames == 0) return 0;
    const uint64_t r = read_.load(std::memory_order_relaxed);
    const uint64_t w = write_.load(std::memory_order_acquire);
    const uint64_t avail = (w >= r) ? (w - r) : 0;
    if (avail == 0) return 0;
    const uint32_t count = static_cast<uint32_t>(std::min<uint64_t>(avail, maxFrames));
    for (uint32_t i = 0; i < count; ++i) {
      const size_t idx = static_cast<size_t>((r + i) & kMask) * kChannels;
      for (uint32_t c = 0; c < kChannels; ++c) {
        dstInterleaved[i * kChannels + c] = samples_[idx + c];
      }
    }
    read_.store(r + count, std::memory_order_release);
    return count;
  }

 private:
  static constexpr uint64_t kCapacityFrames = 262144;
  static constexpr uint64_t kMask = kCapacityFrames - 1;
  std::vector<float> samples_;
  std::atomic<uint64_t> read_{0};
  std::atomic<uint64_t> write_{0};
};

static void writeWavHeader24(std::FILE* fp, uint64_t frames, double sampleRate, uint16_t channels) {
  if (!fp) return;
  const uint32_t sr = static_cast<uint32_t>(std::max(8000.0, std::min(192000.0, std::round(sampleRate))));
  const uint16_t bitsPerSample = 24;
  const uint16_t blockAlign = channels * (bitsPerSample / 8);
  const uint32_t byteRate = sr * blockAlign;
  const uint64_t rawBytes64 = frames * blockAlign;
  const uint32_t dataBytes = static_cast<uint32_t>(std::min<uint64_t>(rawBytes64, 0xFFFFFF00ull));
  const uint32_t riffSize = 36u + dataBytes + (dataBytes & 1u);

  uint8_t hdr[44]{};
  auto put16 = [&](size_t off, uint16_t v) {
    hdr[off] = static_cast<uint8_t>(v & 0xFFu);
    hdr[off + 1] = static_cast<uint8_t>((v >> 8) & 0xFFu);
  };
  auto put32 = [&](size_t off, uint32_t v) {
    hdr[off] = static_cast<uint8_t>(v & 0xFFu);
    hdr[off + 1] = static_cast<uint8_t>((v >> 8) & 0xFFu);
    hdr[off + 2] = static_cast<uint8_t>((v >> 16) & 0xFFu);
    hdr[off + 3] = static_cast<uint8_t>((v >> 24) & 0xFFu);
  };
  std::memcpy(hdr + 0, "RIFF", 4);
  put32(4, riffSize);
  std::memcpy(hdr + 8, "WAVEfmt ", 8);
  put32(16, 16u);
  put16(20, 1u);  // PCM
  put16(22, channels);
  put32(24, sr);
  put32(28, byteRate);
  put16(32, blockAlign);
  put16(34, bitsPerSample);
  std::memcpy(hdr + 36, "data", 4);
  put32(40, dataBytes);

  std::fseek(fp, 0, SEEK_SET);
  std::fwrite(hdr, 1, sizeof(hdr), fp);
}

static bool decodeMonoAudioFile(NSURL* url, double targetRate, std::vector<float>& outSamples, NSString** error) {
  auto failWith = [&](NSString* msg) -> bool {
    if (error) *error = msg;
    return false;
  };
  if (!url) return failWith(@"No audio file URL provided.");
  ExtAudioFileRef file = nullptr;
  if (ExtAudioFileOpenURL((__bridge CFURLRef)url, &file) != noErr || !file) {
    return failWith(@"Could not open audio file. Use WAV, AIFF, MP3, M4A, ALAC, or FLAC.");
  }
  std::unique_ptr<OpaqueExtAudioFile, OSStatus (*)(ExtAudioFileRef)> guard(file, ExtAudioFileDispose);

  AudioStreamBasicDescription fileFmt{};
  UInt32 propSize = sizeof(fileFmt);
  if (ExtAudioFileGetProperty(file, kExtAudioFileProperty_FileDataFormat, &propSize, &fileFmt) != noErr) {
    return failWith(@"Could not read the audio file format.");
  }
  if ((fileFmt.mChannelsPerFrame != 1 && fileFmt.mChannelsPerFrame != 2) ||
      !std::isfinite(fileFmt.mSampleRate) || fileFmt.mSampleRate < 8000.0 || fileFmt.mSampleRate > 192000.0) {
    return failWith(@"Use a mono or stereo audio file at 8–192 kHz.");
  }

  AudioStreamBasicDescription clientFmt{};
  clientFmt.mSampleRate = targetRate > 0.0 ? targetRate : fileFmt.mSampleRate;
  clientFmt.mFormatID = kAudioFormatLinearPCM;
  clientFmt.mFormatFlags = kAudioFormatFlagIsFloat | kAudioFormatFlagIsPacked;
  clientFmt.mBitsPerChannel = 32;
  clientFmt.mChannelsPerFrame = 1;
  clientFmt.mFramesPerPacket = 1;
  clientFmt.mBytesPerFrame = sizeof(float);
  clientFmt.mBytesPerPacket = sizeof(float);
  if (ExtAudioFileSetProperty(file, kExtAudioFileProperty_ClientDataFormat, sizeof(clientFmt), &clientFmt) != noErr) {
    return failWith(@"Could not convert the audio file to mono float at the engine sample rate.");
  }

  constexpr size_t kMaxDISamples = 32u * 1024u * 1024u;  // ~11 min at 48 kHz
  std::vector<float> samples;
  std::vector<float> chunk(8192);
  while (samples.size() < kMaxDISamples) {
    UInt32 frames = static_cast<UInt32>(std::min<size_t>(chunk.size(), kMaxDISamples - samples.size()));
    AudioBufferList list{};
    list.mNumberBuffers = 1;
    list.mBuffers[0] = {1u, static_cast<UInt32>(frames * sizeof(float)), chunk.data()};
    if (ExtAudioFileRead(file, &frames, &list) != noErr) {
      return failWith(@"Failed decoding audio file partway through.");
    }
    if (frames == 0) break;
    for (UInt32 i = 0; i < frames; ++i) {
      if (!std::isfinite(chunk[i])) return failWith(@"Audio file contains non-finite samples.");
    }
    samples.insert(samples.end(), chunk.begin(), chunk.begin() + frames);
  }
  if (samples.size() < 64) {
    return failWith(@"The audio file is empty or too short.");
  }
  outSamples.swap(samples);
  return true;
}

// Single-producer/single-consumer queue. UI->audio and audio->UI each have
// their own instance, so the Core Audio callback never takes a mutex.
class MessageRing {
 public:
  bool push(uint32_t size, uint32_t format, const void* data) noexcept {
    if (!data || size > kMessageSize) return false;
    const size_t write = write_.load(std::memory_order_relaxed);
    const size_t next = (write + 1) % kMessageCount;
    if (next == read_.load(std::memory_order_acquire)) return false;
    slots_[write].size = size;
    slots_[write].format = format;
    std::memcpy(slots_[write].bytes.data(), data, size);
    write_.store(next, std::memory_order_release);
    return true;
  }

  bool pop(FixedMessage& message) noexcept {
    const size_t read = read_.load(std::memory_order_relaxed);
    if (read == write_.load(std::memory_order_acquire)) return false;
    message = slots_[read];
    read_.store((read + 1) % kMessageCount, std::memory_order_release);
    return true;
  }

 private:
  std::array<FixedMessage, kMessageCount> slots_{};
  std::atomic<size_t> read_{0};
  std::atomic<size_t> write_{0};
};

class StandaloneHost {
 public:
  StandaloneHost() {
    mapFeature_.handle = this;
    mapFeature_.map = mapURI;
    logFeature_.handle = this;
    logFeature_.printf = logPrintf;
    logFeature_.vprintf = logVPrintf;
    resizeFeature_.handle = this;
    resizeFeature_.ui_resize = resizeUI;

    // LV2 control defaults, in port order (ports 4..33, excluding audio port 31).
    controls_ = {0.0f, 0.0f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f, 0.0f,
                 0.0f, 0.0f, 0.0f, -80.0f, 0.0f, -1.0f, 0.0f, 1.0f,
                 1.0f, 1.0f, 0.0f, 150.0f, 2.0f, 0.0f, 0.0f,
                 20000.0f, 0.0f, 0.0f, 0.0f};
    stereoControls_ = {0.0f, 0.0f};
    advancedControls_.fill(0.0f);
    speakerControls_ = {0.0f, 25.0f, 25.0f, 50.0f, 50.0f};
    fxControls_ = {0.0f, 0.0f, 0.0f, 400.0f, 35.0f, 40.0f, 0.0f, 0.0f, 50.0f, 50.0f, 50.0f, 10.0f, 0.0f};
  }

  ~StandaloneHost() { stop(); }

  bool start(NSWindow* window, NSView* parent, NSString** error) {
    window_ = window;
    parentView_ = parent;
    loadPersistedAudioSettings();
    if (sampleRate_ <= 0.0) {
      sampleRate_ = defaultOutputSampleRate();
      if (sampleRate_ <= 0.0) sampleRate_ = 48000.0;
    }

    atomSequence_ = map(LV2_ATOM__Sequence);
    eventTransfer_ = map(LV2_ATOM__eventTransfer);
    atomInt_ = map(LV2_ATOM__Int);
    maxBlockLength_ = map(LV2_BUF_SIZE__maxBlockLength);

    maxFramesOption_ = static_cast<int32_t>(kMaxFrames);
    options_[0] = {LV2_OPTIONS_INSTANCE, 0, maxBlockLength_, sizeof(maxFramesOption_),
                   atomInt_, &maxFramesOption_};
    options_[1] = {};

    mapLV2Feature_ = {LV2_URID__map, &mapFeature_};
    scheduleLV2Feature_ = {LV2_WORKER__schedule, worker_.scheduleFeature()};
    logLV2Feature_ = {LV2_LOG__log, &logFeature_};
    optionsLV2Feature_ = {LV2_OPTIONS__options, options_.data()};
    const LV2_Feature* dspFeatures[] = {&mapLV2Feature_, &scheduleLV2Feature_,
                                        &logLV2Feature_, &optionsLV2Feature_, nullptr};

    plugin_ = std::make_unique<NAMRig::Plugin>();
    if (!plugin_->initialize(sampleRate_, dspFeatures)) {
      return fail(error, @"The rig DSP could not be initialized.");
    }
    standaloneHeadroomGuard_.initialize(sampleRate_);
    headphoneMonitor_.initialize(sampleRate_);
    headphoneGuard_.initialize(sampleRate_);

    resetSequence(controlBuffer_, sizeof(LV2_Atom_Sequence_Body), true);
    resetSequence(notifyBuffer_, kAtomBufferSize - sizeof(LV2_Atom), true);
    plugin_->ports.control = reinterpret_cast<LV2_Atom_Sequence*>(controlBuffer_.data());
    plugin_->ports.notify = reinterpret_cast<LV2_Atom_Sequence*>(notifyBuffer_.data());
    plugin_->ports.audio_in = input_.data();
    plugin_->ports.audio_out = output_.data();
    plugin_->ports.audio_out_r = outputR_.data();
    NAMRig::bindStandaloneControls(plugin_->ports, {
        {4, controls_}, {32, stereoControls_}, {34, advancedControls_},
        {42, speakerControls_}, {47, fxControls_},
        {NAMRig::kTransformerControlFirstPort, transformerControls_},
        {NAMRig::kRackControlFirstPort, rackControls_},
        {NAMRig::kPowerTubeTypePort, tubeControls_},
        {NAMRig::kMidPushPort, {&midPushControl_, 1}},
        {NAMRig::kPinEqFirstPort, pinEqControls_},
        {NAMRig::kOverdriveDrivePort, overdriveControls_},
        {NAMRig::kCompressorAttackPort, compressorControls_},
        {NAMRig::kOverdriveEnabledPort, {&overdriveEnabled_, 1}},
        {NAMRig::kPostCompressorFirstPort, postCompressorControls_},
        {NAMRig::kOverdriveTightPort, {&overdriveTight_, 1}},
        {NAMRig::kOverdriveVoicingPort, {&overdriveVoicing_, 1}},
        {NAMRig::kPedal2EnabledPort, pedalBoardControls_},
        {NAMRig::kOutputCeilingPort, masterOutputControls_},
        {NAMRig::kToneEqModePort, toneEqControls_},
        {NAMRig::kDropPitchPort, {&dropPitchControl_, 1}},
        {NAMRig::kModelBandLimitPort, {&modelBandLimitControl_, 1}},
        {NAMRig::kDropPitchAttackPort, dropPitchShapingControls_},
        {NAMRig::kModelBandLimitCutoffPort, modelBandLimitParamsControls_},
        {NAMRig::kSpatialCenterBlendPort, {&spatialCenterBlendControl_, 1}},
        {NAMRig::kSpeakerProfileBPort, {&speakerBProfileControl_, 1}},
        {NAMRig::kCabLowCutSlopePort, cabCutSlopeControls_},
        {NAMRig::kCabIrAutoTrimPort, {&cabIrAutoTrimControl_, 1}}});

    if (!worker_.start(plugin_.get(),
                       {NAMRig::Plugin::work, NAMRig::Plugin::workResponse, nullptr}))
      return fail(error, @"The rig worker could not be started.");
    [RigRiffRecorder sharedRecorder].renderHandler = ^NSData*(RigPreset* preset, NSData* di, double rate, NSError** renderError) {
      return rigRenderDI(preset, di, rate, renderError);
    };

    parentLV2Feature_ = {LV2_UI__parent, (__bridge void*)parent};
    mapUILV2Feature_ = {LV2_URID__map, &mapFeature_};
    resizeLV2Feature_ = {LV2_UI__resize, &resizeFeature_};
    const LV2_Feature* uiFeatures[] = {&mapUILV2Feature_, &parentLV2Feature_,
                                       &resizeLV2Feature_, nullptr};
    uiDescriptor_ = lv2ui_descriptor(0);
    if (!uiDescriptor_) return fail(error, @"The native rig UI is unavailable.");
    LV2UI_Widget widget = nullptr;
    uiHandle_ = uiDescriptor_->instantiate(uiDescriptor_, NAM_RIG_URI, nullptr, uiWrite,
                                           this, &widget, uiFeatures);
    if (!uiHandle_) return fail(error, @"The native rig UI could not be created.");

    if (!startAudio(error)) return false;
    observeDisplaySleep();
    uiTimer_ = [NSTimer scheduledTimerWithTimeInterval:(1.0 / 30.0)
                                                target:[NSBlockOperation blockOperationWithBlock:^{
                                                  this->drainUIEvents();
                                                }]
                                              selector:@selector(main)
                                              userInfo:nil
                                               repeats:YES];
    [[NSRunLoop mainRunLoop] addTimer:uiTimer_ forMode:NSRunLoopCommonModes];
    return true;
  }

  void stopAudioUnits() {
    // CoreAudio must finish its callback (and that callback's cab job) before
    // the helper leaves the old workgroup or its AudioUnit is disposed.
    // Close the callback gate even if CoreAudio reports a stop error. New
    // callbacks render silence; only the existing callback owns the cab wait.
    renderState_.fetch_or(kRenderSuspended, std::memory_order_acq_rel);
    if (audioUnit_) AudioOutputUnitStop(audioUnit_);
    while (renderState_.load(std::memory_order_acquire) & kRenderActive)
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    if (plugin_) plugin_->setCabinetWorker(nullptr);
    if (plugin_) plugin_->setPolyphaseWorker(nullptr);
    cabinetWorker_.stop();
    polyphaseWorker_.stop();
    if (inputUnit_) {
      AudioOutputUnitStop(inputUnit_);
      AudioUnitUninitialize(inputUnit_);
      AudioComponentInstanceDispose(inputUnit_);
      inputUnit_ = nullptr;
    }
    if (audioUnit_) {
      AudioOutputUnitStop(audioUnit_);
      AudioUnitUninitialize(audioUnit_);
      AudioComponentInstanceDispose(audioUnit_);
      audioUnit_ = nullptr;
    }
  }

  void stop() {
    if (isOutputRecording()) {
      stopOutputRecording();
    }
    [uiTimer_ invalidate];
    uiTimer_ = nil;
    stopObservingDisplaySleep();
    stopAudioUnits();
    if (uiDescriptor_ && uiHandle_) {
      uiDescriptor_->cleanup(uiHandle_);
      uiHandle_ = nullptr;
    }
    worker_.stop();
    plugin_.reset();
  }

  double sampleRate() const { return sampleRate_; }
  uint32_t bufferSize() const { return bufferSize_; }
  const std::string& inputDeviceUID() const { return inputDeviceUID_; }
  const std::string& outputDeviceUID() const { return outputDeviceUID_; }
  const std::string& activeInputDeviceName() const { return activeInputDeviceName_; }
  const std::string& activeOutputDeviceName() const { return activeOutputDeviceName_; }
  int inputChannel() const { return inputChannel_.load(std::memory_order_relaxed); }
  uint32_t activeInputChannelCount() const { return activeInputChannelCount_; }
  const std::vector<std::string>& activeInputChannelNames() const { return activeInputChannelNames_; }
  int outputChannel() const { return outputChannel_.load(std::memory_order_relaxed); }
  uint32_t activeOutputChannelCount() const { return activeOutputChannelCount_; }
  const std::vector<std::string>& activeOutputChannelNames() const { return activeOutputChannelNames_; }

  bool setInputDeviceUID(const std::string& uid, NSString** error = nullptr) {
    if (inputDeviceUID_ == uid) return true;
    const std::string prev = inputDeviceUID_;
    inputDeviceUID_ = uid;
    inputChannel_.store(0, std::memory_order_relaxed);
    if (!restartAudioEngine(error)) {
      inputDeviceUID_ = prev;
      restartAudioEngine(nullptr);
      return false;
    }
    savePersistedAudioSettings();
    return true;
  }

  bool setOutputDeviceUID(const std::string& uid, NSString** error = nullptr) {
    if (outputDeviceUID_ == uid) return true;
    const std::string prev = outputDeviceUID_;
    outputDeviceUID_ = uid;
    outputChannel_.store(-1, std::memory_order_relaxed);
    if (!restartAudioEngine(error)) {
      outputDeviceUID_ = prev;
      restartAudioEngine(nullptr);
      return false;
    }
    savePersistedAudioSettings();
    return true;
  }

  void setInputChannel(int channel) {
    inputChannel_.store(channel, std::memory_order_relaxed);
    savePersistedAudioSettings();
    lastCpuUiTime_ = 0.0;
    updateCpuDisplay();
  }

  void setOutputChannel(int channel) {
    outputChannel_.store(channel, std::memory_order_relaxed);
    savePersistedAudioSettings();
    lastCpuUiTime_ = 0.0;
    updateCpuDisplay();
  }

  bool setSampleRate(double rate, NSString** error = nullptr) {
    if (rate <= 0.0 || std::fabs(sampleRate_ - rate) < 0.5) return true;
    const double prev = sampleRate_;
    sampleRate_ = rate;
    if (!restartAudioEngine(error)) {
      sampleRate_ = prev;
      restartAudioEngine(nullptr);
      return false;
    }
    savePersistedAudioSettings();
    return true;
  }

  bool setBufferSize(uint32_t frames, NSString** error = nullptr) {
    frames = std::max<uint32_t>(32u, std::min<uint32_t>(kMaxFrames, frames));
    if (bufferSize_ == frames) return true;
    const uint32_t prev = bufferSize_;
    bufferSize_ = frames;
    if (!restartAudioEngine(error)) {
      bufferSize_ = prev;
      restartAudioEngine(nullptr);
      return false;
    }
    savePersistedAudioSettings();
    return true;
  }

  enum class MulticoreMode : int {
    Wide = 0,
    Legacy = 1,
    Serial = 2,
  };
  static constexpr size_t kLegacyMulticoreHelpers = 3;

  MulticoreMode multicoreMode() const noexcept { return multicoreMode_; }
  int headphoneMode() const noexcept { return headphoneMonitor_.mode(); }
  void setHeadphoneMode(int mode) noexcept { headphoneMonitor_.setMode(mode); }
  size_t totalMulticoreHelpers() const noexcept { return polyphaseWorker_.helperCount(); }
  size_t activeMulticoreThreads() const noexcept {
    return polyphaseWorker_.effectiveHelperCount() + 1;
  }

  struct SignalChainSnapshot {
    double hostSampleRate = 48000.0;
    double dspSampleRate = 48000.0;
    bool rateAdapted = false;
    uint32_t bufferSize = 128;
    size_t activeThreads = 1;
    std::string inputDeviceName;
    int inputChannel = 0;
    std::string outputDeviceName;
    int outputChannel = -1;
    bool diPlaybackActive = false;
    std::string diFileName;
    float inputCalibrationDbu = 12.0f;
    uint32_t upgradesMask = NAMRig::EngineMode::kDefaultUpgradesMask;
    int headphoneMode = 0;
    std::array<std::string, 6> stagePaths{};
    std::array<float, 27> controls{};
    std::array<float, 2> stereoControls{};
    std::array<float, 8> advancedControls{};
    std::array<float, 5> speakerControls{};
    std::array<float, 13> fxControls{};
    NAMRig::TransformerAdjustments transformerControls = NAMRig::kTransformerControlDefaults;
    std::array<float, NAMRig::kRackCount> rackControls = NAMRig::kRackControlDefaults;
    std::array<float, 2> tubeControls{};
    float midPushControl = 0.0f;
    std::array<float, 3> overdriveControls{};
    float overdriveTight = NAMRig::kOverdriveTightDefault;
    float overdriveVoicing = NAMRig::kOverdriveVoicingDefault;
    float overdriveEnabled = 1.0f;
    std::array<float, 3> compressorControls{};
    std::array<float, 4> postCompressorControls = NAMRig::kPostCompressorDefaults;
    std::array<float, 3> pedalBoardControls{};
    std::array<float, 3> masterOutputControls{};
    std::array<float, NAMRig::kToneEqControlCount> toneEqControls = NAMRig::toneEqDefaults();
    float dropPitchControl = NAMRig::kDropPitchDefault;
    float modelBandLimitControl = NAMRig::kModelBandLimitDefault;
    std::array<float, 2> dropPitchShapingControls{};
    std::array<float, 3> modelBandLimitParamsControls{};
    float spatialCenterBlendControl = NAMRig::kSpatialCenterBlendDefault;
    float speakerBProfileControl = NAMRig::kSpeakerProfileBDefault;
    std::array<float, 2> cabCutSlopeControls{};
    float cabIrAutoTrimControl = NAMRig::kCabIrAutoTrimDefault;
    std::array<float, NAMRig::kPinEqPortCount> pinEqControls = NAMRig::pinEqDefaults();
  };

  SignalChainSnapshot signalChainSnapshot() const {
    SignalChainSnapshot s;
    s.hostSampleRate = sampleRate_ > 0.0 ? sampleRate_ : 48000.0;
    s.rateAdapted = plugin_ && plugin_->rateAdapted();
    s.dspSampleRate = (plugin_ && plugin_->sampleRate > 0.0) ? plugin_->sampleRate : s.hostSampleRate;
    s.bufferSize = bufferSize_;
    s.activeThreads = activeMulticoreThreads();
    s.inputDeviceName = activeInputDeviceName_;
    s.inputChannel = inputChannel_.load(std::memory_order_relaxed);
    s.outputDeviceName = activeOutputDeviceName_;
    s.outputChannel = outputChannel_.load(std::memory_order_relaxed);
    s.diPlaybackActive = isDIPlaybackActive();
    s.diFileName = diPlayFileName_ ? ([diPlayFileName_ UTF8String] ?: "") : "";
    s.inputCalibrationDbu = NAMRig::EngineMode::requestedInputCalibrationDbu();
    s.upgradesMask = NAMRig::EngineMode::requestedUpgradesMask();
    s.headphoneMode = headphoneMonitor_.mode();
    copyActiveRigStagePaths(s.stagePaths);
    s.controls = controls_;
    s.stereoControls = stereoControls_;
    s.advancedControls = advancedControls_;
    s.speakerControls = speakerControls_;
    s.fxControls = fxControls_;
    s.transformerControls = transformerControls_;
    s.rackControls = rackControls_;
    s.tubeControls = tubeControls_;
    s.midPushControl = midPushControl_;
    s.overdriveControls = overdriveControls_;
    s.overdriveTight = overdriveTight_;
    s.overdriveVoicing = overdriveVoicing_;
    s.overdriveEnabled = overdriveEnabled_;
    s.compressorControls = compressorControls_;
    s.postCompressorControls = postCompressorControls_;
    s.pedalBoardControls = pedalBoardControls_;
    s.masterOutputControls = masterOutputControls_;
    s.toneEqControls = toneEqControls_;
    s.dropPitchControl = dropPitchControl_;
    s.modelBandLimitControl = modelBandLimitControl_;
    s.dropPitchShapingControls = dropPitchShapingControls_;
    s.modelBandLimitParamsControls = modelBandLimitParamsControls_;
    s.spatialCenterBlendControl = spatialCenterBlendControl_;
    s.speakerBProfileControl = speakerBProfileControl_;
    s.cabCutSlopeControls = cabCutSlopeControls_;
    s.cabIrAutoTrimControl = cabIrAutoTrimControl_;
    s.pinEqControls = pinEqControls_;
    return s;
  }

  void setMulticoreMode(MulticoreMode mode) {
    multicoreMode_ = mode;
    const size_t limit =
        mode == MulticoreMode::Wide ? NAMRig::PolyphaseWorker::kMaxHelpers
        : mode == MulticoreMode::Legacy ? kLegacyMulticoreHelpers
                                        : 0;
    polyphaseWorker_.setActiveHelperLimit(limit);
    updateMulticoreDisplay();
  }

  void toggleMulticoreMode() {
    const size_t total = polyphaseWorker_.helperCount();
    if (total == 0) {
      updateMulticoreDisplay();
      return;
    }
    if (total > kLegacyMulticoreHelpers) {
      // Flip Wide (e.g. 7T) <-> Legacy (4T); return from Serial to Wide.
      setMulticoreMode(multicoreMode_ == MulticoreMode::Wide
                           ? MulticoreMode::Legacy
                           : MulticoreMode::Wide);
    } else {
      setMulticoreMode(multicoreMode_ == MulticoreMode::Serial
                           ? MulticoreMode::Wide
                           : MulticoreMode::Serial);
    }
  }

  void setMulticoreButton(NSButton* button) {
    mcPillBtn_ = button;
    updateMulticoreDisplay();
  }

  void updateMulticoreDisplay() {
    if (!mcPillBtn_) return;
    const size_t total = polyphaseWorker_.helperCount();
    const size_t activeThreads = polyphaseWorker_.effectiveHelperCount() + 1;
    const size_t wideThreads = total + 1;

    NSString* title = nil;
    NSColor* textColor = nil;
    NSColor* borderColor = nil;
    NSColor* bgColor = nil;
    NSString* tip = nil;

    if (total == 0) {
      title = @"1T SERIAL";
      textColor = [NSColor colorWithSRGBRed:0.62 green:0.66 blue:0.74 alpha:1.0];
      borderColor = [NSColor colorWithSRGBRed:0.145 green:0.165 blue:0.208 alpha:1.0];
      bgColor = [NSColor colorWithSRGBRed:0.086 green:0.098 blue:0.129 alpha:1.0];
      tip = @"Multicore Polyphase Pool unavailable (running single-threaded on audio thread).";
    } else if (multicoreMode_ == MulticoreMode::Serial) {
      title = @"1T SERIAL";
      textColor = [NSColor colorWithSRGBRed:1.00 green:0.56 blue:0.56 alpha:1.0];
      borderColor = [NSColor colorWithSRGBRed:0.90 green:0.38 blue:0.38 alpha:0.72];
      bgColor = [NSColor colorWithSRGBRed:0.16 green:0.08 blue:0.09 alpha:1.0];
      tip = [NSString stringWithFormat:
          @"Multicore Pool A/B — Serial (1 thread, helpers paused). "
          @"Click (or press ⇧⌘M) to restore Wide Pool (%zu threads). Right-click to choose mode.",
          wideThreads];
    } else if (multicoreMode_ == MulticoreMode::Legacy && total > kLegacyMulticoreHelpers) {
      title = [NSString stringWithFormat:@"%zuT LEGACY", activeThreads];
      textColor = [NSColor colorWithSRGBRed:1.00 green:0.78 blue:0.34 alpha:1.0];
      borderColor = [NSColor colorWithSRGBRed:0.95 green:0.68 blue:0.22 alpha:0.75];
      bgColor = [NSColor colorWithSRGBRed:0.16 green:0.12 blue:0.06 alpha:1.0];
      tip = [NSString stringWithFormat:
          @"Multicore Pool A/B — Legacy (%zu threads / %zu helpers, single-cluster cap). "
          @"Click (or press ⇧⌘M) to flip to Wide Pool (%zu threads) live. Right-click for Serial.",
          activeThreads, polyphaseWorker_.effectiveHelperCount(), wideThreads];
    } else {
      title = total > kLegacyMulticoreHelpers
          ? [NSString stringWithFormat:@"%zuT WIDE", activeThreads]
          : [NSString stringWithFormat:@"%zuT MULTI", activeThreads];
      textColor = [NSColor colorWithSRGBRed:0.34 green:0.88 blue:1.00 alpha:1.0];
      borderColor = [NSColor colorWithSRGBRed:0.20 green:0.78 blue:0.94 alpha:0.70];
      bgColor = [NSColor colorWithSRGBRed:0.06 green:0.13 blue:0.17 alpha:1.0];
      tip = total > kLegacyMulticoreHelpers
          ? [NSString stringWithFormat:
                @"Multicore Pool A/B — Wide (%zu threads / %zu helpers, cross-cluster for True 16x/32x). "
                @"Click (or press ⇧⌘M) to flip to Legacy (4 threads) live. Right-click for Serial.",
                activeThreads, polyphaseWorker_.effectiveHelperCount()]
          : [NSString stringWithFormat:
                @"Multicore Pool A/B — Active (%zu threads / %zu helpers). "
                @"Click (or press ⇧⌘M) to toggle Serial (1 thread) live.",
                activeThreads, polyphaseWorker_.effectiveHelperCount()];
    }

    NSDictionary* attrs = @{
      NSFontAttributeName: [NSFont monospacedDigitSystemFontOfSize:10.0 weight:NSFontWeightBold],
      NSForegroundColorAttributeName: textColor,
    };
    mcPillBtn_.attributedTitle = [[NSAttributedString alloc] initWithString:title attributes:attrs];
    mcPillBtn_.toolTip = tip;
    if (mcPillBtn_.layer) {
      mcPillBtn_.layer.borderColor = borderColor.CGColor;
      mcPillBtn_.layer.backgroundColor = bgColor.CGColor;
    }
  }

  void setCpuMeterViews(NSTextField* label, NSView* barFill, NSView* barSlot) {
    cpuLabel_ = label;
    cpuBarFill_ = barFill;
    cpuBarSlot_ = barSlot;
    lastCpuUiTime_ = 0.0;
    updateCpuDisplay();
  }

  void setAnimatedAmpViews(StandaloneAnimatedAmpView* headerAmp,
                           StandaloneAnimatedAmpView* dockAmp) {
    headerAmpView_ = headerAmp;
    dockAmpView_ = dockAmp;
  }

  void setRecordingViews(NSView* pill, NSButton* toggleBtn, NSTextField* timeLabel,
                         NSButton* revealBtn) {
    recPill_ = pill;
    recToggleBtn_ = toggleBtn;
    recTimeLabel_ = timeLabel;
    recRevealBtn_ = revealBtn;
    updateRecordingDisplay(true);
  }

  void setDIPlaybackViews(NSView* pill, NSButton* toggleBtn, NSButton* loadBtn) {
    diPill_ = pill;
    diToggleBtn_ = toggleBtn;
    diLoadBtn_ = loadBtn;
    updateDIPlaybackDisplay();
  }

  static NSString* recordingsDirectoryPath() {
    NSArray<NSString*>* musicDirs =
        NSSearchPathForDirectoriesInDomains(NSMusicDirectory, NSUserDomainMask, YES);
    NSString* musicBase =
        musicDirs.firstObject ?: [NSHomeDirectory() stringByAppendingPathComponent:@"Music"];
    NSString* dir = [musicBase stringByAppendingPathComponent:@"NAM Workstation Recordings"];
    [[NSFileManager defaultManager] createDirectoryAtPath:dir
                              withIntermediateDirectories:YES
                                               attributes:nil
                                                    error:nil];
    return dir;
  }

  bool isOutputRecording() const noexcept {
    return outputRecording_.load(std::memory_order_acquire);
  }

  bool isDIPlaybackActive() const noexcept {
    return diPlayActive_.load(std::memory_order_acquire);
  }

  bool hasLoadedDIPlayback() const noexcept {
    return diPlayHasSamples_;
  }

  bool hasLastSavedDIRecording() const noexcept {
    return lastSavedDIRecordingPath_.length > 0 &&
           [[NSFileManager defaultManager] fileExistsAtPath:lastSavedDIRecordingPath_];
  }

  NSString* lastSavedDIRecordingPath() const noexcept {
    return lastSavedDIRecordingPath_;
  }

  bool loadDIPlaybackFromURL(NSURL* url, bool startPlayback, NSString** error = nullptr) {
    if (!url) return fail(error, @"No Clean DI audio file selected.");
    const double targetRate = sampleRate_ > 0.0 ? sampleRate_ : 48000.0;
    std::vector<float> decoded;
    if (!decodeMonoAudioFile(url, targetRate, decoded, error)) {
      return false;
    }

    diPlayActive_.store(false, std::memory_order_release);
    const uint32_t prev = renderState_.fetch_or(kRenderSuspended, std::memory_order_acq_rel);
    while (renderState_.load(std::memory_order_acquire) & kRenderActive) {
      std::this_thread::sleep_for(std::chrono::microseconds(200));
    }
    diPlaySamples_.swap(decoded);
    diPlayCursor_.store(0, std::memory_order_relaxed);
    if ((prev & kRenderSuspended) == 0) {
      renderState_.fetch_and(~kRenderSuspended, std::memory_order_release);
    }

    diPlayHasSamples_ = !diPlaySamples_.empty();
    diPlaySampleRate_ = targetRate;
    diPlaySourceURL_ = url;
    diPlayFileName_ = url.lastPathComponent ?: @"Clean DI.wav";
    if (startPlayback && diPlayHasSamples_) {
      diPlayActive_.store(true, std::memory_order_release);
    }
    updateDIPlaybackDisplay();
    return true;
  }

  bool useLastRecordedDI(NSString** error = nullptr) {
    if (!hasLastSavedDIRecording()) {
      return fail(error, @"No Clean DI recording found yet. Record a take with ● REC first.");
    }
    return loadDIPlaybackFromURL([NSURL fileURLWithPath:lastSavedDIRecordingPath_], true, error);
  }

  void toggleDIPlayback() {
    if (!diPlayHasSamples_) return;
    if (isDIPlaybackActive()) {
      stopDIPlayback();
    } else {
      diPlayCursor_.store(0, std::memory_order_relaxed);
      diPlayActive_.store(true, std::memory_order_release);
      updateDIPlaybackDisplay();
    }
  }

  void stopDIPlayback() {
    if (!isDIPlaybackActive()) return;
    diPlayActive_.store(false, std::memory_order_release);
    updateDIPlaybackDisplay();
  }

  bool startOutputRecording(NSString** error = nullptr) {
    if (isOutputRecording()) return true;
    NSString* dir = recordingsDirectoryPath();
    NSDateFormatter* fmt = [[NSDateFormatter alloc] init];
    fmt.locale = [NSLocale localeWithLocaleIdentifier:@"en_US_POSIX"];
    fmt.dateFormat = @"yyyy-MM-dd HH-mm-ss";
    NSString* stamp = [fmt stringFromDate:[NSDate date]];
    NSString* baseName = [NSString stringWithFormat:@"NAM Workstation %@", stamp];
    NSString* filePath = [dir stringByAppendingPathComponent:
                              [baseName stringByAppendingPathExtension:@"wav"]];
    NSString* diFilePath = [dir stringByAppendingPathComponent:
                                [NSString stringWithFormat:@"%@ - Clean DI.wav", baseName]];
    NSFileManager* fm = [NSFileManager defaultManager];
    int suffix = 2;
    while ([fm fileExistsAtPath:filePath] || [fm fileExistsAtPath:diFilePath]) {
      NSString* numberedBase = [NSString stringWithFormat:@"%@-%d", baseName, suffix++];
      filePath = [dir stringByAppendingPathComponent:[numberedBase stringByAppendingPathExtension:@"wav"]];
      diFilePath = [dir stringByAppendingPathComponent:[NSString stringWithFormat:@"%@ - Clean DI.wav", numberedBase]];
    }

    std::FILE* fp = std::fopen(filePath.fileSystemRepresentation, "wb");
    if (!fp) {
      return fail(error, @"Could not create recording file in ~/Music/NAM Workstation Recordings.");
    }
    std::FILE* diFp = std::fopen(diFilePath.fileSystemRepresentation, "wb");
    if (!diFp) {
      std::fclose(fp);
      [fm removeItemAtPath:filePath error:nil];
      return fail(error, @"Could not create Clean DI recording file in ~/Music/NAM Workstation Recordings.");
    }
    const double sr = sampleRate_ > 0.0 ? sampleRate_ : 48000.0;
    writeWavHeader24(fp, 0, sr, 2);
    writeWavHeader24(diFp, 0, sr, 1);

    outputRecordRing_.clear();
    diRecordRing_.clear();
    outputRecordedFrames_.store(0, std::memory_order_relaxed);
    outputWrittenFrames_ = 0;
    diWrittenFrames_ = 0;
    outputDitherRng_ = 0x9E3779B97F4A7C15ULL;
    outputRecordSampleRate_ = sr;
    outputRecordFile_ = fp;
    diRecordFile_ = diFp;
    activeRecordingPath_ = filePath;
    activeDIRecordingPath_ = diFilePath;
    outputRecording_.store(true, std::memory_order_release);
    updateRecordingDisplay(true);
    return true;
  }

  NSString* stopOutputRecording() {
    if (!isOutputRecording() && !outputRecordFile_ && !diRecordFile_) return lastSavedRecordingPath_;
    outputRecording_.store(false, std::memory_order_release);
    drainOutputRecordingToDisk();
    NSString* savedPath = activeRecordingPath_;
    NSString* savedDIPath = activeDIRecordingPath_;
    auto finalizeWavFile = [&](std::FILE*& fp, uint64_t writtenFrames, uint16_t channels) {
      if (!fp) return;
      writeWavHeader24(fp, writtenFrames, outputRecordSampleRate_, channels);
      const uint64_t dataBytes = writtenFrames * channels * 3ull;
      if (dataBytes & 1ull) {
        const uint8_t pad = 0;
        std::fwrite(&pad, 1, 1, fp);
      }
      std::fflush(fp);
      std::fclose(fp);
      fp = nullptr;
    };
    finalizeWavFile(outputRecordFile_, outputWrittenFrames_, 2);
    finalizeWavFile(diRecordFile_, diWrittenFrames_, 1);
    activeRecordingPath_ = nil;
    activeDIRecordingPath_ = nil;
    if (outputWrittenFrames_ > 0 && savedPath.length > 0) {
      lastSavedRecordingPath_ = savedPath;
      lastSavedRecordingDuration_ =
          outputRecordSampleRate_ > 0.0
              ? static_cast<double>(outputWrittenFrames_) / outputRecordSampleRate_
              : 0.0;
    } else if (savedPath.length > 0) {
      [[NSFileManager defaultManager] removeItemAtPath:savedPath error:nil];
    }
    if (diWrittenFrames_ > 0 && savedDIPath.length > 0) {
      lastSavedDIRecordingPath_ = savedDIPath;
    } else if (savedDIPath.length > 0) {
      [[NSFileManager defaultManager] removeItemAtPath:savedDIPath error:nil];
    }
    updateRecordingDisplay(true);
    return lastSavedRecordingPath_;
  }

  void toggleOutputRecording(NSString** error = nullptr) {
    if (isOutputRecording()) {
      stopOutputRecording();
    } else {
      startOutputRecording(error);
    }
  }

  void revealOutputRecordingInFinder() {
    NSFileManager* fm = [NSFileManager defaultManager];
    NSString* targetPath = isOutputRecording() ? activeRecordingPath_ : lastSavedRecordingPath_;
    if (targetPath.length > 0 && [fm fileExistsAtPath:targetPath]) {
      NSURL* fileURL = [NSURL fileURLWithPath:targetPath];
      [[NSWorkspace sharedWorkspace] activateFileViewerSelectingURLs:@[fileURL]];
      return;
    }
    NSString* dir = recordingsDirectoryPath();
    [[NSWorkspace sharedWorkspace] openURL:[NSURL fileURLWithPath:dir isDirectory:YES]];
  }

 private:
  template <uint32_t kChannels>
  void drainRingToWav24(SampleRecordRing<kChannels>& ring, std::FILE* fp,
                        uint64_t& writtenFrames, bool applyTpdfDither = false) {
    if (!fp) return;
    constexpr uint32_t kChunkFrames = 4096;
    if (outputFloatScratch_.size() < kChunkFrames * kChannels) {
      outputFloatScratch_.resize(kChunkFrames * kChannels);
    }
    if (outputPcmScratch_.size() < kChunkFrames * kChannels * 3) {
      outputPcmScratch_.resize(kChunkFrames * kChannels * 3);
    }
    auto nextUniform01 = [this]() noexcept -> double {
      outputDitherRng_ += 0x9E3779B97F4A7C15ULL;
      uint64_t z = outputDitherRng_;
      z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ULL;
      z = (z ^ (z >> 27)) * 0x94D049BB133111EBULL;
      z = z ^ (z >> 31);
      return static_cast<double>(z >> 11) * (1.0 / 9007199254740992.0);
    };
    while (true) {
      const uint32_t n = ring.popChunk(outputFloatScratch_.data(), kChunkFrames);
      if (n == 0) break;
      const size_t totalSamples = static_cast<size_t>(n) * kChannels;
      for (size_t i = 0; i < totalSamples; ++i) {
        const float raw = std::isfinite(outputFloatScratch_[i]) ? outputFloatScratch_[i] : 0.0f;
        int32_t v = 0;
        if (applyTpdfDither) {
          const double tpdf = (nextUniform01() + nextUniform01()) - 1.0;
          const double scaled = std::clamp(
              static_cast<double>(raw) * 8388607.0 + tpdf, -8388607.0, 8388607.0);
          v = static_cast<int32_t>(std::lrint(scaled));
        } else {
          const float clamped = std::clamp(raw, -1.0f, 1.0f);
          v = static_cast<int32_t>(std::lrint(clamped * 8388607.0f));
        }
        outputPcmScratch_[i * 3 + 0] = static_cast<uint8_t>(v & 0xFF);
        outputPcmScratch_[i * 3 + 1] = static_cast<uint8_t>((v >> 8) & 0xFF);
        outputPcmScratch_[i * 3 + 2] = static_cast<uint8_t>((v >> 16) & 0xFF);
      }
      std::fwrite(outputPcmScratch_.data(), 1, totalSamples * 3, fp);
      writtenFrames += n;
    }
  }

  void drainOutputRecordingToDisk() {
    const bool useDither =
        NAMRig::EngineMode::hasUpgrade(NAMRig::EngineMode::kUpgradeCabMasterAndDither);
    drainRingToWav24(outputRecordRing_, outputRecordFile_, outputWrittenFrames_, useDither);
    drainRingToWav24(diRecordRing_, diRecordFile_, diWrittenFrames_, false);
  }

  static NSString* formatRecordingClock(double seconds) {
    const long totalSec = std::max<long>(0, std::lround(std::floor(seconds)));
    const long mins = totalSec / 60;
    const long secs = totalSec % 60;
    return [NSString stringWithFormat:@"%02ld:%02ld", mins, secs];
  }

  void updateRecordingDisplay(bool force = false) {
    if (!recToggleBtn_ && !recTimeLabel_) return;
    const bool rec = isOutputRecording();
    const CFAbsoluteTime now = CFAbsoluteTimeGetCurrent();
    if (!force && rec == lastRecUiState_ && (now - lastRecUiTime_) < 0.2) return;
    lastRecUiState_ = rec;
    lastRecUiTime_ = now;

    double seconds = lastSavedRecordingDuration_;
    if (rec) {
      const uint64_t frames = outputRecordedFrames_.load(std::memory_order_relaxed);
      const double sr = outputRecordSampleRate_ > 0.0 ? outputRecordSampleRate_ : 48000.0;
      seconds = static_cast<double>(frames) / sr;
    }
    if (recTimeLabel_) {
      recTimeLabel_.stringValue = formatRecordingClock(seconds);
      recTimeLabel_.textColor = rec
          ? [NSColor colorWithSRGBRed:1.00 green:0.42 blue:0.42 alpha:1.0]
          : (lastSavedRecordingPath_.length > 0
                 ? [NSColor colorWithSRGBRed:0.86 green:0.89 blue:0.95 alpha:1.0]
                 : [NSColor colorWithSRGBRed:0.58 green:0.63 blue:0.72 alpha:1.0]);
    }
    if (recPill_ && recPill_.layer) {
      recPill_.layer.borderColor = rec
          ? [NSColor colorWithSRGBRed:0.92 green:0.24 blue:0.24 alpha:0.85].CGColor
          : [NSColor colorWithSRGBRed:0.145 green:0.165 blue:0.208 alpha:1.0].CGColor;
      recPill_.layer.backgroundColor = rec
          ? [NSColor colorWithSRGBRed:0.18 green:0.07 blue:0.08 alpha:1.0].CGColor
          : [NSColor colorWithSRGBRed:0.086 green:0.098 blue:0.129 alpha:1.0].CGColor;
    }
    if (recToggleBtn_) {
      NSString* title = rec ? @"■ STOP" : @"● REC";
      NSColor* fg = rec
          ? [NSColor colorWithSRGBRed:1.00 green:0.38 blue:0.38 alpha:1.0]
          : [NSColor colorWithSRGBRed:0.94 green:0.32 blue:0.32 alpha:1.0];
      NSDictionary* attrs = @{
        NSFontAttributeName: [NSFont systemFontOfSize:10.5 weight:NSFontWeightBold],
        NSForegroundColorAttributeName: fg,
      };
      recToggleBtn_.attributedTitle =
          [[NSAttributedString alloc] initWithString:title attributes:attrs];
      recToggleBtn_.toolTip = rec
          ? @"Stop recording and auto-save transformed + Clean DI WAVs to ~/Music/NAM Workstation Recordings (⌘R)."
          : @"Record transformed stereo output + Clean DI WAV to ~/Music/NAM Workstation Recordings (⌘R).";
    }
    if (recRevealBtn_) {
      if (lastSavedRecordingPath_.length > 0) {
        recRevealBtn_.toolTip = [NSString stringWithFormat:
            @"Last saved: %@ (+ Clean DI) — Click to reveal in Finder.",
            lastSavedRecordingPath_.lastPathComponent];
      } else {
        recRevealBtn_.toolTip = @"Open ~/Music/NAM Workstation Recordings in Finder.";
      }
    }
    updateDIPlaybackDisplay();
  }

  void updateDIPlaybackDisplay() {
    if (!diToggleBtn_ && !diPill_ && !diLoadBtn_) return;
    const bool active = isDIPlaybackActive();
    if (diPill_ && diPill_.layer) {
      diPill_.layer.borderColor = active
          ? [NSColor colorWithSRGBRed:0.20 green:0.78 blue:0.94 alpha:0.85].CGColor
          : [NSColor colorWithSRGBRed:0.145 green:0.165 blue:0.208 alpha:1.0].CGColor;
      diPill_.layer.backgroundColor = active
          ? [NSColor colorWithSRGBRed:0.06 green:0.14 blue:0.18 alpha:1.0].CGColor
          : [NSColor colorWithSRGBRed:0.086 green:0.098 blue:0.129 alpha:1.0].CGColor;
    }
    if (diToggleBtn_) {
      NSString* title = active ? @"■ DI" : @"▶ DI";
      NSColor* fg = active
          ? [NSColor colorWithSRGBRed:0.30 green:0.88 blue:1.00 alpha:1.0]
          : (diPlayHasSamples_ || hasLastSavedDIRecording()
                 ? [NSColor colorWithSRGBRed:0.76 green:0.82 blue:0.92 alpha:1.0]
                 : [NSColor colorWithSRGBRed:0.54 green:0.60 blue:0.70 alpha:1.0]);
      NSDictionary* attrs = @{
        NSFontAttributeName: [NSFont systemFontOfSize:10.5 weight:NSFontWeightBold],
        NSForegroundColorAttributeName: fg,
      };
      diToggleBtn_.attributedTitle =
          [[NSAttributedString alloc] initWithString:title attributes:attrs];
      if (active) {
        diToggleBtn_.toolTip = [NSString stringWithFormat:
            @"Looping Clean DI (%@) into the live rig for A/B testing. Click to stop (⇧⌘D).",
            diPlayFileName_ ?: @"WAV"];
      } else if (diPlayHasSamples_) {
        diToggleBtn_.toolTip = [NSString stringWithFormat:
            @"Play/loop loaded Clean DI (%@) through the live rig for A/B testing (⇧⌘D).",
            diPlayFileName_ ?: @"WAV"];
      } else if (hasLastSavedDIRecording()) {
        diToggleBtn_.toolTip = [NSString stringWithFormat:
            @"Loop last recorded Clean DI (%@) through the live rig for A/B testing.",
            lastSavedDIRecordingPath_.lastPathComponent];
      } else {
        diToggleBtn_.toolTip = @"Load and loop a Clean DI WAV through the live rig for A/B preset testing.";
      }
    }
    if (diLoadBtn_) {
      diLoadBtn_.toolTip = diPlayFileName_.length > 0
          ? [NSString stringWithFormat:@"Loaded Clean DI: %@ — Click to choose another WAV (⇧⌘L).", diPlayFileName_]
          : @"Choose a Clean DI WAV file to loop through the live rig (⇧⌘L).";
    }
  }
  static NSString* audioSettingsFilePath() {
    NSArray<NSString*>* paths = NSSearchPathForDirectoriesInDomains(
        NSApplicationSupportDirectory, NSUserDomainMask, YES);
    NSString* base = paths.firstObject ?: [NSHomeDirectory() stringByAppendingPathComponent:@"Library/Application Support"];
    NSString* dir = [base stringByAppendingPathComponent:@"NAM Workstation"];
    [[NSFileManager defaultManager] createDirectoryAtPath:dir
                              withIntermediateDirectories:YES
                                               attributes:nil
                                                    error:nil];
    return [dir stringByAppendingPathComponent:@"standalone-audio.json"];
  }

  void loadPersistedAudioSettings() {
    NSData* data = [NSData dataWithContentsOfFile:audioSettingsFilePath()];
    if (!data) return;
    NSDictionary* dict = [NSJSONSerialization JSONObjectWithData:data options:0 error:nil];
    if (![dict isKindOfClass:[NSDictionary class]]) return;
    if ([dict[@"inputDeviceUID"] isKindOfClass:[NSString class]]) {
      inputDeviceUID_ = [dict[@"inputDeviceUID"] UTF8String] ?: "";
    }
    if ([dict[@"outputDeviceUID"] isKindOfClass:[NSString class]]) {
      outputDeviceUID_ = [dict[@"outputDeviceUID"] UTF8String] ?: "";
    }
    if ([dict[@"inputChannel"] respondsToSelector:@selector(intValue)]) {
      inputChannel_.store([dict[@"inputChannel"] intValue], std::memory_order_relaxed);
    }
    if ([dict[@"outputChannel"] respondsToSelector:@selector(intValue)]) {
      outputChannel_.store([dict[@"outputChannel"] intValue], std::memory_order_relaxed);
    }
    if ([dict[@"sampleRate"] respondsToSelector:@selector(doubleValue)]) {
      const double sr = [dict[@"sampleRate"] doubleValue];
      if (sr >= 44100.0 && sr <= 192000.0) sampleRate_ = sr;
    }
    if ([dict[@"bufferSize"] respondsToSelector:@selector(unsignedIntValue)]) {
      const uint32_t bs = [dict[@"bufferSize"] unsignedIntValue];
      if (bs >= 32 && bs <= kMaxFrames) bufferSize_ = bs;
    }
  }

  void savePersistedAudioSettings() const {
    NSDictionary* dict = @{
      @"inputDeviceUID": [NSString stringWithUTF8String:inputDeviceUID_.c_str()] ?: @"",
      @"outputDeviceUID": [NSString stringWithUTF8String:outputDeviceUID_.c_str()] ?: @"",
      @"inputChannel": @(inputChannel_.load(std::memory_order_relaxed)),
      @"outputChannel": @(outputChannel_.load(std::memory_order_relaxed)),
      @"sampleRate": @(sampleRate_),
      @"bufferSize": @(bufferSize_),
    };
    NSData* data = [NSJSONSerialization dataWithJSONObject:dict
                                                   options:NSJSONWritingPrettyPrinted
                                                     error:nil];
    if (data) {
      [data writeToFile:audioSettingsFilePath() atomically:YES];
    }
  }

  bool restartAudioEngine(NSString** error) {
    if (isOutputRecording() && std::fabs(outputRecordSampleRate_ - sampleRate_) > 0.5) {
      stopOutputRecording();
    }
    stopAudioUnits();
    if (plugin_ && std::fabs(plugin_->hostSampleRate - sampleRate_) > 0.5) {
      plugin_->setSampleRateAndReload(sampleRate_);
      standaloneHeadroomGuard_.initialize(sampleRate_);
      headphoneMonitor_.initialize(sampleRate_);
      headphoneGuard_.initialize(sampleRate_);
    }
    if (diPlaySourceURL_ && std::fabs(diPlaySampleRate_ - sampleRate_) > 0.5) {
      const bool wasActive = isDIPlaybackActive();
      NSString* reloadErr = nil;
      if (!loadDIPlaybackFromURL(diPlaySourceURL_, wasActive, &reloadErr)) {
        stopDIPlayback();
      }
    }
    const bool ok = startAudio(error);
    cpuPeakPercent_.store(0.0f, std::memory_order_relaxed);
    cpuOverrunsSincePoll_.store(0, std::memory_order_relaxed);
    displayedCpuPeak_ = 0.0f;
    totalCpuOverruns_ = 0;
    lastCpuUiTime_ = 0.0;
    updateCpuDisplay();
    return ok;
  }

  static bool fail(NSString** error, NSString* message) {
    if (error) *error = message;
    return false;
  }

  LV2_URID map(const char* uri) {
    std::lock_guard<std::mutex> lock(uriMutex_);
    const auto found = urids_.find(uri);
    if (found != urids_.end()) return found->second;
    const LV2_URID id = static_cast<LV2_URID>(uris_.size() + 1);
    uris_.emplace_back(uri);
    urids_.emplace(uris_.back(), id);
    return id;
  }

  static LV2_URID mapURI(LV2_URID_Map_Handle handle, const char* uri) {
    return static_cast<StandaloneHost*>(handle)->map(uri);
  }

  static int logVPrintf(LV2_Log_Handle, LV2_URID, const char* format, va_list args) {
    return std::vfprintf(stderr, format, args);
  }

  static int logPrintf(LV2_Log_Handle handle, LV2_URID type, const char* format, ...) {
    va_list args;
    va_start(args, format);
    const int result = logVPrintf(handle, type, format, args);
    va_end(args);
    return result;
  }

  static void uiWrite(LV2UI_Controller controller, uint32_t port, uint32_t size,
                      uint32_t format, const void* buffer) {
    auto* host = static_cast<StandaloneHost*>(controller);
    if (format == 0 && port >= 4 && port <= 30 && size == sizeof(float)) {
      host->controls_[port - 4] = *static_cast<const float*>(buffer);
      return;
    }
    if (format == 0 && port >= 32 && port <= 33 && size == sizeof(float)) {
      host->stereoControls_[port - 32] = *static_cast<const float*>(buffer);
      return;
    }
    if (format == 0 && port >= 34 && port <= 41 && size == sizeof(float)) {
      host->advancedControls_[port - 34] = *static_cast<const float*>(buffer);
      return;
    }
    if (format == 0 && port >= 42 && port <= 46 && size == sizeof(float)) {
      host->speakerControls_[port - 42] = *static_cast<const float*>(buffer);
      return;
    }
    if (format == 0 && port >= 47 && port <= 59 && size == sizeof(float)) {
      host->fxControls_[port - 47] = *static_cast<const float*>(buffer);
      return;
    }
    if (format == 0 && port >= NAMRig::kTransformerControlFirstPort &&
        port < NAMRig::kTransformerControlFirstPort + NAMRig::kTransformerControlCount &&
        size == sizeof(float)) {
      host->transformerControls_[port - NAMRig::kTransformerControlFirstPort] =
          *static_cast<const float*>(buffer);
      return;
    }
    if (format == 0 && port >= NAMRig::kRackControlFirstPort &&
        port < NAMRig::kRackControlFirstPort + NAMRig::kRackCount && size == sizeof(float)) {
      host->rackControls_[port - NAMRig::kRackControlFirstPort] =
          *static_cast<const float*>(buffer);
      return;
    }
    if (format == 0 && port >= NAMRig::kPowerTubeTypePort &&
        port <= NAMRig::kPowerTubeCharacterPort && size == sizeof(float)) {
      host->tubeControls_[port - NAMRig::kPowerTubeTypePort] =
          *static_cast<const float*>(buffer);
      return;
    }
    if (format == 0 && port == NAMRig::kMidPushPort && size == sizeof(float)) {
      host->midPushControl_ = *static_cast<const float*>(buffer);
      return;
    }
    if (format == 0 && port >= NAMRig::kOverdriveDrivePort &&
        port <= NAMRig::kOverdriveLevelPort && size == sizeof(float)) {
      host->overdriveControls_[port - NAMRig::kOverdriveDrivePort] =
          *static_cast<const float*>(buffer);
      return;
    }
    if (format == 0 && port >= NAMRig::kCompressorAttackPort &&
        port <= NAMRig::kCompressorEnabledPort && size == sizeof(float)) {
      host->compressorControls_[port - NAMRig::kCompressorAttackPort] =
          *static_cast<const float*>(buffer);
      return;
    }
    if (format == 0 && port == NAMRig::kOverdriveEnabledPort && size == sizeof(float)) {
      host->overdriveEnabled_ = *static_cast<const float*>(buffer);
      return;
    }
    if (format == 0 && port >= NAMRig::kPostCompressorFirstPort &&
        port <= NAMRig::kPostCompressorEnabledPort && size == sizeof(float)) {
      host->postCompressorControls_[port - NAMRig::kPostCompressorFirstPort] =
          *static_cast<const float*>(buffer);
      return;
    }
    if (format == 0 && port == NAMRig::kOverdriveTightPort && size == sizeof(float)) {
      host->overdriveTight_ = *static_cast<const float*>(buffer);
      return;
    }
    if (format == 0 && port == NAMRig::kOverdriveVoicingPort && size == sizeof(float)) {
      host->overdriveVoicing_ = *static_cast<const float*>(buffer);
      return;
    }
    if (format == 0 && port >= NAMRig::kPedal2EnabledPort && port <= NAMRig::kPedalOrderPort && size == sizeof(float)) {
      host->pedalBoardControls_[port - NAMRig::kPedal2EnabledPort] = *static_cast<const float*>(buffer);
      return;
    }
    if (format == 0 && NAMRig::isPinEqPort(port) && size == sizeof(float)) {
      host->pinEqControls_[port - NAMRig::kPinEqFirstPort] = *static_cast<const float*>(buffer);
      return;
    }
    if (format == 0 && port >= NAMRig::kOutputCeilingPort && port <= NAMRig::kOutputBalancePort && size == sizeof(float)) {
      host->masterOutputControls_[port - NAMRig::kOutputCeilingPort] = *static_cast<const float*>(buffer);
      return;
    }
    if (format == 0 && port >= NAMRig::kToneEqModePort &&
        port < NAMRig::kToneEqModePort + NAMRig::kToneEqControlCount && size == sizeof(float)) {
      host->toneEqControls_[port - NAMRig::kToneEqModePort] = *static_cast<const float*>(buffer);
      return;
    }
    if (format == 0 && port == NAMRig::kDropPitchPort && size == sizeof(float)) {
      host->dropPitchControl_ = static_cast<float>(NAMRig::clampDropPitch(*static_cast<const float*>(buffer)));
      return;
    }
    if (format == 0 && port == NAMRig::kModelBandLimitPort && size == sizeof(float)) {
      host->modelBandLimitControl_ = *static_cast<const float*>(buffer) >= 0.5f ? 1.0f : 0.0f;
      return;
    }
    if (format == 0 && port >= NAMRig::kDropPitchAttackPort &&
        port <= NAMRig::kDropPitchSustainPort && size == sizeof(float)) {
      host->dropPitchShapingControls_[port - NAMRig::kDropPitchAttackPort] =
          std::clamp(*static_cast<const float*>(buffer), 0.0f, 100.0f);
      return;
    }
    if (format == 0 && port >= NAMRig::kModelBandLimitCutoffPort &&
        port <= NAMRig::kModelBandLimitRipplePort && size == sizeof(float)) {
      const float v = *static_cast<const float*>(buffer);
      if (port == NAMRig::kModelBandLimitCutoffPort) {
        host->modelBandLimitParamsControls_[0] = NAMRig::ModelBandLimit::clampCutoffHz(v);
      } else if (port == NAMRig::kModelBandLimitSlopePort) {
        host->modelBandLimitParamsControls_[1] =
            static_cast<float>(NAMRig::ModelBandLimit::clampSlope(v));
      } else {
        host->modelBandLimitParamsControls_[2] = NAMRig::ModelBandLimit::clampRippleDb(v);
      }
      return;
    }
    if (format == 0 && port == NAMRig::kSpatialCenterBlendPort && size == sizeof(float)) {
      host->spatialCenterBlendControl_ = *static_cast<const float*>(buffer) >= 0.5f ? 1.0f : 0.0f;
      return;
    }
    if (format == 0 && port == NAMRig::kSpeakerProfileBPort && size == sizeof(float)) {
      const float raw = *static_cast<const float*>(buffer);
      host->speakerBProfileControl_ = std::isfinite(raw)
          ? static_cast<float>(NAMRig::SpeakerDynamics::clampProfileB(static_cast<int>(
                std::clamp(raw, 0.0f, static_cast<float>(NAMRig::SpeakerDynamics::kProfileBCount - 1)) + 0.5f)))
          : NAMRig::kSpeakerProfileBDefault;
      return;
    }
    if (format == 0 && port >= NAMRig::kCabLowCutSlopePort &&
        port <= NAMRig::kCabHighCutSlopePort && size == sizeof(float)) {
      host->cabCutSlopeControls_[port - NAMRig::kCabLowCutSlopePort] =
          static_cast<float>(NAMRig::clampCabCutSlope(*static_cast<const float*>(buffer)));
      return;
    }
    if (format == 0 && port == NAMRig::kCabIrAutoTrimPort && size == sizeof(float)) {
      host->cabIrAutoTrimControl_ = *static_cast<const float*>(buffer) >= 0.5f ? 1.0f : 0.0f;
      return;
    }
    if (port == 0 && format == host->eventTransfer_)
      host->uiToAudio_.push(size, format, buffer);
  }

  static int resizeUI(LV2UI_Feature_Handle handle, int width, int height) {
    auto* host = static_cast<StandaloneHost*>(handle);
    if (!host->window_) return 1;
    if ((host->window_.styleMask & NSWindowStyleMaskFullScreen) != 0) {
      [host->window_.contentView setNeedsLayout:YES];
      [host->window_.contentView setNeedsDisplay:YES];
      return 0;
    }
    if (host->parentView_) {
      host->parentView_.frame = NSMakeRect(0, 0, width, height);
    }
    NSRect content = NSMakeRect(0, 0, width, height + kToolbarStripHeight);
    NSRect frame = [host->window_ frameRectForContentRect:content];
    NSRect old = host->window_.frame;
    frame.origin.x = old.origin.x;
    frame.origin.y = NSMaxY(old) - frame.size.height;
    [host->window_ setFrame:frame display:YES animate:NO];
    [host->window_.contentView setNeedsLayout:YES];
    [host->window_.contentView setNeedsDisplay:YES];
    return 0;
  }

  // Only the sequence header needs clearing: readers stop at atom.size, the
  // forge overwrites whatever it appends, and buildControlSequence() zeroes
  // its own event padding. Pass fullClear only at setup, never per block
  // (clearing both 16 KB buffers every callback was pure audio-thread churn).
  void resetSequence(std::array<uint8_t, kAtomBufferSize>& buffer, uint32_t size,
                     bool fullClear = false) {
    if (fullClear) std::memset(buffer.data(), 0, buffer.size());
    else std::memset(buffer.data(), 0, sizeof(LV2_Atom_Sequence));
    auto* sequence = reinterpret_cast<LV2_Atom_Sequence*>(buffer.data());
    sequence->atom.type = atomSequence_;
    sequence->atom.size = size;
  }

  void buildControlSequence() noexcept {
    resetSequence(controlBuffer_, sizeof(LV2_Atom_Sequence_Body));
    auto* sequence = reinterpret_cast<LV2_Atom_Sequence*>(controlBuffer_.data());
    size_t used = sizeof(LV2_Atom_Sequence);
    FixedMessage message;
    while (uiToAudio_.pop(message)) {
      const size_t eventSize = sizeof(int64_t) + message.size;
      const size_t padded = lv2_atom_pad_size(static_cast<uint32_t>(eventSize));
      if (used + padded > controlBuffer_.size()) break;
      auto* event = reinterpret_cast<LV2_Atom_Event*>(controlBuffer_.data() + used);
      event->time.frames = 0;
      std::memcpy(&event->body, message.bytes.data(), message.size);
      if (padded > eventSize)
        std::memset(reinterpret_cast<uint8_t*>(event) + eventSize, 0, padded - eventSize);
      used += padded;
      sequence->atom.size += static_cast<uint32_t>(padded);
    }
  }

  void collectNotifications() noexcept {
    auto* sequence = reinterpret_cast<LV2_Atom_Sequence*>(notifyBuffer_.data());
    LV2_ATOM_SEQUENCE_FOREACH(sequence, event) {
      const uint32_t size = lv2_atom_total_size(&event->body);
      audioToUI_.push(size, eventTransfer_, &event->body);
    }
  }

  void drainUIEvents() {
    if (!uiDescriptor_ || !uiHandle_) return;
    FixedMessage message;
    while (audioToUI_.pop(message))
      uiDescriptor_->port_event(uiHandle_, 1, message.size, message.format,
                                message.bytes.data());

    // Output controls are cheap to poll at UI rate (tuner and auto-cab state).
    for (uint32_t port : {11u, 17u, 18u, 29u})
      uiDescriptor_->port_event(uiHandle_, port, sizeof(float), 0, &controls_[port - 4]);

    uiDescriptor_->port_event(uiHandle_, NAMRig::kOutputReductionPort, sizeof(float), 0,
                                &masterOutputControls_[2]);
    if (isOutputRecording()) {
      drainOutputRecordingToDisk();
    }
    updateRecordingDisplay();
    updateCpuDisplay();
    updateAnimatedAmpIcons();
  }

  // Animation is purely cosmetic, so it only runs while someone can see it:
  // the header icon while the window is actually on screen (not minimized,
  // hidden, or fully covered), the Dock icon while the display is awake and
  // this login session is in front. When nothing is visible the audio thread
  // also stops computing the peak that drives them (ampIconsVisible_).
  void updateAnimatedAmpIcons() {
    const bool headerVisible = headerAmpView_ && window_ && !NSApp.isHidden &&
        (window_.occlusionState & NSWindowOcclusionStateVisible) != 0;
    const bool dockVisible = dockAmpView_ && !displayAsleep_;
    ampIconsVisible_.store(headerVisible || dockVisible, std::memory_order_relaxed);
    if (!headerVisible && !dockVisible) return;

    ampPhase_ += 0.085;
    const float sig = signalLevel_.load(std::memory_order_relaxed);
    if (headerVisible) {
      headerAmpView_.phase = ampPhase_;
      headerAmpView_.signalLevel = sig;
      [headerAmpView_ setNeedsDisplay:YES];
    }
    if (dockVisible && (++dockFrameTick_ % 3 == 0)) {
      dockAmpView_.phase = ampPhase_;
      dockAmpView_.signalLevel = sig;
      [dockAmpView_ setNeedsDisplay:YES];
      [[NSApp dockTile] display];
    }
  }

  void observeDisplaySleep() {
    NSNotificationCenter* center = [[NSWorkspace sharedWorkspace] notificationCenter];
    auto setAsleep = [this, center](NSNotificationName name, bool asleep) {
      id token = [center addObserverForName:name
                                     object:nil
                                      queue:[NSOperationQueue mainQueue]
                                 usingBlock:^(NSNotification*) { this->displayAsleep_ = asleep; }];
      if (token) displayObservers_.push_back(token);
    };
    setAsleep(NSWorkspaceScreensDidSleepNotification, true);
    setAsleep(NSWorkspaceScreensDidWakeNotification, false);
    setAsleep(NSWorkspaceSessionDidResignActiveNotification, true);
    setAsleep(NSWorkspaceSessionDidBecomeActiveNotification, false);
  }

  void stopObservingDisplaySleep() {
    NSNotificationCenter* center = [[NSWorkspace sharedWorkspace] notificationCenter];
    for (id token : displayObservers_) [center removeObserver:token];
    displayObservers_.clear();
  }

  void updateCpuDisplay() {
    const CFAbsoluteTime now = CFAbsoluteTimeGetCurrent();
    if (now - lastCpuUiTime_ < 0.5) return;
    lastCpuUiTime_ = now;
    const float pct = cpuLoadPercent_.load(std::memory_order_relaxed);
    const float clamped = std::max(0.0f, std::min(100.0f, pct));
    const float windowPeak = cpuPeakPercent_.exchange(clamped, std::memory_order_relaxed);
    const uint32_t windowOverruns = cpuOverrunsSincePoll_.exchange(0, std::memory_order_relaxed);
    displayedCpuPeak_ = std::max({clamped, windowPeak, displayedCpuPeak_ * 0.72f});
    if (windowOverruns > 0) totalCpuOverruns_ += windowOverruns;

    if (cpuLabel_) {
      cpuLabel_.stringValue = [NSString stringWithFormat:@"CPU %4.1f%%", clamped];
    }
    if (cpuBarFill_ && cpuBarSlot_) {
      const CGFloat slotW = cpuBarSlot_.bounds.size.width;
      const CGFloat fillW = std::max<CGFloat>(0.0, std::min<CGFloat>(slotW, slotW * (clamped / 100.0f)));
      cpuBarFill_.frame = NSMakeRect(0, 0, fillW, cpuBarSlot_.bounds.size.height);
      const bool danger = clamped > 80.0f || windowOverruns > 0 || displayedCpuPeak_ >= 95.0f;
      const bool warn = clamped > 50.0f || displayedCpuPeak_ >= 75.0f;
      NSColor* fillColor =
          danger ? [NSColor colorWithSRGBRed:0.95 green:0.22 blue:0.20 alpha:1.0]
        : warn   ? [NSColor colorWithSRGBRed:1.00 green:0.60 blue:0.20 alpha:1.0]
                 : [NSColor colorWithSRGBRed:0.20 green:0.82 blue:0.96 alpha:1.0];
      cpuBarFill_.layer.backgroundColor = fillColor.CGColor;
      const double budgetUs = sampleRate_ > 0.0 ? (static_cast<double>(bufferSize_) / sampleRate_) * 1.0e6 : 0.0;
      NSString* tip = [NSString stringWithFormat:
          @"Audio DSP Load — Avg: %.1f%% · Peak callback: %.1f%% (Budget: %.0f µs @ %u smp / %.1f kHz)%@",
          clamped, displayedCpuPeak_, budgetUs, bufferSize_, sampleRate_ / 1000.0,
          totalCpuOverruns_ > 0
              ? [NSString stringWithFormat:@" · Overruns (>100%%): %llu",
                                           static_cast<unsigned long long>(totalCpuOverruns_)]
              : @""];
      if (cpuLabel_) cpuLabel_.toolTip = tip;
      if (cpuBarSlot_.superview) cpuBarSlot_.superview.toolTip = tip;
    }
    if (window_) {
      NSString* inName = [NSString stringWithUTF8String:activeInputDeviceName_.c_str()] ?: @"Default Input";
      NSString* outName = [NSString stringWithUTF8String:activeOutputDeviceName_.c_str()] ?: @"Default Output";
      const int ch = inputChannel_.load(std::memory_order_relaxed);
      NSString* chSuffix = (activeInputChannelCount_ > 1)
          ? (ch < 0 ? @" (In 1+2)" : [NSString stringWithFormat:@" (In %d)", ch + 1])
          : @"";
      window_.subtitle = [NSString stringWithFormat:@"%@%@ → %@ · %.1f kHz · %u smp · CPU %.1f%% (Pk %.0f%%)",
                                                    inName, chSuffix, outName,
                                                    sampleRate_ / 1000.0, bufferSize_,
                                                    clamped, std::min(999.0f, displayedCpuPeak_)];
    }
  }

  void extractSelectedChannel(const AudioBufferList* captureList,
                              UInt32 frames,
                              float* dstMono) noexcept {
    if (!captureList || captureList->mNumberBuffers == 0) {
      std::fill_n(dstMono, frames, 0.0f);
      return;
    }
    const int sel = inputChannel_.load(std::memory_order_relaxed);
    if (sel < 0 && captureList->mNumberBuffers >= 2) {
      const float* ch0 = static_cast<const float*>(captureList->mBuffers[0].mData);
      const float* ch1 = static_cast<const float*>(captureList->mBuffers[1].mData);
      if (ch0 && ch1) {
        // Measure channel peaks to avoid halving mono instruments (e.g. guitar in In 1 or In 2
        // on a multi-channel interface with In 1+2 selected). If only one channel is active,
        // route it at unity gain (0 dB) rather than cutting it by -6 dB.
        float p0 = 0.0f, p1 = 0.0f;
        for (UInt32 i = 0; i < frames; ++i) {
          const float a = std::fabs(ch0[i]);
          const float b = std::fabs(ch1[i]);
          if (a > p0) p0 = a;
          if (b > p1) p1 = b;
        }
        constexpr float kActiveThreshold = 1.0e-4f; // ~ -80 dBFS
        if (p0 > kActiveThreshold && p1 <= std::max(kActiveThreshold, 0.05f * p0)) {
          std::copy_n(ch0, frames, dstMono);
          return;
        }
        if (p1 > kActiveThreshold && p0 <= std::max(kActiveThreshold, 0.05f * p1)) {
          std::copy_n(ch1, frames, dstMono);
          return;
        }
        // Both channels active (stereo instrument/pedals) or both quiet: sum at unity gain
        for (UInt32 i = 0; i < frames; ++i) {
          dstMono[i] = ch0[i] + ch1[i];
        }
        return;
      }
    }
    const UInt32 bufIdx = (sel >= 0 && static_cast<UInt32>(sel) < captureList->mNumberBuffers)
                              ? static_cast<UInt32>(sel)
                              : 0u;
    const float* src = static_cast<const float*>(captureList->mBuffers[bufIdx].mData);
    if (src) {
      std::copy_n(src, frames, dstMono);
    } else {
      std::fill_n(dstMono, frames, 0.0f);
    }
  }

  AudioBufferList* prepareCaptureBufferList(UInt32 frames) noexcept {
    auto* list = reinterpret_cast<AudioBufferList*>(captureListStorage_.data());
    const UInt32 nBufs = std::max<UInt32>(1u, std::min<UInt32>(captureChannels_, kMaxInputChannels));
    list->mNumberBuffers = nBufs;
    for (UInt32 ch = 0; ch < nBufs; ++ch) {
      list->mBuffers[ch].mNumberChannels = 1;
      list->mBuffers[ch].mDataByteSize = frames * sizeof(float);
      list->mBuffers[ch].mData = captureChannelData_[ch].data();
    }
    return list;
  }

  static OSStatus inputRender(void* context, AudioUnitRenderActionFlags* flags,
                              const AudioTimeStamp* timestamp, UInt32 busNumber,
                              UInt32 frames, AudioBufferList*) {
    return static_cast<StandaloneHost*>(context)->captureInputAudio(
        flags, timestamp, busNumber, frames);
  }

  OSStatus captureInputAudio(AudioUnitRenderActionFlags* flags,
                             const AudioTimeStamp* timestamp,
                             UInt32 busNumber,
                             UInt32 frames) noexcept {
    if (!inputUnit_ || frames == 0 || frames > kMaxFrames) return noErr;
    AudioBufferList* captureList = prepareCaptureBufferList(frames);
    const OSStatus status = AudioUnitRender(inputUnit_, flags, timestamp,
                                            busNumber, frames, captureList);
    if (status == noErr) {
      extractSelectedChannel(captureList, frames, captureMonoScratch_.data());
      inputRing_.push(captureMonoScratch_.data(), frames);
    } else {
      std::fill_n(captureMonoScratch_.data(), frames, 0.0f);
      inputRing_.push(captureMonoScratch_.data(), frames);
    }
    return noErr;
  }

  static OSStatus render(void* context, AudioUnitRenderActionFlags* flags,
                         const AudioTimeStamp* timestamp, UInt32, UInt32 frames,
                         AudioBufferList* ioData) {
    return static_cast<StandaloneHost*>(context)->renderAudio(flags, timestamp, frames, ioData);
  }

  OSStatus renderAudio(AudioUnitRenderActionFlags* flags, const AudioTimeStamp* timestamp,
                       UInt32 frames, AudioBufferList* ioData) noexcept {
    uint32_t expected = 0;
    if (frames > kMaxFrames || !ioData || ioData->mNumberBuffers == 0 ||
        !renderState_.compare_exchange_strong(expected, kRenderActive,
                                              std::memory_order_acquire)) {
      if (ioData)
        for (UInt32 i = 0; i < ioData->mNumberBuffers; ++i)
          if (ioData->mBuffers[i].mData)
            std::memset(ioData->mBuffers[i].mData, 0, ioData->mBuffers[i].mDataByteSize);
      return noErr;
    }
    struct RenderGuard {
      std::atomic<uint32_t>& state;
      ~RenderGuard() { state.fetch_and(~kRenderActive, std::memory_order_release); }
    } guard{renderState_};

    const auto t0 = std::chrono::steady_clock::now();

    if (useSplitInputUnit_) {
      if (inputUnit_) {
        inputRing_.pop(input_.data(), frames, std::max<uint32_t>(bufferSize_ * 4, frames * 4));
      } else {
        std::fill_n(input_.data(), frames, 0.0f);
      }
    } else {
      AudioBufferList* captureList = prepareCaptureBufferList(frames);
      const OSStatus status = AudioUnitRender(audioUnit_, flags, timestamp, 1, frames, captureList);
      if (status == noErr) {
        extractSelectedChannel(captureList, frames, input_.data());
      } else {
        std::fill_n(input_.data(), frames, 0.0f);
      }
    }

    if (diPlayActive_.load(std::memory_order_acquire) && !diPlaySamples_.empty()) {
      const size_t total = diPlaySamples_.size();
      size_t cursor = diPlayCursor_.load(std::memory_order_relaxed);
      if (cursor >= total) cursor %= total;
      for (UInt32 i = 0; i < frames; ++i) {
        input_[i] = diPlaySamples_[cursor];
        if (++cursor >= total) cursor = 0;
      }
      diPlayCursor_.store(cursor, std::memory_order_relaxed);
    }

    const bool rec = outputRecording_.load(std::memory_order_acquire);
    if (rec) {
      diRecordRing_.push(input_.data(), nullptr, frames);
    }

    worker_.applyResponses();
    buildControlSequence();
    resetSequence(notifyBuffer_, kAtomBufferSize - sizeof(LV2_Atom));
    // Measure the DSP deadline after AudioUnitRender input capture: CabinetWorker
    // already enforces its own 100 us post-cab safety window, while PolyphaseWorker
    // avoids prematurely rejecting helpers into 1-core serial fallback on 32-sample buffers.
    const uint64_t cabinetDeadline = mach_absolute_time() +
        static_cast<uint64_t>(frames * audioTicksPerFrame_);
    plugin_->process(frames, cabinetDeadline);
    if (NAMRig::EngineMode::hasUpgrade(NAMRig::EngineMode::kUpgradeCabMasterAndDither) &&
        masterOutputControls_[0] > -0.15f) {
      standaloneHeadroomGuard_.process(output_.data(), outputR_.data(), frames, -0.15f, 0.0f, true);
    } else {
      standaloneHeadroomGuard_.process(output_.data(), outputR_.data(), frames, 0.0f, 0.0f, false);
    }
    collectNotifications();
    rigRiffRecorderPushPair(input_.data(), output_.data(), outputR_.data(), frames, sampleRate_,
        static_cast<uint32_t>(std::max(0.0f, controls_[29 - 4])));
    if (rec) {
      const uint32_t pushed = outputRecordRing_.push(output_.data(), outputR_.data(), frames);
      if (pushed > 0) {
        outputRecordedFrames_.fetch_add(pushed, std::memory_order_relaxed);
      }
    }

    // Apply Headphone Monitoring Mode strictly after WAV & Riff Recorder taps so
    // recordings and presets stay speaker-flat while headphones hear in-room monitors.
    const bool hpWasActive = headphoneMonitor_.isActiveOrFading();
    headphoneMonitor_.process(output_.data(), outputR_.data(), frames);
    if (hpWasActive || headphoneMonitor_.isActiveOrFading()) {
      headphoneGuard_.process(output_.data(), outputR_.data(), frames, -0.15f, 0.0f, true);
    } else {
      headphoneGuard_.process(output_.data(), outputR_.data(), frames, 0.0f, 0.0f, false);
    }

    // The block peak only drives the animated amp icons; skip the scan while
    // neither icon is on screen (the main thread publishes that flag).
    if (ampIconsVisible_.load(std::memory_order_relaxed)) {
      float blockPeak = 0.0f;
      for (UInt32 i = 0; i < frames; ++i) {
        const float a = std::fabs(output_[i]);
        const float b = std::fabs(outputR_[i]);
        if (a > blockPeak) blockPeak = a;
        if (b > blockPeak) blockPeak = b;
      }
      const float prevSig = signalLevel_.load(std::memory_order_relaxed);
      const float normPeak = std::min(1.0f, blockPeak * 1.8f);
      const float nextSig = normPeak > prevSig ? (0.4f * prevSig + 0.6f * normPeak)
                                               : (0.92f * prevSig + 0.08f * normPeak);
      signalLevel_.store(nextSig, std::memory_order_relaxed);
    }

    const int outCh = outputChannel_.load(std::memory_order_relaxed);
    auto writeChannelSample = [&](UInt32 chIdx, UInt32 frameIdx, float* chPtr, UInt32 stride) {
      float sample = 0.0f;
      if (outCh == -1) {
        if (chIdx == 0) sample = output_[frameIdx];
        else if (chIdx == 1) sample = outputR_[frameIdx];
      } else if (outCh == -2) {
        if (chIdx == 0 || chIdx == 1) sample = 0.5f * (output_[frameIdx] + outputR_[frameIdx]);
      } else if (outCh <= -100) {
        const UInt32 pairIdx = static_cast<UInt32>(-(outCh + 100));
        const UInt32 leftCh = pairIdx * 2u;
        const UInt32 rightCh = leftCh + 1u;
        if (chIdx == leftCh) sample = output_[frameIdx];
        else if (chIdx == rightCh) sample = outputR_[frameIdx];
      } else if (outCh >= 0 && chIdx == static_cast<UInt32>(outCh)) {
        sample = 0.5f * (output_[frameIdx] + outputR_[frameIdx]);
      }
      chPtr[frameIdx * stride] = sample;
    };

    if (ioData->mNumberBuffers >= 2 &&
        ioData->mBuffers[0].mNumberChannels == 1) {
      const UInt32 numBufs = ioData->mNumberBuffers;
      for (UInt32 b = 0; b < numBufs; ++b) {
        float* buf = static_cast<float*>(ioData->mBuffers[b].mData);
        if (!buf) continue;
        if (outCh == -1) {
          if (b == 0) std::copy_n(output_.data(), frames, buf);
          else if (b == 1) std::copy_n(outputR_.data(), frames, buf);
          else std::fill_n(buf, frames, 0.0f);
        } else if (outCh == -2) {
          if (b == 0 || b == 1) {
            for (UInt32 f = 0; f < frames; ++f) buf[f] = 0.5f * (output_[f] + outputR_[f]);
          } else {
            std::fill_n(buf, frames, 0.0f);
          }
        } else {
          for (UInt32 f = 0; f < frames; ++f) writeChannelSample(b, f, buf, 1);
        }
      }
    } else if (ioData->mNumberBuffers > 0) {
      float* destination = static_cast<float*>(ioData->mBuffers[0].mData);
      const UInt32 channels = ioData->mBuffers[0].mNumberChannels;
      if (destination && channels >= 2) {
        for (UInt32 frame = 0; frame < frames; ++frame) {
          for (UInt32 ch = 0; ch < channels; ++ch) {
            writeChannelSample(ch, frame, destination + ch, channels);
          }
        }
      } else if (destination) {
        for (UInt32 frame = 0; frame < frames; ++frame)
          destination[frame] = 0.5f * (output_[frame] + outputR_[frame]);
      }
    }

    const auto t1 = std::chrono::steady_clock::now();
    if (sampleRate_ > 0.0 && frames > 0) {
      const double elapsedSec = std::chrono::duration<double>(t1 - t0).count();
      const double budgetSec = static_cast<double>(frames) / sampleRate_;
      if (budgetSec > 0.0) {
        const float rawPct = std::max(0.0f, static_cast<float>((elapsedSec / budgetSec) * 100.0));
        float prevPeak = cpuPeakPercent_.load(std::memory_order_relaxed);
        while (rawPct > prevPeak &&
               !cpuPeakPercent_.compare_exchange_weak(prevPeak, rawPct, std::memory_order_relaxed)) {}
        if (rawPct >= 100.0f) {
          cpuOverrunsSincePoll_.fetch_add(1, std::memory_order_relaxed);
        }
        const float pct = std::min(100.0f, rawPct);
        const float prev = cpuLoadPercent_.load(std::memory_order_relaxed);
        const float smoothed = prev <= 0.001f ? pct : (0.95f * prev + 0.05f * pct);
        cpuLoadPercent_.store(smoothed, std::memory_order_relaxed);
      }
    }
    return noErr;
  }

  static double defaultOutputSampleRate() {
    AudioDeviceID device = defaultAudioDeviceID(false);
    return queryDeviceNominalSampleRate(device);
  }

  bool configureSingleDuplexHAL(AudioDeviceID device, uint32_t inChannels, double streamRate) {
    stopAudioUnits();
    useSplitInputUnit_ = false;
    captureChannels_ = std::max<uint32_t>(1u, std::min<uint32_t>(inChannels, kMaxInputChannels));
    outputChannels_ = std::max<uint32_t>(2u, std::min<uint32_t>(activeOutputChannelCount_, kMaxInputChannels));

    AudioComponentDescription description{};
    description.componentType = kAudioUnitType_Output;
    description.componentSubType = kAudioUnitSubType_HALOutput;
    description.componentManufacturer = kAudioUnitManufacturer_Apple;
    AudioComponent component = AudioComponentFindNext(nullptr, &description);
    if (!component || AudioComponentInstanceNew(component, &audioUnit_) != noErr)
      return false;

    UInt32 enableIn = 1;
    UInt32 enableOut = 1;
    if (AudioUnitSetProperty(audioUnit_, kAudioOutputUnitProperty_EnableIO,
                             kAudioUnitScope_Input, 1, &enableIn, sizeof(enableIn)) != noErr ||
        AudioUnitSetProperty(audioUnit_, kAudioOutputUnitProperty_EnableIO,
                             kAudioUnitScope_Output, 0, &enableOut, sizeof(enableOut)) != noErr) {
      stopAudioUnits();
      return false;
    }

    if (device != kAudioObjectUnknown) {
      if (AudioUnitSetProperty(audioUnit_, kAudioOutputUnitProperty_CurrentDevice,
                               kAudioUnitScope_Global, 0, &device, sizeof(device)) != noErr) {
        stopAudioUnits();
        return false;
      }
    }

    AudioStreamBasicDescription inputFormat{};
    inputFormat.mSampleRate = streamRate;
    inputFormat.mFormatID = kAudioFormatLinearPCM;
    inputFormat.mFormatFlags = static_cast<AudioFormatFlags>(kAudioFormatFlagsNativeFloatPacked) |
                               static_cast<AudioFormatFlags>(kAudioFormatFlagIsNonInterleaved);
    inputFormat.mFramesPerPacket = 1;
    inputFormat.mChannelsPerFrame = captureChannels_;
    inputFormat.mBitsPerChannel = 32;
    inputFormat.mBytesPerFrame = sizeof(float);
    inputFormat.mBytesPerPacket = sizeof(float);

    AudioStreamBasicDescription outputFormat = inputFormat;
    outputFormat.mChannelsPerFrame = outputChannels_;

    if (AudioUnitSetProperty(audioUnit_, kAudioUnitProperty_StreamFormat,
                             kAudioUnitScope_Output, 1, &inputFormat,
                             sizeof(inputFormat)) != noErr) {
      stopAudioUnits();
      return false;
    }
    if (AudioUnitSetProperty(audioUnit_, kAudioUnitProperty_StreamFormat,
                             kAudioUnitScope_Input, 0, &outputFormat,
                             sizeof(outputFormat)) != noErr) {
      outputFormat.mChannelsPerFrame = 2;
      outputChannels_ = 2;
      if (AudioUnitSetProperty(audioUnit_, kAudioUnitProperty_StreamFormat,
                               kAudioUnitScope_Input, 0, &outputFormat,
                               sizeof(outputFormat)) != noErr) {
        stopAudioUnits();
        return false;
      }
    }

    UInt32 maxFrames = kMaxFrames;
    AudioUnitSetProperty(audioUnit_, kAudioUnitProperty_MaximumFramesPerSlice,
                         kAudioUnitScope_Global, 0, &maxFrames, sizeof(maxFrames));
    AURenderCallbackStruct callback{render, this};
    if (AudioUnitSetProperty(audioUnit_, kAudioUnitProperty_SetRenderCallback,
                             kAudioUnitScope_Input, 0, &callback, sizeof(callback)) != noErr ||
        AudioUnitInitialize(audioUnit_) != noErr ||
        !startOutputAudio(streamRate)) {
      stopAudioUnits();
      return false;
    }
    return true;
  }

  bool configureSplitHAL(AudioDeviceID inDevice,
                         uint32_t inChannels,
                         AudioDeviceID outDevice,
                         double streamRate) {
    stopAudioUnits();
    useSplitInputUnit_ = true;
    inputRing_.clear();
    captureChannels_ = std::max<uint32_t>(1u, std::min<uint32_t>(inChannels, kMaxInputChannels));
    outputChannels_ = std::max<uint32_t>(2u, std::min<uint32_t>(activeOutputChannelCount_, kMaxInputChannels));

    AudioComponentDescription description{};
    description.componentType = kAudioUnitType_Output;
    description.componentSubType = kAudioUnitSubType_HALOutput;
    description.componentManufacturer = kAudioUnitManufacturer_Apple;
    AudioComponent component = AudioComponentFindNext(nullptr, &description);
    if (!component) return false;

    // 1. Configure dedicated Input HAL unit if an input device with input channels is available.
    if (inDevice != kAudioObjectUnknown && inChannels > 0) {
      if (AudioComponentInstanceNew(component, &inputUnit_) == noErr) {
        UInt32 enableIn = 1;
        UInt32 disableOut = 0;
        bool inputOk =
            AudioUnitSetProperty(inputUnit_, kAudioOutputUnitProperty_EnableIO,
                                 kAudioUnitScope_Input, 1, &enableIn, sizeof(enableIn)) == noErr &&
            AudioUnitSetProperty(inputUnit_, kAudioOutputUnitProperty_EnableIO,
                                 kAudioUnitScope_Output, 0, &disableOut, sizeof(disableOut)) == noErr &&
            AudioUnitSetProperty(inputUnit_, kAudioOutputUnitProperty_CurrentDevice,
                                 kAudioUnitScope_Global, 0, &inDevice, sizeof(inDevice)) == noErr;

        if (inputOk) {
          AudioStreamBasicDescription inputFormat{};
          inputFormat.mSampleRate = streamRate;
          inputFormat.mFormatID = kAudioFormatLinearPCM;
          inputFormat.mFormatFlags = static_cast<AudioFormatFlags>(kAudioFormatFlagsNativeFloatPacked) |
                               static_cast<AudioFormatFlags>(kAudioFormatFlagIsNonInterleaved);
          inputFormat.mFramesPerPacket = 1;
          inputFormat.mChannelsPerFrame = captureChannels_;
          inputFormat.mBitsPerChannel = 32;
          inputFormat.mBytesPerFrame = sizeof(float);
          inputFormat.mBytesPerPacket = sizeof(float);

          UInt32 maxFrames = kMaxFrames;
          AudioUnitSetProperty(inputUnit_, kAudioUnitProperty_MaximumFramesPerSlice,
                               kAudioUnitScope_Global, 0, &maxFrames, sizeof(maxFrames));
          AURenderCallbackStruct inCallback{inputRender, this};
          inputOk =
              AudioUnitSetProperty(inputUnit_, kAudioUnitProperty_StreamFormat,
                                   kAudioUnitScope_Output, 1, &inputFormat,
                                   sizeof(inputFormat)) == noErr &&
              AudioUnitSetProperty(inputUnit_, kAudioOutputUnitProperty_SetInputCallback,
                                   kAudioUnitScope_Global, 0, &inCallback,
                                   sizeof(inCallback)) == noErr &&
              AudioUnitInitialize(inputUnit_) == noErr &&
              AudioOutputUnitStart(inputUnit_) == noErr;
        }
        if (!inputOk) {
          AudioUnitUninitialize(inputUnit_);
          AudioComponentInstanceDispose(inputUnit_);
          inputUnit_ = nullptr;
        }
      }
    }

    // 2. Configure dedicated Output HAL unit.
    if (outDevice == kAudioObjectUnknown ||
        AudioComponentInstanceNew(component, &audioUnit_) != noErr) {
      stopAudioUnits();
      return false;
    }

    UInt32 enableOut = 1;
    UInt32 disableIn = 0;
    if (AudioUnitSetProperty(audioUnit_, kAudioOutputUnitProperty_EnableIO,
                             kAudioUnitScope_Output, 0, &enableOut, sizeof(enableOut)) != noErr ||
        AudioUnitSetProperty(audioUnit_, kAudioOutputUnitProperty_EnableIO,
                             kAudioUnitScope_Input, 1, &disableIn, sizeof(disableIn)) != noErr ||
        AudioUnitSetProperty(audioUnit_, kAudioOutputUnitProperty_CurrentDevice,
                             kAudioUnitScope_Global, 0, &outDevice, sizeof(outDevice)) != noErr) {
      stopAudioUnits();
      return false;
    }

    AudioStreamBasicDescription outputFormat{};
    outputFormat.mSampleRate = streamRate;
    outputFormat.mFormatID = kAudioFormatLinearPCM;
    outputFormat.mFormatFlags = static_cast<AudioFormatFlags>(kAudioFormatFlagsNativeFloatPacked) |
                               static_cast<AudioFormatFlags>(kAudioFormatFlagIsNonInterleaved);
    outputFormat.mFramesPerPacket = 1;
    outputFormat.mChannelsPerFrame = outputChannels_;
    outputFormat.mBitsPerChannel = 32;
    outputFormat.mBytesPerFrame = sizeof(float);
    outputFormat.mBytesPerPacket = sizeof(float);

    UInt32 maxFrames = kMaxFrames;
    AudioUnitSetProperty(audioUnit_, kAudioUnitProperty_MaximumFramesPerSlice,
                         kAudioUnitScope_Global, 0, &maxFrames, sizeof(maxFrames));
    AURenderCallbackStruct outCallback{render, this};
    if (AudioUnitSetProperty(audioUnit_, kAudioUnitProperty_StreamFormat,
                             kAudioUnitScope_Input, 0, &outputFormat,
                             sizeof(outputFormat)) != noErr) {
      outputFormat.mChannelsPerFrame = 2;
      outputChannels_ = 2;
      if (AudioUnitSetProperty(audioUnit_, kAudioUnitProperty_StreamFormat,
                               kAudioUnitScope_Input, 0, &outputFormat,
                               sizeof(outputFormat)) != noErr) {
        stopAudioUnits();
        return false;
      }
    }
    if (AudioUnitSetProperty(audioUnit_, kAudioUnitProperty_SetRenderCallback,
                             kAudioUnitScope_Input, 0, &outCallback,
                             sizeof(outCallback)) != noErr ||
        AudioUnitInitialize(audioUnit_) != noErr ||
        !startOutputAudio(streamRate)) {
      stopAudioUnits();
      return false;
    }
    return true;
  }

  bool configureVoiceProcessingFallback(double streamRate) {
    stopAudioUnits();
    useSplitInputUnit_ = false;
    captureChannels_ = 1;

    AudioComponentDescription description{};
    description.componentType = kAudioUnitType_Output;
    description.componentSubType = kAudioUnitSubType_VoiceProcessingIO;
    description.componentManufacturer = kAudioUnitManufacturer_Apple;
    AudioComponent component = AudioComponentFindNext(nullptr, &description);
    if (!component || AudioComponentInstanceNew(component, &audioUnit_) != noErr)
      return false;

    UInt32 enabled = 1;
    if (AudioUnitSetProperty(audioUnit_, kAudioOutputUnitProperty_EnableIO,
                             kAudioUnitScope_Input, 1, &enabled, sizeof(enabled)) != noErr) {
      stopAudioUnits();
      return false;
    }

    UInt32 bypass = 1;
    AudioUnitSetProperty(audioUnit_, kAUVoiceIOProperty_BypassVoiceProcessing,
                         kAudioUnitScope_Global, 0, &bypass, sizeof(bypass));
    UInt32 agc = 0;
    AudioUnitSetProperty(audioUnit_, kAUVoiceIOProperty_VoiceProcessingEnableAGC,
                         kAudioUnitScope_Global, 0, &agc, sizeof(agc));

    AudioStreamBasicDescription inputFormat{};
    inputFormat.mSampleRate = streamRate;
    inputFormat.mFormatID = kAudioFormatLinearPCM;
    inputFormat.mFormatFlags = static_cast<AudioFormatFlags>(kAudioFormatFlagsNativeFloatPacked) |
                               static_cast<AudioFormatFlags>(kAudioFormatFlagIsNonInterleaved);
    inputFormat.mFramesPerPacket = 1;
    inputFormat.mChannelsPerFrame = 1;
    inputFormat.mBitsPerChannel = 32;
    inputFormat.mBytesPerFrame = sizeof(float);
    inputFormat.mBytesPerPacket = sizeof(float);
    AudioStreamBasicDescription outputFormat = inputFormat;
    outputFormat.mChannelsPerFrame = 2;

    if (AudioUnitSetProperty(audioUnit_, kAudioUnitProperty_StreamFormat,
                             kAudioUnitScope_Output, 1, &inputFormat,
                             sizeof(inputFormat)) != noErr ||
        AudioUnitSetProperty(audioUnit_, kAudioUnitProperty_StreamFormat,
                             kAudioUnitScope_Input, 0, &outputFormat,
                             sizeof(outputFormat)) != noErr) {
      stopAudioUnits();
      return false;
    }

    UInt32 maxFrames = kMaxFrames;
    AudioUnitSetProperty(audioUnit_, kAudioUnitProperty_MaximumFramesPerSlice,
                         kAudioUnitScope_Global, 0, &maxFrames, sizeof(maxFrames));
    AURenderCallbackStruct callback{render, this};
    if (AudioUnitSetProperty(audioUnit_, kAudioUnitProperty_SetRenderCallback,
                             kAudioUnitScope_Input, 0, &callback, sizeof(callback)) != noErr ||
        AudioUnitInitialize(audioUnit_) != noErr || !startOutputAudio(streamRate)) {
      stopAudioUnits();
      return false;
    }
    return true;
  }

  bool startOutputAudio(double streamRate) {
    mach_timebase_info_data_t timebase{};
    mach_timebase_info(&timebase);
    audioTicksPerFrame_ = timebase.numer > 0
        ? 1.0e9 * timebase.denom / (timebase.numer * streamRate) : 0.0;
    // Build selections apply to Finder/Dock launches; environment overrides
    // are temporary so either path can still be compared without rebuilding.
    const char* parallel = std::getenv("NAM_WORKSTATION_PARALLEL_CABS");
    const char* parallelModels = std::getenv("NAM_WORKSTATION_PARALLEL_MODELS");
    const bool useParallelCabs = parallel ? std::strcmp(parallel, "1") == 0
                                         : NAM_WORKSTATION_PARALLEL_CABS_DEFAULT != 0;
    const bool useParallelModels = parallelModels ? std::strcmp(parallelModels, "0") != 0
                                                : NAM_WORKSTATION_PARALLEL_MODELS_DEFAULT != 0;
    if (useParallelCabs || useParallelModels) {
      void* rawGroup = nullptr;
      UInt32 size = sizeof(rawGroup);
      if (AudioUnitGetProperty(audioUnit_, kAudioOutputUnitProperty_OSWorkgroup,
                               kAudioUnitScope_Global, 0, &rawGroup, &size) == noErr && rawGroup) {
        // AudioUnitGetProperty returns +1; ARC releases our reference after
        // the helper has retained it for its entire join/leave lifetime.
        os_workgroup_t group = (__bridge_transfer os_workgroup_t)rawGroup;
        const size_t maxThreads = os_workgroup_max_parallel_threads(group, nullptr);
        // Leave 1 P-core of headroom when the workgroup spans > 4 threads so
        // coreaudiod's RT IO thread does not contend with the last helper core.
        size_t helpers = maxThreads > 4 ? maxThreads - 2
                                        : (maxThreads > 1 ? maxThreads - 1 : 0);
        if (helpers && useParallelCabs &&
            cabinetWorker_.start((__bridge void*)group, bufferSize_ / streamRate)) {
          plugin_->setCabinetWorker(&cabinetWorker_);
          --helpers;
        }
        if (helpers && useParallelModels &&
            polyphaseWorker_.start((__bridge void*)group, bufferSize_ / streamRate, helpers)) {
          plugin_->setPolyphaseWorker(&polyphaseWorker_);
          std::fprintf(stderr, "Multicore models: %zu helper threads enabled\n",
                       polyphaseWorker_.helperCount());
        } else if (useParallelModels) {
          std::fprintf(stderr, "Multicore models unavailable; using serial processing\n");
        }
      } else if (useParallelModels) {
        std::fprintf(stderr, "No audio workgroup; using serial model processing\n");
      }
    }
    renderState_.store(0, std::memory_order_release);
    return AudioOutputUnitStart(audioUnit_) == noErr;
  }

  bool startAudio(NSString** error) {
    const auto devices = enumerateAudioDevices();
    AudioDeviceID inDev = defaultAudioDeviceID(true);
    AudioDeviceID outDev = defaultAudioDeviceID(false);

    if (!inputDeviceUID_.empty()) {
      for (const auto& d : devices) {
        if (d.uid == inputDeviceUID_ && d.inputChannels > 0) {
          inDev = d.deviceID;
          break;
        }
      }
    }
    if (!outputDeviceUID_.empty()) {
      for (const auto& d : devices) {
        if (d.uid == outputDeviceUID_ && d.outputChannels > 0) {
          outDev = d.deviceID;
          break;
        }
      }
    }

    // When Input is left at System Default ("") and Output is a duplex audio
    // interface (e.g. Scarlett Solo) while macOS's default input is the built-in
    // microphone, prefer the duplex output interface so input and output share
    // a single hardware clock (avoiding split-HAL clock-drift clicks/pops).
    if (inputDeviceUID_.empty() && inDev != outDev && outDev != kAudioObjectUnknown) {
      const CoreAudioDeviceInfo* inInfo = nullptr;
      const CoreAudioDeviceInfo* outInfo = nullptr;
      for (const auto& d : devices) {
        if (d.deviceID == inDev) inInfo = &d;
        if (d.deviceID == outDev) outInfo = &d;
      }
      const bool inIsBuiltInMic = !inInfo || inInfo->inputChannels == 0 ||
          inInfo->uid.find("BuiltInMicrophone") != std::string::npos;
      if (outInfo && outInfo->inputChannels > 0 && inIsBuiltInMic) {
        inDev = outDev;
      }
    }

    activeInputDeviceName_ = "Default Input";
    activeOutputDeviceName_ = "Default Output";
    activeInputChannelCount_ = 1;
    activeInputChannelNames_ = {"Input 1"};
    activeOutputChannelCount_ = 2;
    activeOutputChannelNames_ = {"Output 1", "Output 2"};

    for (const auto& d : devices) {
      if (d.deviceID == inDev && d.inputChannels > 0) {
        activeInputDeviceName_ = d.name;
        activeInputChannelCount_ = d.inputChannels;
        activeInputChannelNames_ = d.inputChannelNames;
      }
      if (d.deviceID == outDev && d.outputChannels > 0) {
        activeOutputDeviceName_ = d.name;
        activeOutputChannelCount_ = d.outputChannels;
        activeOutputChannelNames_ = d.outputChannelNames;
      }
    }

    const int curCh = inputChannel_.load(std::memory_order_relaxed);
    if (curCh >= static_cast<int>(activeInputChannelCount_)) {
      inputChannel_.store(0, std::memory_order_relaxed);
    } else if (curCh < 0 && activeInputChannelCount_ < 2) {
      inputChannel_.store(0, std::memory_order_relaxed);
    }

    const int curOutCh = outputChannel_.load(std::memory_order_relaxed);
    if (curOutCh >= static_cast<int>(activeOutputChannelCount_)) {
      outputChannel_.store(-1, std::memory_order_relaxed);
    } else if (curOutCh <= -100) {
      const int pairIdx = -(curOutCh + 100);
      if (pairIdx * 2 + 1 >= static_cast<int>(activeOutputChannelCount_)) {
        outputChannel_.store(-1, std::memory_order_relaxed);
      }
    }

    applyDeviceSampleRateAndBufferSize(inDev, kAudioObjectPropertyScopeInput, sampleRate_, bufferSize_);
    applyDeviceSampleRateAndBufferSize(outDev, kAudioObjectPropertyScopeOutput, sampleRate_, bufferSize_);

    const uint32_t actualBuf = queryDeviceBufferFrameSize(outDev, kAudioObjectPropertyScopeOutput);
    if (actualBuf >= 16 && actualBuf <= kMaxFrames) {
      bufferSize_ = actualBuf;
    }

    if (inDev != kAudioObjectUnknown && inDev == outDev && activeInputChannelCount_ > 0) {
      if (configureSingleDuplexHAL(outDev, activeInputChannelCount_, sampleRate_)) return true;
    }
    if (configureSplitHAL(inDev, activeInputChannelCount_, outDev, sampleRate_)) return true;
    if (configureVoiceProcessingFallback(sampleRate_)) return true;
    if (sampleRate_ > 48000.0 && configureVoiceProcessingFallback(48000.0)) return true;
    return fail(error, @"Core Audio could not start. Check microphone permission and the selected input/output devices.");
  }

  NSWindow* __weak window_ = nil;
  NAMRig::CabinetWorker cabinetWorker_;
  NAMRig::PolyphaseWorker polyphaseWorker_;
  MulticoreMode multicoreMode_ = MulticoreMode::Wide;
  NSButton* __weak mcPillBtn_ = nil;
  static constexpr uint32_t kRenderActive = 1, kRenderSuspended = 2;
  std::atomic<uint32_t> renderState_{kRenderSuspended};
  double audioTicksPerFrame_ = 0.0;
  NSView* __weak parentView_ = nil;
  NSTextField* __weak cpuLabel_ = nil;
  NSView* __weak cpuBarFill_ = nil;
  NSView* __weak cpuBarSlot_ = nil;
  NSView* __weak recPill_ = nil;
  NSButton* __weak recToggleBtn_ = nil;
  NSTextField* __weak recTimeLabel_ = nil;
  NSButton* __weak recRevealBtn_ = nil;
  NSView* __weak diPill_ = nil;
  NSButton* __weak diToggleBtn_ = nil;
  NSButton* __weak diLoadBtn_ = nil;
  StandaloneAnimatedAmpView* __weak headerAmpView_ = nil;
  StandaloneAnimatedAmpView* __weak dockAmpView_ = nil;
  std::atomic<float> cpuLoadPercent_{0.0f};
  std::atomic<float> cpuPeakPercent_{0.0f};
  std::atomic<uint32_t> cpuOverrunsSincePoll_{0};
  float displayedCpuPeak_ = 0.0f;
  uint64_t totalCpuOverruns_ = 0;
  std::atomic<float> signalLevel_{0.0f};
  std::atomic<bool> ampIconsVisible_{true};
  std::atomic<bool> outputRecording_{false};
  std::atomic<uint64_t> outputRecordedFrames_{0};
  SampleRecordRing<2> outputRecordRing_;
  SampleRecordRing<1> diRecordRing_;
  std::vector<float> outputFloatScratch_;
  std::vector<uint8_t> outputPcmScratch_;
  std::FILE* outputRecordFile_ = nullptr;
  std::FILE* diRecordFile_ = nullptr;
  uint64_t outputWrittenFrames_ = 0;
  uint64_t diWrittenFrames_ = 0;
  double outputRecordSampleRate_ = 48000.0;
  NSString* __strong activeRecordingPath_ = nil;
  NSString* __strong activeDIRecordingPath_ = nil;
  NSString* __strong lastSavedRecordingPath_ = nil;
  NSString* __strong lastSavedDIRecordingPath_ = nil;
  std::atomic<bool> diPlayActive_{false};
  std::atomic<size_t> diPlayCursor_{0};
  std::vector<float> diPlaySamples_;
  bool diPlayHasSamples_ = false;
  double diPlaySampleRate_ = 48000.0;
  NSURL* __strong diPlaySourceURL_ = nil;
  NSString* __strong diPlayFileName_ = nil;
  double lastSavedRecordingDuration_ = 0.0;
  CFAbsoluteTime lastRecUiTime_ = 0.0;
  bool lastRecUiState_ = false;
  bool displayAsleep_ = false;
  std::vector<id> displayObservers_;
  double ampPhase_ = 0.0;
  uint32_t dockFrameTick_ = 0;
  CFAbsoluteTime lastCpuUiTime_ = 0.0;
  NSTimer* __strong uiTimer_ = nil;

  AudioUnit inputUnit_ = nullptr;
  AudioUnit audioUnit_ = nullptr;
  bool useSplitInputUnit_ = false;
  uint32_t captureChannels_ = 1;
  uint32_t outputChannels_ = 2;
  std::string inputDeviceUID_;
  std::string outputDeviceUID_;
  std::string activeInputDeviceName_ = "Default Input";
  std::string activeOutputDeviceName_ = "Default Output";
  uint32_t activeInputChannelCount_ = 1;
  std::vector<std::string> activeInputChannelNames_{"Input 1"};
  std::atomic<int> inputChannel_{0};
  uint32_t activeOutputChannelCount_ = 2;
  std::vector<std::string> activeOutputChannelNames_{"Output 1", "Output 2"};
  std::atomic<int> outputChannel_{-1};
  double sampleRate_ = 0.0;
  uint32_t bufferSize_ = 128;

  AudioSampleRing inputRing_;
  alignas(AudioBufferList) std::array<
      uint8_t, sizeof(AudioBufferList) + (kMaxInputChannels - 1) * sizeof(AudioBuffer)>
      captureListStorage_{};
  std::array<std::array<float, kMaxFrames>, kMaxInputChannels> captureChannelData_{};
  std::array<float, kMaxFrames> captureMonoScratch_{};

  std::unique_ptr<NAMRig::Plugin> plugin_;
  NAMRig::MasterOutput standaloneHeadroomGuard_;
  NAMRig::HeadphoneMonitor headphoneMonitor_;
  NAMRig::MasterOutput headphoneGuard_;
  uint64_t outputDitherRng_ = 0x9E3779B97F4A7C15ULL;
  const LV2UI_Descriptor* uiDescriptor_ = nullptr;
  LV2UI_Handle uiHandle_ = nullptr;

  std::array<float, kMaxFrames> input_{};
  std::array<float, kMaxFrames> output_{};
  std::array<float, kMaxFrames> outputR_{};
  std::array<float, 27> controls_{};
  std::array<float, 2> stereoControls_{};
  std::array<float, 8> advancedControls_{};
  std::array<float, 5> speakerControls_{};
  std::array<float, 13> fxControls_{};
  NAMRig::TransformerAdjustments transformerControls_ = NAMRig::kTransformerControlDefaults;
  std::array<float, NAMRig::kRackCount> rackControls_ = NAMRig::kRackControlDefaults;
  std::array<float, 2> tubeControls_ = {0.0f, NAMRig::kPowerTubeCharacterDefault};
  float midPushControl_ = 0.0f;
  std::array<float, 3> overdriveControls_ = {0.0f, NAMRig::Overdrive::kToneDefault, 0.0f};
  float overdriveTight_ = NAMRig::kOverdriveTightDefault;
  std::array<float, 3> pedalBoardControls_{};
  std::array<float, 3> masterOutputControls_{};
  float overdriveVoicing_ = NAMRig::kOverdriveVoicingDefault;
  float overdriveEnabled_ = 1.0f;
  std::array<float, 3> compressorControls_ = {NAMRig::kCompressorAttackDefault, NAMRig::kCompressorReleaseDefault, 1.0f};
  std::array<float, 4> postCompressorControls_ = NAMRig::kPostCompressorDefaults;
  std::array<float, NAMRig::kToneEqControlCount> toneEqControls_ = NAMRig::toneEqDefaults();
  float dropPitchControl_ = NAMRig::kDropPitchDefault;
  float modelBandLimitControl_ = NAMRig::kModelBandLimitDefault;
  std::array<float, 2> dropPitchShapingControls_ = {
      NAMRig::kDropPitchAttackDefault,
      NAMRig::kDropPitchSustainDefault,
  };
  std::array<float, 3> modelBandLimitParamsControls_ = {
      NAMRig::kModelBandLimitCutoffDefault,
      NAMRig::kModelBandLimitSlopeDefault,
      NAMRig::kModelBandLimitRippleDefault,
  };
  float spatialCenterBlendControl_ = NAMRig::kSpatialCenterBlendDefault;
  float speakerBProfileControl_ = NAMRig::kSpeakerProfileBDefault;
  std::array<float, 2> cabCutSlopeControls_ = {
      NAMRig::kCabLowCutSlopeDefault,
      NAMRig::kCabHighCutSlopeDefault,
  };
  float cabIrAutoTrimControl_ = NAMRig::kCabIrAutoTrimDefault;
  std::array<float, NAMRig::kPinEqPortCount> pinEqControls_ = NAMRig::pinEqDefaults();
  std::array<uint8_t, kAtomBufferSize> controlBuffer_{};
  std::array<uint8_t, kAtomBufferSize> notifyBuffer_{};
  MessageRing uiToAudio_;
  MessageRing audioToUI_;

  std::mutex uriMutex_;
  std::deque<std::string> uris_;
  std::unordered_map<std::string, LV2_URID> urids_;
  LV2_URID atomSequence_ = 0, eventTransfer_ = 0, atomInt_ = 0, maxBlockLength_ = 0;
  LV2_URID_Map mapFeature_{};
  LV2_Log_Log logFeature_{};
  LV2UI_Resize resizeFeature_{};
  LV2_Feature mapLV2Feature_{}, scheduleLV2Feature_{}, logLV2Feature_{}, optionsLV2Feature_{};
  LV2_Feature parentLV2Feature_{}, mapUILV2Feature_{}, resizeLV2Feature_{};
  int32_t maxFramesOption_ = kMaxFrames;
  std::array<LV2_Options_Option, 2> options_{};

  NAMRig::StandaloneWorker worker_;
};

static NSString* compactDeviceTitle(const std::string& rawName) {
  NSString* s = [NSString stringWithUTF8String:rawName.c_str()] ?: @"Audio";
  s = [s stringByReplacingOccurrencesOfString:@"Scarlett Solo 4th Gen" withString:@"Scarlett Solo"];
  s = [s stringByReplacingOccurrencesOfString:@"Scarlett 2i2 4th Gen" withString:@"Scarlett 2i2"];
  s = [s stringByReplacingOccurrencesOfString:@"MacBook Pro Microphone" withString:@"MacBook Mic"];
  s = [s stringByReplacingOccurrencesOfString:@"MacBook Air Microphone" withString:@"MacBook Mic"];
  s = [s stringByReplacingOccurrencesOfString:@"MacBook Pro Speakers" withString:@"MacBook Spkr"];
  s = [s stringByReplacingOccurrencesOfString:@"MacBook Air Speakers" withString:@"MacBook Spkr"];
  s = [s stringByReplacingOccurrencesOfString:@"External Headphones" withString:@"Headphones"];
  s = [s stringByReplacingOccurrencesOfString:@"External Microphone" withString:@"Ext Mic"];
  if (s.length > 14) {
    s = [[s substringToIndex:13] stringByAppendingString:@"…"];
  }
  return s;
}

}  // namespace

@interface StandaloneTitlebarRecContainerView : NSView
@property(nonatomic, strong) NSView* diPill;
@property(nonatomic, strong) NSView* recPill;
@end

@implementation StandaloneTitlebarRecContainerView
- (NSSize)intrinsicContentSize {
  return NSMakeSize(264.0, 28.0);
}
- (void)layout {
  [super layout];
  CGFloat recX = self.bounds.size.width - 24.0;
  if (_recPill) {
    const CGFloat pillW = _recPill.frame.size.width;
    const CGFloat pillH = _recPill.frame.size.height;
    recX = std::max<CGFloat>(0.0, self.bounds.size.width - 24.0 - pillW);
    const CGFloat y = std::floor((self.bounds.size.height - pillH) * 0.5);
    _recPill.frame = NSMakeRect(recX, y, pillW, pillH);
  }
  if (_diPill) {
    const CGFloat pillW = _diPill.frame.size.width;
    const CGFloat pillH = _diPill.frame.size.height;
    const CGFloat x = std::max<CGFloat>(0.0, recX - 8.0 - pillW);
    const CGFloat y = std::floor((self.bounds.size.height - pillH) * 0.5);
    _diPill.frame = NSMakeRect(x, y, pillW, pillH);
  }
}
@end

@interface StandaloneContentRootView : NSView
@property(nonatomic, strong) NSView* cpuPill;
@property(nonatomic, strong) NSButton* mcPill;
@property(nonatomic, strong) NSPopUpButton* audioPopup;
@property(nonatomic, strong) StandaloneAnimatedAmpView* ampIconView;
@property(nonatomic, strong) NSView* pluginHostView;
@end

@implementation StandaloneContentRootView
- (void)layout {
  [super layout];
  if (_pluginHostView) {
    const CGFloat availW = self.bounds.size.width;
    const CGFloat availH = self.bounds.size.height - kToolbarStripHeight;
    const CGFloat baseW = 1520.0;
    const CGFloat baseH = 980.0;

    const CGFloat scale = std::max<CGFloat>(1.0, std::min<CGFloat>(availW / baseW, availH / baseH));
    const CGFloat scaledW = std::floor(baseW * scale);
    const CGFloat scaledH = std::floor(baseH * scale);
    const CGFloat hostX = std::max<CGFloat>(0.0, std::floor((availW - scaledW) / 2.0));
    const CGFloat hostY = std::max<CGFloat>(0.0, std::floor((availH - scaledH) / 2.0));
    _pluginHostView.frame = NSMakeRect(hostX, hostY, scaledW, scaledH);
    for (NSView* pluginView in _pluginHostView.subviews) {
      pluginView.frame = _pluginHostView.bounds;
      [pluginView setNeedsLayout:YES];
    }
  }
  for (NSView* sub in self.subviews) {
    for (NSView* child in sub.subviews) {
      [child setNeedsLayout:YES];
    }
    [sub setNeedsLayout:YES];
  }
  if (_ampIconView) {
    const CGFloat iconS = 24.0;
    const CGFloat iconX = 12.0;
    const CGFloat iconY = self.bounds.size.height - kToolbarStripHeight + (kToolbarStripHeight - iconS) / 2.0;
    _ampIconView.frame = NSMakeRect(iconX, iconY, iconS, iconS);
  }
  const CGFloat pillW = 136.0;
  const CGFloat pillH = 24.0;
  const CGFloat pillX = self.bounds.size.width - 24.0 - pillW;
  const CGFloat pillY = self.bounds.size.height - kToolbarStripHeight + (kToolbarStripHeight - pillH) / 2.0;
  const CGFloat mcW = 86.0;
  const CGFloat mcX = pillX - 8.0 - mcW;
  if (_audioPopup) {
    // Narrow enough that the plugin's header (A/B START button) stays uncovered.
    const CGFloat audioW = kAudioPopupWidth;
    const CGFloat audioH = 24.0;
    const CGFloat audioX = (_mcPill ? mcX : pillX) - 8.0 - audioW;
    const CGFloat audioY = self.bounds.size.height - kToolbarStripHeight + (kToolbarStripHeight - audioH) / 2.0;
    _audioPopup.frame = NSMakeRect(audioX, audioY, audioW, audioH);
    [_audioPopup removeFromSuperview];
    [self addSubview:_audioPopup positioned:NSWindowAbove relativeTo:nil];
  }
  if (_mcPill) {
    _mcPill.frame = NSMakeRect(mcX, pillY, mcW, pillH);
    [_mcPill removeFromSuperview];
    [self addSubview:_mcPill positioned:NSWindowAbove relativeTo:nil];
  }
  if (_cpuPill) {
    _cpuPill.frame = NSMakeRect(pillX, pillY, pillW, pillH);
    if (self.subviews.lastObject != _cpuPill) {
      [_cpuPill removeFromSuperview];
      [self addSubview:_cpuPill positioned:NSWindowAbove relativeTo:nil];
    }
  }
}

- (void)drawRect:(NSRect)dirtyRect {
  (void)dirtyRect;
  [[NSColor colorWithSRGBRed:0.047 green:0.055 blue:0.075 alpha:1.0] setFill];
  NSRectFill(self.bounds);
  NSRect stripRect = NSMakeRect(0, self.bounds.size.height - kToolbarStripHeight,
                                self.bounds.size.width, kToolbarStripHeight);
  [[NSColor colorWithSRGBRed:0.067 green:0.078 blue:0.106 alpha:1.0] setFill];
  NSRectFill(stripRect);
  NSRect sepRect = NSMakeRect(0, self.bounds.size.height - kToolbarStripHeight,
                              self.bounds.size.width, 1.0);
  [[NSColor colorWithSRGBRed:0.145 green:0.165 blue:0.208 alpha:1.0] setFill];
  NSRectFill(sepRect);
}
@end

struct SignalChainNode {
  enum class Kind { Section, Step, Tap };
  enum class State { Active, Standby, Bypassed };

  Kind kind = Kind::Step;
  State state = State::Bypassed;
  int stepNumber = 0;
  NSString* title = @"";
  NSString* detail = @"";
  NSString* toolTip = @"";
  NSInteger navStage = -1;
  NSString* navModule = @"main";
};

static bool scEndsWithWavCI(const std::string& path) {
  if (path.size() < 4) return false;
  const std::string tail = path.substr(path.size() - 4);
  return (tail[0] == '.' &&
          (tail[1] == 'w' || tail[1] == 'W') &&
          (tail[2] == 'a' || tail[2] == 'A') &&
          (tail[3] == 'v' || tail[3] == 'V'));
}

static NSString* scDisplayModelName(const std::string& path, bool keepWavExt = false) {
  if (path.empty()) return @"";
  NSString* raw = [NSString stringWithUTF8String:path.c_str()];
  NSString* name = raw.lastPathComponent ?: @"";
  if (!keepWavExt || !scEndsWithWavCI(path)) {
    NSString* ext = name.pathExtension.lowercaseString;
    if ([ext isEqualToString:@"nam"] || (!keepWavExt && [ext isEqualToString:@"wav"])) {
      name = [name stringByDeletingPathExtension];
    }
  }
  if (name.length > 26) {
    name = [[name substringToIndex:25] stringByAppendingString:@"…"];
  }
  return name;
}

static NSString* scOversampleLabel(int mode) {
  static NSString* const kLabels[6] = {
    @"Base 1x", @"True 2x", @"True 4x", @"True 8x", @"True 16x", @"True 32x"
  };
  const int idx = std::clamp(NAMRig::oversampleMenuIndexFromMode(mode), 0, 5);
  return kLabels[idx];
}

static NSString* scOverdriveVoicingName(int voicing) {
  static NSString* const kNames[5] = {
    @"Classic TS", @"SD-1 Asym", @"LED Turbo", @"Germanium", @"Clean Boost"
  };
  return kNames[std::clamp(voicing, 0, 4)];
}

static NSString* scTransformerProfileName(int profile) {
  static NSString* const kNames[13] = {
    @"Captured / Off", @"Modern Iron", @"US Vintage", @"UK Vintage", @"Small Iron",
    @"Tight Metal", @"Extended Range", @"Thrash Bite", @"Doom Iron", @"Studio Linear",
    @"Tweed Bloom", @"Class-A Chime", @"Bass Iron"
  };
  return kNames[std::clamp(profile, 0, 12)];
}

static int scPinEqActiveCount(const std::array<float, NAMRig::kPinEqPortCount>& pins,
                              NAMRig::PinEqPane pane) {
  const auto bands = NAMRig::readPinBands(pane, [&](uint32_t port) {
    return pins[port - NAMRig::kPinEqFirstPort];
  });
  int count = 0;
  for (const auto& b : bands) {
    if (b.shape != NAMRig::kPinOff && std::fabs(b.gainDb) > 0.05f) ++count;
  }
  return count;
}

static int scToneEqActiveCount(const std::array<float, NAMRig::kToneEqControlCount>& tone) {
  const auto bands = NAMRig::readToneEqBands([&](uint32_t port) {
    return tone[port - NAMRig::kToneEqModePort];
  });
  int count = 0;
  for (const auto& b : bands) {
    if (b.shape != NAMRig::kPinOff && std::fabs(b.gainDb) > 0.05f) ++count;
  }
  return count;
}

static int scCutSlopeDb(float raw) {
  const int idx = NAMRig::clampCabCutSlope(raw);
  return idx == NAMRig::kCabCutSlope24 ? 24 : (idx == NAMRig::kCabCutSlope18 ? 18 : 12);
}

static std::vector<SignalChainNode> buildSignalChainNodes(
    const StandaloneHost::SignalChainSnapshot& s, int* outActiveCount, int* outStepCount) {
  using State = SignalChainNode::State;
  using Kind = SignalChainNode::Kind;
  std::vector<SignalChainNode> nodes;
  int step = 0;
  int active = 0;

  auto addSection = [&](NSString* title) {
    SignalChainNode n;
    n.kind = Kind::Section;
    n.title = title;
    nodes.push_back(std::move(n));
  };
  auto addStep = [&](State st, NSString* title, NSString* detail, NSString* tip,
                     NSInteger navStage, NSString* navModule) {
    SignalChainNode n;
    n.kind = Kind::Step;
    n.state = st;
    n.stepNumber = ++step;
    n.title = title;
    n.detail = detail;
    n.toolTip = tip;
    n.navStage = navStage;
    n.navModule = navModule ?: @"main";
    if (st == State::Active) ++active;
    nodes.push_back(std::move(n));
  };
  auto addTap = [&](State st, NSString* title, NSString* detail, NSString* tip,
                    NSInteger navStage, NSString* navModule) {
    SignalChainNode n;
    n.kind = Kind::Tap;
    n.state = st;
    n.title = title;
    n.detail = detail;
    n.toolTip = tip;
    n.navStage = navStage;
    n.navModule = navModule ?: @"main";
    nodes.push_back(std::move(n));
  };

  const auto rackOn = [&](NAMRig::Rack r) {
    return s.rackControls[static_cast<size_t>(r)] >= 0.5f;
  };
  const bool analogUpgraded = (s.upgradesMask & NAMRig::EngineMode::kUpgradeAnalogStages) != 0u;
  const bool pedalEnabled[3] = {
    s.controls[7 - 4] >= 0.5f,
    s.pedalBoardControls[0] >= 0.5f,
    s.pedalBoardControls[1] >= 0.5f,
  };
  const size_t pedalStageIdx[3] = {0, 4, 5};
  const int pedalOsMode = static_cast<int>(std::lround(s.controls[20 - 4]));
  const int pedalOsIdx = NAMRig::oversampleMenuIndexFromMode(pedalOsMode);
  const int ampOsMode = static_cast<int>(std::lround(s.controls[21 - 4]));
  const int ampOsIdx = NAMRig::oversampleMenuIndexFromMode(ampOsMode);
  const int pedalOrder = std::clamp(static_cast<int>(std::lround(s.pedalBoardControls[2])), 0, 5);
  static constexpr size_t kPedalOrders[6][3] = {
    {0, 1, 2}, {0, 2, 1}, {1, 0, 2}, {1, 2, 0}, {2, 0, 1}, {2, 1, 0}
  };

  const bool ampEnabled = s.controls[8 - 4] >= 0.5f;
  const bool hasAmpModel = !s.stagePaths[1].empty();
  const bool ampActive = ampEnabled && hasAmpModel;
  const bool cabAEnabled = s.controls[9 - 4] >= 0.5f;
  const bool hasCabA = !s.stagePaths[2].empty();
  const bool cabAActive = cabAEnabled && hasCabA;
  const bool cabBEnabled = s.fxControls[0] >= 0.5f;
  const bool hasCabB = !s.stagePaths[3].empty();
  const bool cabBActive = cabBEnabled && hasCabB;
  const bool cabAIsWav = scEndsWithWavCI(s.stagePaths[2]);
  const bool inlineMonoNamCab = cabAActive && !cabAIsWav && !cabBActive;
  const bool cabAnyActive = cabAActive || cabBActive;

  const bool manualBandLimit = s.modelBandLimitControl >= 0.5f;
  const float blCutoff = s.modelBandLimitParamsControls[0];
  const int blOrder = (NAMRig::ModelBandLimit::clampSlope(s.modelBandLimitParamsControls[1]) + 1) * 12;

  // ---- 1. INPUT & PRE-AMP ----
  addSection(@"INPUT & PRE-AMP");
  {
    NSString* srcDetail = s.diPlaybackActive
        ? [NSString stringWithFormat:@"Clean DI Loop (%@)",
              s.diFileName.empty() ? @"WAV" : [NSString stringWithUTF8String:s.diFileName.c_str()]]
        : [NSString stringWithFormat:@"%@ · %.1f kHz",
              compactDeviceTitle(s.inputDeviceName), s.hostSampleRate / 1000.0];
    if (s.rateAdapted) {
      srcDetail = [srcDetail stringByAppendingFormat:@" → Rate Adapter (%.1f kHz)",
                      s.dspSampleRate / 1000.0];
    }
    addStep(State::Active, @"Audio Input Source", srcDetail,
            @"Captures live audio interface mono/sum input (or Clean DI Loop). "
            @"44.1 kHz-family sessions run through HostRateAdapter to 48 kHz-family DSP internally.",
            0, @"main");
  }
  {
    const bool tunerOn = s.controls[16 - 4] >= 0.5f;
    addTap(tunerOn ? State::Active : State::Standby,
           @"Raw Input Meter & Tuner",
           tunerOn ? @"Tuner ON · Input dBFS active" : @"Input dBFS active · Tuner standby",
           @"Taps raw input BEFORE Noise Gate, Input Trim, and Drop Pitch so pitch detection and input clipping meters are unaffected by downstream processing.",
           4, @"tuner");
  }
  {
    const float gateDb = s.controls[15 - 4];
    const float gateRel = s.controls[23 - 4];
    const bool gateOn = gateDb > -79.99f;
    addStep(gateOn ? State::Active : State::Bypassed,
            @"Noise Gate",
            gateOn ? [NSString stringWithFormat:@"%.1f dB · %.0f ms release", gateDb, gateRel]
                   : @"OFF (−80 dB)",
            @"Expander noise gate with fast qualified onset and mute-aware release. Runs before Input Trim.",
            0, @"main");
  }
  {
    const float inDb = s.controls[4 - 4];
    const bool trimNonZero = std::fabs(inDb) > 0.05f;
    addStep(trimNonZero ? State::Active : State::Standby,
            @"Input Level Trim",
            [NSString stringWithFormat:@"%+.1f dB%@", inDb, trimNonZero ? @"" : @" (Unity)"],
            @"Smoothed input dB gain trim applied immediately after the Noise Gate.",
            0, @"main");
  }
  {
    const int dropSt = NAMRig::clampDropPitch(s.dropPitchControl);
    const float atk = s.dropPitchShapingControls[0];
    const float sus = s.dropPitchShapingControls[1];
    addStep(dropSt != 0 ? State::Active : State::Bypassed,
            @"Drop Pitch / Virtual Capo",
            dropSt != 0 ? [NSString stringWithFormat:@"%+d st · Atk %.0f%% · Sus %.0f%%", dropSt, atk, sus]
                        : @"Bypass (0 st)",
            @"Native-rate polyphonic dual-scale STFT pitch shifter (-12..+12 semitones) with passive-pickup compensation. Bit-exact bypass at 0 st.",
            0, @"main");
  }
  {
    const bool gateOn = s.controls[15 - 4] > -79.99f;
    const bool pocketOn = analogUpgraded && gateOn && ampActive;
    addStep(pocketOn ? State::Active : State::Bypassed,
            @"Palm-Mute Pocket Tightener",
            pocketOn ? @"Active (<155 Hz decay tightening)"
                     : (gateOn ? @"Inactive (requires active Amp)" : @"Bypassed (Noise Gate OFF)"),
            @"Tightens palm-mute decay & stop-thump below 155 Hz post-Drop Pitch when Analog Stages upgrade, Noise Gate, and an active Amp NAM are engaged.",
            0, @"main");
  }
  {
    const bool compOn = s.compressorControls[2] >= 0.5f;
    const float compAmt = s.controls[28 - 4];
    const bool compProcessing = compOn && compAmt > 0.05f;
    addStep(compProcessing ? State::Active : (compOn ? State::Standby : State::Bypassed),
            @"Pre-Amp Compressor",
            !compOn ? @"Bypassed"
                    : (compProcessing
                           ? [NSString stringWithFormat:@"%.0f%% · %.0f / %.0f ms",
                                 compAmt, s.compressorControls[0], s.compressorControls[1]]
                           : @"ON · 0% (Neutral)"),
            @"Feed-forward mono guitar compressor before the pedal/amp chain.",
            0, @"compressor");
  }

  // ---- 2. PEDALS ----
  addSection([NSString stringWithFormat:@"PEDALS (SERIAL %zu → %zu → %zu)",
                        kPedalOrders[pedalOrder][0] + 1,
                        kPedalOrders[pedalOrder][1] + 1,
                        kPedalOrders[pedalOrder][2] + 1]);
  bool upstreamNonlinear = false;
  for (size_t pos = 0; pos < 3; ++pos) {
    const size_t pIdx = kPedalOrders[pedalOrder][pos];
    const size_t stage = pedalStageIdx[pIdx];
    const bool on = pedalEnabled[pIdx];
    const std::string& path = s.stagePaths[stage];
    const bool active = on && !path.empty();
    NSString* title = [NSString stringWithFormat:@"Pedal %zu NAM", pIdx + 1];
    NSString* detail = nil;
    if (active) {
      NSString* blTag = @"";
      if (pedalOsIdx > 0) {
        if (manualBandLimit) {
          blTag = [NSString stringWithFormat:@" · HF %.1fk", blCutoff / 1000.0f];
        } else if (upstreamNonlinear) {
          blTag = @" · Auto Bessel";
        }
      }
      detail = [NSString stringWithFormat:@"%@ (%@%@ · +%.1f dBu)",
                   scDisplayModelName(path), scOversampleLabel(pedalOsMode), blTag, s.inputCalibrationDbu];
      upstreamNonlinear = true;
    } else if (!path.empty()) {
      detail = [NSString stringWithFormat:@"Bypassed (%@)", scDisplayModelName(path)];
    } else {
      detail = on ? @"Empty slot" : @"Bypassed (Empty)";
    }
    addStep(active ? State::Active : State::Bypassed, title, detail,
            @"Runs inside the serial NAM chain (adjacent matching True-Nx stages share one oversample cascade): "
            @"HF Filter (if oversampled/nonlinear) → Input Cal (dBu) → NAM Inference → Output Cal → DC Blocker.",
            1, @"main");
  }

  // ---- 3. AMP & ANALOG STAGES ----
  addSection(@"AMP & ANALOG STAGES");
  {
    const bool odOn = s.overdriveEnabled >= 0.5f;
    const float odDrive = s.overdriveControls[0];
    const float odTone = s.overdriveControls[1];
    const float odLevel = s.overdriveControls[2];
    const int voicing = static_cast<int>(std::lround(s.overdriveVoicing));
    const bool odNonZero = odOn && (odDrive > 0.05f || std::fabs(odLevel) > 0.05f || std::fabs(odTone - 50.0f) > 0.5f);
    if (odOn && voicing != 4 && odDrive > 0.05f && ampActive) upstreamNonlinear = true;
    NSString* detail = !ampActive
        ? @"Skipped (Amp bypassed/empty)"
        : (!odOn ? @"Bypassed"
                 : [NSString stringWithFormat:@"%@ · Drv %.0f%% · Tight %.0f Hz · Lvl %+.1f dB",
                       scOverdriveVoicingName(voicing), odDrive, s.overdriveTight, odLevel]);
    addStep((ampActive && odNonZero) ? State::Active : ((ampActive && odOn) ? State::Standby : State::Bypassed),
            @"Pre-Amp Overdrive / Boost", detail,
            @"Runs inside the Amp block's pre-amp domain BEFORE Amp Drive and Pre-Amp Sculpt (oversampled with the amp).",
            0, @"boost");
  }
  {
    const float drv = s.controls[22 - 4];
    const bool nonZero = std::fabs(drv) > 0.05f;
    NSString* detail = !ampActive
        ? @"Skipped (Amp bypassed/empty)"
        : [NSString stringWithFormat:@"%+.1f dB%@", drv, nonZero ? @"" : @" (Unity)"];
    addStep((ampActive && nonZero) ? State::Active : (ampActive ? State::Standby : State::Bypassed),
            @"Amp Drive", detail,
            @"Smoothed dB gain stage immediately after Pre-Amp Overdrive and before Pre-Amp Tonal Sculpt.",
            2, @"main");
  }
  {
    const bool sculptOn = rackOn(NAMRig::Rack::Sculpt);
    const float bright = s.advancedControls[39 - 34];
    const float inputEq = s.advancedControls[40 - 34];
    const float midPush = s.midPushControl;
    const int pinCount = scPinEqActiveCount(s.pinEqControls, NAMRig::PinEqPane::Sculpt);
    const bool sculptNonZero = sculptOn && (bright > 0.05f || inputEq > 0.05f || midPush > 0.05f || pinCount > 0);
    NSString* detail = !ampActive
        ? @"Skipped (Amp bypassed/empty)"
        : (!sculptOn ? @"Bypassed (Rack OFF)"
                     : (sculptNonZero
                            ? [NSString stringWithFormat:@"InEQ %.0f%% · Brt %.0f%% · Mid %.0f%%%@",
                                  inputEq, bright, midPush,
                                  pinCount > 0 ? [NSString stringWithFormat:@" · %d Pins", pinCount] : @""]
                            : @"ON · Neutral (0%)"));
    addStep((ampActive && sculptNonZero) ? State::Active : ((ampActive && sculptOn) ? State::Standby : State::Bypassed),
            @"Pre-Amp Tonal Sculpt (Pre-Amp EQ)", detail,
            @"Runs inside the Amp pre-stage: Dynamic TPT Input EQ HPF → Gain-Coupled 2.6 kHz Bright Cap → Mid Push → Sculpt 6-Band Pin EQ.",
            0, @"sculpt");
  }
  addTap(ampActive ? State::Active : State::Standby,
         @"Pre-Amp Level Meter",
         @"Taps peak after Pre-Amp Sculpt, before Amp NAM",
         @"Monitors signal level hitting the Amp NAM model input.",
         2, @"main");
  {
    const bool autoBessel = !manualBandLimit && upstreamNonlinear;
    const bool osAbove1x = ampOsIdx > 0 || s.dspSampleRate > 48500.0;
    const bool active = ampActive && osAbove1x && (manualBandLimit || autoBessel);
    NSString* detail = !ampActive
        ? @"Skipped (Amp bypassed/empty)"
        : (manualBandLimit
               ? [NSString stringWithFormat:@"Chebyshev %.1f kHz · %d dB/oct%@",
                     blCutoff / 1000.0f, blOrder, osAbove1x ? @"" : @" (inactive at 1x)"]
               : (autoBessel && osAbove1x
                      ? @"Auto 6th-Order Bessel (inter-stage)"
                      : @"Bypassed"));
    addStep(active ? State::Active : (manualBandLimit ? State::Standby : State::Bypassed),
            @"Amp HF Filter (Model Band-Limit)", detail,
            @"Anti-aliasing low-pass directly in front of each NAM model when domain rate > model rate. "
            @"Uses Chebyshev Type I when enabled, or automatic 6th-order Bessel if an upstream stage was nonlinear.",
            0, @"main");
  }
  {
    NSString* detail = ampActive
        ? [NSString stringWithFormat:@"%@ (%@ · +%.1f dBu)",
              scDisplayModelName(s.stagePaths[1]), scOversampleLabel(ampOsMode), s.inputCalibrationDbu]
        : (!s.stagePaths[1].empty() ? [NSString stringWithFormat:@"Bypassed (%@)", scDisplayModelName(s.stagePaths[1])]
                                    : @"Empty");
    addStep(ampActive ? State::Active : State::Bypassed,
            @"Amp NAM", detail,
            @"Neural Amp Modeler amp inference in its True-Nx / native / rational domain, followed by Stage DC Blocker.",
            2, @"main");
  }
  {
    const bool powerOn = rackOn(NAMRig::Rack::Power);
    const bool tubeRackOn = rackOn(NAMRig::Rack::PowerTube);
    const int tubeType = NAMRig::PowerTube::clampProfile(static_cast<int>(std::lround(s.tubeControls[0])));
    const float tubeChar = s.tubeControls[1];
    const float pres = s.advancedControls[34 - 34];
    const float depth = s.advancedControls[35 - 34];
    const float sag = s.advancedControls[36 - 34];
    const float bias = s.advancedControls[37 - 34];
    const float nfb = s.advancedControls[38 - 34];
    const float master = s.advancedControls[41 - 34];
    const bool powerNonNeutral = powerOn &&
        (std::fabs(pres) > 0.05f || std::fabs(depth) > 0.05f || sag > 0.05f ||
         std::fabs(bias) > 0.05f || nfb > 0.05f || master > 0.05f);
    const bool tubeActive = tubeRackOn && tubeType != NAMRig::PowerTube::kCaptured && tubeChar > 0.05f;
    NSString* tubeTag = tubeActive
        ? [NSString stringWithFormat:@"%s %.0f%%",
              tubeType == NAMRig::PowerTube::kEL34 ? "EL34" : "6L6", tubeChar]
        : @"Tube Captured";
    NSString* detail = !ampActive
        ? @"Skipped (Amp bypassed/empty)"
        : ((!powerOn && !tubeActive)
               ? @"Bypassed"
               : [NSString stringWithFormat:@"Mst %.0f%% · Sag %.0f%% · NFB %.0f%% · %@",
                     master, sag, nfb, tubeTag]);
    addStep((ampActive && (powerNonNeutral || tubeActive)) ? State::Active
            : ((ampActive && (powerOn || tubeRackOn)) ? State::Standby : State::Bypassed),
            @"Dynamic Power Stage & Tube", detail,
            @"Virtual power amp negative-feedback loop solved per sample (Presence, Depth, Sag, Bias, NFB, Master Drive) plus optional 6L6/EL34 tube character.",
            2, @"power");
  }
  {
    const bool xfOn = rackOn(NAMRig::Rack::Transformer);
    const int xfType = NAMRig::OutputTransformer::clampProfile(static_cast<int>(std::lround(s.controls[30 - 4])));
    const int xfPins = scPinEqActiveCount(s.pinEqControls, NAMRig::PinEqPane::Transformer);
    const bool xfActive = xfOn && (xfType != NAMRig::OutputTransformer::kCaptured || xfPins > 0);
    NSString* detail = !ampActive
        ? @"Skipped (Amp bypassed/empty)"
        : (!xfOn ? @"Bypassed (Rack OFF)"
                 : [NSString stringWithFormat:@"%@%@",
                       scTransformerProfileName(xfType),
                       xfPins > 0 ? [NSString stringWithFormat:@" · %d Pins", xfPins] : @""]);
    addStep((ampActive && xfActive) ? State::Active : ((ampActive && xfOn) ? State::Standby : State::Bypassed),
            @"Output Transformer", detail,
            @"Flux-domain transformer core saturation, bandwidth limits, voicing & leakage resonance, followed by Transformer Pin EQ.",
            2, @"transformer");
  }
  {
    const bool spkOn = rackOn(NAMRig::Rack::Speaker);
    const int rawSpkA = NAMRig::SpeakerDynamics::clampProfile(static_cast<int>(std::lround(s.speakerControls[0])));
    const int rawSpkB = NAMRig::SpeakerDynamics::clampProfileB(static_cast<int>(std::lround(s.speakerBProfileControl)));
    int resolvedSpkA = rawSpkA;
    if (resolvedSpkA == NAMRig::SpeakerDynamics::kAuto) {
      resolvedSpkA = NAMRig::SpeakerDynamics::profileFromCabPath(s.stagePaths[2].c_str());
      if (cabBActive && !s.stagePaths[3].empty() && !cabAActive) {
        resolvedSpkA = NAMRig::SpeakerDynamics::profileFromCabPath(s.stagePaths[3].c_str());
      }
    }
    int resolvedSpkB = resolvedSpkA;
    if (cabBActive) {
      if (rawSpkB == NAMRig::SpeakerDynamics::kAuto ||
          (rawSpkB == NAMRig::SpeakerDynamics::kMatchCabA &&
           rawSpkA == NAMRig::SpeakerDynamics::kAuto)) {
        resolvedSpkB = NAMRig::SpeakerDynamics::profileFromCabPath(s.stagePaths[3].c_str());
      } else if (rawSpkB != NAMRig::SpeakerDynamics::kMatchCabA) {
        resolvedSpkB = rawSpkB;
      }
    }
    const int spkPins = scPinEqActiveCount(s.pinEqControls, NAMRig::PinEqPane::Speaker);
    const bool spkActive = spkOn && (resolvedSpkA != NAMRig::SpeakerDynamics::kCaptured ||
                                     (cabBActive && resolvedSpkB != NAMRig::SpeakerDynamics::kCaptured) ||
                                     spkPins > 0);
    NSString* spkLabelA = (rawSpkA == NAMRig::SpeakerDynamics::kAuto)
        ? [NSString stringWithFormat:@"Auto (%s)", NAMRig::SpeakerDynamics::profileName(resolvedSpkA)]
        : [NSString stringWithUTF8String:NAMRig::SpeakerDynamics::profileName(resolvedSpkA)];
    NSString* spkLabelB = (rawSpkB == NAMRig::SpeakerDynamics::kMatchCabA &&
                           rawSpkA != NAMRig::SpeakerDynamics::kAuto)
        ? @"Match Cab A"
        : ((rawSpkB == NAMRig::SpeakerDynamics::kAuto ||
            (rawSpkB == NAMRig::SpeakerDynamics::kMatchCabA &&
             rawSpkA == NAMRig::SpeakerDynamics::kAuto))
               ? [NSString stringWithFormat:@"Auto (%s)", NAMRig::SpeakerDynamics::profileName(resolvedSpkB)]
               : [NSString stringWithUTF8String:NAMRig::SpeakerDynamics::profileBName(rawSpkB)]);
    NSString* detail = !ampActive
        ? @"Skipped (Amp bypassed/empty)"
        : (!spkOn ? @"Bypassed (Rack OFF)"
                  : [NSString stringWithFormat:@"%@%@%@",
                        spkLabelA,
                        cabBActive ? [NSString stringWithFormat:@" / B:%@", spkLabelB] : @"",
                        spkPins > 0 ? [NSString stringWithFormat:@" · %d Pins", spkPins] : @""]);
    addStep((ampActive && spkActive) ? State::Active : ((ampActive && spkOn) ? State::Standby : State::Bypassed),
            @"Speaker Dynamics", detail,
            @"Reactive speaker impedance resonance & excursion dynamics (coupled to Power Stage NFB) + Speaker Pin EQ. "
            @"Runs split dual profiles for Cab A and Cab B when their speaker profiles differ.",
            3, @"cablab");
  }
  addTap(ampActive ? State::Active : State::Standby,
         @"Post-Amp Level Meter",
         @"Taps peak after Speaker Dynamics, before Cabinet",
         @"Monitors signal level leaving the Amp + Analog post-stages into the Cabinet stage.",
         2, @"main");

  if (inlineMonoNamCab) {
    addStep(State::Active, @"Cab A (Inline .nam)",
            [NSString stringWithFormat:@"%@ (%@ · Serial)",
                  scDisplayModelName(s.stagePaths[2]), scOversampleLabel(ampOsMode)],
            @"Single mono .nam cabinet runs inline at the end of the serial oversampled chain before entering the stereo post-chain.",
            3, @"main");
  }

  // ---- 4. CABINET & CONSOLE ----
  addSection(@"CABINET & CONSOLE");
  if (!inlineMonoNamCab) {
    NSString* cabDetail = nil;
    if (!cabAnyActive) {
      cabDetail = (!hasCabA && !hasCabB) ? @"Empty (Direct / No Cab)" : @"Bypassed";
    } else if (cabAActive && cabBActive) {
      cabDetail = [NSString stringWithFormat:@"A:%@ + B:%@ (Align %+.2f ms%@)",
                      scDisplayModelName(s.stagePaths[2], true),
                      scDisplayModelName(s.stagePaths[3], true),
                      s.fxControls[2],
                      s.fxControls[12] >= 0.5f ? @" · Pol Ø" : @""];
    } else if (cabAActive) {
      cabDetail = [NSString stringWithFormat:@"Cab A: %@ (%.1f dB)",
                      scDisplayModelName(s.stagePaths[2], true), s.controls[25 - 4]];
    } else {
      cabDetail = [NSString stringWithFormat:@"Cab B: %@ (%.1f dB%@)",
                      scDisplayModelName(s.stagePaths[3], true), s.fxControls[1],
                      s.fxControls[12] >= 0.5f ? @" · Pol Ø" : @""];
    }
    addStep(cabAnyActive ? State::Active : State::Bypassed,
            cabBActive ? @"Parallel Cabinets (Cab A + Cab B)" : @"Cabinet Stage (Cab A)",
            cabDetail,
            @"Cab A & Cab B run in parallel from the post-amp tap (WAV IR zero-latency hybrid convolution or parallel .nam), "
            @"with sample-accurate phase alignment delay, polarity invert, and independent level trims.",
            3, @"main");
  }
  {
    const bool spatialOn = rackOn(NAMRig::Rack::Spatial);
    const float width = s.stereoControls[0];
    const bool centerBlend = s.spatialCenterBlendControl >= 0.5f;
    NSString* detail = !spatialOn
        ? (cabAActive && cabBActive ? @"Bypassed (50/50 Mono Sum)" : @"Bypassed")
        : (cabAActive && cabBActive
               ? [NSString stringWithFormat:@"%@ · Width %.0f%% + Dual-Cab Shelf",
                     centerBlend ? @"Centered Blend (Dome 90°)" : @"A/B Split Pan", width]
               : [NSString stringWithFormat:@"Stereo M/S Width %.0f%%", width]);
    addStep((spatialOn && (width > 0.05f || (cabAActive && cabBActive))) ? State::Active
            : (spatialOn ? State::Standby : State::Bypassed),
            @"Spatial Acoustics & Stereo Width", detail,
            @"Combines Cab A/B (A/B Split pan, Centered Blend Dome 90° stereoizer, or single stereo IR M/S width) plus <210 Hz dual-cab coherence compensation.",
            4, @"spatial");
  }
  {
    const bool consoleOn = rackOn(NAMRig::Rack::CabConsole);
    const float lowCut = s.controls[26 - 4];
    const float highCut = s.controls[27 - 4];
    const int lowSlope = scCutSlopeDb(s.cabCutSlopeControls[0]);
    const int highSlope = scCutSlopeDb(s.cabCutSlopeControls[1]);
    const int conPins = scPinEqActiveCount(s.pinEqControls, NAMRig::PinEqPane::CabConsole);
    const bool cutsActive = (lowCut >= 20.0f) || (highCut < 19990.0f);
    const bool active = cabAnyActive && consoleOn && (cutsActive || conPins > 0);
    NSString* detail = !cabAnyActive
        ? @"Skipped (No active Cab)"
        : (!consoleOn ? @"Bypassed (Rack OFF)"
                      : [NSString stringWithFormat:@"LC %@ · HC %@%@",
                            lowCut >= 20.0f ? [NSString stringWithFormat:@"%.0f Hz/%d", lowCut, lowSlope] : @"OFF",
                            highCut < 19990.0f ? [NSString stringWithFormat:@"%.1fk/%d", highCut / 1000.0f, highSlope] : @"OFF",
                            conPins > 0 ? [NSString stringWithFormat:@" · %d Pins", conPins] : @""]);
    addStep(active ? State::Active : ((cabAnyActive && consoleOn) ? State::Standby : State::Bypassed),
            @"Cab Console (Cuts & Pin EQ)", detail,
            @"Runs at base rate after cabinet mixing: Cab Low Cut (12/18/24 dB/oct) → Cab High Cut (12/18/24 dB/oct) → Cab Console 6-Band Pin EQ.",
            3, @"cablab");
  }
  {
    const bool anyModel = ampActive ||
        (pedalEnabled[0] && !s.stagePaths[0].empty()) ||
        (pedalEnabled[1] && !s.stagePaths[4].empty()) ||
        (pedalEnabled[2] && !s.stagePaths[5].empty()) ||
        (cabAActive && !cabAIsWav) ||
        (cabBActive && !scEndsWithWavCI(s.stagePaths[3]));
    addStep(anyModel ? State::Active : State::Bypassed,
            @"Post-Chain DC Blocker",
            anyModel ? @"Active (Stereo DC removal)" : @"Bypassed (No NAM models active)",
            @"Removes residual DC offset after the cabinet stage whenever any NAM neural model processed.",
            3, @"cablab");
  }

  // ---- 5. POST-EQ & POST-FX ----
  addSection(@"POST-EQ & POST-FX");
  {
    const bool multiband = s.toneEqControls[0] >= 0.5f;
    if (multiband) {
      const int activeBands = scToneEqActiveCount(s.toneEqControls);
      addStep(activeBands > 0 ? State::Active : State::Standby,
              @"Post-Amp Tone EQ",
              activeBands > 0 ? [NSString stringWithFormat:@"Multiband Graphic (%d active bands)", activeBands]
                              : @"Multiband Graphic (Flat)",
              @"7-band stereo Post-Amp Graphic/Parametric Pin EQ (replaces 3-band Bass/Mid/Treble when Multiband mode is active).",
              2, @"main");
    } else {
      const float bass = s.controls[12 - 4];
      const float mid = s.controls[13 - 4];
      const float treble = s.controls[14 - 4];
      const bool eqActive = std::fabs(bass) > 0.05f || std::fabs(mid) > 0.05f || std::fabs(treble) > 0.05f;
      addStep(eqActive ? State::Active : State::Standby,
              @"Post-Amp Tone EQ",
              eqActive ? [NSString stringWithFormat:@"3-Band (B %+.1f · M %+.1f · T %+.1f dB)", bass, mid, treble]
                       : @"3-Band Tone Stack (Flat 0 dB)",
              @"Stereo post-cab RBJ biquad Tone Stack: Bass (150 Hz low shelf) → Mid (700 Hz peak) → Treble (3 kHz high shelf).",
              2, @"main");
    }
  }
  {
    const float outDb = s.controls[5 - 4];
    const bool muted = outDb <= -50.0f;
    const bool nonZero = std::fabs(outDb) > 0.05f;
    addStep(muted ? State::Standby : (nonZero ? State::Active : State::Standby),
            @"Output Level Trim",
            muted ? @"MUTED (Tuner / -80 dB)"
                  : [NSString stringWithFormat:@"%+.1f dB%@", outDb, nonZero ? @"" : @" (Unity)"],
            @"Smoothed stereo output gain trim before Post-FX (tuner mute operates here while leaving tuner reference tone & metronome audible).",
            4, @"main");
  }
  {
    const bool compOn = s.postCompressorControls[3] >= 0.5f;
    const float amt = s.postCompressorControls[0];
    const bool processing = compOn && amt > 0.05f;
    addStep(processing ? State::Active : (compOn ? State::Standby : State::Bypassed),
            @"Post-FX Stereo Compressor",
            !compOn ? @"Bypassed"
                    : (processing ? [NSString stringWithFormat:@"%.0f%% · %.0f / %.0f ms",
                                        amt, s.postCompressorControls[1], s.postCompressorControls[2]]
                                  : @"ON · 0% (Neutral)"),
            @"Linked stereo post-cab dynamics compressor before Delay and Reverb.",
            4, @"postcomp");
  }
  {
    const bool delayOn = rackOn(NAMRig::Rack::Delay);
    const float mix = s.fxControls[6];
    const bool processing = delayOn && mix > 0.05f;
    addStep(processing ? State::Active : (delayOn ? State::Standby : State::Bypassed),
            @"Stereo Delay",
            !delayOn ? @"Bypassed (Rack OFF)"
                     : (processing ? [NSString stringWithFormat:@"%.0f ms · FB %.0f%% · Mix %.0f%%",
                                         s.fxControls[3], s.fxControls[4], mix]
                                   : @"ON · Mix 0% (Bypass)"),
            @"Stereo tape-style delay after Post-FX Compressor (mix 0% is exact bypass).",
            4, @"delay");
  }
  {
    const bool spatialOn = rackOn(NAMRig::Rack::Spatial);
    const bool reverbOn = rackOn(NAMRig::Rack::Reverb);
    const float roomMix = s.stereoControls[1];
    const float plateMix = s.fxControls[7];
    const bool roomActive = spatialOn && roomMix > 0.05f;
    const bool plateActive = reverbOn && plateMix > 0.05f;
    NSString* detail = (!roomActive && !plateActive)
        ? ((!spatialOn && !reverbOn) ? @"Bypassed (Racks OFF)" : @"Mix 0% (Bypass)")
        : [NSString stringWithFormat:@"Room %@ · Plate %@",
              roomActive ? [NSString stringWithFormat:@"%.0f%%", roomMix] : @"OFF",
              plateActive ? [NSString stringWithFormat:@"%.0f%% (Dec %.0f%%)", plateMix, s.fxControls[8]] : @"OFF"];
    addStep((roomActive || plateActive) ? State::Active : ((reverbOn || spatialOn) ? State::Standby : State::Bypassed),
            @"Room & Plate Reverb", detail,
            @"Diffused true-stereo early-reflection Room (Spatial rack) + Quad-LFO Dattorro Plate Reverb tank (Reverb rack).",
            4, (!plateActive && roomActive) ? @"spatial" : @"reverb");
  }

  // ---- 6. MASTER & HARDWARE OUTPUT ----
  addSection(@"MASTER & HARDWARE OUTPUT");
  addTap(State::Standby,
         @"Tuner Tone & Metronome Mix",
         @"Mixed post-output-trim (audible even when guitar is muted)",
         @"Reference tuner sine wave and practice metronome clicks sum after Output Level Trim and before Master Output Limiter.",
         4, @"tuner");
  {
    const float ceilDb = s.masterOutputControls[0];
    const float bal = s.masterOutputControls[1];
    const bool active = ceilDb < -0.05f || std::fabs(bal) > 0.5f;
    NSString* detail = active
        ? [NSString stringWithFormat:@"Ceiling %.1f dBFS · Bal %+.0f%%%@",
              ceilDb, bal, s.rateAdapted ? @" (post Rate Adapter Out)" : @""]
        : [NSString stringWithFormat:@"Bypass (0.0 dBFS · Center)%@",
              s.rateAdapted ? @" · Rate Adapter Out" : @""];
    addStep(active ? State::Active : State::Standby,
            @"Master Output Limiter & Balance", detail,
            @"Final stereo balance and 4x true-peak sample limiter (runs after HostRateAdapter output resampler when 44.1 kHz-family rate-adapted).",
            4, @"main");
  }
  addStep(State::Active,
          @"Standalone Safety Guard & Recording Tap",
          @"−0.15 dBFS Headroom Guard → Speaker-Flat WAV / Riff Tap",
          @"Protects hardware output from >−0.15 dBFS inter-sample peaks, then taps speaker-flat stereo audio for WAV Output Recording and Riff Recorder.",
          4, @"main");
  {
    const int hp = s.headphoneMode;
    const bool hpOn = hp != NAMRig::HeadphoneMonitor::kOff;
    addStep(hpOn ? State::Active : State::Standby,
            @"Headphone Monitoring Mode → Out",
            [NSString stringWithFormat:@"%s → %@",
                  NAMRig::HeadphoneMonitor::modeTitle(hp),
                  compactDeviceTitle(s.outputDeviceName)],
            @"Live hardware monitor output ONLY (runs strictly after WAV & Riff Recorder taps): binaural crossfeed, Haas room reflections, and speaker-in-room EQ.",
            4, @"main");
  }

  if (outActiveCount) *outActiveCount = active;
  if (outStepCount) *outStepCount = step;
  return nodes;
}

static NSString* formatSignalChainFlowText(const StandaloneHost::SignalChainSnapshot& s) {
  int activeCount = 0;
  int stepCount = 0;
  const auto nodes = buildSignalChainNodes(s, &activeCount, &stepCount);
  NSMutableString* out = [NSMutableString string];
  [out appendFormat:@"Axe FX Signal Chain (%.1f kHz%s · %zuT · +%.1f dBu Cal · %d/%d Active)\n",
                    s.hostSampleRate / 1000.0,
                    s.rateAdapted ? "→48k" : "",
                    s.activeThreads,
                    s.inputCalibrationDbu,
                    activeCount,
                    stepCount];
  NSMutableArray<NSString*>* compactFlow = [NSMutableArray array];
  for (const auto& n : nodes) {
    if (n.kind == SignalChainNode::Kind::Section) {
      [out appendFormat:@"\n[%@]\n", n.title];
    } else if (n.kind == SignalChainNode::Kind::Tap) {
      [out appendFormat:@"  ↳ %@ — %@\n", n.title, n.detail];
    } else {
      const char* mark = n.state == SignalChainNode::State::Active ? "●"
                       : (n.state == SignalChainNode::State::Standby ? "◐" : "○");
      [out appendFormat:@"  %02d %s %@ — %@\n", n.stepNumber, mark, n.title, n.detail];
      if (n.state == SignalChainNode::State::Active) {
        [compactFlow addObject:n.title];
      }
    }
  }
  if (compactFlow.count > 0) {
    [out appendFormat:@"\nActive Flow:\n%@\n", [compactFlow componentsJoinedByString:@" → "]];
  }
  return out;
}

@interface StandaloneAppDelegate : NSObject <NSApplicationDelegate, NSWindowDelegate, NSMenuDelegate>
@end

@implementation StandaloneAppDelegate {
  NSWindow* _window;
  NSView* _pluginHostView;
  NSPopUpButton* _audioPopup;
  NSMenu* _mcPillMenu;
  NSMenu* _appMenu;
  NSMenu* _appAudioSubmenu;
  NSMenu* _appCalibrationSubmenu;
  NSMenu* _appHeadphoneSubmenu;
  NSMenu* _appSignalChainSubmenu;
  NSMenuItem* _appHeadphoneToggleItem;
  int _lastActiveHeadphoneMode;
  StandaloneAnimatedAmpView* _dockAmpView;
  std::unique_ptr<StandaloneHost> _host;
}

- (NSString*)audioSummaryTitle {
  if (!_host) return @"Audio I/O · 48k / 128";
  NSString* inShort = compactDeviceTitle(_host->activeInputDeviceName());
  NSString* outShort = compactDeviceTitle(_host->activeOutputDeviceName());
  const int ch = _host->inputChannel();
  NSString* chTag = (_host->activeInputChannelCount() > 1)
      ? (ch < 0 ? @" 1+2" : [NSString stringWithFormat:@" %d", ch + 1])
      : @"";
  const int outCh = _host->outputChannel();
  NSString* outChTag = @" 1+2";
  if (outCh >= 0) {
    outChTag = [NSString stringWithFormat:@" %d", outCh + 1];
  } else if (outCh <= -100) {
    const int p = -(outCh + 100);
    outChTag = [NSString stringWithFormat:@" %d+%d", p * 2 + 1, p * 2 + 2];
  }
  const double khz = _host->sampleRate() / 1000.0;
  NSString* khzStr = (std::fabs(khz - std::round(khz)) < 0.05)
      ? [NSString stringWithFormat:@"%.0fk", khz]
      : [NSString stringWithFormat:@"%.1fk", khz];
  NSString* hpSuffix = (_host->headphoneMode() != NAMRig::HeadphoneMonitor::kOff)
      ? [NSString stringWithFormat:@" · HP (%s)",
                                   NAMRig::HeadphoneMonitor::modeShortBadge(_host->headphoneMode())]
      : @"";
  // Same interface both ways: don't repeat the device name (full names are in the tooltip).
  if ([inShort isEqualToString:outShort]) {
    return [NSString stringWithFormat:@"%@%@ ▸%@ · %@/%u%@",
                                      inShort, chTag, outChTag, khzStr, _host->bufferSize(), hpSuffix];
  }
  return [NSString stringWithFormat:@"%@%@ ▸ %@%@ · %@/%u%@",
                                    inShort, chTag, outShort, outChTag, khzStr, _host->bufferSize(), hpSuffix];
}

- (void)populateAudioMenu:(NSMenu*)menu includeTitleItem:(BOOL)includeTitleItem {
  if (!menu || !_host) return;
  [menu removeAllItems];
  menu.autoenablesItems = NO;

  if (includeTitleItem) {
    NSMenuItem* titleItem = [[NSMenuItem alloc] initWithTitle:[self audioSummaryTitle]
                                                       action:NULL
                                                keyEquivalent:@""];
    [menu addItem:titleItem];
  }

  const auto devices = enumerateAudioDevices();
  const AudioDeviceID defInID = defaultAudioDeviceID(true);
  const AudioDeviceID defOutID = defaultAudioDeviceID(false);
  std::string defInName = "System Default";
  std::string defOutName = "System Default";
  for (const auto& d : devices) {
    if (d.deviceID == defInID && d.inputChannels > 0) defInName = d.name;
    if (d.deviceID == defOutID && d.outputChannels > 0) defOutName = d.name;
  }

  auto addHeader = ^(NSString* text) {
    NSMenuItem* hdr = [[NSMenuItem alloc] initWithTitle:text action:NULL keyEquivalent:@""];
    hdr.enabled = NO;
    NSDictionary* attrs = @{
      NSFontAttributeName: [NSFont systemFontOfSize:10.0 weight:NSFontWeightBold],
      NSForegroundColorAttributeName: [NSColor secondaryLabelColor],
    };
    hdr.attributedTitle = [[NSAttributedString alloc] initWithString:text attributes:attrs];
    [menu addItem:hdr];
  };

  // 1. INPUT DEVICE
  addHeader(@"INPUT DEVICE");
  {
    NSString* defTitle = [NSString stringWithFormat:@"System Default (%s)", defInName.c_str()];
    NSMenuItem* defItem = [[NSMenuItem alloc] initWithTitle:defTitle
                                                     action:@selector(selectInputDevice:)
                                              keyEquivalent:@""];
    defItem.target = self;
    defItem.representedObject = @"";
    defItem.state = _host->inputDeviceUID().empty() ? NSControlStateValueOn : NSControlStateValueOff;
    [menu addItem:defItem];

    for (const auto& d : devices) {
      if (d.inputChannels == 0) continue;
      NSString* title = [NSString stringWithFormat:@"%s (%u in)", d.name.c_str(), d.inputChannels];
      NSMenuItem* item = [[NSMenuItem alloc] initWithTitle:title
                                                    action:@selector(selectInputDevice:)
                                             keyEquivalent:@""];
      item.target = self;
      item.representedObject = [NSString stringWithUTF8String:d.uid.c_str()];
      item.state = (_host->inputDeviceUID() == d.uid) ? NSControlStateValueOn : NSControlStateValueOff;
      [menu addItem:item];
    }
  }

  // 2. INPUT SOURCE / CHANNEL
  [menu addItem:[NSMenuItem separatorItem]];
  addHeader(@"INPUT SOURCE / CHANNEL");
  {
    const auto& chNames = _host->activeInputChannelNames();
    const uint32_t chCount = std::max<uint32_t>(1u, _host->activeInputChannelCount());
    const int activeCh = _host->inputChannel();
    const uint32_t limit = std::min<uint32_t>(chCount, kMaxInputChannels);
    for (uint32_t ch = 0; ch < limit; ++ch) {
      NSString* title = (ch < chNames.size())
          ? [NSString stringWithUTF8String:chNames[ch].c_str()]
          : [NSString stringWithFormat:@"Input %u", ch + 1];
      NSMenuItem* item = [[NSMenuItem alloc] initWithTitle:title
                                                    action:@selector(selectInputChannel:)
                                             keyEquivalent:@""];
      item.target = self;
      item.tag = static_cast<NSInteger>(ch);
      item.state = (activeCh == static_cast<int>(ch)) ? NSControlStateValueOn : NSControlStateValueOff;
      [menu addItem:item];
    }
    if (chCount >= 2) {
      NSMenuItem* stereoItem = [[NSMenuItem alloc] initWithTitle:@"Input 1 + 2 (Stereo Sum)"
                                                          action:@selector(selectInputChannel:)
                                                   keyEquivalent:@""];
      stereoItem.target = self;
      stereoItem.tag = -1;
      stereoItem.state = (activeCh < 0) ? NSControlStateValueOn : NSControlStateValueOff;
      [menu addItem:stereoItem];
    }
  }

  // 3. OUTPUT DEVICE
  [menu addItem:[NSMenuItem separatorItem]];
  addHeader(@"OUTPUT DEVICE");
  {
    NSString* defTitle = [NSString stringWithFormat:@"System Default (%s)", defOutName.c_str()];
    NSMenuItem* defItem = [[NSMenuItem alloc] initWithTitle:defTitle
                                                     action:@selector(selectOutputDevice:)
                                              keyEquivalent:@""];
    defItem.target = self;
    defItem.representedObject = @"";
    defItem.state = _host->outputDeviceUID().empty() ? NSControlStateValueOn : NSControlStateValueOff;
    [menu addItem:defItem];

    for (const auto& d : devices) {
      if (d.outputChannels == 0) continue;
      NSString* title = [NSString stringWithFormat:@"%s (%u out)", d.name.c_str(), d.outputChannels];
      NSMenuItem* item = [[NSMenuItem alloc] initWithTitle:title
                                                    action:@selector(selectOutputDevice:)
                                             keyEquivalent:@""];
      item.target = self;
      item.representedObject = [NSString stringWithUTF8String:d.uid.c_str()];
      item.state = (_host->outputDeviceUID() == d.uid) ? NSControlStateValueOn : NSControlStateValueOff;
      [menu addItem:item];
    }
  }

  // 4. OUTPUT SOURCE / CHANNEL
  [menu addItem:[NSMenuItem separatorItem]];
  addHeader(@"OUTPUT SOURCE / CHANNEL");
  {
    const auto& outNames = _host->activeOutputChannelNames();
    const uint32_t outCount = std::max<uint32_t>(2u, _host->activeOutputChannelCount());
    const int activeOutCh = _host->outputChannel();
    const uint32_t limit = std::min<uint32_t>(outCount, kMaxInputChannels);
    for (uint32_t ch = 0; ch < limit; ++ch) {
      NSString* title = (ch < outNames.size())
          ? [NSString stringWithUTF8String:outNames[ch].c_str()]
          : [NSString stringWithFormat:@"Output %u", ch + 1];
      NSMenuItem* item = [[NSMenuItem alloc] initWithTitle:title
                                                    action:@selector(selectOutputChannel:)
                                             keyEquivalent:@""];
      item.target = self;
      item.tag = static_cast<NSInteger>(ch);
      item.state = (activeOutCh == static_cast<int>(ch)) ? NSControlStateValueOn : NSControlStateValueOff;
      [menu addItem:item];
    }
    NSMenuItem* stereoOutItem = [[NSMenuItem alloc] initWithTitle:@"Output 1 + 2 (Stereo Out)"
                                                           action:@selector(selectOutputChannel:)
                                                    keyEquivalent:@""];
    stereoOutItem.target = self;
    stereoOutItem.tag = -1;
    stereoOutItem.state = (activeOutCh == -1) ? NSControlStateValueOn : NSControlStateValueOff;
    [menu addItem:stereoOutItem];

    NSMenuItem* dualMonoOutItem = [[NSMenuItem alloc] initWithTitle:@"Output 1 + 2 (Dual Mono)"
                                                             action:@selector(selectOutputChannel:)
                                                      keyEquivalent:@""];
    dualMonoOutItem.target = self;
    dualMonoOutItem.tag = -2;
    dualMonoOutItem.state = (activeOutCh == -2) ? NSControlStateValueOn : NSControlStateValueOff;
    [menu addItem:dualMonoOutItem];

    for (uint32_t pair = 1; pair * 2 + 1 < limit; ++pair) {
      NSString* pairTitle = [NSString stringWithFormat:@"Output %u + %u (Stereo Out)",
                                                       pair * 2 + 1, pair * 2 + 2];
      NSMenuItem* pairItem = [[NSMenuItem alloc] initWithTitle:pairTitle
                                                        action:@selector(selectOutputChannel:)
                                                 keyEquivalent:@""];
      pairItem.target = self;
      const int pairTag = -100 - static_cast<int>(pair);
      pairItem.tag = pairTag;
      pairItem.state = (activeOutCh == pairTag) ? NSControlStateValueOn : NSControlStateValueOff;
      [menu addItem:pairItem];
    }
  }

  // 5. SAMPLE RATE (kHz)
  [menu addItem:[NSMenuItem separatorItem]];
  addHeader(@"SAMPLE RATE");
  {
    const double kRates[] = {44100.0, 48000.0, 88200.0, 96000.0, 176400.0, 192000.0};
    for (double r : kRates) {
      NSString* title = [NSString stringWithFormat:@"%.1f kHz (%.0f Hz)", r / 1000.0, r];
      NSMenuItem* item = [[NSMenuItem alloc] initWithTitle:title
                                                    action:@selector(selectSampleRate:)
                                             keyEquivalent:@""];
      item.target = self;
      item.representedObject = @(r);
      item.state = (std::fabs(_host->sampleRate() - r) < 1.0)
                       ? NSControlStateValueOn
                       : NSControlStateValueOff;
      [menu addItem:item];
    }
  }

  // 6. BUFFER SIZE
  [menu addItem:[NSMenuItem separatorItem]];
  addHeader(@"BUFFER SIZE");
  {
    const uint32_t kBuffers[] = {32, 64, 128, 256, 512, 1024, 2048};
    const double sr = _host->sampleRate() > 0.0 ? _host->sampleRate() : 48000.0;
    for (uint32_t buf : kBuffers) {
      const double latencyMs = (static_cast<double>(buf) / sr) * 1000.0;
      NSString* title = [NSString stringWithFormat:@"%u samples (%.1f ms)", buf, latencyMs];
      NSMenuItem* item = [[NSMenuItem alloc] initWithTitle:title
                                                    action:@selector(selectBufferSize:)
                                             keyEquivalent:@""];
      item.target = self;
      item.tag = static_cast<NSInteger>(buf);
      item.state = (_host->bufferSize() == buf) ? NSControlStateValueOn : NSControlStateValueOff;
      [menu addItem:item];
    }
  }

  // 7a. MULTICORE THREAD POOL (LIVE A/B)
  [menu addItem:[NSMenuItem separatorItem]];
  addHeader(@"MULTICORE THREAD POOL (A/B)");
  [self appendMulticoreItemsToMenu:menu];

  // 7b. INTERFACE INPUT CALIBRATION (dBu)
  [menu addItem:[NSMenuItem separatorItem]];
  addHeader(@"INTERFACE INPUT CALIBRATION (dBu)");
  {
    const float curCalDbu = NAMRig::EngineMode::requestedInputCalibrationDbu();
    struct CalEntry {
      float dbu;
      NSString* title;
    };
    const CalEntry kCals[] = {
      {8.5f,  @"+8.5 dBu  (Audient iD4 / iD14 / iD24 Inst)"},
      {9.0f,  @"+9.0 dBu  (SSL 2 / 2+ Inst)"},
      {10.0f, @"+10.0 dBu (MOTU M2 / M4 Inst)"},
      {12.0f, @"+12.0 dBu (Scarlett 4th Gen / RME / NAM Default)"},
      {12.5f, @"+12.5 dBu (Scarlett 3rd Gen Inst)"},
      {13.0f, @"+13.0 dBu (UAD Volt / PreSonus Inst)"},
      {15.0f, @"+15.0 dBu (High-Headroom Inst / Active DI)"},
      {18.0f, @"+18.0 dBu (Apollo Hi-Z / Line / Reamp)"},
    };
    for (const auto& c : kCals) {
      NSMenuItem* item = [[NSMenuItem alloc] initWithTitle:c.title
                                                    action:@selector(selectInputCalibrationDbu:)
                                             keyEquivalent:@""];
      item.target = self;
      item.representedObject = @(c.dbu);
      item.state = (std::fabs(curCalDbu - c.dbu) < 0.05f)
                       ? NSControlStateValueOn
                       : NSControlStateValueOff;
      [menu addItem:item];
    }
  }

  // 7c. HEADPHONE MONITORING MODE (LIVE MONITOR ONLY)
  [menu addItem:[NSMenuItem separatorItem]];
  addHeader(@"HEADPHONE MONITORING MODE (⌥⌘H)");
  [self appendHeadphoneItemsToMenu:menu includeSeparatorsAndNote:NO];

  // 8. PROFILER
  [menu addItem:[NSMenuItem separatorItem]];
  addHeader(@"DSP PERFORMANCE PROFILER");
  {
    NSMenuItem* profItem = [[NSMenuItem alloc] initWithTitle:@"Profile Active Preset…"
                                                      action:@selector(profileActivePresetAction:)
                                               keyEquivalent:@""];
    profItem.target = self;
    [menu addItem:profItem];

    NSMenuItem* profAllItem = [[NSMenuItem alloc] initWithTitle:@"Profile All Presets…"
                                                         action:@selector(profileAllPresetsAction:)
                                                  keyEquivalent:@""];
    profAllItem.target = self;
    [menu addItem:profAllItem];
  }
}

- (void)appendMulticoreItemsToMenu:(NSMenu*)menu {
  const size_t totalHelpers = _host ? _host->totalMulticoreHelpers() : 0;
  const size_t wideThreads = totalHelpers + 1;
  const auto curMode = _host ? _host->multicoreMode() : StandaloneHost::MulticoreMode::Wide;

  struct McEntry {
    StandaloneHost::MulticoreMode mode;
    NSString* title;
    NSString* tip;
    BOOL enabled;
  };
  NSString* wideTitle = totalHelpers > StandaloneHost::kLegacyMulticoreHelpers
      ? [NSString stringWithFormat:@"Wide Pool — %zu Threads (New / Auto)", wideThreads]
      : (totalHelpers > 0
             ? [NSString stringWithFormat:@"Multicore Pool — %zu Threads (Auto)", wideThreads]
             : @"Multicore Pool (Unavailable)");
  const BOOL hasWideSplit = totalHelpers > StandaloneHost::kLegacyMulticoreHelpers;
  NSString* legacyTitle = hasWideSplit
      ? @"Legacy Pool — 4 Threads (Old / 3 Helpers)"
      : @"Legacy Pool — 4 Threads (Same as Auto)";
  const McEntry kEntries[] = {
    {StandaloneHost::MulticoreMode::Wide, wideTitle,
     @"Use all available audio workgroup helper threads (spans both P-core clusters for True 16x/32x).",
     totalHelpers > 0},
    {StandaloneHost::MulticoreMode::Legacy, legacyTitle,
     @"Cap helper dispatch to 3 helpers (4 threads total) to A/B test against the legacy single-cluster pool.",
     hasWideSplit},
    {StandaloneHost::MulticoreMode::Serial, @"Serial — 1 Thread (Single Core)",
     @"Pause helper dispatch live and run all model phases on the audio callback thread.",
     totalHelpers > 0},
  };
  for (const auto& e : kEntries) {
    NSMenuItem* item = [[NSMenuItem alloc] initWithTitle:e.title
                                                  action:@selector(selectMulticoreMode:)
                                           keyEquivalent:@""];
    item.target = self;
    item.tag = static_cast<NSInteger>(e.mode);
    item.toolTip = e.tip;
    item.enabled = e.enabled;
    const BOOL checked = (totalHelpers == 0)
        ? (e.mode == StandaloneHost::MulticoreMode::Serial)
        : (curMode == e.mode || (!hasWideSplit && curMode == StandaloneHost::MulticoreMode::Legacy &&
                                 e.mode == StandaloneHost::MulticoreMode::Wide));
    item.state = checked ? NSControlStateValueOn : NSControlStateValueOff;
    [menu addItem:item];
  }
}

- (void)populateMulticoreMenu:(NSMenu*)menu {
  [menu removeAllItems];
  menu.autoenablesItems = NO;
  NSMenuItem* hdr = [[NSMenuItem alloc] initWithTitle:@"Multicore Thread Pool (Live A/B · ⇧⌘M)"
                                               action:NULL
                                        keyEquivalent:@""];
  hdr.enabled = NO;
  [menu addItem:hdr];
  [menu addItem:[NSMenuItem separatorItem]];
  [self appendMulticoreItemsToMenu:menu];
}

- (void)populateCalibrationMenu:(NSMenu*)menu {
  [menu removeAllItems];
  menu.autoenablesItems = NO;

  const float curCalDbu = NAMRig::EngineMode::requestedInputCalibrationDbu();
  struct CalEntry {
    float dbu;
    NSString* title;
  };
  const CalEntry kCals[] = {
    {8.5f,  @"+8.5 dBu  (Audient iD4 / iD14 / iD24 Inst)"},
    {9.0f,  @"+9.0 dBu  (SSL 2 / 2+ Inst)"},
    {10.0f, @"+10.0 dBu (MOTU M2 / M4 Inst)"},
    {12.0f, @"+12.0 dBu (Scarlett 4th Gen / RME / NAM Default)"},
    {12.5f, @"+12.5 dBu (Scarlett 3rd Gen Inst)"},
    {13.0f, @"+13.0 dBu (UAD Volt / PreSonus Inst)"},
    {15.0f, @"+15.0 dBu (High-Headroom Inst / Active DI)"},
    {18.0f, @"+18.0 dBu (Apollo Hi-Z / Line / Reamp)"},
  };
  for (const auto& c : kCals) {
    NSMenuItem* item = [[NSMenuItem alloc] initWithTitle:c.title
                                                  action:@selector(selectInputCalibrationDbu:)
                                           keyEquivalent:@""];
    item.target = self;
    item.representedObject = @(c.dbu);
    item.toolTip = @"Match your audio interface's 0 dBFS instrument-input headroom to NAM model input_level_dbu.";
    item.state = (std::fabs(curCalDbu - c.dbu) < 0.05f)
                     ? NSControlStateValueOn
                     : NSControlStateValueOff;
    [menu addItem:item];
  }
}

- (void)appendHeadphoneItemsToMenu:(NSMenu*)menu includeSeparatorsAndNote:(BOOL)includeSeparatorsAndNote {
  using HM = NAMRig::HeadphoneMonitor;
  const int curMode = _host ? _host->headphoneMode() : HM::kOff;

  struct HpEntry {
    int mode;
    NSString* title;
    NSString* tip;
  };
  const HpEntry kEntries[] = {
    {HM::kOff,
     @"Off (Active Speakers)",
     @"Bypass headphone spatializer — bit-exact flat output for active studio monitors."},
    {HM::kOpenBackNearfield,
     @"Open-Back — Studio Nearfields",
     @"±30° calibrated studio monitors in a treated control room: 265 µs binaural crossfeed, 1.9–12 ms Haas reflections, +2.8 dB <92 Hz open-back boundary thump, and 3.65 kHz ear-canal de-glare."},
    {HM::kOpenBackAmpInRoom,
     @"Open-Back — Amp in the Room",
     @"Standing 6–8 ft in front of a real cabinet in a wood tracking room: 310 µs crossfeed, richer 2.5–17 ms wood reflections, +3.4 dB floor-coupled 4x12 knock, and off-axis cone smoothness."},
    {HM::kClosedBackIem,
     @"Closed-Back / IEMs",
     @"Binaural nearfield crossfeed, 1.9–12 ms Haas externalization, -0.9 dB 215 Hz cup-boxiness trim, and pinna de-glare without extra sub-bass boost."},
  };

  for (size_t idx = 0; idx < sizeof(kEntries) / sizeof(kEntries[0]); ++idx) {
    const auto& e = kEntries[idx];
    if (includeSeparatorsAndNote && idx == 1) {
      [menu addItem:[NSMenuItem separatorItem]];
    }
    NSMenuItem* item = [[NSMenuItem alloc] initWithTitle:e.title
                                                  action:@selector(selectHeadphoneModeAction:)
                                           keyEquivalent:@""];
    item.target = self;
    item.tag = e.mode;
    item.toolTip = e.tip;
    item.state = (curMode == e.mode) ? NSControlStateValueOn : NSControlStateValueOff;
    [menu addItem:item];
  }

  if (includeSeparatorsAndNote) {
    [menu addItem:[NSMenuItem separatorItem]];
    NSMenuItem* noteItem = [[NSMenuItem alloc]
        initWithTitle:@"Live Hardware Output Only — WAV Recordings Stay Speaker-Flat"
               action:NULL
        keyEquivalent:@""];
    noteItem.enabled = NO;
    [menu addItem:noteItem];
  }
}

- (void)populateHeadphoneMenu:(NSMenu*)menu {
  [menu removeAllItems];
  menu.autoenablesItems = NO;
  [self appendHeadphoneItemsToMenu:menu includeSeparatorsAndNote:YES];
}

- (void)updateHeadphoneToggleMenuItem {
  if (!_appHeadphoneToggleItem) return;
  const int curMode = _host ? _host->headphoneMode() : NAMRig::HeadphoneMonitor::kOff;
  _appHeadphoneToggleItem.state =
      (curMode != NAMRig::HeadphoneMonitor::kOff) ? NSControlStateValueOn : NSControlStateValueOff;
  _appHeadphoneToggleItem.title = [NSString stringWithFormat:
      @"A/B Toggle Headphone Mode (%s)",
      NAMRig::HeadphoneMonitor::modeShortBadge(curMode)];
}

- (void)applyHeadphoneMode:(int)mode {
  const int clamped = NAMRig::HeadphoneMonitor::clampMode(mode);
  NSUserDefaults* defs = [NSUserDefaults standardUserDefaults];
  if (clamped != NAMRig::HeadphoneMonitor::kOff) {
    _lastActiveHeadphoneMode = clamped;
    [defs setInteger:clamped forKey:@"NAMWorkstationHeadphoneMonitorLastActiveMode"];
  }
  if (_host) {
    _host->setHeadphoneMode(clamped);
  }
  [defs setInteger:clamped forKey:@"NAMWorkstationHeadphoneMonitorMode"];
  [self refreshAudioMenusAndTitle];
}

- (void)selectHeadphoneModeAction:(NSMenuItem*)sender {
  [self applyHeadphoneMode:static_cast<int>(sender.tag)];
}

- (void)toggleHeadphoneModeABAction:(id)sender {
  (void)sender;
  const int curMode = _host ? _host->headphoneMode() : NAMRig::HeadphoneMonitor::kOff;
  if (curMode != NAMRig::HeadphoneMonitor::kOff) {
    _lastActiveHeadphoneMode = curMode;
    [self applyHeadphoneMode:NAMRig::HeadphoneMonitor::kOff];
  } else {
    const int restore = (_lastActiveHeadphoneMode > NAMRig::HeadphoneMonitor::kOff &&
                         _lastActiveHeadphoneMode < NAMRig::HeadphoneMonitor::kModeCount)
        ? _lastActiveHeadphoneMode
        : static_cast<int>(NAMRig::HeadphoneMonitor::kOpenBackNearfield);
    [self applyHeadphoneMode:restore];
  }
}

- (void)refreshAudioMenusAndTitle {
  if (_audioPopup) {
    [self populateAudioMenu:_audioPopup.menu includeTitleItem:YES];
    [_audioPopup setTitle:[self audioSummaryTitle]];
    const double sr = _host ? _host->sampleRate() : 48000.0;
    const uint32_t buf = _host ? _host->bufferSize() : 128u;
    const double ms = (sr > 0.0) ? (static_cast<double>(buf) / sr) * 1000.0 : 0.0;
    const int hpMode = _host ? _host->headphoneMode() : 0;
    _audioPopup.toolTip = [NSString stringWithFormat:
        @"Audio I/O & Engine Settings — Input: %s → Output: %s · %.1f kHz · %u samples (%.1f ms) · Headphone Mode: %s. "
        @"Click to change input/output devices, channels, sample rate, buffer size, input calibration (dBu), or Headphone Monitoring Mode (⌥⌘H).",
        _host ? _host->activeInputDeviceName().c_str() : "Default",
        _host ? _host->activeOutputDeviceName().c_str() : "Default",
        sr / 1000.0, buf, ms,
        NAMRig::HeadphoneMonitor::modeTitle(hpMode)];
  }
  if (_appAudioSubmenu) {
    [self populateAudioMenu:_appAudioSubmenu includeTitleItem:NO];
  }
  if (_appCalibrationSubmenu) {
    [self populateCalibrationMenu:_appCalibrationSubmenu];
  }
  if (_appHeadphoneSubmenu) {
    [self populateHeadphoneMenu:_appHeadphoneSubmenu];
  }
  if (_appSignalChainSubmenu) {
    [self populateSignalChainMenu:_appSignalChainSubmenu];
  }
  [self updateHeadphoneToggleMenuItem];
  if (_host) {
    _host->updateMulticoreDisplay();
  }
}

- (void)populateSignalChainMenu:(NSMenu*)menu {
  if (!menu) return;
  [menu removeAllItems];
  menu.autoenablesItems = NO;

  if (!_host) {
    NSMenuItem* empty = [[NSMenuItem alloc] initWithTitle:@"Engine Not Running" action:NULL keyEquivalent:@""];
    empty.enabled = NO;
    [menu addItem:empty];
    return;
  }

  const auto snapshot = _host->signalChainSnapshot();
  int activeCount = 0;
  int stepCount = 0;
  const auto nodes = buildSignalChainNodes(snapshot, &activeCount, &stepCount);

  NSString* headerSummary = [NSString stringWithFormat:
      @"Signal Chain (Exact DSP Order) · %.1f kHz%s · %zuT · +%.1f dBu · %d/%d Active",
      snapshot.hostSampleRate / 1000.0,
      snapshot.rateAdapted ? "→48k" : "",
      snapshot.activeThreads,
      snapshot.inputCalibrationDbu,
      activeCount,
      stepCount];
  NSMenuItem* summaryItem = [[NSMenuItem alloc] initWithTitle:headerSummary action:NULL keyEquivalent:@""];
  summaryItem.enabled = NO;
  summaryItem.attributedTitle = [[NSAttributedString alloc]
      initWithString:headerSummary
          attributes:@{
            NSFontAttributeName: [NSFont systemFontOfSize:11.0 weight:NSFontWeightSemibold],
            NSForegroundColorAttributeName: [NSColor secondaryLabelColor],
          }];
  summaryItem.toolTip = @"Complete live audio signal flow from Audio Input to Hardware Output. Click any stage to jump to it in the window.";
  [menu addItem:summaryItem];

  NSFont* monoFont = [NSFont monospacedDigitSystemFontOfSize:11.0 weight:NSFontWeightMedium];
  NSFont* titleActiveFont = [NSFont systemFontOfSize:12.5 weight:NSFontWeightSemibold];
  NSFont* titleDimFont = [NSFont systemFontOfSize:12.5 weight:NSFontWeightRegular];
  NSFont* detailFont = [NSFont systemFontOfSize:11.5 weight:NSFontWeightRegular];
  NSFont* sectionFont = [NSFont systemFontOfSize:10.0 weight:NSFontWeightBold];

  for (const auto& node : nodes) {
    if (node.kind == SignalChainNode::Kind::Section) {
      [menu addItem:[NSMenuItem separatorItem]];
      NSMenuItem* hdr = [[NSMenuItem alloc] initWithTitle:node.title action:NULL keyEquivalent:@""];
      hdr.enabled = NO;
      hdr.attributedTitle = [[NSAttributedString alloc]
          initWithString:node.title
              attributes:@{
                NSFontAttributeName: sectionFont,
                NSForegroundColorAttributeName: [NSColor secondaryLabelColor],
              }];
      [menu addItem:hdr];
      continue;
    }

    NSMutableAttributedString* attr = [[NSMutableAttributedString alloc] init];
    NSString* prefix = (node.kind == SignalChainNode::Kind::Tap)
        ? @"   ↳  "
        : [NSString stringWithFormat:@"%02d  ", node.stepNumber];
    [attr appendAttributedString:[[NSAttributedString alloc]
        initWithString:prefix
            attributes:@{
              NSFontAttributeName: monoFont,
              NSForegroundColorAttributeName: [NSColor tertiaryLabelColor],
            }]];

    NSString* dotStr = node.state == SignalChainNode::State::Active ? @"● "
                     : (node.state == SignalChainNode::State::Standby ? @"◐ " : @"○ ");
    NSColor* dotColor = node.state == SignalChainNode::State::Active ? [NSColor systemGreenColor]
                      : (node.state == SignalChainNode::State::Standby ? [NSColor systemOrangeColor]
                                                                       : [NSColor tertiaryLabelColor]);
    [attr appendAttributedString:[[NSAttributedString alloc]
        initWithString:dotStr
            attributes:@{
              NSFontAttributeName: [NSFont systemFontOfSize:10.5 weight:NSFontWeightRegular],
              NSForegroundColorAttributeName: dotColor,
            }]];

    const bool isActive = node.state == SignalChainNode::State::Active;
    const bool isBypassed = node.state == SignalChainNode::State::Bypassed;
    [attr appendAttributedString:[[NSAttributedString alloc]
        initWithString:node.title
            attributes:@{
              NSFontAttributeName: isActive ? titleActiveFont : titleDimFont,
              NSForegroundColorAttributeName: isBypassed ? [NSColor secondaryLabelColor] : [NSColor labelColor],
            }]];

    if (node.detail.length > 0) {
      [attr appendAttributedString:[[NSAttributedString alloc]
          initWithString:[NSString stringWithFormat:@"  —  %@", node.detail]
              attributes:@{
                NSFontAttributeName: detailFont,
                NSForegroundColorAttributeName: isBypassed ? [NSColor tertiaryLabelColor] : [NSColor secondaryLabelColor],
              }]];
    }

    NSMenuItem* item = [[NSMenuItem alloc] initWithTitle:node.title
                                                  action:@selector(selectSignalChainNode:)
                                           keyEquivalent:@""];
    item.target = self;
    item.enabled = YES;
    item.attributedTitle = attr;
    item.toolTip = node.toolTip;
    item.representedObject = @{
      @"stage": @(node.navStage),
      @"module": node.navModule ?: @"main",
    };
    [menu addItem:item];
  }

  [menu addItem:[NSMenuItem separatorItem]];
  NSMenuItem* copyItem = [[NSMenuItem alloc] initWithTitle:@"Copy Signal Chain Flow to Clipboard"
                                                    action:@selector(copySignalChainAction:)
                                             keyEquivalent:@""];
  copyItem.target = self;
  copyItem.toolTip = @"Copy the complete ordered DSP signal chain and active flow summary to the clipboard.";
  [menu addItem:copyItem];
}

- (void)selectSignalChainNode:(NSMenuItem*)sender {
  if (![sender.representedObject isKindOfClass:[NSDictionary class]]) return;
  NSDictionary* info = (NSDictionary*)sender.representedObject;
  NSNumber* stageNum = info[@"stage"];
  NSString* moduleKey = [info[@"module"] isKindOfClass:[NSString class]] ? info[@"module"] : @"main";
  const NSInteger stage = stageNum ? stageNum.integerValue : -1;
  navigateToSignalChainTargetInActiveRig(stage, moduleKey);
  if (_window) {
    [_window makeKeyAndOrderFront:nil];
  }
}

- (void)copySignalChainAction:(id)sender {
  (void)sender;
  if (!_host) return;
  NSString* flowText = formatSignalChainFlowText(_host->signalChainSnapshot());
  NSPasteboard* pb = [NSPasteboard generalPasteboard];
  [pb clearContents];
  [pb setString:flowText forType:NSPasteboardTypeString];
}

- (void)menuNeedsUpdate:(NSMenu*)menu {
  if (menu == _appMenu) {
    [self updateHeadphoneToggleMenuItem];
  } else if (menu == _audioPopup.menu) {
    [self populateAudioMenu:menu includeTitleItem:YES];
  } else if (menu == _appAudioSubmenu) {
    [self populateAudioMenu:menu includeTitleItem:NO];
  } else if (menu == _appCalibrationSubmenu) {
    [self populateCalibrationMenu:menu];
  } else if (menu == _appHeadphoneSubmenu) {
    [self populateHeadphoneMenu:menu];
  } else if (menu == _appSignalChainSubmenu) {
    [self populateSignalChainMenu:menu];
  } else if (menu == _mcPillMenu) {
    [self populateMulticoreMenu:menu];
  }
}

- (void)selectInputCalibrationDbu:(NSMenuItem*)sender {
  if (![sender.representedObject respondsToSelector:@selector(floatValue)]) return;
  const float dbu = [sender.representedObject floatValue];
  NAMRig::EngineMode::requestInputCalibrationDbu(dbu);
  [[NSUserDefaults standardUserDefaults] setObject:@(NAMRig::EngineMode::requestedInputCalibrationDbu())
                                            forKey:@"NAMWorkstationInputCalibrationDbu"];
  [self refreshAudioMenusAndTitle];
}

- (void)selectInputDevice:(NSMenuItem*)sender {
  if (!_host) return;
  NSString* uidObj = [sender.representedObject isKindOfClass:[NSString class]]
                         ? sender.representedObject
                         : @"";
  NSString* err = nil;
  if (!_host->setInputDeviceUID([uidObj UTF8String] ?: "", &err) && err) {
    NSAlert* alert = [[NSAlert alloc] init];
    alert.messageText = @"Could Not Switch Input Device";
    alert.informativeText = err;
    [alert runModal];
  }
  [self refreshAudioMenusAndTitle];
}

- (void)selectInputChannel:(NSMenuItem*)sender {
  if (!_host) return;
  _host->setInputChannel(static_cast<int>(sender.tag));
  [self refreshAudioMenusAndTitle];
}

- (void)selectOutputDevice:(NSMenuItem*)sender {
  if (!_host) return;
  NSString* uidObj = [sender.representedObject isKindOfClass:[NSString class]]
                         ? sender.representedObject
                         : @"";
  NSString* err = nil;
  if (!_host->setOutputDeviceUID([uidObj UTF8String] ?: "", &err) && err) {
    NSAlert* alert = [[NSAlert alloc] init];
    alert.messageText = @"Could Not Switch Output Device";
    alert.informativeText = err;
    [alert runModal];
  }
  [self refreshAudioMenusAndTitle];
}

- (void)selectOutputChannel:(NSMenuItem*)sender {
  if (!_host) return;
  _host->setOutputChannel(static_cast<int>(sender.tag));
  [self refreshAudioMenusAndTitle];
}

- (void)selectSampleRate:(NSMenuItem*)sender {
  if (!_host || ![sender.representedObject respondsToSelector:@selector(doubleValue)]) return;
  const double rate = [sender.representedObject doubleValue];
  NSString* err = nil;
  if (!_host->setSampleRate(rate, &err) && err) {
    NSAlert* alert = [[NSAlert alloc] init];
    alert.messageText = @"Could Not Change Sample Rate";
    alert.informativeText = err;
    [alert runModal];
  }
  [self refreshAudioMenusAndTitle];
}

- (void)selectBufferSize:(NSMenuItem*)sender {
  if (!_host) return;
  const uint32_t buf = static_cast<uint32_t>(sender.tag);
  NSString* err = nil;
  if (!_host->setBufferSize(buf, &err) && err) {
    NSAlert* alert = [[NSAlert alloc] init];
    alert.messageText = @"Could Not Change Buffer Size";
    alert.informativeText = err;
    [alert runModal];
  }
  [self refreshAudioMenusAndTitle];
}

- (void)selectMulticoreMode:(NSMenuItem*)sender {
  if (!_host) return;
  const int raw = static_cast<int>(sender.tag);
  const auto mode = raw == 1 ? StandaloneHost::MulticoreMode::Legacy
                  : raw == 2 ? StandaloneHost::MulticoreMode::Serial
                             : StandaloneHost::MulticoreMode::Wide;
  _host->setMulticoreMode(mode);
  [self refreshAudioMenusAndTitle];
}

- (void)toggleMulticorePoolAction:(id)sender {
  (void)sender;
  if (!_host) return;
  _host->toggleMulticoreMode();
  [self refreshAudioMenusAndTitle];
}

extern void openAICopilotInActiveRig();

- (void)profileActivePresetAction:(id)sender {
  (void)sender;
  [RigStandaloneProfiler profileActivePresetWithParentWindow:_window];
}

- (void)profileAllPresetsAction:(id)sender {
  (void)sender;
  [RigStandaloneProfiler profileAllPresetsWithParentWindow:_window];
}

- (void)openAICopilotAction:(id)sender {
  (void)sender;
  openAICopilotInActiveRig();
}

- (void)toggleOutputRecordingAction:(id)sender {
  (void)sender;
  if (!_host) return;
  NSString* err = nil;
  _host->toggleOutputRecording(&err);
  if (err.length > 0) {
    NSAlert* alert = [[NSAlert alloc] init];
    alert.messageText = @"Could Not Start Output Recording";
    alert.informativeText = err;
    [alert runModal];
  }
}

- (void)revealOutputRecordingAction:(id)sender {
  (void)sender;
  if (!_host) return;
  _host->revealOutputRecordingInFinder();
}

- (void)loadDIWavAction:(id)sender {
  (void)sender;
  if (!_host) return;
  NSOpenPanel* panel = [NSOpenPanel openPanel];
  panel.allowedFileTypes = @[@"wav", @"aif", @"aiff", @"caf", @"flac", @"mp3", @"m4a"];
  panel.title = @"Load Clean DI WAV for A/B Testing";
  panel.message = @"Select a clean guitar DI audio file to loop through the live rig so you can A/B test presets with identical playing.";
  panel.prompt = @"Load & Loop DI";
  panel.canChooseDirectories = NO;
  panel.allowsMultipleSelection = NO;
  NSString* recDir = StandaloneHost::recordingsDirectoryPath();
  if (recDir.length > 0) {
    panel.directoryURL = [NSURL fileURLWithPath:recDir isDirectory:YES];
  }
  [panel beginSheetModalForWindow:_window completionHandler:^(NSModalResponse response) {
    if (response != NSModalResponseOK || !panel.URL || !self->_host) return;
    NSString* err = nil;
    if (!self->_host->loadDIPlaybackFromURL(panel.URL, true, &err) && err.length > 0) {
      NSAlert* alert = [[NSAlert alloc] init];
      alert.messageText = @"Could Not Load Clean DI Audio";
      alert.informativeText = err;
      [alert runModal];
    }
  }];
}

- (void)toggleDIPlaybackAction:(id)sender {
  (void)sender;
  if (!_host) return;
  if (_host->hasLoadedDIPlayback()) {
    _host->toggleDIPlayback();
  } else if (_host->hasLastSavedDIRecording()) {
    NSString* err = nil;
    if (!_host->useLastRecordedDI(&err) && err.length > 0) {
      NSAlert* alert = [[NSAlert alloc] init];
      alert.messageText = @"Could Not Play Last Clean DI";
      alert.informativeText = err;
      [alert runModal];
    }
  } else {
    [self loadDIWavAction:sender];
  }
}

- (void)useLastRecordedDIAction:(id)sender {
  (void)sender;
  if (!_host) return;
  NSString* err = nil;
  if (!_host->useLastRecordedDI(&err) && err.length > 0) {
    NSAlert* alert = [[NSAlert alloc] init];
    alert.messageText = @"No Clean DI Recording Available";
    alert.informativeText = err;
    [alert runModal];
  }
}

- (void)applicationDidFinishLaunching:(NSNotification*)notification {
  (void)notification;
  [NSApp setActivationPolicy:NSApplicationActivationPolicyRegular];
  NSMenu* menu = [[NSMenu alloc] init];
  NSMenuItem* appItem = [[NSMenuItem alloc] init];
  [menu addItem:appItem];
  NSMenu* appMenu = [[NSMenu alloc] initWithTitle:@"NAM Workstation"];
  appMenu.autoenablesItems = NO;
  appMenu.delegate = self;
  _appMenu = appMenu;

  NSMenuItem* audioMenuItem = [[NSMenuItem alloc] initWithTitle:@"Audio I/O & Device Setup"
                                                         action:NULL
                                                  keyEquivalent:@""];
  _appAudioSubmenu = [[NSMenu alloc] initWithTitle:@"Audio I/O & Device Setup"];
  _appAudioSubmenu.delegate = self;
  audioMenuItem.submenu = _appAudioSubmenu;
  [appMenu addItem:audioMenuItem];

  NSMenuItem* calMenuItem = [[NSMenuItem alloc] initWithTitle:@"Interface Input Calibration (dBu)"
                                                       action:NULL
                                                keyEquivalent:@""];
  _appCalibrationSubmenu = [[NSMenu alloc] initWithTitle:@"Interface Input Calibration (dBu)"];
  _appCalibrationSubmenu.delegate = self;
  calMenuItem.submenu = _appCalibrationSubmenu;
  [appMenu addItem:calMenuItem];

  NSMenuItem* hpMenuItem = [[NSMenuItem alloc] initWithTitle:@"Headphone Monitoring Mode"
                                                      action:NULL
                                               keyEquivalent:@""];
  _appHeadphoneSubmenu = [[NSMenu alloc] initWithTitle:@"Headphone Monitoring Mode"];
  _appHeadphoneSubmenu.delegate = self;
  hpMenuItem.submenu = _appHeadphoneSubmenu;
  [appMenu addItem:hpMenuItem];

  NSMenuItem* chainMenuItem = [[NSMenuItem alloc] initWithTitle:@"Signal Chain"
                                                         action:NULL
                                                  keyEquivalent:@""];
  _appSignalChainSubmenu = [[NSMenu alloc] initWithTitle:@"Signal Chain"];
  _appSignalChainSubmenu.delegate = self;
  chainMenuItem.submenu = _appSignalChainSubmenu;
  chainMenuItem.toolTip =
      @"Visualize the complete live DSP signal chain from Input to Output in exact processing order.";
  [appMenu addItem:chainMenuItem];

  [appMenu addItem:[NSMenuItem separatorItem]];

  _appHeadphoneToggleItem = [[NSMenuItem alloc] initWithTitle:@"A/B Toggle Headphone Mode (Off)"
                                                       action:@selector(toggleHeadphoneModeABAction:)
                                                keyEquivalent:@"h"];
  _appHeadphoneToggleItem.keyEquivalentModifierMask =
      NSEventModifierFlagCommand | NSEventModifierFlagOption;
  _appHeadphoneToggleItem.target = self;
  _appHeadphoneToggleItem.toolTip =
      @"Click-free live A/B toggle between Active Speakers (Off) and Headphone Monitoring Mode (⌥⌘H).";
  [appMenu addItem:_appHeadphoneToggleItem];

  NSMenuItem* mcToggleItem = [[NSMenuItem alloc] initWithTitle:@"Toggle Multicore Pool (Wide / Legacy)"
                                                        action:@selector(toggleMulticorePoolAction:)
                                                 keyEquivalent:@"M"];
  mcToggleItem.keyEquivalentModifierMask = NSEventModifierFlagCommand | NSEventModifierFlagShift;
  mcToggleItem.target = self;
  [appMenu addItem:mcToggleItem];

  [appMenu addItem:[NSMenuItem separatorItem]];

  NSMenuItem* profActiveItem = [[NSMenuItem alloc] initWithTitle:@"Profile Active Preset…"
                                                          action:@selector(profileActivePresetAction:)
                                                   keyEquivalent:@"p"];
  profActiveItem.keyEquivalentModifierMask = NSEventModifierFlagCommand;
  profActiveItem.target = self;
  [appMenu addItem:profActiveItem];

  NSMenuItem* profAllItem = [[NSMenuItem alloc] initWithTitle:@"Profile All Presets…"
                                                       action:@selector(profileAllPresetsAction:)
                                                keyEquivalent:@"P"];
  profAllItem.keyEquivalentModifierMask = NSEventModifierFlagCommand | NSEventModifierFlagShift;
  profAllItem.target = self;
  [appMenu addItem:profAllItem];

  NSMenuItem* copilotItem = [[NSMenuItem alloc] initWithTitle:@"AI Tone Tuning…"
                                                       action:@selector(openAICopilotAction:)
                                                keyEquivalent:@"k"];
  copilotItem.keyEquivalentModifierMask = NSEventModifierFlagCommand;
  copilotItem.target = self;
  [appMenu addItem:copilotItem];

  [appMenu addItem:[NSMenuItem separatorItem]];

  NSMenuItem* recToggleItem = [[NSMenuItem alloc] initWithTitle:@"Start/Stop Output Recording"
                                                         action:@selector(toggleOutputRecordingAction:)
                                                  keyEquivalent:@"r"];
  recToggleItem.keyEquivalentModifierMask = NSEventModifierFlagCommand;
  recToggleItem.target = self;
  [appMenu addItem:recToggleItem];

  NSMenuItem* recRevealItem = [[NSMenuItem alloc] initWithTitle:@"Show Recordings in Finder"
                                                         action:@selector(revealOutputRecordingAction:)
                                                  keyEquivalent:@""];
  recRevealItem.target = self;
  [appMenu addItem:recRevealItem];

  [appMenu addItem:[NSMenuItem separatorItem]];

  NSMenuItem* diLoadItem = [[NSMenuItem alloc] initWithTitle:@"Load Clean DI WAV for A/B…"
                                                      action:@selector(loadDIWavAction:)
                                               keyEquivalent:@"L"];
  diLoadItem.keyEquivalentModifierMask = NSEventModifierFlagCommand | NSEventModifierFlagShift;
  diLoadItem.target = self;
  [appMenu addItem:diLoadItem];

  NSMenuItem* diToggleItem = [[NSMenuItem alloc] initWithTitle:@"Play/Stop Clean DI Loop"
                                                        action:@selector(toggleDIPlaybackAction:)
                                                 keyEquivalent:@"D"];
  diToggleItem.keyEquivalentModifierMask = NSEventModifierFlagCommand | NSEventModifierFlagShift;
  diToggleItem.target = self;
  [appMenu addItem:diToggleItem];

  NSMenuItem* diLastItem = [[NSMenuItem alloc] initWithTitle:@"Use Last Recorded Clean DI"
                                                      action:@selector(useLastRecordedDIAction:)
                                               keyEquivalent:@""];
  diLastItem.target = self;
  [appMenu addItem:diLastItem];

  [appMenu addItem:[NSMenuItem separatorItem]];
  [appMenu addItemWithTitle:@"Quit NAM Workstation"
                     action:@selector(terminate:)
              keyEquivalent:@"q"];
  appItem.submenu = appMenu;

  NSMenuItem* editItem = [[NSMenuItem alloc] init];
  NSMenu* editMenu = [[NSMenu alloc] initWithTitle:@"Edit"];
  [editMenu addItemWithTitle:@"Undo" action:@selector(undo:) keyEquivalent:@"z"];
  [editMenu addItemWithTitle:@"Redo" action:@selector(redo:) keyEquivalent:@"Z"];
  [editMenu addItem:[NSMenuItem separatorItem]];
  [editMenu addItemWithTitle:@"Cut" action:@selector(cut:) keyEquivalent:@"x"];
  [editMenu addItemWithTitle:@"Copy" action:@selector(copy:) keyEquivalent:@"c"];
  [editMenu addItemWithTitle:@"Paste" action:@selector(paste:) keyEquivalent:@"v"];
  [editMenu addItemWithTitle:@"Select All" action:@selector(selectAll:) keyEquivalent:@"a"];
  editItem.submenu = editMenu;
  [menu addItem:editItem];

  NSMenuItem* viewItem = [[NSMenuItem alloc] init];
  NSMenu* viewMenu = [[NSMenu alloc] initWithTitle:@"View"];
  NSMenuItem* fullScreenItem = [[NSMenuItem alloc] initWithTitle:@"Toggle Full Screen"
                                                          action:@selector(toggleFullScreen:)
                                                   keyEquivalent:@"f"];
  fullScreenItem.keyEquivalentModifierMask = NSEventModifierFlagControl | NSEventModifierFlagCommand;
  [viewMenu addItem:fullScreenItem];
  viewItem.submenu = viewMenu;
  [menu addItem:viewItem];

  NSMenuItem* windowItem = [[NSMenuItem alloc] init];
  NSMenu* windowMenu = [[NSMenu alloc] initWithTitle:@"Window"];
  [windowMenu addItemWithTitle:@"Minimize" action:@selector(performMiniaturize:) keyEquivalent:@"m"];
  [windowMenu addItemWithTitle:@"Zoom" action:@selector(performZoom:) keyEquivalent:@""];
  [windowMenu addItem:[NSMenuItem separatorItem]];
  [windowMenu addItemWithTitle:@"Bring All to Front" action:@selector(arrangeInFront:) keyEquivalent:@""];
  windowItem.submenu = windowMenu;
  [menu addItem:windowItem];
  NSApp.windowsMenu = windowMenu;

  NSApp.mainMenu = menu;

  // Live animated tube-amp Dock tile icon
  _dockAmpView = [[StandaloneAnimatedAmpView alloc] initWithFrame:NSMakeRect(0, 0, 128, 128)];
  NSApp.dockTile.contentView = _dockAmpView;
  [NSApp.dockTile display];

  const NSRect initialContent = NSMakeRect(0, 0, 1520, 980 + kToolbarStripHeight);
  _window = [[NSWindow alloc]
      initWithContentRect:initialContent
                styleMask:NSWindowStyleMaskTitled | NSWindowStyleMaskClosable |
                          NSWindowStyleMaskMiniaturizable | NSWindowStyleMaskResizable
                  backing:NSBackingStoreBuffered
                    defer:NO];
  _window.title = @"NAM Workstation";
  _window.appearance = [NSAppearance appearanceNamed:NSAppearanceNameDarkAqua];
  _window.delegate = self;
  _window.releasedWhenClosed = NO;
  _window.collectionBehavior = NSWindowCollectionBehaviorFullScreenPrimary;
  _window.minSize = NSMakeSize(1520, 980 + kToolbarStripHeight);

  StandaloneContentRootView* rootContent =
      [[StandaloneContentRootView alloc] initWithFrame:initialContent];
  rootContent.autoresizingMask = NSViewWidthSizable | NSViewHeightSizable;
  _window.contentView = rootContent;

  _pluginHostView = [[NSView alloc] initWithFrame:NSMakeRect(0, 0, 1520, 980)];
  _pluginHostView.autoresizingMask = NSViewNotSizable;
  rootContent.pluginHostView = _pluginHostView;
  [rootContent addSubview:_pluginHostView];

  // Top-left animated tube-amp badge in the header toolbar strip.
  StandaloneAnimatedAmpView* headerAmp =
      [[StandaloneAnimatedAmpView alloc] initWithFrame:NSMakeRect(12, 980 + 2, 24, 24)];
  headerAmp.toolTip = @"NAM Workstation · Active Tube Amp Engine (tubes glow with your guitar signal).";
  rootContent.ampIconView = headerAmp;
  [rootContent addSubview:headerAmp positioned:NSWindowAbove relativeTo:nil];

  // Top-banner Audio I/O dropdown menu (Input Device, Input Channel, Output Device, Output Channel, kHz, Buffer Size).
  _audioPopup = [[NSPopUpButton alloc] initWithFrame:NSMakeRect(1520 - 24 - 136 - 8 - 86 - 8 - kAudioPopupWidth, 980 + 2, kAudioPopupWidth, 24)
                                           pullsDown:YES];
  _audioPopup.controlSize = NSControlSizeSmall;
  _audioPopup.font = [NSFont systemFontOfSize:11.0 weight:NSFontWeightMedium];
  _audioPopup.appearance = [NSAppearance appearanceNamed:NSAppearanceNameAqua];
  _audioPopup.menu.delegate = self;
  rootContent.audioPopup = _audioPopup;
  [rootContent addSubview:_audioPopup positioned:NSWindowAbove relativeTo:nil];

  // Live Multicore Pool A/B pill right next to the CPU meter (Wide / Legacy / Serial).
  NSButton* mcPill = [[NSButton alloc] initWithFrame:NSMakeRect(1520 - 24 - 136 - 8 - 86, 980 + 2, 86, 24)];
  mcPill.bordered = NO;
  mcPill.bezelStyle = NSBezelStyleInline;
  mcPill.wantsLayer = YES;
  mcPill.layer.cornerRadius = 8.0;
  mcPill.layer.borderWidth = 1.0;
  mcPill.layer.backgroundColor = [NSColor colorWithSRGBRed:0.06 green:0.13 blue:0.17 alpha:1.0].CGColor;
  mcPill.layer.borderColor = [NSColor colorWithSRGBRed:0.20 green:0.78 blue:0.94 alpha:0.70].CGColor;
  mcPill.target = self;
  mcPill.action = @selector(toggleMulticorePoolAction:);
  _mcPillMenu = [[NSMenu alloc] initWithTitle:@"Multicore Thread Pool"];
  _mcPillMenu.autoenablesItems = NO;
  _mcPillMenu.delegate = self;
  mcPill.menu = _mcPillMenu;
  rootContent.mcPill = mcPill;
  [rootContent addSubview:mcPill positioned:NSWindowAbove relativeTo:nil];

  // Top-right CPU meter pill in the header toolbar strip (matches input/output dB pills).
  NSView* cpuPill = [[NSView alloc] initWithFrame:NSMakeRect(1520 - 24 - 136, 980 + 2, 136, 24)];
  cpuPill.wantsLayer = YES;
  cpuPill.layer.backgroundColor = [NSColor colorWithSRGBRed:0.086 green:0.098 blue:0.129 alpha:1.0].CGColor;
  cpuPill.layer.cornerRadius = 8.0;
  cpuPill.layer.borderWidth = 1.0;
  cpuPill.layer.borderColor = [NSColor colorWithSRGBRed:0.145 green:0.165 blue:0.208 alpha:1.0].CGColor;
  cpuPill.toolTip = @"Real-time audio DSP CPU load (% of audio callback buffer budget).";

  NSTextField* cpuLabel = [NSTextField labelWithString:@"CPU  0.0%"];
  cpuLabel.font = [NSFont monospacedDigitSystemFontOfSize:10.5 weight:NSFontWeightMedium];
  cpuLabel.textColor = [NSColor colorWithSRGBRed:0.86 green:0.89 blue:0.95 alpha:1.0];
  cpuLabel.alignment = NSTextAlignmentLeft;
  cpuLabel.frame = NSMakeRect(8, 4, 68, 16);
  [cpuPill addSubview:cpuLabel];

  NSView* cpuSlot = [[NSView alloc] initWithFrame:NSMakeRect(78, 8, 50, 8)];
  cpuSlot.wantsLayer = YES;
  cpuSlot.layer.backgroundColor = [NSColor colorWithSRGBRed:0.125 green:0.145 blue:0.188 alpha:1.0].CGColor;
  cpuSlot.layer.cornerRadius = 2.0;
  [cpuPill addSubview:cpuSlot];

  NSView* cpuFill = [[NSView alloc] initWithFrame:NSMakeRect(0, 0, 0, 8)];
  cpuFill.wantsLayer = YES;
  cpuFill.layer.backgroundColor = [NSColor colorWithSRGBRed:0.20 green:0.82 blue:0.96 alpha:1.0].CGColor;
  cpuFill.layer.cornerRadius = 2.0;
  [cpuSlot addSubview:cpuFill];

  rootContent.cpuPill = cpuPill;
  [rootContent addSubview:cpuPill positioned:NSWindowAbove relativeTo:nil];

  // Right-hand grey titlebar DI re-amp + output recorder pills (aligned above CPU pill).
  const CGFloat diPillW = 96.0;
  const CGFloat recPillW = 136.0;
  const CGFloat recPillH = 22.0;
  StandaloneTitlebarRecContainerView* recContainer =
      [[StandaloneTitlebarRecContainerView alloc] initWithFrame:NSMakeRect(0, 0, diPillW + 8.0 + recPillW + 24.0, 28.0)];

  NSView* diPill = [[NSView alloc] initWithFrame:NSMakeRect(0, 3, diPillW, recPillH)];
  diPill.wantsLayer = YES;
  diPill.layer.backgroundColor = [NSColor colorWithSRGBRed:0.086 green:0.098 blue:0.129 alpha:1.0].CGColor;
  diPill.layer.cornerRadius = 7.0;
  diPill.layer.borderWidth = 1.0;
  diPill.layer.borderColor = [NSColor colorWithSRGBRed:0.145 green:0.165 blue:0.208 alpha:1.0].CGColor;
  diPill.toolTip = @"Loop a Clean DI WAV through the live rig for A/B preset testing.";

  NSButton* diToggleBtn = [[NSButton alloc] initWithFrame:NSMakeRect(4, 1, 60, 20)];
  diToggleBtn.bordered = NO;
  diToggleBtn.bezelStyle = NSBezelStyleInline;
  diToggleBtn.target = self;
  diToggleBtn.action = @selector(toggleDIPlaybackAction:);
  [diPill addSubview:diToggleBtn];

  NSView* diDivider = [[NSView alloc] initWithFrame:NSMakeRect(66, 4, 1, 14)];
  diDivider.wantsLayer = YES;
  diDivider.layer.backgroundColor = [NSColor colorWithSRGBRed:0.18 green:0.21 blue:0.27 alpha:1.0].CGColor;
  [diPill addSubview:diDivider];

  NSButton* diLoadBtn = [[NSButton alloc] initWithFrame:NSMakeRect(68, 1, 26, 20)];
  diLoadBtn.bordered = NO;
  diLoadBtn.bezelStyle = NSBezelStyleInline;
  NSDictionary* diLoadAttrs = @{
    NSFontAttributeName: [NSFont systemFontOfSize:11.0 weight:NSFontWeightSemibold],
    NSForegroundColorAttributeName: [NSColor colorWithSRGBRed:0.72 green:0.78 blue:0.88 alpha:1.0],
  };
  diLoadBtn.attributedTitle =
      [[NSAttributedString alloc] initWithString:@"…" attributes:diLoadAttrs];
  diLoadBtn.target = self;
  diLoadBtn.action = @selector(loadDIWavAction:);
  diLoadBtn.toolTip = @"Choose a Clean DI WAV file to loop through the live rig (⇧⌘L).";
  [diPill addSubview:diLoadBtn];

  recContainer.diPill = diPill;
  [recContainer addSubview:diPill];

  NSView* recPill = [[NSView alloc] initWithFrame:NSMakeRect(0, 3, recPillW, recPillH)];
  recPill.wantsLayer = YES;
  recPill.layer.backgroundColor = [NSColor colorWithSRGBRed:0.086 green:0.098 blue:0.129 alpha:1.0].CGColor;
  recPill.layer.cornerRadius = 7.0;
  recPill.layer.borderWidth = 1.0;
  recPill.layer.borderColor = [NSColor colorWithSRGBRed:0.145 green:0.165 blue:0.208 alpha:1.0].CGColor;
  recPill.toolTip = @"Record transformed stereo output + Clean DI WAV to ~/Music/NAM Workstation Recordings.";

  NSButton* recToggleBtn = [[NSButton alloc] initWithFrame:NSMakeRect(4, 1, 56, 20)];
  recToggleBtn.bordered = NO;
  recToggleBtn.bezelStyle = NSBezelStyleInline;
  recToggleBtn.target = self;
  recToggleBtn.action = @selector(toggleOutputRecordingAction:);
  [recPill addSubview:recToggleBtn];

  NSView* recDivider1 = [[NSView alloc] initWithFrame:NSMakeRect(61, 4, 1, 14)];
  recDivider1.wantsLayer = YES;
  recDivider1.layer.backgroundColor = [NSColor colorWithSRGBRed:0.18 green:0.21 blue:0.27 alpha:1.0].CGColor;
  [recPill addSubview:recDivider1];

  NSTextField* recTimeLabel = [NSTextField labelWithString:@"00:00"];
  recTimeLabel.font = [NSFont monospacedDigitSystemFontOfSize:10.5 weight:NSFontWeightMedium];
  recTimeLabel.textColor = [NSColor colorWithSRGBRed:0.58 green:0.63 blue:0.72 alpha:1.0];
  recTimeLabel.alignment = NSTextAlignmentCenter;
  recTimeLabel.frame = NSMakeRect(63, 3, 46, 15);
  [recPill addSubview:recTimeLabel];

  NSView* recDivider2 = [[NSView alloc] initWithFrame:NSMakeRect(110, 4, 1, 14)];
  recDivider2.wantsLayer = YES;
  recDivider2.layer.backgroundColor = [NSColor colorWithSRGBRed:0.18 green:0.21 blue:0.27 alpha:1.0].CGColor;
  [recPill addSubview:recDivider2];

  NSButton* recRevealBtn = [[NSButton alloc] initWithFrame:NSMakeRect(112, 1, 22, 20)];
  recRevealBtn.bordered = NO;
  recRevealBtn.bezelStyle = NSBezelStyleInline;
  NSDictionary* revealAttrs = @{
    NSFontAttributeName: [NSFont systemFontOfSize:11.0 weight:NSFontWeightSemibold],
    NSForegroundColorAttributeName: [NSColor colorWithSRGBRed:0.72 green:0.78 blue:0.88 alpha:1.0],
  };
  recRevealBtn.attributedTitle =
      [[NSAttributedString alloc] initWithString:@"↗" attributes:revealAttrs];
  recRevealBtn.target = self;
  recRevealBtn.action = @selector(revealOutputRecordingAction:);
  recRevealBtn.toolTip = @"Open ~/Music/NAM Workstation Recordings in Finder.";
  [recPill addSubview:recRevealBtn];

  recContainer.recPill = recPill;
  [recContainer addSubview:recPill];
  [recContainer.widthAnchor constraintEqualToConstant:diPillW + 8.0 + recPillW + 24.0].active = YES;

  NSTitlebarAccessoryViewController* titlebarRecAccessory =
      [[NSTitlebarAccessoryViewController alloc] init];
  titlebarRecAccessory.view = recContainer;
  titlebarRecAccessory.layoutAttribute = NSLayoutAttributeRight;
  [_window addTitlebarAccessoryViewController:titlebarRecAccessory];

  [_window center];

  // Restore saved audio interface input headroom calibration (dBu) before
  // starting the host so initial audio callbacks use the calibrated headroom.
  // All DSP sound-quality upgrades remain unconditionally enabled.
  {
    NSUserDefaults* defs = [NSUserDefaults standardUserDefaults];
    NSNumber* savedCal = [defs objectForKey:@"NAMWorkstationInputCalibrationDbu"];
    const float initialCal = savedCal
        ? [savedCal floatValue]
        : NAMRig::EngineMode::kDefaultInputCalibrationDbu;
    NAMRig::EngineMode::setInputCalibrationDbu(initialCal);

    [defs removeObjectForKey:@"NAMWorkstationDspUpgradesLastActiveMaskV2"];
    [defs removeObjectForKey:@"NAMWorkstationDspUpgradesMaskV2"];
    NAMRig::EngineMode::setUpgradesMask(NAMRig::EngineMode::kUpgradeAll);
  }

  _host = std::make_unique<StandaloneHost>();
  {
    NSUserDefaults* defs = [NSUserDefaults standardUserDefaults];
    NSNumber* savedLastHp = [defs objectForKey:@"NAMWorkstationHeadphoneMonitorLastActiveMode"];
    _lastActiveHeadphoneMode = savedLastHp
        ? NAMRig::HeadphoneMonitor::clampMode([savedLastHp intValue])
        : static_cast<int>(NAMRig::HeadphoneMonitor::kOpenBackNearfield);
    if (_lastActiveHeadphoneMode == NAMRig::HeadphoneMonitor::kOff) {
      _lastActiveHeadphoneMode = NAMRig::HeadphoneMonitor::kOpenBackNearfield;
    }
    NSNumber* savedHp = [defs objectForKey:@"NAMWorkstationHeadphoneMonitorMode"];
    const int initialHp = savedHp
        ? NAMRig::HeadphoneMonitor::clampMode([savedHp intValue])
        : static_cast<int>(NAMRig::HeadphoneMonitor::kOff);
    _host->setHeadphoneMode(initialHp);
  }
  NSString* error = nil;
  if (!_host->start(_window, _pluginHostView, &error)) {
    NSAlert* alert = [[NSAlert alloc] init];
    alert.messageText = @"NAM Workstation could not start";
    alert.informativeText = error ?: @"Unknown error";
    [alert runModal];
    [NSApp terminate:nil];
    return;
  }
  _host->setCpuMeterViews(cpuLabel, cpuFill, cpuSlot);
  _host->setMulticoreButton(mcPill);
  _host->setRecordingViews(recPill, recToggleBtn, recTimeLabel, recRevealBtn);
  _host->setDIPlaybackViews(diPill, diToggleBtn, diLoadBtn);
  _host->setAnimatedAmpViews(headerAmp, _dockAmpView);
  [self refreshAudioMenusAndTitle];
  [rootContent setNeedsLayout:YES];
  [_window makeKeyAndOrderFront:nil];
  [NSApp activateIgnoringOtherApps:YES];
  // Developer Local API (for local CLI tool development / testing).
  // Disabled by default for distribution safety so no localhost ports are opened on end-user machines.
  BOOL enableDevAPI = [[NSProcessInfo processInfo].environment[@"NAM_WORKSTATION_DEV_API"] boolValue] ||
                      [[NSUserDefaults standardUserDefaults] boolForKey:@"EnableLocalDevAPI"];
  if (enableDevAPI) {
    [[RigLocalServer sharedServer] startWithPort:48920];
  }
}

- (BOOL)applicationShouldTerminateAfterLastWindowClosed:(NSApplication*)sender {
  (void)sender;
  return YES;
}

- (void)windowDidResize:(NSNotification*)notification {
  (void)notification;
  [_window.contentView setNeedsLayout:YES];
  [_window.contentView layoutSubtreeIfNeeded];
  [_window.contentView setNeedsDisplay:YES];
}

- (void)windowDidEnterFullScreen:(NSNotification*)notification {
  (void)notification;
  [_window.contentView setNeedsLayout:YES];
  [_window.contentView layoutSubtreeIfNeeded];
  [_window.contentView setNeedsDisplay:YES];
}

- (void)windowDidExitFullScreen:(NSNotification*)notification {
  (void)notification;
  [_window.contentView setNeedsLayout:YES];
  [_window.contentView layoutSubtreeIfNeeded];
  [_window.contentView setNeedsDisplay:YES];
}

- (void)applicationWillTerminate:(NSNotification*)notification {
  (void)notification;
  if ([[RigLocalServer sharedServer] isRunning]) {
    [[RigLocalServer sharedServer] stop];
  }
  _host.reset();
}

@end

int main(int argc, const char* argv[]) {
  (void)argc;
  (void)argv;
  @autoreleasepool {
    NSApplication* app = [NSApplication sharedApplication];
    StandaloneAppDelegate* delegate = [[StandaloneAppDelegate alloc] init];
    app.delegate = delegate;
    [app run];
  }
  return 0;
}
