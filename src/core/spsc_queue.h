#pragma once

// Fila sem lock de um produtor e um consumidor, com tamanho fixo (seção 3).
//
// - A memória é alocada uma vez no construtor (na thread da interface).
//   tryPush e tryPop não alocam, não travam e não lançam exceção: podem ser
//   chamados na thread de áudio.
// - Exatamente uma thread chama tryPush e exatamente uma chama tryPop.

#include <atomic>
#include <cstddef>
#include <memory>
#include <new>
#include <type_traits>
#include <utility>

namespace naar {

inline constexpr std::size_t kCacheLine = 64;

template <typename T, std::size_t Capacity>
class SpscQueue {
  static_assert(Capacity >= 2 && (Capacity & (Capacity - 1)) == 0,
                "Capacity DEVE ser potência de 2");
  static_assert(std::is_nothrow_move_assignable_v<T> && std::is_nothrow_default_constructible_v<T>,
                "T DEVE ser movível sem exceção e construível por padrão");

 public:
  SpscQueue() : slots_(std::make_unique<T[]>(Capacity)) {}
  SpscQueue(const SpscQueue&) = delete;
  SpscQueue& operator=(const SpscQueue&) = delete;

  static constexpr std::size_t capacity() noexcept { return Capacity; }

  // Produtor. Devolve false se a fila estiver cheia.
  bool tryPush(T value) noexcept {
    const std::size_t head = producer_.head.load(std::memory_order_relaxed);
    if (head - producer_.cachedTail == Capacity) {
      producer_.cachedTail = consumer_.tail.load(std::memory_order_acquire);
      if (head - producer_.cachedTail == Capacity) {
        return false;
      }
    }
    slots_[head & kMask] = std::move(value);
    producer_.head.store(head + 1, std::memory_order_release);
    return true;
  }

  // Consumidor. Devolve false se a fila estiver vazia.
  bool tryPop(T& out) noexcept {
    const std::size_t tail = consumer_.tail.load(std::memory_order_relaxed);
    if (tail == consumer_.cachedHead) {
      consumer_.cachedHead = producer_.head.load(std::memory_order_acquire);
      if (tail == consumer_.cachedHead) {
        return false;
      }
    }
    out = std::move(slots_[tail & kMask]);
    consumer_.tail.store(tail + 1, std::memory_order_release);
    return true;
  }

  // Aproximado: exato apenas quando nenhuma das duas threads está ativa.
  std::size_t sizeApprox() const noexcept {
    const std::size_t head = producer_.head.load(std::memory_order_acquire);
    const std::size_t tail = consumer_.tail.load(std::memory_order_acquire);
    return head - tail;
  }

 private:
  static constexpr std::size_t kMask = Capacity - 1;

  // Cada lado fica na sua linha de cache para evitar falso compartilhamento.
  struct alignas(kCacheLine) Producer {
    std::atomic<std::size_t> head{0};
    std::size_t cachedTail = 0;
  };
  struct alignas(kCacheLine) Consumer {
    std::atomic<std::size_t> tail{0};
    std::size_t cachedHead = 0;
  };

  Producer producer_;
  Consumer consumer_;
  std::unique_ptr<T[]> slots_;
};

}  // namespace naar
