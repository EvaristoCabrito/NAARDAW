#include "model/project.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <numbers>

namespace naar::model {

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

const char* clipKindName(ClipKind kind) noexcept {
  switch (kind) {
    case ClipKind::Audio:
      return "audio";
    case ClipKind::Midi:
      return "midi";
    case ClipKind::Video:
      return "video";
    case ClipKind::Generator:
      return "generator";
  }
  return "audio";
}

namespace {
constexpr const char* kBlendNames[] = {"normal", "add", "multiply", "screen"};
constexpr const char* kTransitionNames[] = {"cut", "dissolve", "fadeToBlack", "ofx"};

template <typename E, std::size_t N>
bool parseName(const char* name, const char* const (&names)[N], E* out) noexcept {
  for (std::size_t i = 0; i < N; ++i) {
    if (name != nullptr && std::strcmp(name, names[i]) == 0) {
      *out = static_cast<E>(i);
      return true;
    }
  }
  return false;
}
}  // namespace

const char* blendModeName(BlendMode mode) noexcept {
  return kBlendNames[static_cast<int>(mode)];
}

bool parseBlendMode(const char* name, BlendMode* out) noexcept {
  return parseName(name, kBlendNames, out);
}

const char* transitionKindName(TransitionKind kind) noexcept {
  return kTransitionNames[static_cast<int>(kind)];
}

bool parseTransitionKind(const char* name, TransitionKind* out) noexcept {
  return parseName(name, kTransitionNames, out);
}

const OfxParamValue* OfxSlot::param(const std::string& paramName) const noexcept {
  for (const OfxParamValue& p : params) {
    if (p.name == paramName) {
      return &p;
    }
  }
  return nullptr;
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

const char* inputKindName(InputKind kind) noexcept {
  switch (kind) {
    case InputKind::Audio:
      return "audio";
    case InputKind::Midi:
      return "midi";
    case InputKind::None:
      break;
  }
  return "none";
}

namespace {
constexpr const char* kModeNames[] = {"off", "read", "write", "touch", "latch"};
}  // namespace

const char* automationModeName(AutomationMode mode) noexcept {
  return kModeNames[static_cast<int>(mode)];
}

bool parseAutomationMode(const char* name, AutomationMode* out) noexcept {
  for (int i = 0; i < 5; ++i) {
    if (name != nullptr && std::strcmp(name, kModeNames[i]) == 0) {
      *out = static_cast<AutomationMode>(i);
      return true;
    }
  }
  return false;
}

namespace {

const MediaStream* nthStream(const std::vector<MediaStream>& streams, MediaStream::Kind kind,
                             int n) noexcept {
  int seen = 0;
  for (const MediaStream& s : streams) {
    if (s.kind == kind) {
      if (seen == n) {
        return &s;
      }
      ++seen;
    }
  }
  return nullptr;
}

}  // namespace

const MediaStream* Media::audioStream(int n) const noexcept {
  return nthStream(streams, MediaStream::Kind::Audio, n);
}

const MediaStream* Media::videoStream(int n) const noexcept {
  return nthStream(streams, MediaStream::Kind::Video, n);
}

const MediaStream* Media::clipStream(const Clip& c) const noexcept {
  switch (c.kind) {
    case ClipKind::Audio:
      return audioStream(c.stream);
    case ClipKind::Video:
      return videoStream(c.stream);
    case ClipKind::Midi:
    case ClipKind::Generator:
      break;
  }
  return nullptr;
}

// --- Mapa de andamento --------------------------------------------------------

namespace {

double quartersPerBar(const TempoPoint& p) noexcept {
  return static_cast<double>(p.numerator) * 4.0 / static_cast<double>(std::max(p.denominator, 1));
}

// Folga ao decidir em que compasso um instante cai: o instante que volta de
// semínimas para flicks erra até 1 flick (remapTime).
constexpr double kBarEpsilon = 1e-6;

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
      const auto k = static_cast<std::int64_t>(std::floor((target - q) / qpb + kBarEpsilon));
      if (barIndex != nullptr) {
        *barIndex = bar + std::max<std::int64_t>(k, 0);
      }
      return q + static_cast<double>(std::max<std::int64_t>(k, 0)) * qpb;
    }
    bar += static_cast<std::int64_t>(std::ceil(segment / qpb - kBarEpsilon));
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
    const auto bars = last ? 0 : static_cast<std::int64_t>(std::ceil(segment / qpb - kBarEpsilon));
    if (last || bar + bars > barIndex) {
      return timeAtQuarters(q + static_cast<double>(barIndex - bar) * qpb);
    }
    bar += bars;
    q += segment;
  }
  return 0;
}

Flicks remapTime(const TempoMap& from, const TempoMap& to, Flicks time) noexcept {
  return to.timeAtQuarters(from.quartersAt(time));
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
  return automationValue(lane.points, time);
}

double automationValue(std::span<const AutomationPoint> pts, Flicks time) noexcept {
  return curveAt(pts, time);
}

std::vector<AutomationPoint> overwriteAutomation(std::span<const AutomationPoint> old, Flicks from,
                                                 Flicks to,
                                                 std::span<const AutomationPoint> recorded,
                                                 Flicks glide) {
  to = std::max(to, from);
  glide = std::max<Flicks>(glide, 0);
  std::vector<AutomationPoint> out;
  out.reserve(old.size() + recorded.size() + 2);
  for (const AutomationPoint& p : old) {
    if (p.time < from) {
      out.push_back(p);
    }
  }
  if (!old.empty()) {
    out.push_back(AutomationPoint{from, automationValue(old, from), CurveShape::Linear});
  }
  for (AutomationPoint p : recorded) {
    p.time = std::clamp(p.time, from, to);
    p.value = std::clamp(p.value, 0.0, 1.0);
    p.curve = CurveShape::Linear;
    out.push_back(p);
  }
  if (!old.empty()) {
    const Flicks back = to + glide;
    out.push_back(AutomationPoint{back, automationValue(old, back), CurveShape::Linear});
    for (const AutomationPoint& p : old) {
      if (p.time > back) {
        out.push_back(p);
      }
    }
  }
  std::stable_sort(out.begin(), out.end(), [](const AutomationPoint& a, const AutomationPoint& b) {
    return a.time < b.time;
  });
  return out;
}

std::vector<AutomationPoint> thinAutomation(std::span<const AutomationPoint> points,
                                            double tolerance) {
  const std::size_t n = points.size();
  if (n < 3) {
    return {points.begin(), points.end()};
  }
  // Douglas-Peucker sem recursão, na vertical (o tempo não tem erro).
  std::vector<char> keep(n, 0);
  keep.front() = 1;
  keep.back() = 1;
  std::vector<std::pair<std::size_t, std::size_t>> stack{{0, n - 1}};
  while (!stack.empty()) {
    const auto [a, b] = stack.back();
    stack.pop_back();
    if (b <= a + 1) {
      continue;
    }
    const AutomationPoint& pa = points[a];
    const AutomationPoint& pb = points[b];
    std::size_t worst = 0;
    double worstError = -1.0;
    for (std::size_t i = a + 1; i < b; ++i) {
      double error = 0.0;
      // Curva que não é reta, degrau ou ponto no mesmo instante: fica.
      if (points[i].curve != CurveShape::Linear || pa.time == pb.time ||
          points[i].time == points[i - 1].time || points[i].time == points[i + 1].time) {
        error = 2.0;
      } else {
        const double x =
            static_cast<double>(points[i].time - pa.time) / static_cast<double>(pb.time - pa.time);
        error = std::fabs(points[i].value - (pa.value + (pb.value - pa.value) * x));
      }
      if (error > worstError) {
        worstError = error;
        worst = i;
      }
    }
    if (pa.curve != CurveShape::Linear) {
      worstError = 2.0;  // o segmento a..b deixaria de seguir a curva de a
    }
    if (worstError > tolerance) {
      keep[worst] = 1;
      stack.emplace_back(a, worst);
      stack.emplace_back(worst, b);
    }
  }
  std::vector<AutomationPoint> out;
  for (std::size_t i = 0; i < n; ++i) {
    if (keep[i] != 0) {
      out.push_back(points[i]);
    }
  }
  return out;
}

}  // namespace naar::model