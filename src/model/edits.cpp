#include "model/edits.h"

#include <algorithm>
#include <limits>
#include <map>
#include <utility>

namespace naar::model::edits {

namespace {

std::vector<Id> audioTracks(const Project& p) {
  std::vector<Id> ids;
  for (const Track& t : p.tracks) {
    if (t.kind == TrackKind::Audio) {
      ids.push_back(t.id);
    }
  }
  return ids;
}

int audioOrdinal(const std::vector<Id>& audio, Id track) {
  const auto it = std::find(audio.begin(), audio.end(), track);
  return it == audio.end() ? -1 : static_cast<int>(it - audio.begin());
}

// Duração utilizável da fonte de um clip (0 = desconhecida, sem limite).
Flicks sourceLength(const Project& p, const Clip& c) {
  const Media* m = p.findMedia(c.media);
  if (m == nullptr) {
    return 0;
  }
  if (const MediaStream* s = m->audioStream(c.stream); s != nullptr && s->duration > 0) {
    return s->duration;
  }
  return m->duration;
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
  if (t == nullptr) {
    return kNoId;
  }
  clip.id = tx.newId();
  clip.start = std::max<Flicks>(0, clip.start);
  clampFades(clip);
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
  const std::vector<Id> audio = audioTracks(p);
  Flicks minStart = std::numeric_limits<Flicks>::max();
  int minOrd = std::numeric_limits<int>::max();
  int maxOrd = -1;
  for (const Id id : clips) {
    Id track = kNoId;
    p.findClip(id, &track, nullptr);
    minStart = std::min(minStart, p.clip(id)->start);
    const int ord = audioOrdinal(audio, track);
    minOrd = std::min(minOrd, ord);
    maxOrd = std::max(maxOrd, ord);
  }
  delta = std::max(delta, -minStart);
  if (minOrd < 0) {
    trackDelta = 0;  // algum clip fora de trilha de áudio: só no tempo
  } else {
    trackDelta = std::clamp(trackDelta, -minOrd, static_cast<int>(audio.size()) - 1 - maxOrd);
  }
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
    const int ord = audioOrdinal(audio, track);
    const int dstIndex = ord + trackDelta;
    const Id dst = ord < 0 ? track : audio[static_cast<std::size_t>(dstIndex)];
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
    left->length = at - left->start;
    left->fadeOut = Fade{};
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
  const std::vector<Id> audio = audioTracks(p);
  Flicks minStart = std::numeric_limits<Flicks>::max();
  Flicks maxEnd = 0;
  int minOrd = std::numeric_limits<int>::max();
  for (const Id id : clips) {
    Id track = kNoId;
    p.findClip(id, &track, nullptr);
    const int ord = audioOrdinal(audio, track);
    if (ord < 0) {
      continue;
    }
    const Clip* c = p.clip(id);
    minStart = std::min(minStart, c->start);
    maxEnd = std::max(maxEnd, c->end());
    minOrd = std::min(minOrd, ord);
  }
  for (const Id id : clips) {
    Id track = kNoId;
    p.findClip(id, &track, nullptr);
    const int ord = audioOrdinal(audio, track);
    if (ord < 0) {
      continue;
    }
    Clipboard::Item item;
    item.trackOffset = ord - minOrd;
    item.clip = *p.clip(id);
    item.clip.start -= minStart;
    cb.items.push_back(item);
  }
  cb.length = cb.items.empty() ? 0 : maxEnd - minStart;
  return cb;
}

std::vector<Id> pasteClips(Transaction& tx, const Clipboard& cb, Id firstTrack, Flicks at,
                           bool ripple) {
  std::vector<Id> created;
  if (cb.empty()) {
    return created;
  }
  const Project& p = tx.project();
  std::vector<Id> audio = audioTracks(p);
  int base = audioOrdinal(audio, firstTrack);
  if (base < 0) {
    base = 0;
  }
  int maxOffset = 0;
  for (const auto& item : cb.items) {
    maxOffset = std::max(maxOffset, item.trackOffset);
  }
  // Faltam trilhas: cria no fim.
  while (static_cast<int>(audio.size()) <= base + maxOffset) {
    addTrack(tx, TrackKind::Audio, "Áudio " + std::to_string(audio.size() + 1), p.tracks.size());
    audio = audioTracks(p);
  }
  at = std::max<Flicks>(0, at);
  if (ripple) {
    std::vector<int> touched;
    touched.reserve(cb.items.size());
    for (const auto& item : cb.items) {
      touched.push_back(item.trackOffset);
    }
    std::sort(touched.begin(), touched.end());
    touched.erase(std::unique(touched.begin(), touched.end()), touched.end());
    for (const int off : touched) {
      const int index = base + off;
      shiftFrom(*tx.track(audio[static_cast<std::size_t>(index)]), at, cb.length, kNoId);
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
    const int index = base + item.trackOffset;
    created.push_back(addClip(tx, audio[static_cast<std::size_t>(index)], c));
  }
  return created;
}

std::vector<Id> duplicateClips(Transaction& tx, std::span<const Id> selection) {
  const Project& p = tx.project();
  const Clipboard cb = copyClips(p, selection);
  if (cb.empty()) {
    return {};
  }
  const std::vector<Id> clips = withLinked(p, selection);
  const std::vector<Id> audio = audioTracks(p);
  Flicks end = 0;
  int minOrd = std::numeric_limits<int>::max();
  for (const Id id : clips) {
    Id track = kNoId;
    p.findClip(id, &track, nullptr);
    const int ord = audioOrdinal(audio, track);
    if (ord >= 0) {
      minOrd = std::min(minOrd, ord);
      end = std::max(end, p.clip(id)->end());
    }
  }
  return pasteClips(tx, cb, audio[static_cast<std::size_t>(minOrd)], end, false);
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

}  // namespace naar::model::edits
