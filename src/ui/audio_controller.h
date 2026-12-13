#pragma once

// Dispositivo de áudio do estúdio (etapa 3, D-055): liga, desliga, troca e
// sobrevive a desconexões sem fechar o programa.
//
// - Um evento do dispositivo (desconectado, padrão mudou, formato mudou) ou o
//   vigia (o callback parou de ser chamado por kStallTimeout) param o
//   transporte, fecham o dispositivo e tentam reabrir na hora.
// - Se não reabrir, o estado fica Lost com a mesma configuração. Cada aviso
//   de dispositivo novo (devicesChanged) e, por segurança, a cada
//   kRetryInterval, tenta de novo. Quando volta, retoma a reprodução se
//   estava tocando.
// - Tudo na thread da interface. O dispositivo concreto vem de uma fábrica
//   (os testes usam um dispositivo falso).

#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>

#include "platform/audio_device.h"

namespace naar::ui {

class AudioController {
 public:
  using Clock = std::chrono::steady_clock;
  static constexpr auto kStallTimeout = std::chrono::seconds(2);
  static constexpr auto kRetryDelay = std::chrono::milliseconds(300);
  static constexpr auto kRetryInterval = std::chrono::seconds(3);

  using Factory = std::function<std::unique_ptr<platform::IAudioDevice>(platform::AudioApi)>;

  // O que o controlador pede ao resto do programa.
  struct Host {
    platform::IAudioCallback* callback = nullptr;
    // Antes de start(): prepara o motor e os plugins para o formato.
    std::function<void(const platform::AudioStreamFormat&)> prepare;
    std::function<void(bool)> setStreaming;
    std::function<bool()> playing;
    std::function<void()> stopTransport;
    std::function<void()> startTransport;
  };

  enum class State : std::uint8_t {
    Off,      // desligado de propósito (ou nunca ligado)
    Running,  // tocando no dispositivo
    Lost,     // caiu; esperando o dispositivo voltar
    Failed,   // não abriu com esta configuração (erro em error())
  };

  AudioController(Factory factory, Host host);
  ~AudioController();
  AudioController(const AudioController&) = delete;
  AudioController& operator=(const AudioController&) = delete;

  // Liga (ou religa) com a configuração. false: Failed, motivo em error().
  bool open(const platform::AudioDeviceConfig& config);
  // Desliga de propósito.
  void close();

  // A cada quadro ou temporizador: trata o evento pendente do dispositivo, o
  // vigia e as novas tentativas. true se algo mudou (caiu, reabriu, voltou).
  bool poll(Clock::time_point now = Clock::now());
  // Um dispositivo entrou ou saiu: se o áudio caiu, tenta voltar logo.
  void devicesChanged(Clock::time_point now = Clock::now());

  State state() const { return state_; }
  bool running() const { return state_ == State::Running; }
  const std::string& error() const { return error_; }
  platform::IAudioDevice* device() const { return device_.get(); }
  const platform::AudioDeviceConfig& config() const { return config_; }
  int reconnects() const { return reconnects_; }

 private:
  bool start();
  void shutDevice();
  void lose(const char* why, Clock::time_point now);

  Factory factory_;
  Host host_;
  std::unique_ptr<platform::IAudioDevice> device_;
  platform::AudioApi deviceApi_ = platform::AudioApi::Wasapi;
  platform::AudioDeviceConfig config_;
  State state_ = State::Off;
  std::string error_;
  bool resume_ = false;  // estava tocando quando caiu
  Clock::time_point nextRetry_{};
  std::uint64_t lastCallbacks_ = 0;
  Clock::time_point lastProgress_{};
  int reconnects_ = 0;
};

}  // namespace naar::ui
