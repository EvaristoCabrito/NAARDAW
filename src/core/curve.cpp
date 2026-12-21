#include "core/curve.h"

#include <algorithm>
#include <cmath>
#include <numbers>

namespace naar {

double curveValue(CurveShape shape, double x) noexcept {
  x = std::clamp(x, 0.0, 1.0);
  switch (shape) {
    case CurveShape::Linear:
      return x;
    case CurveShape::Smooth:
      return 0.5 - 0.5 * std::cos(std::numbers::pi * x);
    case CurveShape::Fast:
      return 1.0 - (1.0 - x) * (1.0 - x);
    case CurveShape::Slow:
      return x * x;
  }
  return x;
}

double curveAt(std::span<const CurvePoint> pts, Flicks time) noexcept {
  if (pts.empty()) {
    return 0.0;
  }
  if (time <= pts.front().time) {
    return pts.front().value;
  }
  if (time >= pts.back().time) {
    return pts.back().value;
  }
  const auto it = std::upper_bound(pts.begin(), pts.end(), time,
                                   [](Flicks t, const CurvePoint& p) { return t < p.time; });
  const CurvePoint& b = *it;
  const CurvePoint& a = *(it - 1);
  if (b.time == a.time) {
    return b.value;
  }
  const double x = static_cast<double>(time - a.time) / static_cast<double>(b.time - a.time);
  return a.value + (b.value - a.value) * curveValue(a.curve, x);
}

}  // namespace naar
