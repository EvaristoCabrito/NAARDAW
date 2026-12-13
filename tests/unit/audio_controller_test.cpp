// Troca e desconexão de dispositivo sem fechar o programa (etapa 3, critério 1;
// D-055). Um dispositivo falso faz o papel da interface USB: some, volta,
// para de chamar o callback.

#include <doctest/doctest.h>

#include <memory>
#include <string>

#include "ui/audio_controller.h"

namespace {

using naar::platform::AudioApi;
using naar::platform::AudioDeviceConfig;
using naar::platform::AudioDeviceStats;
using naar::platform::AudioLatency;
using naar::platform::AudioStreamFormat;
using naar::platform::DeviceEvent;
using naar::platform::IAudioCallback;
using naar::platform::IAudioDevice;
using naar::ui::AudioController;
using namespace std::chrono_literals;

// O "fio" da interface USB, compartilhado entre o teste e o dispositivo.
struct Plug {
  bool present = true;
  DeviceEvent pending = DeviceEvent::None;
  int opens = 0;
  int starts = 0;
};

class FakeDevice final : public IAudioDevice {
 public:
  explicit FakeDevice(Plug& plug) : plug_(plug) {}
  bool open(const AudioDeviceConfig&, std::string* error) override {
    ++plug_.opens;
    if (!plug_.present) {
      *error = "dispositivo não encontrado";
      return false;
    }
    open_ = true;
    return true;
  }
  void close() override { open_ = false; }
  bool isOpen() const override { return open_; }
  bool start(IAudioCallback*, std::string*) override {
    ++plug_.starts;
    running_ = true;
    return true;
  }
  void stop() override { running_ = false; }
  bool isRunning() const override { return running_; }
  AudioStreamFormat format() const override {
    AudioStreamFormat f;
    f.sampleRate = 48000;
    f.maxBlock = 64;
    return f;
  }
  AudioLatency latency() const override { return {}; }
  AudioDeviceStats& stats() override { return stats_; }
  DeviceEvent takeEvent() override {
    const DeviceEvent e = plug_.pending;
    plug_.pending = DeviceEvent::None;
    return e;
  }

 private:
  Plug& plug_;
  AudioDeviceStats stats_;
  bool open_ = false;
  bool running_ = false;
};

// O resto do programa: transporte e preparação do motor.
struct Rig {
  Plug plug;
  bool playing = false;
  int prepares = 0;
  int streamingOn = 0;
  std::unique_ptr<AudioController> audio;
  FakeDevice* device = nullptr;

  Rig() {
    AudioController::Host host;
    host.prepare = [this](const AudioStreamFormat&) { ++prepares; };
    host.setStreaming = [this](bool on) { streamingOn += on ? 1 : 0; };
    host.playing = [this] { return playing; };
    host.stopTransport = [this] { playing = false; };
    host.startTransport = [this] { playing = true; };
    audio = std::make_unique<AudioController>(
        [this](AudioApi) {
          auto d = std::make_unique<FakeDevice>(plug);
          device = d.get();
          return d;
        },
        std::move(host));
  }
  // O dispositivo chama o callback (o vigia vê progresso).
  void tick() { device->stats().callbacks.fetch_add(1); }
};

}  // namespace

TEST_CASE(
    "dispositivo: desconectar tocando não derruba; reconectar retoma o áudio e a reprodução") {
  Rig r;
  REQUIRE(r.audio->open({}));
  CHECK(r.audio->state() == AudioController::State::Running);
  r.playing = true;
  const auto t0 = AudioController::Clock::now();

  // Cabo puxado: o dispositivo avisa e não abre mais.
  r.plug.present = false;
  r.plug.pending = DeviceEvent::DeviceLost;
  CHECK(r.audio->poll(t0));
  CHECK(r.audio->state() == AudioController::State::Lost);
  CHECK_FALSE(r.playing);                 // o transporte parou
  CHECK_FALSE(r.device->isRunning());     // nada roda no dispositivo morto
  CHECK_FALSE(r.audio->error().empty());  // o motivo aparece na interface

  // Esperando: nenhuma tentativa antes do intervalo.
  const int opens = r.plug.opens;
  CHECK_FALSE(r.audio->poll(t0 + 1s));
  CHECK(r.plug.opens == opens);
  // Outro dispositivo mexeu (não o nosso): tenta logo, falha, continua esperando.
  r.audio->devicesChanged(t0 + 1s);
  CHECK_FALSE(r.audio->poll(t0 + 1s + AudioController::kRetryDelay));
  CHECK(r.plug.opens == opens + 1);
  CHECK(r.audio->state() == AudioController::State::Lost);

  // Cabo de volta: o aviso do Windows faz reabrir e a reprodução continua.
  r.plug.present = true;
  r.audio->devicesChanged(t0 + 2s);
  CHECK(r.audio->poll(t0 + 2s + AudioController::kRetryDelay));
  CHECK(r.audio->state() == AudioController::State::Running);
  CHECK(r.device->isRunning());
  CHECK(r.playing);
  CHECK(r.audio->reconnects() == 1);
  CHECK(r.audio->error().empty());
}

TEST_CASE("dispositivo: sem aviso do Windows, tenta de novo sozinho a cada intervalo") {
  Rig r;
  REQUIRE(r.audio->open({}));
  const auto t0 = AudioController::Clock::now();
  r.plug.present = false;
  r.plug.pending = DeviceEvent::DeviceLost;
  r.audio->poll(t0);
  REQUIRE(r.audio->state() == AudioController::State::Lost);
  r.plug.present = true;
  CHECK_FALSE(r.audio->poll(t0 + AudioController::kRetryInterval - 1ms));
  CHECK(r.audio->poll(t0 + AudioController::kRetryInterval));
  CHECK(r.audio->running());
  CHECK_FALSE(r.playing);  // não tocava quando caiu: continua parado
}

TEST_CASE("dispositivo: callback parado conta como perda (vigia) e reabre na hora") {
  Rig r;
  REQUIRE(r.audio->open({}));
  const int prepares = r.prepares;
  r.playing = true;
  const auto t0 = AudioController::Clock::now();
  r.tick();
  CHECK_FALSE(r.audio->poll(t0 + 1s));
  CHECK_FALSE(r.audio->poll(t0 + 2s));  // progresso há 1 s
  // Nenhum callback por mais de kStallTimeout: o driver travou sem avisar.
  r.audio->poll(t0 + 2s + AudioController::kStallTimeout + 1ms);
  CHECK(r.audio->running());
  CHECK(r.audio->reconnects() == 1);
  CHECK(r.prepares == prepares + 1);  // o motor recebe o formato de novo
  CHECK(r.playing);
}

TEST_CASE("dispositivo: evento de formato ou de padrão reabre sem perder o estado") {
  for (const DeviceEvent e : {DeviceEvent::FormatChanged, DeviceEvent::DefaultDeviceChanged}) {
    Rig r;
    REQUIRE(r.audio->open({}));
    r.playing = true;
    r.plug.pending = e;
    CHECK(r.audio->poll());
    CHECK(r.audio->running());
    CHECK(r.playing);
    CHECK(r.plug.starts == 2);
  }
}

TEST_CASE("dispositivo: configuração que não abre fica Failed; desligar volta a Off") {
  Rig r;
  r.plug.present = false;
  CHECK_FALSE(r.audio->open({}));
  CHECK(r.audio->state() == AudioController::State::Failed);
  CHECK_FALSE(r.audio->error().empty());
  // Failed não tenta sozinho: a configuração é que está errada.
  const int opens = r.plug.opens;
  r.plug.present = true;
  r.audio->devicesChanged();
  r.audio->poll(AudioController::Clock::now() + 1h);
  CHECK(r.plug.opens == opens);
  REQUIRE(r.audio->open({}));
  r.audio->close();
  CHECK(r.audio->state() == AudioController::State::Off);
  CHECK_FALSE(r.device->isRunning());
}
