#include "ui/audio_controller.h"

#include <algorithm>
#include <utility>

#include "core/log.h"

namespace naar::ui {

namespace {

const char* eventText(platform::DeviceEvent e) {
  switch (e) {
    case platform::DeviceEvent::DeviceLost:
      return "dispositivo desconectado";
    case platform::DeviceEvent::DefaultDeviceChanged:
      return "dispositivo padrão mudou";
    case platform::DeviceEvent::FormatChanged:
      return "formato mudou";
    default:
      return "nenhum";
  }
}

}  // namespace

AudioController::AudioController(Factory factory, Host host)
    : factory_(std::move(factory)), host_(std::move(host)) {}

AudioController::~AudioController() {
  shutDevice();
}

void AudioController::shutDevice() {
  if (device_ == nullptr) {
    return;
  }
  device_->stop();
  if (host_.setStreaming) {
    host_.setStreaming(false);
  }
  device_->close();
}

bool AudioController::start() {
  if (device_ == nullptr || deviceApi_ != config_.api) {
    shutDevice();
    device_ = factory_(config_.api);
    deviceApi_ = config_.api;
  }
  shutDevice();
  error_.clear();
  std::string error;
  if (device_ == nullptr || !device_->open(config_, &error)) {
    error_ = device_ == nullptr ? std::string("sistema de áudio indisponível") : error;
    return false;
  }
  if (host_.prepare) {
    host_.prepare(device_->format());
  }
  if (host_.setStreaming) {
    host_.setStreaming(true);
  }
  if (!device_->start(host_.callback, &error)) {
    if (host_.setStreaming) {
      host_.setStreaming(false);
    }
    device_->close();
    error_ = error;
    return false;
  }
  lastCallbacks_ = device_->stats().callbacks.load();
  lastProgress_ = Clock::now();
  return true;
}

bool AudioController::open(const platform::AudioDeviceConfig& config) {
  config_ = config;
  resume_ = false;
  if (start()) {
    state_ = State::Running;
    return true;
  }
  state_ = State::Failed;
  log::error("Áudio: {}", error_);
  return false;
}

void AudioController::close() {
  shutDevice();
  state_ = State::Off;
  resume_ = false;
  error_.clear();
}

void AudioController::lose(const char* why, Clock::time_point now) {
  const bool wasPlaying = host_.playing && host_.playing();
  resume_ = resume_ || wasPlaying;
  if (wasPlaying && host_.stopTransport) {
    host_.stopTransport();
  }
  log::warn("Áudio: {}; reabrindo o dispositivo", why);
  if (start()) {
    state_ = State::Running;
    ++reconnects_;
    log::info("Áudio: dispositivo reaberto");
    if (resume_ && host_.startTransport) {
      host_.startTransport();
    }
    resume_ = false;
    return;
  }
  // Não voltou: espera um aviso de dispositivo ou a próxima tentativa.
  state_ = State::Lost;
  nextRetry_ = now + kRetryInterval;
  log::warn("Áudio: o dispositivo não voltou ({}); esperando reconectar", error_);
}

bool AudioController::poll(Clock::time_point now) {
  if (state_ == State::Running && device_ != nullptr) {
    const platform::DeviceEvent e = device_->takeEvent();
    if (e != platform::DeviceEvent::None) {
      lose(eventText(e), now);
      return true;
    }
    if (!device_->isRunning()) {
      lose("a thread de áudio terminou", now);
      return true;
    }
    // Vigia: o callback parou sem o dispositivo avisar.
    const std::uint64_t calls = device_->stats().callbacks.load();
    if (calls != lastCallbacks_) {
      lastCallbacks_ = calls;
      lastProgress_ = now;
    } else if (now - lastProgress_ > kStallTimeout) {
      lose("o dispositivo parou de pedir áudio", now);
      return true;
    }
    return false;
  }
  if (state_ != State::Lost || now < nextRetry_) {
    return false;
  }
  if (!start()) {
    nextRetry_ = now + kRetryInterval;
    return false;
  }
  state_ = State::Running;
  ++reconnects_;
  log::info("Áudio: dispositivo de volta");
  if (resume_ && host_.startTransport) {
    host_.startTransport();
  }
  resume_ = false;
  return true;
}
void AudioController::devicesChanged(Clock::time_point now) {
  if (state_ == State::Lost) {
    nextRetry_ = std::min(nextRetry_, now + kRetryDelay);
  }
}

}  // namespace naar::ui
