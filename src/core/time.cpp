#include "core/time.h"

#if defined(_MSC_VER) && !defined(__clang__)
#include <intrin.h>
#endif

namespace naar {
namespace {

struct U128 {
  std::uint64_t hi = 0;
  std::uint64_t lo = 0;
};

U128 mul64(std::uint64_t a, std::uint64_t b) noexcept {
#if defined(_MSC_VER) && !defined(__clang__)
  U128 r;
  r.lo = _umul128(a, b, &r.hi);
  return r;
#else
  const unsigned __int128 p = static_cast<unsigned __int128>(a) * b;
  return {static_cast<std::uint64_t>(p >> 64), static_cast<std::uint64_t>(p)};
#endif
}

// Precondição: n.hi < d (o quociente cabe em 64 bits).
std::uint64_t div128(U128 n, std::uint64_t d, std::uint64_t& remainder) noexcept {
#if defined(_MSC_VER) && !defined(__clang__)
  return _udiv128(n.hi, n.lo, d, &remainder);
#else
  const unsigned __int128 v = (static_cast<unsigned __int128>(n.hi) << 64) | n.lo;
  remainder = static_cast<std::uint64_t>(v % d);
  return static_cast<std::uint64_t>(v / d);
#endif
}

std::uint64_t magnitude(std::int64_t v) noexcept {
  // Correto também para INT64_MIN.
  return v < 0 ? std::uint64_t{0} - static_cast<std::uint64_t>(v) : static_cast<std::uint64_t>(v);
}

}  // namespace

std::int64_t mulDiv(std::int64_t a, std::int64_t b, std::int64_t c, Rounding rounding) noexcept {
  constexpr std::int64_t kMax = std::numeric_limits<std::int64_t>::max();
  constexpr std::int64_t kMin = std::numeric_limits<std::int64_t>::min();
  if (c <= 0) {
    return 0;  // Precondição violada: c > 0. Nunca acontece com taxas válidas.
  }

  const bool negative = (a < 0) != (b < 0);
  const std::uint64_t uc = static_cast<std::uint64_t>(c);
  const U128 product = mul64(magnitude(a), magnitude(b));
  if (product.hi >= uc) {
    return negative ? kMin : kMax;
  }

  std::uint64_t rem = 0;
  const std::uint64_t q = div128(product, uc, rem);

  // Quociente e resto "de piso": valor = qf + rf / c, com 0 <= rf < c.
  // qf é calculado em 128 bits lógicos para detectar saturação.
  std::int64_t qf = 0;
  std::uint64_t rf = 0;
  if (!negative) {
    if (q > static_cast<std::uint64_t>(kMax)) {
      return kMax;
    }
    qf = static_cast<std::int64_t>(q);
    rf = rem;
  } else {
    const std::uint64_t limit = static_cast<std::uint64_t>(kMax) + 1;  // |kMin|
    const std::uint64_t mag = q + (rem != 0 ? 1 : 0);
    if (mag > limit || (mag < q)) {
      return kMin;
    }
    qf = mag == limit ? kMin : -static_cast<std::int64_t>(mag);
    rf = rem != 0 ? uc - rem : 0;
  }

  switch (rounding) {
    case Rounding::Down:
      return qf;
    case Rounding::Up:
      return (rf != 0 && qf != kMax) ? qf + 1 : qf;
    case Rounding::Nearest:
      // rf >= c/2, sem overflow: rf >= c - rf.
      return (rf != 0 && rf >= uc - rf && qf != kMax) ? qf + 1 : qf;
  }
  return qf;
}

}  // namespace naar
