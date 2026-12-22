#pragma once

// Tempo do modelo em flicks (seção 4 da espec).
//
// 1 s = 705 600 000 flicks. Essa unidade divide exatamente as taxas de
// amostragem 44,1k, 48k, 88,2k, 96k e 192k e as taxas de quadro 23,976, 24,
// 25, 29,97, 30, 50, 59,94 e 60. Posições na timeline NÃO DEVEM usar double.
//
// Regras de arredondamento (as únicas do projeto):
// - amostras/quadros -> flicks: exato nas taxas suportadas; nas demais,
//   Rounding::Nearest por padrão (meio arredonda para +infinito).
// - flicks -> amostras/quadros: Rounding::Down por padrão (piso, em direção a
//   -infinito). É a regra do compositor: "arredondado para baixo na grade".
// - Resultados fora da faixa de int64 saturam em kFlicksMin/kFlicksMax.

#include <cstdint>
#include <limits>

namespace naar {

using Flicks = std::int64_t;

inline constexpr Flicks kFlicksPerSecond = 705'600'000;
inline constexpr Flicks kFlicksMax = std::numeric_limits<Flicks>::max();
inline constexpr Flicks kFlicksMin = std::numeric_limits<Flicks>::min();

enum class Rounding : std::uint8_t {
  Down,     // piso (-infinito)
  Nearest,  // mais próximo; meio vai para +infinito
  Up,       // teto (+infinito)
};

// Taxa racional num/den por segundo (ex.: 30000/1001 quadros por segundo).
struct Rational {
  std::int64_t num = 0;
  std::int64_t den = 1;

  friend constexpr bool operator==(const Rational&, const Rational&) = default;
};

namespace frame_rates {
inline constexpr Rational k23_976{24000, 1001};
inline constexpr Rational k24{24, 1};
inline constexpr Rational k25{25, 1};
inline constexpr Rational k29_97{30000, 1001};
inline constexpr Rational k30{30, 1};
inline constexpr Rational k50{50, 1};
inline constexpr Rational k59_94{60000, 1001};
inline constexpr Rational k60{60, 1};
}  // namespace frame_rates

// a * b / c com intermediário de 128 bits. c DEVE ser maior que zero.
// Satura em int64 se o resultado não couber.
[[nodiscard]] std::int64_t mulDiv(std::int64_t a, std::int64_t b, std::int64_t c,
                                  Rounding rounding) noexcept;

// As contas de 128 bits do mulDiv sem intrínsecos: o x86 (ponte de 32 bits,
// etapa 9) não tem _umul128 nem _udiv128. Testadas contra eles no x64.
namespace detail {
struct U128 {
  std::uint64_t hi = 0;
  std::uint64_t lo = 0;
};
[[nodiscard]] U128 mul64Portable(std::uint64_t a, std::uint64_t b) noexcept;
// Precondição: n.hi < d (o quociente cabe em 64 bits).
[[nodiscard]] std::uint64_t div128Portable(U128 n, std::uint64_t d,
                                           std::uint64_t& remainder) noexcept;
}  // namespace detail

[[nodiscard]] constexpr bool isExactSampleRate(std::int64_t sampleRate) noexcept {
  return sampleRate > 0 && kFlicksPerSecond % sampleRate == 0;
}

[[nodiscard]] constexpr bool isExactFrameRate(Rational fps) noexcept {
  return fps.num > 0 && fps.den > 0 && (kFlicksPerSecond * fps.den) % fps.num == 0;
}

[[nodiscard]] inline Flicks samplesToFlicks(std::int64_t samples, std::int64_t sampleRate,
                                            Rounding rounding = Rounding::Nearest) noexcept {
  return mulDiv(samples, kFlicksPerSecond, sampleRate, rounding);
}

[[nodiscard]] inline std::int64_t flicksToSamples(Flicks time, std::int64_t sampleRate,
                                                  Rounding rounding = Rounding::Down) noexcept {
  return mulDiv(time, sampleRate, kFlicksPerSecond, rounding);
}

// Início do quadro `frame` na taxa `fps`.
[[nodiscard]] inline Flicks framesToFlicks(std::int64_t frame, Rational fps,
                                           Rounding rounding = Rounding::Nearest) noexcept {
  // frame * den * kFlicksPerSecond / num. den * kFlicksPerSecond cabe em int64
  // para qualquer den < 13 bilhões.
  return mulDiv(frame, fps.den * kFlicksPerSecond, fps.num, rounding);
}

// Quadro que contém o instante `time` (piso por padrão).
[[nodiscard]] inline std::int64_t flicksToFrames(Flicks time, Rational fps,
                                                 Rounding rounding = Rounding::Down) noexcept {
  return mulDiv(time, fps.num, fps.den * kFlicksPerSecond, rounding);
}

[[nodiscard]] constexpr Flicks secondsToFlicks(std::int64_t seconds) noexcept {
  return seconds * kFlicksPerSecond;
}

}  // namespace naar
