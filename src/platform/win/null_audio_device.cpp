#include "platform/win/null_audio_device.h"

#include <windows.h>
#include <avrt.h>

#include <algorithm>
#include <atomic>
#include <thread>
#include <vector>

#include "core/log.h"
#include "core/rt_check.h"

namespace naar::platform {

namespace {

class NullAudioDevice final : public IAudioDevice {
 public:
  ~NullAudioDevice() override { close(); }

  bool open(const AudioDeviceConfig& config, std::string* error) override {
    (void)error;
    close();
    format_.sampleRate = config.sampleRate != 0 ? config.sampleRate : 48000;
    format_.outputChannels = 2;
    format_.maxBlock = std::max<std::uint32_t>(16, config.blockSize);
    format_.periodFrames = format_.maxBlock;
    format_.bufferFrames = format_.maxBlock * 2;
    format_.mode = ShareMode::Exclusive;
    format_.sampleFormat = "float32";
    format_.deviceName = "Nulo (sem hardware)";
    for (auto& ch : buffers_) {
      ch.assign(format_.maxBlock, 0.0f);
    }
    open_ = true;
    return true;
  }

  void close() override {
    stop();
    open_ = false;
  }
  bool isOpen() const override { return open_; }

  bool start(IAudioCallback* callback, std::string* error) override {
    if (!open_) {
      *error = "dispositivo fechado";
      return false;
    }
    stop();
    callback_ = callback;
    stopping_.store(false);
    thread_ = std::thread([this] { run(); });
    return true;
  }

  void stop() override {
    if (thread_.joinable()) {
      stopping_.store(true);
      thread_.join();
    }
    callback_ = nullptr;
  }
  bool isRunning() const override { return thread_.joinable(); }

  AudioStreamFormat format() const override { return format_; }
  AudioLatency latency() const override {
    AudioLatency l;
    l.outputSamples = format_.bufferFrames;
    l.outputMs = 1000.0 * format_.bufferFrames / std::max(1u, format_.sampleRate);
    return l;
  }
  AudioDeviceStats& stats() override { return stats_; }
  DeviceEvent takeEvent() override { return DeviceEvent::None; }

 private:
  void run() {
    log::setThreadName("audio");
    DWORD taskIndex = 0;
    HANDLE mmcss = AvSetMmThreadCharacteristicsW(L"Pro Audio", &taskIndex);
    HANDLE timer = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION,
                                          TIMER_ALL_ACCESS);
    callback_->audioStarting(format_);
    LARGE_INTEGER freq;
    QueryPerformanceFrequency(&freq);
    const double period =
        static_cast<double>(format_.maxBlock) / static_cast<double>(format_.sampleRate);
    const auto periodTicks = static_cast<std::int64_t>(period * static_cast<double>(freq.QuadPart));
    LARGE_INTEGER next;
    QueryPerformanceCounter(&next);
    float* outputs[2] = {buffers_[0].data(), buffers_[1].data()};
    {
      const rt::ScopedRealtimeThread realtime;
      while (!stopping_.load(std::memory_order_relaxed)) {
        LARGE_INTEGER t0;
        QueryPerformanceCounter(&t0);
        stats_.callbacks.fetch_add(1, std::memory_order_relaxed);
        std::fill(buffers_[0].begin(), buffers_[0].end(), 0.0f);
        std::fill(buffers_[1].begin(), buffers_[1].end(), 0.0f);
        callback_->process(AudioInputBlock{}, outputs, 2, format_.maxBlock);
        LARGE_INTEGER t1;
        QueryPerformanceCounter(&t1);
        const double used =
            static_cast<double>(t1.QuadPart - t0.QuadPart) / static_cast<double>(freq.QuadPart);
        const auto load = static_cast<float>(100.0 * used / period);
        stats_.loadPercent.store(load, std::memory_order_relaxed);
        if (load > stats_.maxLoadPercent.load(std::memory_order_relaxed)) {
          stats_.maxLoadPercent.store(load, std::memory_order_relaxed);
        }
        if (used > period) {
          stats_.overloads.fetch_add(1, std::memory_order_relaxed);
        }
        // Próximo prazo no relógio; atrasou mais de um bloco: conta e segue.
        next.QuadPart += periodTicks;
        if (t1.QuadPart > next.QuadPart + periodTicks) {
          stats_.underruns.fetch_add(1, std::memory_order_relaxed);
          next.QuadPart = t1.QuadPart;
        }
        const std::int64_t wait = next.QuadPart - t1.QuadPart;
        if (wait > 0 && timer != nullptr) {
          LARGE_INTEGER due;
          due.QuadPart = -(wait * 10'000'000 / freq.QuadPart);  // relativo, 100 ns
          SetWaitableTimer(timer, &due, 0, nullptr, nullptr, FALSE);
          WaitForSingleObject(timer, INFINITE);
        }
      }
    }
    callback_->audioStopped();
    if (timer != nullptr) {
      CloseHandle(timer);
    }
    if (mmcss != nullptr) {
      AvRevertMmThreadCharacteristics(mmcss);
    }
  }

  AudioStreamFormat format_;
  AudioDeviceStats stats_;
  std::vector<float> buffers_[2];
  IAudioCallback* callback_ = nullptr;
  std::thread thread_;
  std::atomic<bool> stopping_{false};
  bool open_ = false;
};

}  // namespace

std::unique_ptr<IAudioDevice> createNullAudioDevice() {
  return std::make_unique<NullAudioDevice>();
}

}  // namespace naar::platform
