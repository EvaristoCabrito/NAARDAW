#pragma once

// Trilha de teste da etapa 1: um slot de plugin tocado pelo teclado do
// computador. Fonte para efeitos: o sintetizador interno.
//
// Threads (seção 3):
// - A interface chama prepare(), setPlugin(), detachPlugin(), noteOn/Off().
// - O plugin entra e sai do áudio por uma fila SPSC; o ponteiro antigo volta
//   por outra fila e só então a interface pode destruí-lo.
// - Telemetria por atômicos.

#include <atomic>
#include <cstdint>
#include <vector>

#include "audio/simple_synth.h"
#include "core/spsc_queue.h"
#include "platform/audio_device.h"
#include "plugins/plugin_instance.h"

namespace naar::audio {

namespace detail {
// Mensagens das filas SPSC. Fora da classe: dentro dela, enquanto a classe
// está incompleta, os inicializadores padrão ainda não contam e a fila não
// as aceita como construíveis por padrão sem exceção.
struct TrackCommand {
  plugins::IPluginInstance* plugin = nullptr;
  std::uint32_t generation = 0;
};
struct TrackNote {
  bool on = false;
  bool allOff = false;
  std::uint8_t note = 0;
  float velocity = 0.0f;
};
}  // namespace detail

class TestTrackEngine final : public platform::IAudioCallback {
 public:
  static constexpr std::uint32_t kMaxEvents = 512;

  TestTrackEngine();

  // --- Thread da interface ---
  // Aloca os buffers. Chamar com o áudio parado.
  void prepare(double sampleRate, std::uint32_t maxBlock);
  // true logo ANTES de IAudioDevice::start(); false logo DEPOIS de stop().
  // Enquanto true, só a thread de áudio consome os comandos (uma fila SPSC tem
  // um consumidor só), a não ser que ela já tenha terminado sozinha.
  void setStreaming(bool streaming);
  // Troca o plugin. O anterior sai do áudio no próximo bloco; ele pode ser
  // destruído quando detachPlugin()/takeRetired() o devolver.
  void setPlugin(plugins::IPluginInstance* plugin);
  // Tira o plugin do áudio e espera a confirmação (até 2 s). Devolve false se
  // o áudio não confirmou (o dispositivo travou): não destrua o plugin.
  bool detachPlugin();
  plugins::IPluginInstance* takeRetired();

  void noteOn(int note, float velocity);
  void noteOff(int note);
  void allNotesOff();

  void setGain(float gain) { gain_.store(gain, std::memory_order_relaxed); }
  float gain() const { return gain_.load(std::memory_order_relaxed); }

  struct Meter {
    float peakLeft = 0.0f;
    float peakRight = 0.0f;
  };
  // Lê e zera os picos desde a última leitura.
  Meter takePeaks();
  std::uint64_t nonFiniteBlocks() const { return nonFinite_.load(); }
  bool audioRunning() const { return running_.load(); }

  // --- Thread de áudio (IAudioCallback) ---
  void audioStarting(const platform::AudioStreamFormat& format) override;
  void process(float* const* outputs, std::uint32_t channels,
               std::uint32_t frames) noexcept override;
  void audioStopped() override;

 private:
  using Command = detail::TrackCommand;
  using NoteMsg = detail::TrackNote;

  void applyCommands() noexcept;
  // A interface pode consumir os comandos: não há thread de áudio, ou ela já
  // passou por audioStopped() e não toca mais no motor.
  bool uiOwnsCommands() const;
  void processBlock(float* const* outputs, std::uint32_t channels, std::uint32_t frames) noexcept;

  SpscQueue<Command, 16> commands_;
  SpscQueue<plugins::IPluginInstance*, 16> retired_;
  SpscQueue<NoteMsg, 256> notes_;

  // Estado da thread de áudio.
  plugins::IPluginInstance* plugin_ = nullptr;
  SimpleSynth synth_;
  std::vector<float> storage_;
  float* in_[2] = {nullptr, nullptr};
  float* out_[2] = {nullptr, nullptr};
  std::vector<plugins::PluginEvent> eventStorage_;
  plugins::EventBuffer events_;
  plugins::TransportInfo transport_;
  std::uint32_t maxBlock_ = 0;

  std::atomic<std::uint32_t> appliedGeneration_{0};
  std::uint32_t requestedGeneration_ = 0;  // só na interface
  bool streaming_ = false;                 // só na interface
  std::atomic<bool> audioFinished_{false};
  std::atomic<bool> running_{false};
  std::atomic<float> gain_{1.0f};
  std::atomic<float> peakLeft_{0.0f};
  std::atomic<float> peakRight_{0.0f};
  std::atomic<std::uint64_t> nonFinite_{0};
};

}  // namespace naar::audio
