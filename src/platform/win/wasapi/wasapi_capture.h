#pragma once

// Entrada WASAPI (etapa 5): um cliente de captura lido pela thread de saída a
// cada callback, sem thread própria. Os pacotes vão para uma fila planar; o
// callback recebe tantas amostras quanto a saída, com a ida e volta medida
// pelo relógio do dispositivo (D-069):
//
//   ida e volta = (instante em que a 1ª amostra de saída toca
//                  − instante em que a 1ª amostra de entrada foi capturada) × taxa
//
// Os dois instantes vêm de âncoras (o carimbo QPC do primeiro pacote e a
// posição do relógio da saída) mais a contagem de amostras, então o valor não
// treme de um callback para o outro. Ele só muda quando a entrada falha (fila
// vazia, cheia ou pacote descontínuo): aí a fila se refaz e a ida e volta é
// medida de novo.

#include <windows.h>

#include <audioclient.h>
#include <mmdeviceapi.h>

#include <cstdint>
#include <string>
#include <vector>

#include "platform/audio_device.h"
#include "platform/win/endpoint.h"
#include "platform/win/wasapi/sample_convert.h"

namespace naar::platform::wasapi {

class Capture {
 public:
  Capture() = default;
  ~Capture() { close(); }
  Capture(const Capture&) = delete;
  Capture& operator=(const Capture&) = delete;

  // device: o endpoint de captura, ou o de saída quando loopback. A taxa é a
  // da saída (o modo compartilhado converte; o exclusivo exige a mesma).
  bool open(IMMDevice* device, bool loopback, ShareMode mode, std::uint32_t rate,
            std::uint32_t maxBlock, std::string* error);
  void close();
  bool isOpen() const { return static_cast<bool>(client_); }

  std::uint32_t channels() const { return channels_; }
  const std::string& name() const { return name_; }
  // Latência informada (período do dispositivo + a folga da fila).
  std::uint32_t latencySamples() const { return latency_; }

  // Thread de áudio.
  bool start() noexcept;
  void stop() noexcept;
  // Lê os pacotes que chegaram. false: o dispositivo sumiu.
  bool poll() noexcept;
  // As próximas `frames` amostras em out[0..channels) (planares, até
  // maxBlock). outputTime: instante (s, relógio QPC) em que a primeira
  // amostra de saída deste callback toca. Devolve a ida e volta em amostras,
  // ou -1 com silêncio em out enquanto a fila se forma.
  std::int64_t read(float* const* out, std::uint32_t frames, double outputTime) noexcept;
  std::uint64_t dropouts() const { return dropouts_; }
  // A saída falhou (o tempo dela pulou): a fila se refaz e a ida e volta é
  // medida de novo.
  void resync() noexcept {
    if (primed_) {
      ++dropouts_;
    }
    reset();
  }

 private:
  void push(const BYTE* data, std::uint32_t frames, bool silent) noexcept;
  void reset() noexcept;

  ComPtr<IAudioClient> client_;
  ComPtr<IAudioCaptureClient> capture_;
  SampleFormat format_ = SampleFormat::Float32;
  std::uint32_t deviceChannels_ = 0;
  std::uint32_t channels_ = 0;
  std::uint32_t rate_ = 0;
  std::uint32_t margin_ = 0;
  std::uint32_t latency_ = 0;
  std::string name_;

  // Fila planar: capacidade potência de 2; índices contam amostras desde o
  // começo (só a thread de áudio mexe).
  std::vector<float> storage_;
  std::vector<float*> ring_;
  std::uint64_t mask_ = 0;
  std::uint64_t writeIndex_ = 0;
  std::uint64_t readIndex_ = 0;
  // Âncora da entrada: o índice e o instante (s) de uma amostra capturada.
  bool anchored_ = false;
  std::uint64_t anchorIndex_ = 0;
  double anchorTime_ = 0.0;
  std::uint64_t nextDevicePosition_ = 0;
  bool primed_ = false;
  std::int64_t roundTrip_ = -1;
  std::uint64_t dropouts_ = 0;
};

}  // namespace naar::platform::wasapi
