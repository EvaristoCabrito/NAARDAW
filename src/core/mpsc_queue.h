#pragma once

// Fila sem lock de vários produtores e um consumidor, com tamanho fixo.
// Algoritmo de fila limitada de D. Vyukov: cada célula tem um número de
// sequência; produtores disputam a posição com compare_exchange.
//
// Usada pelo log (seção 13): qualquer thread, inclusive a de áudio, grava sem
// alocar e sem travar. Se a fila estiver cheia, tryPush devolve false.

#include <atomic>
#include <cstddef>
#include <memory>
#include <type_traits>
#include <utility>

#include "core/spsc_queue.h"

namespace naar {

template <typename T, std::size_t Capacity>
class MpscQueue {
  static_assert(Capacity >= 2 && (Capacity & (Capacity - 1)) == 0,
                "Capacity DEVE ser potência de 2");
  static_assert(std::is_nothrow_move_assignable_v<T> && std::is_nothrow_default_constructible_v<T>,
                "T DEVE ser movível sem exceção e construível por padrão");

 public:
  MpscQueue() : cells_(std::make_unique<Cell[]>(Capacity)) {
    for (std::size_t i = 0; i < Capacity; ++i) {
      cells_[i].sequence.store(i, std::memory_order_relaxed);
    }
  }
  MpscQueue(const MpscQueue&) = delete;
  MpscQueue& operator=(const MpscQueue&) = delete;

  bool tryPush(T value) noexcept {
    std::size_t pos = enqueuePos_.load(std::memory_order_relaxed);
    for (;;) {
      Cell& cell = cells_[pos & kMask];
      const std::size_t seq = cell.sequence.load(std::memory_order_acquire);
      const auto diff = static_cast<std::ptrdiff_t>(seq) - static_cast<std::ptrdiff_t>(pos);
      if (diff == 0) {
        if (enqueuePos_.compare_exchange_weak(pos, pos + 1, std::memory_order_relaxed)) {
          cell.value = std::move(value);
          cell.sequence.store(pos + 1, std::memory_order_release);
          return true;
        }
      } else if (diff < 0) {
        return false;  // cheia
      } else {
        pos = enqueuePos_.load(std::memory_order_relaxed);
      }
    }
  }

  // Só o consumidor chama.
  bool tryPop(T& out) noexcept {
    Cell& cell = cells_[dequeuePos_ & kMask];
    const std::size_t seq = cell.sequence.load(std::memory_order_acquire);
    if (static_cast<std::ptrdiff_t>(seq) - static_cast<std::ptrdiff_t>(dequeuePos_ + 1) < 0) {
      return false;  // vazia
    }
    out = std::move(cell.value);
    cell.sequence.store(dequeuePos_ + Capacity, std::memory_order_release);
    ++dequeuePos_;
    return true;
  }

 private:
  static constexpr std::size_t kMask = Capacity - 1;

  struct Cell {
    std::atomic<std::size_t> sequence{0};
    T value{};
  };

  alignas(kCacheLine) std::atomic<std::size_t> enqueuePos_{0};
  alignas(kCacheLine) std::size_t dequeuePos_ = 0;
  std::unique_ptr<Cell[]> cells_;
};

}  // namespace naar
