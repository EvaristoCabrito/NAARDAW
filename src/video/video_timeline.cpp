#include "video/video_timeline.h"

#include <algorithm>
#include <cmath>
#include <numbers>

namespace naar::video {

void Placement::toCanvas(double u, double v, double* px, double* py) const {
  const double a = (u - 0.5) * sx;
  const double b = (v - 0.5) * sy;
  *px = cx + cos * a - sin * b;
  *py = cy + sin * a + cos * b;
}

void Placement::toImage(double px, double py, double* u, double* v) const {
  const double dx = px - cx;
  const double dy = py - cy;
  *u = (cos * dx + sin * dy) / sx + 0.5;
  *v = (-sin * dx + cos * dy) / sy + 0.5;
}

Placement placement(const Layout& layout, int imageW, int imageH, int canvasW, int canvasH,
                    int projectW, int projectH) {
  const double sw = std::max(imageW, 1);
  const double sh = std::max(imageH, 1);
  const double cw = canvasW;
  const double ch = canvasH;
  const double fit = std::min(cw / sw, ch / sh);
  const double s = fit * std::max(layout.scale, 1e-6);
  Placement p;
  p.cx = cw / 2.0 + layout.x * cw / std::max(projectW, 1);
  p.cy = ch / 2.0 + layout.y * ch / std::max(projectH, 1);
  p.sx = s * sw;
  p.sy = s * sh;
  const double rad = layout.rotation * std::numbers::pi / 180.0;
  p.cos = std::cos(rad);
  p.sin = std::sin(rad);
  return p;
}

std::int64_t VideoTimeline::Clip::sourceFrame(Flicks time) const noexcept {
  if (frameRate.num <= 0) {
    return 0;
  }
  return std::max<std::int64_t>(flicksToFrames(time - origin(), frameRate), 0);
}

double VideoTimeline::Clip::opacityAt(Flicks time) const noexcept {
  double a = opacityCurve.empty() ? layout.opacity : curveAt(opacityCurve, time - origin());
  const Flicks in = time - start;
  if (fadeIn > 0 && in < fadeIn) {
    a *= curveValue(fadeInCurve, static_cast<double>(in) / static_cast<double>(fadeIn));
  }
  const Flicks out = end() - time;
  if (fadeOut > 0 && out < fadeOut) {
    a *= curveValue(fadeOutCurve, static_cast<double>(out) / static_cast<double>(fadeOut));
  }
  return std::clamp(a, 0.0, 1.0);
}

Shot shotAt(std::span<const VideoTimeline::Clip> track, Flicks time) {
  Shot s;
  for (const VideoTimeline::Clip& c : track) {
    if (c.start > time) {
      break;  // em ordem de início
    }
    if (time < c.end() && c.frameRate.num > 0) {
      if (s.clip != nullptr && c.start > s.clip->start) {
        s.from = s.clip;  // o anterior ainda aparece: c começou depois
      } else if (s.clip != nullptr) {
        continue;  // mesmo início: fica o primeiro
      }
      s.clip = &c;
    }
  }
  if (s.clip == nullptr || s.from == nullptr || s.clip->transition == Transition::Cut) {
    s.from = nullptr;
    return s;
  }
  // A transição dura a sobreposição dos dois.
  const Flicks a = s.clip->start;
  const Flicks b = std::min(s.from->end(), s.clip->end());
  s.progress =
      b > a ? std::clamp(static_cast<double>(time - a) / static_cast<double>(b - a), 0.0, 1.0)
            : 1.0;
  return s;
}

LocatedClip locateClip(const VideoTimeline& timeline, Flicks time) {
  for (const auto& track : timeline.tracks) {
    if (const Shot s = shotAt(track, time)) {
      return {s.clip, s.clip->sourceFrame(time)};
    }
  }
  return {};
}

}  // namespace naar::video
