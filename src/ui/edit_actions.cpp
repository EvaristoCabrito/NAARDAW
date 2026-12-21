#include "ui/edit_actions.h"

#include <algorithm>
#include <cwctype>

#include "model/edits.h"
#include "platform/win/paths.h"

namespace naar::ui::actions {

namespace edits = model::edits;
using model::Id;
using model::kNoId;

namespace {

std::vector<Id> clipsAt(const model::Project& p, Flicks t, Id onlyTrack) {
  std::vector<Id> out;
  for (const model::Track& tr : p.tracks) {
    if (onlyTrack != kNoId && tr.id != onlyTrack) {
      continue;
    }
    for (const model::Clip& c : tr.clips) {
      if (c.start < t && c.end() > t) {
        out.push_back(c.id);
      }
    }
  }
  return out;
}

Id firstAudioTrack(const model::Project& p) {
  for (const model::Track& t : p.tracks) {
    if (t.kind == model::TrackKind::Audio) {
      return t.id;
    }
  }
  return kNoId;
}

bool isTrackOf(const model::Project& p, Id id, model::TrackKind kind) {
  const model::Track* t = p.findTrack(id);
  return t != nullptr && t->kind == kind;
}

bool isAudioTrack(const model::Project& p, Id id) {
  return isTrackOf(p, id, model::TrackKind::Audio);
}

std::string nextTrackName(const model::Project& p, model::TrackKind kind) {
  int n = 1;
  for (const model::Track& t : p.tracks) {
    n += t.kind == kind ? 1 : 0;
  }
  const char* base = "Áudio ";
  if (kind == model::TrackKind::Bus) {
    base = "Barramento ";
  } else if (kind == model::TrackKind::Video) {
    base = "Vídeo ";
  }
  return base + std::to_string(n);
}

// Trilhas de destino de uma mídia: as dadas, se são do tipo; senão, criadas
// quando precisar (a de áudio logo depois de `after`, a de vídeo no fim das de
// vídeo).
struct Targets {
  Id audio = kNoId;
  Id video = kNoId;
};

// Clips da mídia a partir de `at`: o vídeo na trilha de vídeo e o áudio na de
// áudio, vinculados quando há os dois (seção 4).
std::vector<Id> addMediaClips(Session& s, model::Transaction& tx, Id media, Targets* targets,
                              Id after, const std::string& name, Flicks at) {
  std::vector<Id> clips;
  const model::Media* m = s.project().findMedia(media);
  if (m == nullptr) {
    return clips;
  }
  const model::MediaStream* video = m->videoStream(0);
  const model::MediaStream* audio = m->audioStream(0);
  const Id link = video != nullptr && audio != nullptr ? tx.newId() : kNoId;
  if (video != nullptr && video->frameRate.num > 0 && video->frameRate.den > 0 &&
      video->width > 0 && video->height > 0) {
    // O primeiro vídeo do projeto define a grade de quadros e o tamanho
    // (o preview mostra um quadro do projeto por vez; seção 9).
    const bool firstVideo = std::none_of(
        s.project().tracks.begin(), s.project().tracks.end(), [](const model::Track& t) {
          return t.kind == model::TrackKind::Video && !t.clips.empty();
        });
    if (firstVideo) {
      model::ProjectSettings& ps = tx.settings();
      ps.frameRate = video->frameRate;
      ps.width = video->width;
      ps.height = video->height;
    }
  }
  if (video != nullptr) {
    if (targets->video == kNoId) {
      targets->video = edits::addTrack(tx, model::TrackKind::Video,
                                       nextTrackName(s.project(), model::TrackKind::Video),
                                       s.project().tracks.size());
    }
    model::Clip c;
    c.kind = model::ClipKind::Video;
    c.media = media;
    c.start = at;
    c.length = video->duration > 0 ? video->duration : m->duration;
    c.linkGroup = link;
    clips.push_back(edits::addClip(tx, targets->video, c));
  }
  if (audio != nullptr) {
    if (targets->audio == kNoId) {
      const int afterIndex = s.project().trackIndex(after);
      targets->audio = edits::addTrack(
          tx, model::TrackKind::Audio, name,
          afterIndex >= 0 ? static_cast<std::size_t>(afterIndex) + 1 : s.project().tracks.size());
    }
    model::Clip c;
    c.media = media;
    c.start = at;
    c.length = audio->duration > 0 ? audio->duration : m->duration;
    c.linkGroup = link;
    clips.push_back(edits::addClip(tx, targets->audio, c));
  }
  return clips;
}

}  // namespace

void splitAtCursor(Session& s, EditorState& e) {
  const Flicks t = s.position();
  std::vector<Id> targets;
  for (const Id id : e.selectedClips) {
    const model::Clip* c = s.project().clip(id);
    if (c != nullptr && c->start < t && c->end() > t) {
      targets.push_back(id);
    }
  }
  if (targets.empty()) {
    targets = clipsAt(s.project(), t, e.selectedTrack);
  }
  if (targets.empty()) {
    return;
  }
  s.edit("Cortar", [&](model::Transaction& tx) { edits::splitClips(tx, targets, t); });
}

void deleteSelection(Session& s, EditorState& e) {
  if (e.notesFocused && e.noteClip != kNoId) {
    deleteNotes(s, e);
    return;
  }
  if (e.selectedClips.empty()) {
    return;
  }
  const std::vector<Id> sel = e.selectedClips;
  s.edit(e.ripple ? "Apagar (ripple)" : "Apagar",
         [&](model::Transaction& tx) { edits::deleteClips(tx, sel, e.ripple); });
  e.prune(s.project());
}

void copySelection(Session& s, EditorState& e) {
  if (!e.selectedClips.empty()) {
    e.clipboard = edits::copyClips(s.project(), e.selectedClips);
    e.status = std::to_string(e.clipboard.items.size()) + " clip(s) copiado(s)";
  }
}

void paste(Session& s, EditorState& e) {
  if (e.clipboard.empty()) {
    return;
  }
  std::vector<Id> pasted;
  s.edit("Colar", [&](model::Transaction& tx) {
    Id track = isAudioTrack(s.project(), e.selectedTrack) ||
                       isTrackOf(s.project(), e.selectedTrack, model::TrackKind::Video)
                   ? e.selectedTrack
                   : firstAudioTrack(s.project());
    const bool onlyVideo = std::all_of(e.clipboard.items.begin(), e.clipboard.items.end(),
                                       [](const model::edits::Clipboard::Item& item) {
                                         return item.clip.kind == model::ClipKind::Video ||
                                                item.clip.kind == model::ClipKind::Generator;
                                       });
    if (track == kNoId && !onlyVideo) {
      track = edits::addTrack(tx, model::TrackKind::Audio,
                              nextTrackName(s.project(), model::TrackKind::Audio),
                              s.project().tracks.size());
    }
    pasted = edits::pasteClips(tx, e.clipboard, track, s.position(), e.ripple);
  });
  if (!pasted.empty()) {
    e.selectedClips = pasted;
  }
}

void duplicateSelection(Session& s, EditorState& e) {
  if (e.selectedClips.empty()) {
    return;
  }
  std::vector<Id> created;
  const std::vector<Id> sel = e.selectedClips;
  s.edit("Duplicar", [&](model::Transaction& tx) { created = edits::duplicateClips(tx, sel); });
  if (!created.empty()) {
    e.selectedClips = created;
  }
}

void selectAll(Session& s, EditorState& e) {
  if (e.notesFocused && e.noteClip != kNoId) {
    e.selectedNotes.clear();
    if (const model::Clip* c = s.project().clip(e.noteClip)) {
      for (const model::MidiNote& n : c->notes) {
        e.selectedNotes.push_back(n.id);
      }
    }
    return;
  }
  e.selectedClips.clear();
  for (const model::Track& t : s.project().tracks) {
    for (const model::Clip& c : t.clips) {
      e.selectedClips.push_back(c.id);
    }
  }
}

void deleteNotes(Session& s, EditorState& e) {
  if (e.selectedNotes.empty()) {
    return;
  }
  const Id clip = e.noteClip;
  const std::vector<Id> sel = e.selectedNotes;
  s.edit("Apagar notas", [&](model::Transaction& tx) { edits::deleteNotes(tx, clip, sel); });
  e.prune(s.project());
}

void quantizeNotes(Session& s, EditorState& e, double gridQuarters) {
  const Id clip = e.noteClip;
  const std::vector<Id> sel = e.selectedNotes;  // vazia: todas
  s.edit("Quantizar",
         [&](model::Transaction& tx) { edits::quantizeNotes(tx, clip, sel, gridQuarters); });
}

Id addMidiClip(Session& s, EditorState& e, Id track, Flicks at, int bars) {
  if (!isAudioTrack(s.project(), track)) {
    return kNoId;
  }
  const model::TempoMap& tempo = s.project().settings.tempo;
  std::int64_t bar = 0;
  tempo.barStartQuarters(std::max<Flicks>(0, at), &bar);
  const Flicks start = tempo.barStart(bar);
  const Flicks end = tempo.barStart(bar + std::max(bars, 1));
  Id clip = kNoId;
  s.edit("Novo clip MIDI",
         [&](model::Transaction& tx) { clip = edits::addMidiClip(tx, track, start, end - start); });
  if (clip != kNoId) {
    e.selectedClips = {clip};
    e.selectedTrack = track;
    e.noteClip = clip;
    e.selectedNotes.clear();
  }
  return clip;
}

void setTempoAt(Session& s, Flicks at, double bpm, int numerator, int denominator) {
  const model::TempoMap& tempo = s.project().settings.tempo;
  std::int64_t bar = 0;
  tempo.barStartQuarters(std::max<Flicks>(0, at), &bar);
  const Flicks start = tempo.barStart(bar);
  s.edit("Andamento", [&](model::Transaction& tx) {
    const std::size_t i = edits::addTempoPoint(tx, start);
    edits::setTempoPoint(tx, i, bpm, numerator, denominator);
  });
}

void linkSelection(Session& s, EditorState& e) {
  if (e.selectedClips.size() > 1) {
    const std::vector<Id> sel = e.selectedClips;
    s.edit("Vincular", [&](model::Transaction& tx) { edits::linkClips(tx, sel); });
  }
}

void unlinkSelection(Session& s, EditorState& e) {
  if (!e.selectedClips.empty()) {
    const std::vector<Id> sel = e.selectedClips;
    s.edit("Desvincular", [&](model::Transaction& tx) { edits::unlinkClips(tx, sel); });
  }
}

Id addTrack(Session& s, EditorState& e, model::TrackKind kind) {
  Id id = kNoId;
  // Logo depois da trilha selecionada, ou no fim.
  std::size_t index = s.project().tracks.size();
  if (const int sel = s.project().trackIndex(e.selectedTrack); sel >= 0) {
    index = static_cast<std::size_t>(sel) + 1;
  }
  s.edit(kind == model::TrackKind::Bus ? "Novo barramento" : "Nova trilha",
         [&](model::Transaction& tx) {
           id = edits::addTrack(tx, kind, nextTrackName(s.project(), kind), index);
         });
  e.selectedTrack = id;
  return id;
}

void deleteSelectedTrack(Session& s, EditorState& e) {
  if (e.selectedTrack == kNoId || s.project().trackIndex(e.selectedTrack) < 0) {
    return;
  }
  const Id t = e.selectedTrack;
  s.edit("Apagar trilha",
         [&](model::Transaction& tx) { edits::deleteTracks(tx, std::span<const Id>(&t, 1)); });
  e.prune(s.project());
}

void toggleMute(Session& s, Id track) {
  s.edit("Mudo", [&](model::Transaction& tx) {
    if (model::Track* t = tx.track(track)) {
      t->mute = !t->mute;
    }
  });
}

namespace {

// Entrada de uma trilha que ainda não tem: MIDI se ela tem instrumento ou
// clips MIDI, senão as entradas 1-2 de áudio.
model::TrackInput defaultInput(Session& s, const model::Track& t) {
  const bool instrument = std::any_of(t.inserts.begin(), t.inserts.end(),
                                      [&](const model::PluginSlot& slot) {
                                        const plugins::IPluginInstance* p = s.instance(slot.id);
                                        return p != nullptr && p->description().isInstrument;
                                      }) ||
                          std::any_of(t.clips.begin(), t.clips.end(), [](const model::Clip& c) {
                            return c.kind == model::ClipKind::Midi;
                          });
  return instrument ? model::TrackInput{model::InputKind::Midi, 0, false}
                    : model::TrackInput{model::InputKind::Audio, 0, true};
}

}  // namespace

void toggleArm(Session& s, Id track) {
  const model::Track* t = s.project().findTrack(track);
  if (t == nullptr || t->kind != model::TrackKind::Audio) {
    return;
  }
  const bool arm = !t->armed;
  const bool needsInput = arm && t->input.kind == model::InputKind::None;
  const model::TrackInput input = defaultInput(s, *t);
  s.edit(arm ? "Armar" : "Desarmar", [&](model::Transaction& tx) {
    if (needsInput) {
      model::edits::setTrackInput(tx, track, input);
    }
    model::edits::setArmed(tx, track, arm);
  });
}

void toggleMonitor(Session& s, Id track) {
  const model::Track* t = s.project().findTrack(track);
  if (t == nullptr || t->kind != model::TrackKind::Audio) {
    return;
  }
  const bool on = !t->monitor;
  const bool needsInput = on && t->input.kind == model::InputKind::None;
  const model::TrackInput input = defaultInput(s, *t);
  s.edit("Monitorar", [&](model::Transaction& tx) {
    if (needsInput) {
      model::edits::setTrackInput(tx, track, input);
    }
    model::edits::setMonitor(tx, track, on);
  });
}

void toggleSolo(Session& s, Id track) {
  s.edit("Solo", [&](model::Transaction& tx) {
    if (model::Track* t = tx.track(track); t != nullptr && t->kind != model::TrackKind::Master) {
      t->solo = !t->solo;
    }
  });
}

std::vector<Id> importFiles(Session& s, EditorState& e,
                            const std::vector<std::filesystem::path>& files, Id track, Flicks at,
                            std::string* errors) {
  std::vector<Id> clips;
  s.edit("Importar", [&](model::Transaction& tx) {
    Targets targets;
    targets.audio = isAudioTrack(s.project(), track) ? track : kNoId;
    targets.video = isTrackOf(s.project(), track, model::TrackKind::Video) ? track : kNoId;
    Flicks pos = std::max<Flicks>(0, at);
    for (const std::filesystem::path& f : files) {
      std::string error;
      const Id media = s.importMedia(tx, f, &error);
      if (media == kNoId) {
        *errors += platform::toUtf8(f.filename().wstring()) + ": " + error + "\n";
        continue;
      }
      const std::vector<Id> added =
          addMediaClips(s, tx, media, &targets, track, platform::toUtf8(f.stem().wstring()), pos);
      clips.insert(clips.end(), added.begin(), added.end());
      pos += s.project().findMedia(media)->duration;
    }
    e.selectedTrack = targets.audio != kNoId ? targets.audio : targets.video;
  });
  if (!clips.empty()) {
    e.selectedClips = clips;
  }
  return clips;
}

Id placeMedia(Session& s, EditorState& e, Id media, Id track, Flicks at) {
  const model::Media* m = s.project().findMedia(media);
  if (m == nullptr) {
    return kNoId;
  }
  std::vector<Id> clips;
  s.edit("Pôr mídia", [&](model::Transaction& tx) {
    Targets targets;
    targets.audio = isAudioTrack(s.project(), track) ? track : kNoId;
    targets.video = isTrackOf(s.project(), track, model::TrackKind::Video) ? track : kNoId;
    clips =
        addMediaClips(s, tx, media, &targets, kNoId,
                      nextTrackName(s.project(), model::TrackKind::Audio), std::max<Flicks>(0, at));
    e.selectedTrack = targets.audio != kNoId ? targets.audio : targets.video;
  });
  if (!clips.empty()) {
    e.selectedClips = clips;
  }
  return clips.empty() ? kNoId : clips.front();
}

bool isImportable(const std::filesystem::path& file) {
  std::wstring ext = file.extension().wstring();
  std::transform(ext.begin(), ext.end(), ext.begin(),
                 [](wchar_t c) { return static_cast<wchar_t>(std::towlower(c)); });
  for (const wchar_t* e :
       {L".wav", L".w64", L".aif", L".aiff", L".flac", L".mp3", L".m4a", L".aac", L".mp4", L".m4v",
        L".mov", L".ogg", L".oga", L".opus", L".mka", L".mkv", L".webm"}) {
    if (ext == e) {
      return true;
    }
  }
  return false;
}

}  // namespace naar::ui::actions
