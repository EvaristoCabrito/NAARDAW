#pragma once

// O que a thread de áudio enxerga de uma gravação (etapa 5): uma fila de
// amostras por trilha armada e os contadores. A memória é toda alocada pela
// interface antes de o motor receber a sessão; o motor só escreve nas filas e
// nos atômicos.

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <vector>

#include "core/spsc_queue.h"

namespace naar::audio {

// Fila de amostras float sem lock, um produtor (áudio) e um consumidor (a
// thread do disco). Capacidade potência de 2, em amostras.
class SampleRing {
 public:
  explicit SampleRing(std::size_t capacity)
      : data_(std::make_unique<float[]>(capacity)), mask_(capacity - 1) {}
  SampleRing(const SampleRing&) = delete;
  SampleRing& operator=(const SampleRing&) = delete;

  std::size_t capacity() const noexcept { return mask_ + 1; }
  // Produtor: quanto cabe agora.
  std::size_t space() const noexcept {
    return capacity() -
           (head_.load(std::memory_order_relaxed) - tail_.load(std::memory_order_acquire));
  }
  // Produtor: escreve `count` amostras de uma vez com fn(i) (só se couber).
  template <typename Fn>
  bool write(std::size_t count, Fn&& fn) noexcept {
    if (space() < count) {
      return false;
    }
    const std::uint64_t head = head_.load(std::memory_order_relaxed);
    for (std::size_t i = 0; i < count; ++i) {
      data_[(head + i) & mask_] = fn(i);
    }
    head_.store(head + count, std::memory_order_release);
    return true;
  }
  // Consumidor: até `max` amostras em out. Devolve quantas.
  std::size_t read(float* out, std::size_t max) noexcept {
    const std::uint64_t tail = tail_.load(std::memory_order_relaxed);
    const std::uint64_t head = head_.load(std::memory_order_acquire);
    const auto n = static_cast<std::size_t>(std::min<std::uint64_t>(head - tail, max));
    for (std::size_t i = 0; i < n; ++i) {
      out[i] = data_[(tail + i) & mask_];
    }
    tail_.store(tail + n, std::memory_order_release);
    return n;
  }
  // Maior ocupação vista pelo produtor (amostras), para as medições.
  std::size_t peak() const noexcept { return peak_.load(std::memory_order_relaxed); }
  void notePeak() noexcept {
    const std::size_t used = capacity() - space();
    if (used > peak_.load(std::memory_order_relaxed)) {
      peak_.store(used, std::memory_order_relaxed);
    }
  }

 private:
  std::unique_ptr<float[]> data_;
  std::uint64_t mask_;
  alignas(kCacheLine) std::atomic<std::uint64_t> head_{0};
  alignas(kCacheLine) std::atomic<std::uint64_t> tail_{0};
  std::atomic<std::size_t> peak_{0};
};

// Uma trilha armada: os canais da entrada que ela grava.
struct RecordTake {
  int inputChannel = 0;
  bool stereo = true;
  std::unique_ptr<SampleRing> ring;  // intercalado (1 ou 2 canais)
  int channels() const noexcept { return stereo ? 2 : 1; }
};

// Nota tocada ao vivo durante a gravação, na posição da timeline que o
// músico ouvia ao tocar (amostras).
// Nota tocada ou solta; ou, para a expressão por nota (MPE, etapa 9), pitch
// bend, pressão (do canal ou da tecla `key`) e CC74 (brilho).
struct RecordedMidi {
  enum class Kind : std::uint8_t { Note, Bend, ChannelPressure, KeyPressure, Brightness };
  std::int64_t pos = 0;
  Kind kind = Kind::Note;
  std::uint8_t channel = 0;
  std::uint8_t key = 0;
  bool on = false;
  float velocity = 0.0f;  // Note: a velocidade; os outros: o valor, 0..1
};

struct RecordSession {
  std::vector<RecordTake> takes;
  // Gravar também as notas ao vivo (trilhas armadas com entrada MIDI).
  bool recordMidi = false;
  SpscQueue<RecordedMidi, 16384> midi;
  std::atomic<std::uint64_t> midiOverflows{0};
  // Escrito pelo motor na primeira amostra gravada: a posição dela na
  // timeline, em amostras (já descontadas a ida e volta, a calibração e o PDC).
  std::atomic<std::int64_t> start{0};
  std::atomic<bool> started{false};
  // Amostras gravadas por trilha (todas iguais).
  std::atomic<std::uint64_t> frames{0};
  // A fila de alguma trilha não tinha espaço: amostras perdidas (falha de disco).
  std::atomic<std::uint64_t> overflows{0};
  // A entrada faltou enquanto gravava (silêncio no lugar, a posição continua certa).
  std::atomic<std::uint64_t> inputGaps{0};
};

// Medida da latência que o relógio não vê (conversores, cabo): o motor toca
// um impulso e guarda a entrada alinhada pela ida e volta informada. Onde o
// impulso aparece, menos onde ele saiu, é a calibração (D-069).
struct CalibrationRun {
  explicit CalibrationRun(std::size_t frames) : buffer(frames, 0.0f) {}
  std::vector<float> buffer;      // a entrada (canais somados), alocada pela interface
  std::size_t filled = 0;         // thread de áudio
  std::int64_t alignedStart = 0;  // índice alinhado de buffer[0]
  std::int64_t impulseAt = 0;     // índice (de saída) do impulso
  bool started = false;
  // O motor terminou e não mexe mais aqui.
  std::atomic<bool> done{false};
};

// Resultado: a calibração em amostras, ou false se o impulso não apareceu.
inline bool calibrationResult(const CalibrationRun& run, std::int64_t* samples,
                              float* peakOut = nullptr) noexcept {
  std::size_t best = 0;
  float peak = 0.0f;
  for (std::size_t i = 0; i < run.filled; ++i) {
    const float v = run.buffer[i] < 0.0f ? -run.buffer[i] : run.buffer[i];
    if (v > peak) {
      peak = v;
      best = i;
    }
  }
  if (peakOut != nullptr) {
    *peakOut = peak;
  }
  if (peak < 0.02f) {
    return false;
  }
  *samples = run.alignedStart + static_cast<std::int64_t>(best) - run.impulseAt;
  return true;
}

}  // namespace naar::audio
