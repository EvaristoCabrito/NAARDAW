#pragma once

// Curvas de 0 a 1 por pontos no tempo: fades e automação (seções 4 e 5) e,
// desde a etapa 8, a automação dos clips de vídeo avaliada pelo compositor.

#include <cstdint>
#include <span>

#include "core/time.h"

namespace naar {

// Forma de uma curva de 0 a 1 (fades e segmentos de automação).
enum class CurveShape : std::uint8_t {
  Linear,
  Smooth,  // S (cosseno): começa e termina devagar
  Fast,    // sobe rápido e assenta: 1 - (1 - x)^2
  Slow,    // começa devagar: x^2
};

// x em [0, 1] -> [0, 1].
double curveValue(CurveShape shape, double x) noexcept;

struct CurvePoint {
  Flicks time = 0;
  double value = 0.0;                     // normalizado 0..1
  CurveShape curve = CurveShape::Linear;  // forma até o próximo ponto

  friend bool operator==(const CurvePoint&, const CurvePoint&) = default;
};

// Valor em `time` (pontos ordenados por tempo). Antes do primeiro e depois do
// último ponto, o valor deles; sem pontos, 0.
double curveAt(std::span<const CurvePoint> points, Flicks time) noexcept;

}  // namespace naar
