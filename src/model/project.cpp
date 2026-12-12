#include "model/project.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <numbers>

namespace naar::model {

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

namespace {
constexpr const char* kCurveNames[] = {"linear", "smooth", "fast", "slow"};
}  // namespace

const char* curveName(CurveShape shape) noexcept {
  return kCurveNames[static_cast<int>(shape)];
}

bool parseCurve(const char* name, CurveShape* out) noexcept {
  for (int i = 0; i < 4; ++i) {
    if (name != nullptr && std::strcmp(name, kCurveNames[i]) == 0) {
      *out = static_cast<CurveShape>(i);
      return true;
    }
  }
  return false;
}

const char* trackKindName(TrackKind kind) noexcept {
  switch (kind) {
    case TrackKind::Audio:
      return "audio";
    case TrackKind::Video:
      return "video";
    case TrackKind::Bus:
      return "bus";
    case TrackKind::Master:
      return "master";
  }
  return "audio";
}

const MediaStream* Media::audioStream(int n) const noexcept {
  int seen = 0;
  for (const MediaStream& s : streams) {
    if (s.kind == MediaStream::Kind::Audio) {
      if (seen == n) {
        return &s;
      }
      ++seen;
    }
  }
  return nullptr;
}

// --- Mapa de andamento --------------------------------------------------------

namespace {

double quartersPerBar(const TempoPoint& p) noexcept {
  return static_cast<double>(p.numerator) * 4.0 / static_cast<double>(std::max(p.denominator, 1));
}

double segmentQuarters(const TempoPoint& p, Flicks dt) noexcept {
  return static_cast<double>(dt) / static_cast<double>(kFlicksPerSecond) * p.bpm / 60.0;
}

}  // namespace

const TempoPoint& TempoMap::at(Flicks time) const noexcept {
  std::size_t i = 0;
  while (i + 1 < points.size() && points[i + 1].time <= time) {
    ++i;
  }
  return points[i];
}

double TempoMap::quartersAt(Flicks time) const noexcept {
  double q = 0.0;
  for (std::size_t i = 0; i < points.size(); ++i) {
    const bool last = i + 1 == points.size();
    if (last || points[i + 1].time > time) {
      return q + segmentQuarters(points[i], time - points[i].time);
    }
    q += segmentQuarters(points[i], points[i + 1].time - points[i].time);
  }
  return q;
}

Flicks TempoMap::timeAtQuarters(double quarters) const noexcept {
  double q = 0.0;
  for (std::size_t i = 0; i < points.size(); ++i) {
    const TempoPoint& p = points[i];
    const bool last = i + 1 == points.size();
    const double segment = last ? 0.0 : segmentQuarters(p, points[i + 1].time - p.time);
    if (last || q + segment > quarters) {
      const double seconds = (quarters - q) * 60.0 / p.bpm;
      return p.time + std::llround(seconds * static_cast<double>(kFlicksPerSecond));
    }
    q += segment;
  }
  return 0;
}

double TempoMap::barStartQuarters(Flicks time, std::int64_t* barIndex) const noexcept {
  const double target = quartersAt(time);
  double q = 0.0;
  std::int64_t bar = 0;
  for (std::size_t i = 0; i < points.size(); ++i) {
    const TempoPoint& p = points[i];
    const double qpb = quartersPerBar(p);
    const bool last = i + 1 == points.size();
    const double segment = last ? 0.0 : segmentQuarters(p, points[i + 1].time - p.time);
    if (last || q + segment > target) {
      const auto k = static_cast<std::int64_t>(std::floor((target - q) / qpb + 1e-9));
      if (barIndex != nullptr) {
        *barIndex = bar + std::max<std::int64_t>(k, 0);
      }
      return q + static_cast<double>(std::max<std::int64_t>(k, 0)) * qpb;
    }
    bar += static_cast<std::int64_t>(std::ceil(segment / qpb - 1e-9));
    q += segment;
  }
  return 0.0;
}

Flicks TempoMap::barStart(std::int64_t barIndex) const noexcept {
  double q = 0.0;
  std::int64_t bar = 0;
  for (std::size_t i = 0; i < points.size(); ++i) {
    const TempoPoint& p = points[i];
    const double qpb = quartersPerBar(p);
    const bool last = i + 1 == points.size();
    const double segment = last ? 0.0 : segmentQuarters(p, points[i + 1].time - p.time);
    const auto bars = last ? 0 : static_cast<std::int64_t>(std::ceil(segment / qpb - 1e-9));
    if (last || bar + bars > barIndex) {
      return timeAtQuarters(q + static_cast<double>(barIndex - bar) * qpb);
    }
    bar += bars;
    q += segment;
  }
  return 0;
}

// --- Projeto ----------------------------------------------------------------

Track* Project::findTrack(Id id) noexcept {
  if (master.id == id) {
    return &master;
  }
  for (Track& t : tracks) {
    if (t.id == id) {
      return &t;
    }
  }
  return nullptr;
}

const Track* Project::findTrack(Id id) const noexcept {
  // NOLINTNEXTLINE(cppcoreguidelines-pro-type-const-cast)
  return const_cast<Project*>(this)->findTrack(id);
}

int Project::trackIndex(Id id) const noexcept {
  for (std::size_t i = 0; i < tracks.size(); ++i) {
    if (tracks[i].id == id) {
      return static_cast<int>(i);
    }
  }
  return -1;
}

Media* Project::findMedia(Id id) noexcept {
  for (Media& m : media) {
    if (m.id == id) {
      return &m;
    }
  }
  return nullptr;
}

const Media* Project::findMedia(Id id) const noexcept {
  // NOLINTNEXTLINE(cppcoreguidelines-pro-type-const-cast)
  return const_cast<Project*>(this)->findMedia(id);
}

bool Project::findClip(Id clipId, Id* trackId, std::size_t* index) const noexcept {
  for (const Track& t : tracks) {
    for (std::size_t i = 0; i < t.clips.size(); ++i) {
      if (t.clips[i].id == clipId) {
        if (trackId != nullptr) {
          *trackId = t.id;
        }
        if (index != nullptr) {
          *index = i;
        }
        return true;
      }
    }
  }
  return false;
}

const Clip* Project::clip(Id clipId) const noexcept {
  Id track = kNoId;
  std::size_t index = 0;
  if (!findClip(clipId, &track, &index)) {
    return nullptr;
  }
  return &findTrack(track)->clips[index];
}

Flicks Project::endTime() const noexcept {
  Flicks end = 0;
  for (const Track& t : tracks) {
    for (const Clip& c : t.clips) {
      end = std::max(end, c.end());
    }
  }
  return end;
}

Project makeEmptyProject() {
  Project p;
  p.master.id = p.newId();
  p.master.kind = TrackKind::Master;
  p.master.name = "Master";
  return p;
}

// --- Fader e pan ----------------------------------------------------------------

namespace {
// Ganho no topo do fader (+6 dB).
const float kMaxGain = std::pow(10.0f, kMaxVolumeDb / 20.0f);
}  // namespace

float dbToGain(float db) noexcept {
  if (db <= kMinVolumeDb) {
    return 0.0f;
  }
  return std::pow(10.0f, db / 20.0f);
}

float gainToDb(float gain) noexcept {
  if (gain <= 0.0f) {
    return kMinVolumeDb;
  }
  return std::max(kMinVolumeDb, 20.0f * std::log10(gain));
}

float volumeToNormalized(float db) noexcept {
  const float g = dbToGain(std::min(db, kMaxVolumeDb));
  return std::cbrt(g / kMaxGain);
}

float normalizedToVolume(double normalized) noexcept {
  const auto n = static_cast<float>(std::clamp(normalized, 0.0, 1.0));
  return std::min(kMaxVolumeDb, gainToDb(kMaxGain * n * n * n));
}

void panGains(float pan, float* left, float* right) noexcept {
  // Balanço estéreo de potência constante: no centro, ganho 1 nos dois lados;
  // para um lado, o outro cai até o silêncio.
  pan = std::clamp(pan, -1.0f, 1.0f);
  const float half = std::numbers::pi_v<float> / 2.0f;
  *left = pan <= 0.0f ? 1.0f : std::cos(pan * half);
  *right = pan >= 0.0f ? 1.0f : std::cos(-pan * half);
}

double fadeInGain(const Fade& fade, Flicks t) noexcept {
  if (fade.length <= 0 || t >= fade.length) {
    return 1.0;
  }
  if (t <= 0) {
    return 0.0;
  }
  return curveValue(fade.curve, static_cast<double>(t) / static_cast<double>(fade.length));
}

double fadeOutGain(const Fade& fade, Flicks remaining) noexcept {
  return fadeInGain(fade, remaining);
}

double automationValue(const AutomationLane& lane, Flicks time) noexcept {
  const auto& pts = lane.points;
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
                                   [](Flicks t, const AutomationPoint& p) { return t < p.time; });
  const AutomationPoint& b = *it;
  const AutomationPoint& a = *(it - 1);
  if (b.time == a.time) {
    return b.value;
  }
  const double x = static_cast<double>(time - a.time) / static_cast<double>(b.time - a.time);
  return a.value + (b.value - a.value) * curveValue(a.curve, x);
}

}  // namespace naar::model
