#include "ui/editor_state.h"

#include <cmath>
#include <format>

namespace naar::ui {

std::string formatTime(Flicks t) {
  const bool negative = t < 0;
  const std::int64_t ms = (negative ? -t : t) / (kFlicksPerSecond / 1000);
  return std::format("{}{}:{:02}.{:03}", negative ? "-" : "", ms / 60000, (ms / 1000) % 60,
                     ms % 1000);
}

std::string formatBars(const model::TempoMap& tempo, Flicks t) {
  std::int64_t bar = 0;
  const double barStart = tempo.barStartQuarters(t, &bar);
  const model::TempoPoint& tp = tempo.at(t);
  const double beatQuarters = 4.0 / tp.denominator;
  const double inBar = tempo.quartersAt(t) - barStart;
  const auto beat = static_cast<std::int64_t>(std::floor(inBar / beatQuarters + 1e-9));
  const auto tick = static_cast<std::int64_t>(
      std::floor((inBar - static_cast<double>(beat) * beatQuarters) * 960.0 + 1e-6));
  return std::format("{}.{}.{:03}", bar + 1, beat + 1, tick);
}

std::string formatDb(float db) {
  if (db <= model::kMinVolumeDb) {
    return "-inf dB";
  }
  return std::format("{:+.1f} dB", db);
}

double gridQuarters(const model::TempoMap& tempo, Flicks around, double pixelsPerSecond) {
  const model::TempoPoint& tp = tempo.at(around);
  const double quarterPx = pixelsPerSecond * 60.0 / tp.bpm;
  const double beat = 4.0 / tp.denominator;
  const double bar = beat * tp.numerator;
  // O menor passo com pelo menos 14 pixels.
  for (const double step : {beat / 4.0, beat / 2.0, beat}) {
    if (step * quarterPx >= 14.0) {
      return step;
    }
  }
  double step = bar;
  while (step * quarterPx < 14.0) {
    step *= 2.0;
  }
  return step;
}

Flicks snapToGrid(const model::TempoMap& tempo, Flicks t, double pixelsPerSecond) {
  const double step = gridQuarters(tempo, t, pixelsPerSecond);
  const double barStart = tempo.barStartQuarters(t);
  const double q = tempo.quartersAt(t);
  const double snapped = barStart + std::round((q - barStart) / step) * step;
  return tempo.timeAtQuarters(std::max(0.0, snapped));
}

}  // namespace naar::ui
