#include "model/edits.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <map>
#include <utility>

namespace naar::model::edits {

namespace {

double finiteOr(double x, double fallback) {
  return std::isfinite(x) ? x : fallback;
}

std::vector<Id> tracksOf(const Project& p, TrackKind kind) {
  std::vector<Id> ids;
  for (const Track& t : p.tracks) {
    if (t.kind == kind) {
      ids.push_back(t.id);
    }
  }
  return ids;
}

int ordinal(const std::vector<Id>& list, Id track) {
  const auto it = std::find(list.begin(), list.end(), track);
  return it == list.end() ? -1 : static_cast<int>(it - list.begin());
}

// Clips de áudio e MIDI ficam nas trilhas de áudio; os de vídeo, nas de vídeo.
// As edições que trocam de trilha andam nas trilhas do tipo de cada clip.
constexpr std::size_t kLanes = 2;
std::size_t laneOf(const Clip& c) {
  return c.kind == ClipKind::Video || c.kind == ClipKind::Generator ? 1 : 0;
}
TrackKind laneKind(std::size_t lane) {
  return lane == 1 ? TrackKind::Video : TrackKind::Audio;
}
std::array<std::vector<Id>, kLanes> laneTracks(const Project& p) {
  return {tracksOf(p, TrackKind::Audio), tracksOf(p, TrackKind::Video)};
}

// Duração utilizável da fonte de um clip (0 = desconhecida, sem limite).
Flicks sourceLength(const Project& p, const Clip& c) {
  const Media* m = p.findMedia(c.media);
  if (m == nullptr) {
    return 0;
  }
  if (const MediaStream* s = m->clipStream(c); s != nullptr && s->duration > 0) {
    return s->duration;
  }
  return m->duration;
}

// Ids novos para os slots OFX e as faixas de um clip copiado; as faixas
// acompanham os slots.
void renumberVideo(Transaction& tx, Clip& c) {
  std::map<Id, Id> slots;
  const auto renumber = [&](OfxSlot& s) {
    const Id id = tx.newId();
    slots[s.id] = id;
    s.id = id;
  };
  for (OfxSlot& s : c.video.effects) {
    renumber(s);
  }
  if (c.kind == ClipKind::Generator) {
    renumber(c.video.generator);
  }
  if (c.video.transition.kind == TransitionKind::Ofx) {
    renumber(c.video.transition.plugin);
  }
  for (AutomationLane& l : c.video.automation) {
    l.id = tx.newId();
    if (l.target.kind == AutomationTargetKind::OfxParam) {
      const auto it = slots.find(l.target.slot);
      l.target.slot = it != slots.end() ? it->second : kNoId;
    }
  }
  std::erase_if(c.video.automation, [](const AutomationLane& l) {
    return l.target.kind == AutomationTargetKind::OfxParam && l.target.slot == kNoId;
  });
}

void clampFades(Clip& c) {
  c.fadeIn.length = std::clamp<Flicks>(c.fadeIn.length, 0, c.length);
  c.fadeOut.length = std::clamp<Flicks>(c.fadeOut.length, 0, c.length - c.fadeIn.length);
}

// Clips agrupados pela trilha onde estão.
std::map<Id, std::vector<Id>> byTrack(const Project& p, std::span<const Id> clips) {
  std::map<Id, std::vector<Id>> out;
  for (const Id c : clips) {
    Id track = kNoId;
    if (p.findClip(c, &track, nullptr)) {
      out[track].push_back(c);
    }
  }
  return out;
}

Clip* clipIn(Track& t, Id clip) {
  for (Clip& c : t.clips) {
    if (c.id == clip) {
      return &c;
    }
  }
  return nullptr;
}

void shiftFrom(Track& t, Flicks from, Flicks delta, Id except) {
  for (Clip& c : t.clips) {
    if (c.id != except && c.start >= from) {
      c.start = std::max<Flicks>(0, c.start + delta);
    }
  }
}

bool contains(std::span<const Id> ids, Id id) {
  return std::find(ids.begin(), ids.end(), id) != ids.end();
}

// O clip MIDI para editar (a trilha entra na transação), ou nullptr.
Clip* midiClip(Transaction& tx, Id clip) {
  Id track = kNoId;
  std::size_t index = 0;
  if (!tx.project().findClip(clip, &track, &index)) {
    return nullptr;
  }
  Clip* c = &tx.track(track)->clips[index];
  return c->kind == ClipKind::Midi ? c : nullptr;
}

void clampNote(MidiNote& n) {
  n.start = std::max<Flicks>(0, n.start);
  n.length = std::max(n.length, kMinNoteLength);
  n.key = std::clamp(n.key, 0, 127);
  n.velocity = std::clamp(n.velocity, 1, 127);
  n.channel = std::clamp(n.channel, 0, 15);
  for (NoteExpressionPoint& p : n.expression) {
    const NoteExpressionRange r = noteExpressionRange(p.kind);
    p.value = std::clamp(finiteOr(p.value, r.neutral), r.low, r.high);
  }
  sortExpression(n);
}

// Um clip MIDI na mesma posição musical depois de o mapa mudar.
void remapMidiClip(Clip& c, const TempoMap& from, const TempoMap& to) {
  const Flicks origin = c.origin();
  const Flicks newOrigin = remapTime(from, to, origin);
  const Flicks start = remapTime(from, to, c.start);
  const Flicks end = remapTime(from, to, c.end());
  c.start = start;
  c.sourceOffset = start - newOrigin;
  c.length = std::max(end - start, kMinClipLength);
  for (MidiNote& n : c.notes) {
    const Flicks a = remapTime(from, to, origin + n.start);
    const Flicks b = remapTime(from, to, origin + n.end());
    for (NoteExpressionPoint& p : n.expression) {
      p.time = remapTime(from, to, origin + n.start + p.time) - a;
    }
    n.start = a - newOrigin;
    n.length = std::max<Flicks>(b - a, 1);
    sortExpression(n);
  }
  sortNotes(c);
}

// Mapa com os pontos nas semínimas `quarters`: o tempo de cada ponto sai do
// anterior e do andamento dele.
void placeByQuarters(TempoMap& map, const std::vector<double>& quarters, std::size_t from) {
  for (std::size_t i = std::max<std::size_t>(from, 1); i < map.points.size(); ++i) {
    const TempoPoint& prev = map.points[i - 1];
    const double seconds = (quarters[i] - quarters[i - 1]) * 60.0 / prev.bpm;
    map.points[i].time = prev.time + std::llround(seconds * static_cast<double>(kFlicksPerSecond));
  }
}

std::vector<double> pointQuarters(const TempoMap& map) {
  std::vector<double> q;
  q.reserve(map.points.size());
  for (const TempoPoint& p : map.points) {
    q.push_back(map.quartersAt(p.time));
  }
  return q;
}

}  // namespace

void sortClips(Track& track) {
  std::stable_sort(track.clips.begin(), track.clips.end(), [](const Clip& a, const Clip& b) {
    return a.start != b.start ? a.start < b.start : a.id < b.id;
  });
}

// --- Trilhas ------------------------------------------------------------------

Id addTrack(Transaction& tx, TrackKind kind, std::string name, std::size_t index) {
  Track t;
  t.id = tx.newId();
  t.kind = kind;
  t.name = std::move(name);
  // As trilhas de vídeo ficam todas acima das outras (seção 10).
  const auto& tracks = tx.project().tracks;
  const auto videos = static_cast<std::size_t>(std::count_if(
      tracks.begin(), tracks.end(), [](const Track& x) { return x.kind == TrackKind::Video; }));
  index =
      kind == TrackKind::Video ? std::min(index, videos) : std::clamp(index, videos, tracks.size());
  return tx.addTrack(std::move(t), index).id;
}

void deleteTracks(Transaction& tx, std::span<const Id> tracks) {
  const Project& p = tx.project();
  for (const Id id : tracks) {
    if (id == p.master.id) {
      continue;
    }
    tx.removeTrack(id);
  }
  std::vector<Id> others;
  others.reserve(p.tracks.size() + 1);
  for (const Track& t : p.tracks) {
    others.push_back(t.id);
  }
  others.push_back(p.master.id);
  for (const Id id : others) {
    const Track* t = p.findTrack(id);
    const bool outputGone =
        t->output != kNoId && std::find(tracks.begin(), tracks.end(), t->output) != tracks.end();
    const bool sendGone = std::any_of(t->sends.begin(), t->sends.end(), [&](const Send& s) {
      return std::find(tracks.begin(), tracks.end(), s.target) != tracks.end();
    });
    if (!outputGone && !sendGone) {
      continue;
    }
    Track* edit = tx.track(id);
    if (outputGone) {
      edit->output = kNoId;
    }
    std::erase_if(edit->sends, [&](const Send& s) {
      return std::find(tracks.begin(), tracks.end(), s.target) != tracks.end();
    });
  }
}

bool wouldCreateCycle(const Project& p, Id from, Id to) {
  if (to == kNoId) {
    return false;
  }
  if (from == to) {
    return true;
  }
  std::vector<Id> stack{to};
  std::vector<Id> seen;
  while (!stack.empty()) {
    const Id id = stack.back();
    stack.pop_back();
    if (id == from) {
      return true;
    }
    if (std::find(seen.begin(), seen.end(), id) != seen.end()) {
      continue;
    }
    seen.push_back(id);
    const Track* t = p.findTrack(id);
    if (t == nullptr) {
      continue;
    }
    if (t->output != kNoId) {
      stack.push_back(t->output);
    }
    for (const Send& s : t->sends) {
      stack.push_back(s.target);
    }
  }
  return false;
}

bool setOutput(Transaction& tx, Id track, Id output) {
  const Project& p = tx.project();
  if (track == p.master.id) {
    return false;
  }
  if (output != kNoId) {
    const Track* bus = p.findTrack(output);
    if (bus == nullptr || bus->kind != TrackKind::Bus || wouldCreateCycle(p, track, output)) {
      return false;
    }
  }
  Track* t = tx.track(track);
  if (t == nullptr) {
    return false;
  }
  t->output = output;
  return true;
}

Id addSend(Transaction& tx, Id track, Id bus) {
  const Project& p = tx.project();
  const Track* b = p.findTrack(bus);
  if (track == p.master.id || b == nullptr || b->kind != TrackKind::Bus ||
      wouldCreateCycle(p, track, bus)) {
    return kNoId;
  }
  Track* t = tx.track(track);
  if (t == nullptr) {
    return kNoId;
  }
  Send s;
  s.id = tx.newId();
  s.target = bus;
  t->sends.push_back(s);
  return s.id;
}

void removeSend(Transaction& tx, Id track, Id send) {
  if (Track* t = tx.track(track)) {
    std::erase_if(t->sends, [&](const Send& s) { return s.id == send; });
  }
}

// --- Mídia e clips --------------------------------------------------------------

Id addMedia(Transaction& tx, Media media) {
  for (const Media& m : tx.project().media) {
    if (m.path == media.path) {
      return m.id;
    }
  }
  media.id = tx.newId();
  const Id id = media.id;
  tx.media().push_back(std::move(media));
  return id;
}

Id addClip(Transaction& tx, Id track, Clip clip) {
  Track* t = tx.track(track);
  if (t == nullptr || t->kind != laneKind(laneOf(clip))) {
    return kNoId;
  }
  clip.id = tx.newId();
  clip.start = std::max<Flicks>(0, clip.start);
  clampFades(clip);
  if (clip.kind == ClipKind::Midi) {
    clip.media = kNoId;
    for (MidiNote& n : clip.notes) {
      n.id = tx.newId();
      clampNote(n);
    }
    sortNotes(clip);
  } else {
    clip.notes.clear();
  }
  if (clip.kind == ClipKind::Generator) {
    clip.media = kNoId;
  }
  if (clip.kind == ClipKind::Video || clip.kind == ClipKind::Generator) {
    renumberVideo(tx, clip);
  } else {
    clip.video = VideoProps{};
  }
  t->clips.push_back(clip);
  sortClips(*t);
  return clip.id;
}

std::vector<Id> withLinked(const Project& p, std::span<const Id> clips) {
  std::vector<Id> out(clips.begin(), clips.end());
  std::vector<Id> groups;
  for (const Id id : clips) {
    if (const Clip* c = p.clip(id); c != nullptr && c->linkGroup != kNoId) {
      groups.push_back(c->linkGroup);
    }
  }
  if (!groups.empty()) {
    for (const Track& t : p.tracks) {
      for (const Clip& c : t.clips) {
        if (c.linkGroup != kNoId &&
            std::find(groups.begin(), groups.end(), c.linkGroup) != groups.end()) {
          out.push_back(c.id);
        }
      }
    }
  }
  std::sort(out.begin(), out.end());
  out.erase(std::unique(out.begin(), out.end()), out.end());
  std::erase_if(out, [&](Id id) { return p.clip(id) == nullptr; });
  return out;
}

void moveClips(Transaction& tx, std::span<const Id> selection, Flicks delta, int trackDelta) {
  const Project& p = tx.project();
  const std::vector<Id> clips = withLinked(p, selection);
  if (clips.empty()) {
    return;
  }
  const auto lanes = laneTracks(p);
  Flicks minStart = std::numeric_limits<Flicks>::max();
  for (const Id id : clips) {
    Id track = kNoId;
    p.findClip(id, &track, nullptr);
    const Clip* c = p.clip(id);
    minStart = std::min(minStart, c->start);
    // Cada clip troca de trilha entre as do seu tipo; o deslocamento é o
    // mesmo para todos e para nas bordas de cada grupo.
    const std::vector<Id>& list = lanes[laneOf(*c)];
    const int ord = ordinal(list, track);
    if (ord < 0) {
      trackDelta = 0;  // clip fora do lugar: só no tempo
    } else {
      trackDelta = std::clamp(trackDelta, -ord, static_cast<int>(list.size()) - 1 - ord);
    }
  }
  delta = std::max(delta, -minStart);
  if (delta == 0 && trackDelta == 0) {
    return;
  }
  std::vector<std::pair<Id, Clip>> moved;  // trilha de destino, clip
  for (const Id id : clips) {
    Id track = kNoId;
    std::size_t index = 0;
    p.findClip(id, &track, &index);
    Track* src = tx.track(track);
    Clip c = src->clips[index];
    src->clips.erase(src->clips.begin() + static_cast<std::ptrdiff_t>(index));
    c.start += delta;
    const std::vector<Id>& list = lanes[laneOf(c)];
    const int ord = ordinal(list, track);
    const Id dst =
        ord < 0 ? track : list[static_cast<std::size_t>(std::ptrdiff_t{ord} + trackDelta)];
    moved.emplace_back(dst, c);
  }
  for (auto& [track, clip] : moved) {
    Track* dst = tx.track(track);
    dst->clips.push_back(clip);
    sortClips(*dst);
  }
}

std::vector<Id> splitClips(Transaction& tx, std::span<const Id> selection, Flicks at) {
  const Project& p = tx.project();
  std::vector<Id> created;
  std::map<Id, Id> newGroups;  // grupo antigo -> grupo das metades da direita
  for (const Id id : withLinked(p, selection)) {
    const Clip* c = p.clip(id);
    if (c == nullptr || at - c->start < kMinClipLength || c->end() - at < kMinClipLength) {
      continue;
    }
    Id track = kNoId;
    p.findClip(id, &track, nullptr);
    Track* t = tx.track(track);
    Clip* left = clipIn(*t, id);
    Clip right = *left;
    right.id = tx.newId();
    right.start = at;
    right.sourceOffset = left->sourceOffset + (at - left->start);
    right.length = left->end() - at;
    right.fadeIn = Fade{};
    // A metade da direita encosta na da esquerda: sem sobreposição, sem
    // transição.
    right.video.transition = VideoTransition{};
    renumberVideo(tx, right);
    left->length = at - left->start;
    left->fadeOut = Fade{};
    if (left->kind == ClipKind::Midi) {
      // As notas que começam na metade da direita vão para ela (a origem é
      // a mesma nas duas metades).
      const Flicks split = at - left->origin();
      std::erase_if(right.notes, [&](const MidiNote& n) { return n.start < split; });
      std::erase_if(left->notes, [&](const MidiNote& n) { return n.start >= split; });
    }
    clampFades(*left);
    clampFades(right);
    if (left->linkGroup != kNoId) {
      auto [it, inserted] = newGroups.try_emplace(left->linkGroup, kNoId);
      if (inserted) {
        it->second = tx.newId();
      }
      right.linkGroup = it->second;
    }
    created.push_back(right.id);
    t->clips.push_back(right);
    sortClips(*t);
  }
  return created;
}

void trimStart(Transaction& tx, std::span<const Id> selection, Flicks delta, bool ripple) {
  const Project& p = tx.project();
  const std::vector<Id> clips = withLinked(p, selection);
  // Um delta único para todos (os vinculados continuam alinhados).
  for (const Id id : clips) {
    const Clip* c = p.clip(id);
    delta = std::max(delta, -c->sourceOffset);
    if (!ripple) {
      delta = std::max(delta, -c->start);
    }
    delta = std::min(delta, c->length - kMinClipLength);
  }
  if (delta == 0) {
    return;
  }
  for (auto& [track, ids] : byTrack(p, clips)) {
    Track* t = tx.track(track);
    // Da direita para a esquerda: o ripple de um não desloca o anterior.
    std::sort(ids.begin(), ids.end(),
              [&](Id a, Id b) { return clipIn(*t, a)->start > clipIn(*t, b)->start; });
    for (const Id id : ids) {
      Clip* c = clipIn(*t, id);
      const Flicks oldEnd = c->end();
      c->sourceOffset += delta;
      c->length -= delta;
      if (ripple) {
        shiftFrom(*t, oldEnd, -delta, c->id);
      } else {
        c->start += delta;
      }
      clampFades(*c);
    }
    sortClips(*t);
  }
}

void trimEnd(Transaction& tx, std::span<const Id> selection, Flicks delta, bool ripple) {
  const Project& p = tx.project();
  const std::vector<Id> clips = withLinked(p, selection);
  for (const Id id : clips) {
    const Clip* c = p.clip(id);
    delta = std::max(delta, kMinClipLength - c->length);
    if (const Flicks source = sourceLength(p, *c); source > 0) {
      delta = std::min(delta, source - c->sourceOffset - c->length);
    }
  }
  if (delta == 0) {
    return;
  }
  for (auto& [track, ids] : byTrack(p, clips)) {
    Track* t = tx.track(track);
    std::sort(ids.begin(), ids.end(),
              [&](Id a, Id b) { return clipIn(*t, a)->start > clipIn(*t, b)->start; });
    for (const Id id : ids) {
      Clip* c = clipIn(*t, id);
      const Flicks oldEnd = c->end();
      c->length += delta;
      if (ripple) {
        shiftFrom(*t, oldEnd, delta, c->id);
      }
      clampFades(*c);
    }
    sortClips(*t);
  }
}

void setFade(Transaction& tx, Id clip, bool fadeIn, Fade fade) {
  Id track = kNoId;
  if (!tx.project().findClip(clip, &track, nullptr)) {
    return;
  }
  Clip* c = clipIn(*tx.track(track), clip);
  fade.length = std::max<Flicks>(0, fade.length);
  if (fadeIn) {
    c->fadeIn = fade;
    c->fadeIn.length = std::min(fade.length, c->length - c->fadeOut.length);
  } else {
    c->fadeOut = fade;
    c->fadeOut.length = std::min(fade.length, c->length - c->fadeIn.length);
  }
}

void setClipGain(Transaction& tx, std::span<const Id> clips, float gainDb) {
  for (auto& [track, ids] : byTrack(tx.project(), clips)) {
    Track* t = tx.track(track);
    for (const Id id : ids) {
      clipIn(*t, id)->gainDb = std::clamp(gainDb, kMinVolumeDb, 24.0f);
    }
  }
}

void deleteClips(Transaction& tx, std::span<const Id> selection, bool ripple) {
  const Project& p = tx.project();
  for (auto& [track, ids] : byTrack(p, withLinked(p, selection))) {
    Track* t = tx.track(track);
    std::sort(ids.begin(), ids.end(),
              [&](Id a, Id b) { return clipIn(*t, a)->start > clipIn(*t, b)->start; });
    for (const Id id : ids) {
      const Clip c = *clipIn(*t, id);
      std::erase_if(t->clips, [&](const Clip& x) { return x.id == id; });
      if (ripple) {
        shiftFrom(*t, c.end(), -c.length, kNoId);
      }
    }
    sortClips(*t);
  }
}

void linkClips(Transaction& tx, std::span<const Id> selection) {
  const Project& p = tx.project();
  const std::vector<Id> clips = withLinked(p, selection);
  if (clips.size() < 2) {
    return;
  }
  const Id group = tx.newId();
  for (auto& [track, ids] : byTrack(p, clips)) {
    Track* t = tx.track(track);
    for (const Id id : ids) {
      clipIn(*t, id)->linkGroup = group;
    }
  }
}

void unlinkClips(Transaction& tx, std::span<const Id> selection) {
  const Project& p = tx.project();
  for (auto& [track, ids] : byTrack(p, withLinked(p, selection))) {
    Track* t = tx.track(track);
    for (const Id id : ids) {
      clipIn(*t, id)->linkGroup = kNoId;
    }
  }
}

Clipboard copyClips(const Project& p, std::span<const Id> selection) {
  Clipboard cb;
  const std::vector<Id> clips = withLinked(p, selection);
  const auto lanes = laneTracks(p);
  Flicks minStart = std::numeric_limits<Flicks>::max();
  Flicks maxEnd = 0;
  std::array<int, kLanes> minOrd{};
  minOrd.fill(std::numeric_limits<int>::max());
  for (const Id id : clips) {
    Id track = kNoId;
    p.findClip(id, &track, nullptr);
    const Clip* c = p.clip(id);
    const int ord = ordinal(lanes[laneOf(*c)], track);
    if (ord < 0) {
      continue;
    }
    minStart = std::min(minStart, c->start);
    maxEnd = std::max(maxEnd, c->end());
    minOrd[laneOf(*c)] = std::min(minOrd[laneOf(*c)], ord);
  }
  for (const Id id : clips) {
    Id track = kNoId;
    p.findClip(id, &track, nullptr);
    const Clip* c = p.clip(id);
    const int ord = ordinal(lanes[laneOf(*c)], track);
    if (ord < 0) {
      continue;
    }
    Clipboard::Item item;
    item.trackOffset = ord - minOrd[laneOf(*c)];
    item.clip = *c;
    item.clip.start -= minStart;
    cb.items.push_back(item);
  }
  cb.length = cb.items.empty() ? 0 : maxEnd - minStart;
  return cb;
}

namespace {

// Cola com a primeira trilha de cada tipo dada pelo índice entre as do tipo.
std::vector<Id> pasteAt(Transaction& tx, const Clipboard& cb, std::array<int, kLanes> base,
                        Flicks at, bool ripple) {
  std::vector<Id> created;
  const Project& p = tx.project();
  auto lanes = laneTracks(p);
  for (std::size_t lane = 0; lane < kLanes; ++lane) {
    int needed = -1;
    for (const auto& item : cb.items) {
      if (laneOf(item.clip) == lane) {
        needed = std::max(needed, base[lane] + item.trackOffset);
      }
    }
    // Faltam trilhas: cria no fim das do tipo (as de vídeo ficam acima das
    // de áudio).
    while (static_cast<int>(lanes[lane].size()) <= needed) {
      const std::size_t count = lanes[lane].size();
      if (lane == 1) {
        addTrack(tx, TrackKind::Video, "Vídeo " + std::to_string(count + 1), count);
      } else {
        addTrack(tx, TrackKind::Audio, "Áudio " + std::to_string(count + 1), p.tracks.size());
      }
      lanes = laneTracks(p);
    }
  }
  at = std::max<Flicks>(0, at);
  const auto target = [&](const Clipboard::Item& item) {
    const std::size_t lane = laneOf(item.clip);
    return lanes[lane][static_cast<std::size_t>(std::ptrdiff_t{base[lane]} + item.trackOffset)];
  };
  if (ripple) {
    std::vector<Id> touched;
    touched.reserve(cb.items.size());
    for (const auto& item : cb.items) {
      touched.push_back(target(item));
    }
    std::sort(touched.begin(), touched.end());
    touched.erase(std::unique(touched.begin(), touched.end()), touched.end());
    for (const Id track : touched) {
      shiftFrom(*tx.track(track), at, cb.length, kNoId);
    }
  }
  std::map<Id, Id> groups;
  for (const auto& item : cb.items) {
    Clip c = item.clip;
    c.start += at;
    if (c.linkGroup != kNoId) {
      auto [it, inserted] = groups.try_emplace(c.linkGroup, kNoId);
      if (inserted) {
        it->second = tx.newId();
      }
      c.linkGroup = it->second;
    }
    created.push_back(addClip(tx, target(item), c));
  }
  return created;
}

}  // namespace

std::vector<Id> pasteClips(Transaction& tx, const Clipboard& cb, Id firstTrack, Flicks at,
                           bool ripple) {
  if (cb.empty()) {
    return {};
  }
  // A trilha clicada dá a primeira do seu tipo; o outro tipo começa na
  // primeira trilha dele.
  const auto lanes = laneTracks(tx.project());
  std::array<int, kLanes> base{};
  for (std::size_t lane = 0; lane < kLanes; ++lane) {
    base[lane] = std::max(0, ordinal(lanes[lane], firstTrack));
  }
  return pasteAt(tx, cb, base, at, ripple);
}

std::vector<Id> duplicateClips(Transaction& tx, std::span<const Id> selection) {
  const Project& p = tx.project();
  const Clipboard cb = copyClips(p, selection);
  if (cb.empty()) {
    return {};
  }
  const auto lanes = laneTracks(p);
  Flicks end = 0;
  std::array<int, kLanes> base{};
  base.fill(std::numeric_limits<int>::max());
  for (const Id id : withLinked(p, selection)) {
    Id track = kNoId;
    p.findClip(id, &track, nullptr);
    const Clip* c = p.clip(id);
    const int ord = ordinal(lanes[laneOf(*c)], track);
    if (ord >= 0) {
      base[laneOf(*c)] = std::min(base[laneOf(*c)], ord);
      end = std::max(end, c->end());
    }
  }
  for (int& b : base) {
    b = b == std::numeric_limits<int>::max() ? 0 : b;
  }
  return pasteAt(tx, cb, base, end, false);
}
// --- Plugins ------------------------------------------------------------------

Id insertPlugin(Transaction& tx, Id track, std::size_t index, PluginSlot slot) {
  Track* t = tx.track(track);
  if (t == nullptr) {
    return kNoId;
  }
  slot.id = tx.newId();
  index = std::min(index, t->inserts.size());
  t->inserts.insert(t->inserts.begin() + static_cast<std::ptrdiff_t>(index), std::move(slot));
  return t->inserts[index].id;
}

void removePlugin(Transaction& tx, Id track, Id slot) {
  if (Track* t = tx.track(track)) {
    std::erase_if(t->inserts, [&](const PluginSlot& s) { return s.id == slot; });
    std::erase_if(t->automation, [&](const AutomationLane& l) {
      return l.target.kind == AutomationTargetKind::PluginParam && l.target.slot == slot;
    });
  }
}

void movePlugin(Transaction& tx, Id track, Id slot, std::size_t newIndex) {
  Track* t = tx.track(track);
  if (t == nullptr) {
    return;
  }
  const auto it = std::find_if(t->inserts.begin(), t->inserts.end(),
                               [&](const PluginSlot& s) { return s.id == slot; });
  if (it == t->inserts.end()) {
    return;
  }
  PluginSlot s = std::move(*it);
  t->inserts.erase(it);
  newIndex = std::min(newIndex, t->inserts.size());
  t->inserts.insert(t->inserts.begin() + static_cast<std::ptrdiff_t>(newIndex), std::move(s));
}

void setPluginBypass(Transaction& tx, Id track, Id slot, bool bypass) {
  if (Track* t = tx.track(track)) {
    for (PluginSlot& s : t->inserts) {
      if (s.id == slot) {
        s.bypass = bypass;
      }
    }
  }
}

void setPluginSandboxed(Transaction& tx, Id track, Id slot, bool sandboxed) {
  if (Track* t = tx.track(track)) {
    for (PluginSlot& s : t->inserts) {
      if (s.id == slot) {
        s.sandboxed = sandboxed;
      }
    }
  }
}

void addMidiControl(Transaction& tx, Id track, Id slot, MidiControl control) {
  if (control.controller < 0 || control.controller > 127 || control.channel < -1 ||
      control.channel > 15) {
    return;
  }
  if (Track* t = tx.track(track)) {
    for (PluginSlot& s : t->inserts) {
      if (s.id != slot) {
        continue;
      }
      std::erase_if(s.midi, [&](const MidiControl& m) {
        return m.controller == control.controller && m.channel == control.channel;
      });
      s.midi.push_back(control);
    }
  }
}

void setPolyMods(Transaction& tx, Id track, Id slot, std::vector<PolyModulation> mods) {
  for (PolyModulation& m : mods) {
    m.depth = std::clamp(finiteOr(m.depth, 0.0), -1.0, 1.0);
  }
  if (Track* t = tx.track(track)) {
    for (PluginSlot& s : t->inserts) {
      if (s.id == slot) {
        s.polyMods = mods;
      }
    }
  }
}

void removeMidiControl(Transaction& tx, Id track, Id slot, std::size_t index) {
  if (Track* t = tx.track(track)) {
    for (PluginSlot& s : t->inserts) {
      if (s.id == slot && index < s.midi.size()) {
        s.midi.erase(s.midi.begin() + static_cast<std::ptrdiff_t>(index));
      }
    }
  }
}

// --- Automação ----------------------------------------------------------------

Id ensureLane(Transaction& tx, Id track, const AutomationTarget& target) {
  if (const Track* t = tx.project().findTrack(track)) {
    for (const AutomationLane& l : t->automation) {
      if (l.target == target) {
        return l.id;
      }
    }
  }
  Track* t = tx.track(track);
  if (t == nullptr) {
    return kNoId;
  }
  AutomationLane lane;
  lane.id = tx.newId();
  lane.target = target;
  t->automation.push_back(lane);
  return lane.id;
}

void setLanePoints(Transaction& tx, Id track, Id lane, std::vector<AutomationPoint> points) {
  Track* t = tx.track(track);
  if (t == nullptr) {
    return;
  }
  for (AutomationPoint& pt : points) {
    pt.value = std::clamp(pt.value, 0.0, 1.0);
    pt.time = std::max<Flicks>(0, pt.time);
  }
  std::stable_sort(
      points.begin(), points.end(),
      [](const AutomationPoint& a, const AutomationPoint& b) { return a.time < b.time; });
  for (AutomationLane& l : t->automation) {
    if (l.id == lane) {
      l.points = std::move(points);
      return;
    }
  }
}

void setLaneMode(Transaction& tx, Id track, Id lane, AutomationMode mode) {
  if (Track* t = tx.track(track)) {
    for (AutomationLane& l : t->automation) {
      if (l.id == lane) {
        l.mode = mode;
      }
    }
  }
}

void removeLane(Transaction& tx, Id track, Id lane) {
  if (Track* t = tx.track(track)) {
    std::erase_if(t->automation, [&](const AutomationLane& l) { return l.id == lane; });
  }
}

void recordAutomation(Transaction& tx, Id track, const AutomationTarget& target, Flicks from,
                      Flicks to, std::span<const AutomationPoint> recorded, Flicks glide) {
  const Id lane = ensureLane(tx, track, target);
  Track* t = tx.track(track);
  if (t == nullptr) {
    return;
  }
  for (AutomationLane& l : t->automation) {
    if (l.id == lane) {
      l.points = overwriteAutomation(l.points, from, to, recorded, glide);
    }
  }
}

// --- MIDI ---------------------------------------------------------------------

void sortExpression(MidiNote& note) {
  std::erase_if(note.expression,
                [&](const NoteExpressionPoint& p) { return p.time < 0 || p.time > note.length; });
  std::stable_sort(note.expression.begin(), note.expression.end(),
                   [](const NoteExpressionPoint& a, const NoteExpressionPoint& b) {
                     return a.time != b.time ? a.time < b.time : a.kind < b.kind;
                   });
}

void setNoteExpression(Transaction& tx, Id clip, Id note, std::vector<NoteExpressionPoint> points) {
  if (Clip* c = midiClip(tx, clip)) {
    for (MidiNote& n : c->notes) {
      if (n.id == note) {
        n.expression = std::move(points);
        clampNote(n);
        return;
      }
    }
  }
}

void drawNoteExpression(Transaction& tx, Id clip, Id note, NoteExpression kind,
                        std::vector<NoteExpressionPoint> drawn) {
  const MidiNote* found = nullptr;
  if (const Clip* c = tx.project().clip(clip)) {
    for (const MidiNote& n : c->notes) {
      if (n.id == note) {
        found = &n;
      }
    }
  }
  if (found == nullptr) {
    return;
  }
  std::vector<NoteExpressionPoint> points = found->expression;
  Flicks from = std::numeric_limits<Flicks>::max();
  Flicks to = std::numeric_limits<Flicks>::min();
  for (NoteExpressionPoint& p : drawn) {
    p.kind = kind;
    from = std::min(from, p.time);
    to = std::max(to, p.time);
  }
  std::erase_if(points, [&](const NoteExpressionPoint& p) {
    return p.kind == kind && (drawn.empty() || (p.time >= from && p.time <= to));
  });
  points.insert(points.end(), drawn.begin(), drawn.end());
  setNoteExpression(tx, clip, note, std::move(points));
}

void sortNotes(Clip& clip) {
  std::stable_sort(clip.notes.begin(), clip.notes.end(), [](const MidiNote& a, const MidiNote& b) {
    if (a.start != b.start) {
      return a.start < b.start;
    }
    return a.key != b.key ? a.key < b.key : a.id < b.id;
  });
}

Id addMidiClip(Transaction& tx, Id track, Flicks start, Flicks length) {
  const Track* t = tx.project().findTrack(track);
  if (t == nullptr || t->kind != TrackKind::Audio) {
    return kNoId;
  }
  Clip c;
  c.kind = ClipKind::Midi;
  c.start = start;
  c.length = std::max(length, kMinClipLength);
  return addClip(tx, track, c);
}

Id addNote(Transaction& tx, Id clip, MidiNote note) {
  Clip* c = midiClip(tx, clip);
  if (c == nullptr) {
    return kNoId;
  }
  note.id = tx.newId();
  clampNote(note);
  c->notes.push_back(note);
  sortNotes(*c);
  return note.id;
}

void moveNotes(Transaction& tx, Id clip, std::span<const Id> notes, Flicks delta, int keyDelta) {
  Clip* c = midiClip(tx, clip);
  if (c == nullptr) {
    return;
  }
  for (const MidiNote& n : c->notes) {
    if (contains(notes, n.id)) {
      delta = std::max(delta, -n.start);
      keyDelta = std::clamp(keyDelta, -n.key, 127 - n.key);
    }
  }
  for (MidiNote& n : c->notes) {
    if (contains(notes, n.id)) {
      n.start += delta;
      n.key += keyDelta;
    }
  }
  sortNotes(*c);
}

void resizeNotes(Transaction& tx, Id clip, std::span<const Id> notes, Flicks delta) {
  Clip* c = midiClip(tx, clip);
  if (c == nullptr) {
    return;
  }
  for (MidiNote& n : c->notes) {
    if (contains(notes, n.id)) {
      n.length = std::max(n.length + delta, kMinNoteLength);
      sortExpression(n);
    }
  }
}

void deleteNotes(Transaction& tx, Id clip, std::span<const Id> notes) {
  if (Clip* c = midiClip(tx, clip)) {
    std::erase_if(c->notes, [&](const MidiNote& n) { return contains(notes, n.id); });
  }
}

void setNoteVelocity(Transaction& tx, Id clip, std::span<const Id> notes, int velocity) {
  if (Clip* c = midiClip(tx, clip)) {
    for (MidiNote& n : c->notes) {
      if (contains(notes, n.id)) {
        n.velocity = std::clamp(velocity, 1, 127);
      }
    }
  }
}

void changeNoteVelocity(Transaction& tx, Id clip, std::span<const Id> notes, int delta) {
  if (Clip* c = midiClip(tx, clip)) {
    for (MidiNote& n : c->notes) {
      if (contains(notes, n.id)) {
        n.velocity = std::clamp(n.velocity + delta, 1, 127);
      }
    }
  }
}

void quantizeNotes(Transaction& tx, Id clip, std::span<const Id> notes, double gridQuarters) {
  if (!(gridQuarters > 0.0)) {
    return;
  }
  Clip* c = midiClip(tx, clip);
  if (c == nullptr) {
    return;
  }
  const TempoMap& tempo = tx.project().settings.tempo;
  const Flicks origin = c->origin();
  for (MidiNote& n : c->notes) {
    if (!notes.empty() && !contains(notes, n.id)) {
      continue;
    }
    const double q = tempo.quartersAt(origin + n.start);
    const double snapped = std::round(q / gridQuarters) * gridQuarters;
    n.start = std::max<Flicks>(0, tempo.timeAtQuarters(snapped) - origin);
  }
  sortNotes(*c);
}

void setNotes(Transaction& tx, Id clip, std::vector<MidiNote> notes) {
  Clip* c = midiClip(tx, clip);
  if (c == nullptr) {
    return;
  }
  for (MidiNote& n : notes) {
    if (n.id == kNoId) {
      n.id = tx.newId();
    }
    clampNote(n);
  }
  c->notes = std::move(notes);
  sortNotes(*c);
}

// --- Andamento ------------------------------------------------------------------

bool validDenominator(int denominator) noexcept {
  return denominator > 0 && denominator <= 64 && (denominator & (denominator - 1)) == 0;
}

void setTempoMap(Transaction& tx, TempoMap map) {
  std::stable_sort(map.points.begin(), map.points.end(),
                   [](const TempoPoint& a, const TempoPoint& b) { return a.time < b.time; });
  if (map.points.empty()) {
    map.points.emplace_back();
  }
  map.points.front().time = 0;
  for (TempoPoint& p : map.points) {
    p.bpm = std::clamp(p.bpm, kMinBpm, kMaxBpm);
    p.numerator = std::clamp(p.numerator, 1, 64);
    if (!validDenominator(p.denominator)) {
      p.denominator = 4;
    }
  }
  // Dois pontos no mesmo instante: fica o último.
  for (std::size_t i = map.points.size(); i-- > 1;) {
    if (map.points[i - 1].time == map.points[i].time) {
      map.points.erase(map.points.begin() + static_cast<std::ptrdiff_t>(i - 1));
    }
  }
  const Project& p = tx.project();
  if (p.settings.tempo == map) {
    return;
  }
  const TempoMap old = p.settings.tempo;
  std::vector<Id> tracks;
  for (const Track& t : p.tracks) {
    if (std::any_of(t.clips.begin(), t.clips.end(),
                    [](const Clip& c) { return c.kind == ClipKind::Midi; })) {
      tracks.push_back(t.id);
    }
  }
  for (const Id id : tracks) {
    Track* t = tx.track(id);
    for (Clip& c : t->clips) {
      if (c.kind == ClipKind::Midi) {
        remapMidiClip(c, old, map);
      }
    }
    sortClips(*t);
  }
  tx.settings().tempo = std::move(map);
}

void setTempoPoint(Transaction& tx, std::size_t index, double bpm, int numerator, int denominator) {
  const TempoMap& old = tx.project().settings.tempo;
  if (index >= old.points.size() || !std::isfinite(bpm)) {
    return;
  }
  const std::vector<double> quarters = pointQuarters(old);
  TempoMap next = old;
  TempoPoint& p = next.points[index];
  p.bpm = std::clamp(bpm, kMinBpm, kMaxBpm);
  p.numerator = std::clamp(numerator, 1, 64);
  if (validDenominator(denominator)) {
    p.denominator = denominator;
  }
  placeByQuarters(next, quarters, index + 1);
  setTempoMap(tx, std::move(next));
}

std::size_t addTempoPoint(Transaction& tx, Flicks time) {
  time = std::max<Flicks>(0, time);
  const TempoMap& old = tx.project().settings.tempo;
  for (std::size_t i = 0; i < old.points.size(); ++i) {
    if (old.points[i].time == time) {
      return i;
    }
  }
  TempoPoint point = old.at(time);
  point.time = time;
  TempoMap next = old;
  const auto it = std::upper_bound(next.points.begin(), next.points.end(), time,
                                   [](Flicks t, const TempoPoint& q) { return t < q.time; });
  const auto index = static_cast<std::size_t>(it - next.points.begin());
  next.points.insert(it, point);
  // O tempo não muda: nenhum clip MIDI precisa ir para outro lugar.
  tx.settings().tempo = std::move(next);
  return index;
}

void removeTempoPoint(Transaction& tx, std::size_t index) {
  const TempoMap& old = tx.project().settings.tempo;
  if (index == 0 || index >= old.points.size()) {
    return;
  }
  std::vector<double> quarters = pointQuarters(old);
  TempoMap next = old;
  next.points.erase(next.points.begin() + static_cast<std::ptrdiff_t>(index));
  quarters.erase(quarters.begin() + static_cast<std::ptrdiff_t>(index));
  placeByQuarters(next, quarters, index);
  setTempoMap(tx, std::move(next));
}

// --- Gravação -------------------------------------------------------------------

void setTrackInput(Transaction& tx, Id track, TrackInput input) {
  const Track* t = tx.project().findTrack(track);
  if (t == nullptr || t->kind != TrackKind::Audio) {
    return;
  }
  input.channel = std::max(input.channel, 0);
  tx.track(track)->input = input;
}

void setArmed(Transaction& tx, Id track, bool armed) {
  const Track* t = tx.project().findTrack(track);
  if (t != nullptr && t->kind == TrackKind::Audio) {
    tx.track(track)->armed = armed;
  }
}

void setMonitor(Transaction& tx, Id track, bool monitor) {
  const Track* t = tx.project().findTrack(track);
  if (t != nullptr && t->kind == TrackKind::Audio) {
    tx.track(track)->monitor = monitor;
  }
}

// --- Vídeo (etapa 8) -------------------------------------------------------------

namespace {

Clip* videoClip(Transaction& tx, Id clip) {
  Id track = kNoId;
  if (!tx.project().findClip(clip, &track, nullptr)) {
    return nullptr;
  }
  Clip* c = clipIn(*tx.track(track), clip);
  return c->kind == ClipKind::Video || c->kind == ClipKind::Generator ? c : nullptr;
}

OfxSlot* slotIn(Clip& c, Id slot) {
  for (OfxSlot& s : c.video.effects) {
    if (s.id == slot) {
      return &s;
    }
  }
  if (c.kind == ClipKind::Generator && c.video.generator.id == slot) {
    return &c.video.generator;
  }
  if (c.video.transition.kind == TransitionKind::Ofx && c.video.transition.plugin.id == slot) {
    return &c.video.transition.plugin;
  }
  return nullptr;
}

void dropLanesOf(Clip& c, Id slot) {
  std::erase_if(c.video.automation, [&](const AutomationLane& l) {
    return l.target.kind == AutomationTargetKind::OfxParam && l.target.slot == slot;
  });
}

}  // namespace

void sanitize(VideoProps& v) {
  v.opacity = std::clamp(finiteOr(v.opacity, 1.0), 0.0, 1.0);
  v.x = std::clamp(finiteOr(v.x, 0.0), -kMaxOffset, kMaxOffset);
  v.y = std::clamp(finiteOr(v.y, 0.0), -kMaxOffset, kMaxOffset);
  v.scale = std::clamp(finiteOr(v.scale, 1.0), kMinScale, kMaxScale);
  v.rotation = std::clamp(finiteOr(v.rotation, 0.0), -3600.0, 3600.0);
  double* sides[4] = {&v.cropLeft, &v.cropTop, &v.cropRight, &v.cropBottom};
  for (double* s : sides) {
    *s = std::clamp(finiteOr(*s, 0.0), 0.0, kMaxCrop);
  }
  // Sobra pelo menos 1% da imagem em cada eixo.
  if (v.cropLeft + v.cropRight > kMaxCrop) {
    v.cropRight = kMaxCrop - v.cropLeft;
  }
  if (v.cropTop + v.cropBottom > kMaxCrop) {
    v.cropBottom = kMaxCrop - v.cropTop;
  }
}

void setVideoLayout(Transaction& tx, std::span<const Id> clips, const VideoProps& layout) {
  VideoProps clean = layout;
  sanitize(clean);
  for (const Id id : clips) {
    if (Clip* c = videoClip(tx, id)) {
      VideoProps& v = c->video;
      v.opacity = clean.opacity;
      v.x = clean.x;
      v.y = clean.y;
      v.scale = clean.scale;
      v.rotation = clean.rotation;
      v.cropLeft = clean.cropLeft;
      v.cropTop = clean.cropTop;
      v.cropRight = clean.cropRight;
      v.cropBottom = clean.cropBottom;
      v.blend = clean.blend;
    }
  }
}

Id addOfxEffect(Transaction& tx, Id clip, std::size_t index, OfxSlot slot) {
  Clip* c = videoClip(tx, clip);
  if (c == nullptr) {
    return kNoId;
  }
  slot.id = tx.newId();
  index = std::min(index, c->video.effects.size());
  c->video.effects.insert(c->video.effects.begin() + static_cast<std::ptrdiff_t>(index), slot);
  return slot.id;
}

void removeOfxEffect(Transaction& tx, Id clip, Id slot) {
  if (Clip* c = videoClip(tx, clip)) {
    std::erase_if(c->video.effects, [&](const OfxSlot& s) { return s.id == slot; });
    dropLanesOf(*c, slot);
  }
}

void moveOfxEffect(Transaction& tx, Id clip, Id slot, std::size_t newIndex) {
  Clip* c = videoClip(tx, clip);
  if (c == nullptr) {
    return;
  }
  auto& fx = c->video.effects;
  const auto it =
      std::find_if(fx.begin(), fx.end(), [&](const OfxSlot& s) { return s.id == slot; });
  if (it == fx.end()) {
    return;
  }
  OfxSlot s = std::move(*it);
  fx.erase(it);
  newIndex = std::min(newIndex, fx.size());
  fx.insert(fx.begin() + static_cast<std::ptrdiff_t>(newIndex), std::move(s));
}

void setOfxBypass(Transaction& tx, Id clip, Id slot, bool bypass) {
  if (Clip* c = videoClip(tx, clip)) {
    if (OfxSlot* s = slotIn(*c, slot)) {
      s->bypass = bypass;
    }
  }
}

void setOfxInputs(Transaction& tx, Id clip, Id slot, bool general, std::vector<OfxInput> inputs) {
  if (Clip* c = videoClip(tx, clip)) {
    if (OfxSlot* s = slotIn(*c, slot)) {
      s->general = general;
      s->inputs = std::move(inputs);
    }
  }
}

void setOfxIsolated(Transaction& tx, Id clip, Id slot, bool isolated) {
  if (Clip* c = videoClip(tx, clip)) {
    if (OfxSlot* s = slotIn(*c, slot)) {
      s->isolated = isolated;
    }
  }
}

void setOfxParam(Transaction& tx, Id clip, Id slot, OfxParamValue value) {
  Clip* c = videoClip(tx, clip);
  OfxSlot* s = c != nullptr ? slotIn(*c, slot) : nullptr;
  if (s == nullptr || value.name.empty()) {
    return;
  }
  for (double& x : value.numbers) {
    x = finiteOr(x, 0.0);
  }
  for (OfxParamValue& p : s->params) {
    if (p.name == value.name) {
      p = std::move(value);
      return;
    }
  }
  s->params.push_back(std::move(value));
}

void resetOfxParam(Transaction& tx, Id clip, Id slot, const std::string& name) {
  Clip* c = videoClip(tx, clip);
  if (OfxSlot* s = c != nullptr ? slotIn(*c, slot) : nullptr) {
    std::erase_if(s->params, [&](const OfxParamValue& p) { return p.name == name; });
  }
}

Id setTransition(Transaction& tx, Id clip, VideoTransition transition) {
  Clip* c = videoClip(tx, clip);
  if (c == nullptr) {
    return kNoId;
  }
  if (c->video.transition.kind == TransitionKind::Ofx) {
    dropLanesOf(*c, c->video.transition.plugin.id);
  }
  if (transition.kind == TransitionKind::Ofx) {
    transition.plugin.id = tx.newId();
  } else {
    transition.plugin = OfxSlot{};
  }
  c->video.transition = std::move(transition);
  return c->video.transition.plugin.id;
}

Id addGeneratorClip(Transaction& tx, Id track, Flicks start, Flicks length, OfxSlot generator) {
  Clip c;
  c.kind = ClipKind::Generator;
  c.start = start;
  c.length = std::max(length, kMinClipLength);
  c.video.generator = std::move(generator);
  return addClip(tx, track, std::move(c));
}

Id ensureClipLane(Transaction& tx, Id clip, const AutomationTarget& target) {
  if (target.kind != AutomationTargetKind::Opacity &&
      target.kind != AutomationTargetKind::OfxParam) {
    return kNoId;
  }
  if (const Clip* c = tx.project().clip(clip)) {
    for (const AutomationLane& l : c->video.automation) {
      if (l.target == target) {
        return l.id;
      }
    }
  }
  Clip* c = videoClip(tx, clip);
  if (c == nullptr ||
      (target.kind == AutomationTargetKind::OfxParam && slotIn(*c, target.slot) == nullptr)) {
    return kNoId;
  }
  AutomationLane lane;
  lane.id = tx.newId();
  lane.target = target;
  c->video.automation.push_back(lane);
  return lane.id;
}

void setClipLanePoints(Transaction& tx, Id clip, Id lane, std::vector<AutomationPoint> points) {
  Clip* c = videoClip(tx, clip);
  if (c == nullptr) {
    return;
  }
  for (AutomationPoint& pt : points) {
    pt.value = std::clamp(finiteOr(pt.value, 0.0), 0.0, 1.0);
    pt.time = std::max<Flicks>(0, pt.time);
  }
  std::stable_sort(
      points.begin(), points.end(),
      [](const AutomationPoint& a, const AutomationPoint& b) { return a.time < b.time; });
  for (AutomationLane& l : c->video.automation) {
    if (l.id == lane) {
      l.points = std::move(points);
      return;
    }
  }
}

void setClipLaneMode(Transaction& tx, Id clip, Id lane, AutomationMode mode) {
  if (Clip* c = videoClip(tx, clip)) {
    for (AutomationLane& l : c->video.automation) {
      if (l.id == lane) {
        // Faixas de clip só tocam ou ficam desligadas.
        l.mode = mode == AutomationMode::Off ? AutomationMode::Off : AutomationMode::Read;
      }
    }
  }
}

void removeClipLane(Transaction& tx, Id clip, Id lane) {
  if (Clip* c = videoClip(tx, clip)) {
    std::erase_if(c->video.automation, [&](const AutomationLane& l) { return l.id == lane; });
  }
}

}  // namespace naar::model::edits