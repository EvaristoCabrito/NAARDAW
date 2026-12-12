#pragma once

// Ring buffer de um clip (seção 5, "Streaming de disco").
//
// O transporte conta um índice de reprodução k a partir do último
// reposicionamento (época). O ring guarda, para cada k, o que o clip toca
// naquele instante, já na ordem de reprodução: um loop é só uma volta no
// mapa k -> posição na timeline (PlaybackMap), e a thread de disco escreve
// as amostras do começo do loop antes de o transporte chegar lá.
//
// Um escritor (thread de disco) e um leitor (thread de áudio ou de um worker).

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <limits>
#include <memory>

namespace naar::audio {

struct LoopRange {
  bool enabled = false;
  std::int64_t start = 0;  // amostras na timeline
  std::int64_t end = 0;

  bool active(std::int64_t origin) const noexcept { return enabled && end > start && origin < end; }
  friend bool operator==(const LoopRange&, const LoopRange&) = default;
};

// k -> posição na timeline (amostras).
struct PlaybackMap {
  std::int64_t origin = 0;
  LoopRange loop;

  std::int64_t positionAt(std::int64_t k) const noexcept {
    const std::int64_t p = origin + k;
    if (!loop.active(origin) || p < loop.end) {
      return p;
    }
    return loop.start + (p - loop.end) % (loop.end - loop.start);
  }
  // Quadros a partir de k até a próxima volta do loop.
  std::int64_t runLength(std::int64_t k) const noexcept {
    if (!loop.active(origin)) {
      return std::numeric_limits<std::int64_t>::max();
    }
    return loop.end - positionAt(k);
  }
};

// Época e índice da thread de áudio, para a thread de disco acompanhar.
struct EngineClock {
  std::atomic<std::uint32_t> epoch{0};       // a que o motor está tocando
  std::atomic<std::int64_t> k{0};            // próximo k que o motor vai pedir
  std::atomic<std::uint32_t> readyEpoch{0};  // época já pré-carregada pelo disco
};

class ClipStream {
 public:
  enum class ReadResult : std::uint8_t {
    Ok,        // dados copiados
    NotReady,  // ring ainda não preenchido para esta época: silêncio
    Underrun,  // faltaram dados: silêncio no que faltou
  };

  ClipStream() = default;
  ClipStream(const ClipStream&) = delete;
  ClipStream& operator=(const ClipStream&) = delete;

  // --- Leitor (thread de áudio) ---------------------------------------------
  // Copia [k, k + n) para out. Quadros antes de baseK são silêncio sem falha.
  ReadResult read(std::uint32_t epoch, std::int64_t k, int n, float* outL, float* outR) noexcept {
    inUse_.store(true, std::memory_order_seq_cst);
    ReadResult result = ReadResult::Ok;
    if (epoch_.load(std::memory_order_seq_cst) != epoch || epoch == 0) {
      result = ReadResult::NotReady;
      std::fill_n(outL, n, 0.0f);
      std::fill_n(outR, n, 0.0f);
    } else {
      const std::int64_t base = baseK_.load(std::memory_order_acquire);
      const std::int64_t written = writeK_.load(std::memory_order_acquire);
      for (int i = 0; i < n;) {
        const std::int64_t at = k + i;
        if (at < base) {
          outL[i] = 0.0f;
          outR[i] = 0.0f;
          ++i;
          continue;
        }
        if (at >= written) {
          std::fill(outL + i, outL + n, 0.0f);
          std::fill(outR + i, outR + n, 0.0f);
          result = ReadResult::Underrun;
          break;
        }
        const auto idx = static_cast<std::size_t>(at % capacity_);
        const auto run =
            static_cast<int>(std::min<std::int64_t>({static_cast<std::int64_t>(n - i), written - at,
                                                     capacity_ - static_cast<std::int64_t>(idx)}));
        std::copy_n(left_ + idx, run, outL + i);
        std::copy_n(right_ + idx, run, outR + i);
        i += run;
      }
      readK_.store(std::max(k + n, base), std::memory_order_release);
    }
    inUse_.store(false, std::memory_order_seq_cst);
    return result;
  }

  // --- Escritor (thread de disco) -------------------------------------------
  bool allocated() const noexcept { return data_ != nullptr; }
  std::int64_t capacity() const noexcept { return capacity_; }

  void allocate(std::int64_t frames) {
    data_ = std::make_unique<float[]>(static_cast<std::size_t>(frames) * 2);
    capacity_ = frames;
    left_ = data_.get();
    right_ = data_.get() + frames;
  }

  // Invalida o ring e espera o leitor sair dele. Depois disso o escritor pode
  // mexer em tudo (ou liberar a memória).
  void invalidate() noexcept {
    epoch_.store(0, std::memory_order_seq_cst);
    while (inUse_.load(std::memory_order_seq_cst)) {
      // Uma leitura dura microssegundos.
    }
  }

  void release() noexcept {
    invalidate();
    data_.reset();
    left_ = right_ = nullptr;
    capacity_ = 0;
  }

  // Recomeça vazio em `base` (chamar depois de invalidate()).
  void restart(std::int64_t base) noexcept {
    baseK_.store(base, std::memory_order_relaxed);
    writeK_.store(base, std::memory_order_relaxed);
    readK_.store(base, std::memory_order_relaxed);
  }

  void publish(std::uint32_t epoch) noexcept { epoch_.store(epoch, std::memory_order_seq_cst); }
  std::uint32_t epoch() const noexcept { return epoch_.load(std::memory_order_acquire); }

  std::int64_t baseK() const noexcept { return baseK_.load(std::memory_order_relaxed); }
  std::int64_t writeK() const noexcept { return writeK_.load(std::memory_order_relaxed); }
  std::int64_t readK() const noexcept { return readK_.load(std::memory_order_acquire); }
  // Espaço livre para escrever.
  std::int64_t space() const noexcept { return readK() + capacity_ - writeK(); }

  // Endereço do quadro k (o chamador respeita a volta do ring).
  float* leftAt(std::int64_t k) noexcept { return left_ + k % capacity_; }
  float* rightAt(std::int64_t k) noexcept { return right_ + k % capacity_; }
  // Pula para k sem escrever (o leitor já passou de tudo antes de k).
  void skipTo(std::int64_t k) noexcept {
    if (k > writeK_.load(std::memory_order_relaxed)) {
      writeK_.store(k, std::memory_order_release);
    }
  }
  void commit(std::int64_t frames) noexcept {
    writeK_.store(writeK_.load(std::memory_order_relaxed) + frames, std::memory_order_release);
  }

 private:
  std::unique_ptr<float[]> data_;
  float* left_ = nullptr;
  float* right_ = nullptr;
  std::int64_t capacity_ = 0;
  std::atomic<std::uint32_t> epoch_{0};
  std::atomic<bool> inUse_{false};
  std::atomic<std::int64_t> baseK_{0};
  std::atomic<std::int64_t> writeK_{0};
  std::atomic<std::int64_t> readK_{0};
};

}  // namespace naar::audio
