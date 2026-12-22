// Modelo: edições, desfazer e arquivo .naar (etapa 2); clips MIDI, mapa de
// andamento editável e gravação de automação (etapa 5).

#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <format>
#include <limits>
#include <map>
#include <random>
#include <regex>
#include <string>
#include <vector>

#include "model/edits.h"
#include "model/project.h"
#include "model/project_file.h"
#include "model/undo.h"

using namespace naar;
using namespace naar::model;

namespace {

constexpr Flicks kSec = kFlicksPerSecond;

// Caminhos na forma do Windows, como a importação os grava.
Media testMedia(const std::string& path, Flicks duration) {
  Media m;
  m.path = path;
  m.fileSize = 1234567;
  m.fileTime = 133000000000000000ull;
  m.quickHash = 0x0123456789abcdefull;
  m.duration = duration;
  m.streams.push_back({MediaStream::Kind::Audio, 0, 48000, 2, duration});
  return m;
}

// Projeto com mídia, três trilhas de áudio com clips, um barramento e um
// plugin com estado pequeno e outro com estado grande.
Project makeTestProject(UndoStack* undo = nullptr) {
  Project p = makeEmptyProject();
  Transaction tx(p, "montagem");
  const Id media = edits::addMedia(tx, testMedia("C:\\proj\\audio\\a.wav", 120 * kSec));
  const Id media2 = edits::addMedia(tx, testMedia("D:\\outro\\b.flac", 30 * kSec));
  std::vector<Id> tracks;
  tracks.reserve(3);
  for (int i = 0; i < 3; ++i) {
    tracks.push_back(edits::addTrack(tx, TrackKind::Audio, "Áudio " + std::to_string(i + 1), 99));
  }
  const Id bus = edits::addTrack(tx, TrackKind::Bus, "Reverb", 99);
  for (int i = 0; i < 3; ++i) {
    for (int c = 0; c < 4; ++c) {
      Clip clip;
      clip.media = c % 2 == 0 ? media : media2;
      clip.start = (c * 7 + i) * kSec;
      clip.length = 5 * kSec;
      clip.sourceOffset = c * kSec;
      clip.gainDb = -1.5f * static_cast<float>(c);
      clip.fadeIn = {kSec / 10, CurveShape::Smooth};
      edits::addClip(tx, tracks[static_cast<std::size_t>(i)], clip);
    }
  }
  edits::addSend(tx, tracks[0], bus);
  PluginSlot small;
  small.pluginId = "00112233445566778899AABBCCDDEEFF";
  small.name = "Ganho";
  small.vendor = "NAAR";
  small.path = "C:/Program Files/Common Files/VST3/x.vst3";
  small.state = Blob(std::vector<std::uint8_t>{1, 2, 3, 250, 0, 7});
  const Id slot = edits::insertPlugin(tx, tracks[1], 0, small);
  PluginSlot big = small;
  big.name = "Grande";
  std::vector<std::uint8_t> bytes(100000);
  for (std::size_t i = 0; i < bytes.size(); ++i) {
    bytes[i] = static_cast<std::uint8_t>(i * 31 + 7);
  }
  big.state = Blob(std::move(bytes));
  edits::insertPlugin(tx, bus, 0, big);
  const Id lane =
      edits::ensureLane(tx, tracks[1], {AutomationTargetKind::PluginParam, slot, 3, {}});
  edits::setLanePoints(tx, tracks[1], lane,
                       {{0, 0.25, CurveShape::Linear}, {2 * kSec, 0.75, CurveShape::Fast}});
  const Id vol = edits::ensureLane(tx, tracks[0], {AutomationTargetKind::Volume, kNoId, 0, {}});
  edits::setLanePoints(tx, tracks[0], vol, {{kSec, 0.5, CurveShape::Slow}});
  tx.settings().tempo.points.push_back({8 * kSec, 90.0, 3, 4});
  auto cmd = tx.finish();
  if (undo != nullptr) {
    undo->push(std::move(cmd));
  }
  return p;
}

std::vector<Id> allClips(const Project& p) {
  std::vector<Id> out;
  for (const Track& t : p.tracks) {
    for (const Clip& c : t.clips) {
      out.push_back(c.id);
    }
  }
  return out;
}

std::vector<Id> midiClips(const Project& p) {
  std::vector<Id> out;
  for (const Track& t : p.tracks) {
    for (const Clip& c : t.clips) {
      if (c.kind == ClipKind::Midi) {
        out.push_back(c.id);
      }
    }
  }
  return out;
}

std::vector<Id> tracksOfKind(const Project& p, TrackKind kind) {
  std::vector<Id> out;
  for (const Track& t : p.tracks) {
    if (t.kind == kind) {
      out.push_back(t.id);
    }
  }
  return out;
}

struct Fuzzer {
  std::mt19937 rng{12345};

  template <typename T>
  const T& pick(const std::vector<T>& v) {
    return v[std::uniform_int_distribution<std::size_t>(0, v.size() - 1)(rng)];
  }
  int range(int lo, int hi) { return std::uniform_int_distribution<int>(lo, hi)(rng); }
  Flicks time(int maxSeconds) {
    return std::uniform_int_distribution<Flicks>(0, maxSeconds * kSec)(rng);
  }
  MidiNote randomNote() {
    MidiNote n;
    n.start = time(8);
    n.length = kSec / 16 + time(1);
    n.key = range(24, 100);
    n.velocity = range(1, 127);
    n.channel = range(0, 15);
    return n;
  }

  // Uma edição aleatória numa transação própria.
  std::unique_ptr<Command> step(Project& p) {
    Transaction tx(p, "edição");
    const std::vector<Id> clips = allClips(p);
    const std::vector<Id> audio = tracksOfKind(p, TrackKind::Audio);
    const std::vector<Id> buses = tracksOfKind(p, TrackKind::Bus);
    std::vector<Id> some;
    if (!clips.empty()) {
      const int n = range(1, std::min<int>(3, static_cast<int>(clips.size())));
      for (int i = 0; i < n; ++i) {
        some.push_back(pick(clips));
      }
      std::sort(some.begin(), some.end());
      some.erase(std::unique(some.begin(), some.end()), some.end());
    }
    switch (range(0, 30)) {
      case 0:
        edits::addTrack(tx, range(0, 3) == 0 ? TrackKind::Bus : TrackKind::Audio, "Nova",
                        static_cast<std::size_t>(range(0, 10)));
        break;
      case 1:
        if (p.tracks.size() > 2) {
          const Id t = pick(p.tracks).id;
          edits::deleteTracks(tx, std::span<const Id>(&t, 1));
        }
        break;
      case 2:
        if (!audio.empty() && !p.media.empty()) {
          Clip c;
          c.media = pick(p.media).id;
          c.start = time(60);
          c.length = kSec + time(4);
          edits::addClip(tx, pick(audio), c);
        }
        break;
      case 3:
        if (!some.empty()) {
          edits::moveClips(tx, some, time(4) - 2 * kSec, range(-1, 1));
        }
        break;
      case 4:
        if (!some.empty()) {
          edits::splitClips(tx, some, time(60));
        }
        break;
      case 5:
        if (!some.empty()) {
          edits::trimStart(tx, some, time(2) - kSec, range(0, 1) == 1);
        }
        break;
      case 6:
        if (!some.empty()) {
          edits::trimEnd(tx, some, time(2) - kSec, range(0, 1) == 1);
        }
        break;
      case 7:
        if (!some.empty()) {
          edits::setFade(tx, some[0], range(0, 1) == 1,
                         {time(1), static_cast<CurveShape>(range(0, 3))});
        }
        break;
      case 8:
        if (!some.empty()) {
          edits::setClipGain(tx, some, static_cast<float>(range(-24, 6)));
        }
        break;
      case 9:
        if (!some.empty()) {
          edits::deleteClips(tx, some, range(0, 1) == 1);
        }
        break;
      case 10:
        if (some.size() > 1) {
          edits::linkClips(tx, some);
        }
        break;
      case 11:
        if (!some.empty()) {
          edits::unlinkClips(tx, some);
        }
        break;
      case 12:
        if (!some.empty() && !audio.empty()) {
          const edits::Clipboard cb = edits::copyClips(p, some);
          edits::pasteClips(tx, cb, pick(audio), time(60), range(0, 1) == 1);
        }
        break;
      case 13:
        if (!some.empty()) {
          edits::duplicateClips(tx, some);
        }
        break;
      case 14: {
        const Id t = pick(p.tracks).id;
        PluginSlot s;
        s.pluginId = "ABCDEF";
        s.name = "P";
        s.state = Blob(std::vector<std::uint8_t>(static_cast<std::size_t>(range(0, 40)), 9));
        edits::insertPlugin(tx, t, static_cast<std::size_t>(range(0, 3)), s);
        break;
      }
      case 15: {
        const Track& t = pick(p.tracks);
        if (!t.inserts.empty()) {
          edits::removePlugin(tx, t.id, pick(t.inserts).id);
        }
        break;
      }
      case 16: {
        const Track& t = pick(p.tracks);
        if (!t.inserts.empty()) {
          edits::movePlugin(tx, t.id, pick(t.inserts).id, static_cast<std::size_t>(range(0, 3)));
        }
        break;
      }
      case 17: {
        const Track& t = pick(p.tracks);
        if (!t.inserts.empty()) {
          edits::setPluginBypass(tx, t.id, pick(t.inserts).id, range(0, 1) == 1);
        }
        break;
      }
      case 18: {
        const Id t = pick(p.tracks).id;
        const Id lane = edits::ensureLane(
            tx, t,
            {range(0, 1) == 1 ? AutomationTargetKind::Pan : AutomationTargetKind::Volume,
             kNoId,
             0,
             {}});
        std::vector<AutomationPoint> pts;
        Flicks at = 0;
        for (int i = range(0, 5); i > 0; --i) {
          at += time(3);
          pts.push_back({at, range(0, 100) / 100.0, static_cast<CurveShape>(range(0, 3))});
        }
        edits::setLanePoints(tx, t, lane, std::move(pts));
        break;
      }
      case 19:
        if (!buses.empty()) {
          edits::setOutput(tx, pick(p.tracks).id, range(0, 2) == 0 ? kNoId : pick(buses));
        }
        break;
      case 20:
        if (!buses.empty()) {
          edits::addSend(tx, pick(p.tracks).id, pick(buses));
        }
        break;
      case 21: {
        const Track& t = pick(p.tracks);
        if (t.inserts.empty()) {
          break;
        }
        const PluginSlot& s = pick(t.inserts);
        if (!s.midi.empty() && range(0, 2) == 0) {
          edits::removeMidiControl(
              tx, t.id, s.id,
              static_cast<std::size_t>(range(0, static_cast<int>(s.midi.size()) - 1)));
        } else {
          edits::addMidiControl(
              tx, t.id, s.id,
              {range(-1, 15), range(0, 127), static_cast<std::uint32_t>(range(0, 999))});
        }
        break;
      }
      case 22:
        if (!audio.empty()) {
          Clip c;
          c.kind = ClipKind::Midi;
          c.start = time(60);
          c.length = kSec + time(8);
          c.sourceOffset = time(1);
          for (int i = range(0, 12); i > 0; --i) {
            c.notes.push_back(randomNote());
          }
          edits::addClip(tx, pick(audio), c);
        }
        break;
      case 23: {
        const std::vector<Id> midi = midiClips(p);
        if (midi.empty()) {
          break;
        }
        const Id clip = pick(midi);
        std::vector<Id> notes;
        for (const MidiNote& n : p.clip(clip)->notes) {
          if (range(0, 1) == 1) {
            notes.push_back(n.id);
          }
        }
        switch (range(0, 6)) {
          case 0:
            edits::addNote(tx, clip, randomNote());
            break;
          case 1:
            edits::moveNotes(tx, clip, notes, time(2) - kSec, range(-12, 12));
            break;
          case 2:
            edits::resizeNotes(tx, clip, notes, time(1) - kSec / 2);
            break;
          case 3:
            edits::deleteNotes(tx, clip, notes);
            break;
          case 4:
            edits::setNoteVelocity(tx, clip, notes, range(1, 127));
            break;
          case 5:
            edits::changeNoteVelocity(tx, clip, notes, range(-40, 40));
            break;
          default:
            edits::quantizeNotes(tx, clip, notes, 1.0 / range(1, 8));
            break;
        }
        break;
      }
      case 24: {
        const auto n = static_cast<int>(p.settings.tempo.points.size());
        edits::setTempoPoint(tx, static_cast<std::size_t>(range(0, n - 1)), 60.0 + range(0, 120),
                             range(2, 7), range(0, 1) == 1 ? 8 : 4);
        break;
      }
      case 25: {
        const auto n = static_cast<int>(p.settings.tempo.points.size());
        if (n > 1 && range(0, 1) == 1) {
          edits::removeTempoPoint(tx, static_cast<std::size_t>(range(1, n - 1)));
        } else {
          edits::addTempoPoint(tx, time(60));
        }
        break;
      }
      case 26:
        if (!audio.empty()) {
          const Id t = pick(audio);
          edits::setArmed(tx, t, range(0, 1) == 1);
          edits::setMonitor(tx, t, range(0, 1) == 1);
          edits::setTrackInput(
              tx, t, {static_cast<InputKind>(range(0, 2)), range(0, 7), range(0, 1) == 1});
        }
        break;
      case 27: {
        const Id t = pick(p.tracks).id;
        const Flicks from = time(30);
        const Flicks to = from + time(10);
        std::vector<AutomationPoint> rec;
        for (Flicks at = from; at <= to; at += kSec / 4 + time(1)) {
          rec.push_back({at, range(0, 100) / 100.0, CurveShape::Linear});
        }
        edits::recordAutomation(
            tx, t,
            {range(0, 1) == 1 ? AutomationTargetKind::Pan : AutomationTargetKind::Volume,
             kNoId,
             0,
             {}},
            from, to, rec, kSec / 20);
        break;
      }
      case 28: {
        const Track& t = pick(p.tracks);
        if (!t.automation.empty()) {
          edits::setLaneMode(tx, t.id, pick(t.automation).id,
                             static_cast<AutomationMode>(range(0, 4)));
        }
        break;
      }
      case 29: {
        const std::vector<Id> midi = midiClips(p);
        if (!midi.empty()) {
          std::vector<MidiNote> notes;
          for (int i = range(0, 8); i > 0; --i) {
            notes.push_back(randomNote());
          }
          edits::setNotes(tx, pick(midi), std::move(notes));
        }
        break;
      }
      default: {
        Track* t = tx.track(pick(p.tracks).id);
        t->volumeDb = static_cast<float>(range(-40, 6));
        t->pan = static_cast<float>(range(-100, 100)) / 100.0f;
        t->mute = range(0, 4) == 0;
        t->solo = range(0, 6) == 0;
        tx.settings().tempo.points.front().bpm = 60.0 + range(0, 120);
        break;
      }
    }
    return tx.finish();
  }
};

std::string serialize(const Project& p) {
  return serializeProject(p, "C:/proj").json;
}

// Primeira linha diferente entre dois textos, para a mensagem do teste.
std::string firstDifference(const std::string& a, const std::string& b) {
  std::size_t line = 1;
  std::size_t start = 0;
  for (std::size_t i = 0; i < std::min(a.size(), b.size()); ++i) {
    if (a[i] != b[i]) {
      const auto lineOf = [&](const std::string& s) {
        return s.substr(start, s.find('\n', start) - start);
      };
      return "linha " + std::to_string(line) + ": [" + lineOf(a) + "] != [" + lineOf(b) + "]";
    }
    if (a[i] == '\n') {
      ++line;
      start = i + 1;
    }
  }
  return a.size() == b.size() ? std::string() : "tamanhos diferentes";
}
bool readFromMap(void* context, const std::string& path, std::vector<std::uint8_t>* out) {
  const auto* states = static_cast<const std::map<std::string, Blob>*>(context);
  const auto it = states->find(path);
  if (it == states->end()) {
    return false;
  }
  out->assign(it->second.bytes().begin(), it->second.bytes().end());
  return true;
}

bool parseWithStates(const SerializedProject& s, Project* out, std::string* error) {
  static std::map<std::string, Blob> states;
  states.clear();
  for (const ExternalState& e : s.states) {
    states[e.relativePath] = e.bytes;
  }
  ParseOptions opt;
  opt.projectDir = "C:/proj";
  opt.readState = &readFromMap;
  opt.readStateContext = &states;
  return parseProject(s.json, opt, out, error);
}

}  // namespace

TEST_CASE("desfazer 200 operações volta ao estado inicial exato") {
  Project p = makeTestProject();
  const Project initial = p;
  const std::string initialJson = serialize(p);
  UndoStack undo;
  Fuzzer fuzz;
  int attempts = 0;
  while (undo.undoCount() < 200 && attempts < 5000) {
    ++attempts;
    if (auto cmd = fuzz.step(p)) {
      undo.push(std::move(cmd));
    }
  }
  REQUIRE(undo.undoCount() == 200);
  CHECK_FALSE(p == initial);
  const Project edited = p;

  for (int i = 0; i < 200; ++i) {
    REQUIRE(undo.undo(p));
  }
  CHECK_FALSE(undo.canUndo());
  CHECK(p == initial);
  CHECK_MESSAGE(serialize(p) == initialJson, firstDifference(initialJson, serialize(p)));

  for (int i = 0; i < 200; ++i) {
    REQUIRE(undo.redo(p));
  }
  CHECK(p == edited);
}

TEST_CASE("transação sem mudança não gera comando") {
  Project p = makeTestProject();
  Transaction tx(p, "nada");
  Track* t = tx.track(p.tracks[0].id);
  t->volumeDb = t->volumeDb;
  CHECK(tx.finish() == nullptr);
}

TEST_CASE("pilha marca o estado salvo") {
  Project p = makeTestProject();
  UndoStack undo;
  CHECK_FALSE(undo.dirty());
  Transaction tx(p, "volume");
  tx.track(p.tracks[0].id)->volumeDb = -3.0f;
  undo.push(tx.finish());
  CHECK(undo.dirty());
  undo.markSaved();
  CHECK_FALSE(undo.dirty());
  undo.undo(p);
  CHECK(undo.dirty());
  undo.redo(p);
  CHECK_FALSE(undo.dirty());
}

TEST_CASE("salvar, abrir e salvar de novo dá o mesmo arquivo e o mesmo projeto") {
  Project p = makeTestProject();
  // Mais estado: edições aleatórias para cobrir vínculos, envios e automação.
  Fuzzer fuzz;
  for (int i = 0; i < 300; ++i) {
    fuzz.step(p);
  }
  const SerializedProject first = serializeProject(p, "C:/proj");
  Project loaded;
  std::string error;
  REQUIRE_MESSAGE(parseWithStates(first, &loaded, &error), error);
  const SerializedProject second = serializeProject(loaded, "C:/proj");
  CHECK_MESSAGE(second.json == first.json, firstDifference(first.json, second.json));
  CHECK(loaded == p);
  REQUIRE(second.states.size() == first.states.size());
}

TEST_CASE("estado grande de plugin vai para arquivo à parte") {
  const Project p = makeTestProject();
  const SerializedProject s = serializeProject(p, "C:/proj");
  REQUIRE(s.states.size() == 1);
  CHECK(s.states[0].bytes.size() == 100000);
  CHECK(s.states[0].relativePath.rfind("states/", 0) == 0);
  CHECK(s.json.find("\"stateFile\"") != std::string::npos);
  // Sem o arquivo de estado, o projeto é recusado.
  Project loaded;
  std::string error;
  ParseOptions opt;
  opt.projectDir = "C:/proj";
  CHECK_FALSE(parseProject(s.json, opt, &loaded, &error));
  CHECK_FALSE(error.empty());
}

TEST_CASE("caminhos de mídia relativos à pasta do projeto") {
  const Project p = makeTestProject();
  const std::string json = serialize(p);
  CHECK(json.find("\"audio/a.wav\"") != std::string::npos);
  CHECK(json.find("D:/outro/b.flac") != std::string::npos);

  // Pasta do projeto relativa (naar.exe projeto.naar): conta a partir da pasta atual.
  Project q = makeEmptyProject();
  {
    Transaction tx(q, "mídia");
    const std::u8string file = std::filesystem::absolute("projetos/audio/c.wav").u8string();
    edits::addMedia(tx, testMedia(std::string(file.begin(), file.end()), kSec));
  }
  const std::string rel = serializeProject(q, "projetos").json;
  CHECK(rel.find("\"audio/c.wav\"") != std::string::npos);
}

TEST_CASE("arquivos corrompidos são recusados") {
  const Project p = makeTestProject();
  const SerializedProject good = serializeProject(p, "C:/proj");
  Project loaded;
  std::string error;
  REQUIRE(parseWithStates(good, &loaded, &error));

  const auto mutate = [&](const std::string& from, const std::string& to) {
    SerializedProject s = good;
    const std::size_t at = s.json.find(from);
    REQUIRE_MESSAGE(at != std::string::npos, from);
    s.json.replace(at, from.size(), to);
    Project out;
    std::string err;
    const bool ok = parseWithStates(s, &out, &err);
    CHECK_MESSAGE(!ok, from << " -> " << to);
    CHECK_MESSAGE(!err.empty(), from);
  };

  SUBCASE("JSON cortado") {
    SerializedProject s = good;
    s.json.resize(s.json.size() / 2);
    CHECK_FALSE(parseWithStates(s, &loaded, &error));
  }
  SUBCASE("vazio") {
    SerializedProject s = good;
    s.json.clear();
    CHECK_FALSE(parseWithStates(s, &loaded, &error));
  }
  SUBCASE("formato mais novo") {
    mutate("\"format\": 6", "\"format\": 7");
  }
  SUBCASE("tipo errado") {
    mutate("\"sampleRate\": 48000", "\"sampleRate\": \"48000\"");
  }
  SUBCASE("taxa absurda") {
    mutate("\"sampleRate\": 48000", "\"sampleRate\": -5");
  }
  SUBCASE("mídia inexistente") {
    const Id media = p.tracks[0].clips[0].media;
    mutate("\"media\": " + std::to_string(media), "\"media\": 999999");
  }
  SUBCASE("id repetido") {
    const Id a = p.tracks[0].id;
    const Id b = p.tracks[1].id;
    mutate("\"id\": " + std::to_string(b) + ",", "\"id\": " + std::to_string(a) + ",");
  }
  SUBCASE("nextId atrasado") {
    mutate("\"nextId\": ", "\"nextId\": 1, \"x\": ");
  }
  SUBCASE("base64 inválido") {
    mutate("\"state\": \"", "\"state\": \"%%%");
  }
  SUBCASE("curva desconhecida") {
    mutate("\"smooth\"", "\"quadrada\"");
  }
}

TEST_CASE("roteamento recusa ciclos") {
  Project p = makeEmptyProject();
  Transaction tx(p, "barramentos");
  const Id a = edits::addTrack(tx, TrackKind::Bus, "A", 9);
  const Id b = edits::addTrack(tx, TrackKind::Bus, "B", 9);
  CHECK(edits::setOutput(tx, a, b));
  CHECK(edits::wouldCreateCycle(p, b, a));
  CHECK_FALSE(edits::setOutput(tx, b, a));
  CHECK(edits::addSend(tx, b, a) == kNoId);
  CHECK_FALSE(edits::setOutput(tx, a, a));
}

TEST_CASE("cortar, apagar com ripple e colar") {
  Project p = makeEmptyProject();
  Transaction tx(p, "edição");
  const Id media = edits::addMedia(tx, testMedia("C:/m.wav", 100 * kSec));
  const Id t = edits::addTrack(tx, TrackKind::Audio, "T", 0);
  Clip c;
  c.media = media;
  c.start = 0;
  c.length = 10 * kSec;
  const Id first = edits::addClip(tx, t, c);
  c.start = 10 * kSec;
  c.sourceOffset = 10 * kSec;
  const Id second = edits::addClip(tx, t, c);

  const std::vector<Id> sel{first};
  const std::vector<Id> right = edits::splitClips(tx, sel, 4 * kSec);
  REQUIRE(right.size() == 1);
  const Clip* l = p.clip(first);
  const Clip* r = p.clip(right[0]);
  CHECK(l->length == 4 * kSec);
  CHECK(r->start == 4 * kSec);
  CHECK(r->length == 6 * kSec);
  CHECK(r->sourceOffset == 4 * kSec);

  // Apagar a metade da esquerda com ripple puxa o resto 4 s para trás.
  edits::deleteClips(tx, sel, true);
  CHECK(p.clip(first) == nullptr);
  CHECK(p.clip(right[0])->start == 0);
  CHECK(p.clip(second)->start == 6 * kSec);

  // Copiar o segundo e colar em 20 s.
  const std::vector<Id> s2{second};
  const edits::Clipboard cb = edits::copyClips(p, s2);
  const std::vector<Id> pasted = edits::pasteClips(tx, cb, t, 20 * kSec, false);
  REQUIRE(pasted.size() == 1);
  CHECK(p.clip(pasted[0])->start == 20 * kSec);
  CHECK(p.clip(pasted[0])->sourceOffset == 10 * kSec);

  // Mover não deixa começar antes de 0.
  edits::moveClips(tx, s2, -100 * kSec, 0);
  CHECK(p.clip(second)->start == 0);
}

TEST_CASE("aparar respeita a mídia e a duração mínima") {
  Project p = makeEmptyProject();
  Transaction tx(p, "aparar");
  const Id media = edits::addMedia(tx, testMedia("C:/m.wav", 10 * kSec));
  const Id t = edits::addTrack(tx, TrackKind::Audio, "T", 0);
  Clip c;
  c.media = media;
  c.start = 5 * kSec;
  c.length = 4 * kSec;
  c.sourceOffset = 2 * kSec;
  const Id id = edits::addClip(tx, t, c);
  const std::vector<Id> sel{id};
  edits::trimStart(tx, sel, -10 * kSec, false);  // alonga à esquerda até o início da mídia
  CHECK(p.clip(id)->sourceOffset == 0);
  CHECK(p.clip(id)->start == 3 * kSec);
  CHECK(p.clip(id)->length == 6 * kSec);
  edits::trimEnd(tx, sel, 100 * kSec, false);  // até o fim da mídia
  CHECK(p.clip(id)->length == 10 * kSec);
  edits::trimEnd(tx, sel, -100 * kSec, false);
  CHECK(p.clip(id)->length == edits::kMinClipLength);
}

TEST_CASE("mapa de andamento") {
  TempoMap m;
  m.points = {{0, 120.0, 4, 4}, {4 * kSec, 60.0, 3, 4}};
  CHECK(m.quartersAt(2 * kSec) == doctest::Approx(4.0));
  CHECK(m.quartersAt(4 * kSec) == doctest::Approx(8.0));
  CHECK(m.quartersAt(5 * kSec) == doctest::Approx(9.0));
  CHECK(m.timeAtQuarters(9.0) == 5 * kSec);
  // Compasso 2 (0-based) começa em 8 semínimas; em 3/4, o seguinte em 11.
  CHECK(m.barStartQuarters(6 * kSec) == doctest::Approx(8.0));
  CHECK(m.barStart(3) == 7 * kSec);
}

TEST_CASE("lei do fader e pan") {
  CHECK(dbToGain(0.0f) == doctest::Approx(1.0f));
  CHECK(dbToGain(kMinVolumeDb) == 0.0f);
  for (const float db : {-60.0f, -20.0f, -6.0f, 0.0f, 6.0f}) {
    CHECK(normalizedToVolume(volumeToNormalized(db)) == doctest::Approx(db).epsilon(1e-3));
  }
  float l = 0.0f;
  float r = 0.0f;
  panGains(0.0f, &l, &r);
  CHECK(l == doctest::Approx(1.0f));
  CHECK(r == doctest::Approx(1.0f));
  panGains(-1.0f, &l, &r);
  CHECK(r == doctest::Approx(0.0f));
}

TEST_CASE("controladores MIDI: mesmo CC e canal troca de parâmetro; outro canal soma; desfaz") {
  Project p = makeTestProject();
  Track* track = nullptr;
  for (Track& t : p.tracks) {
    if (!t.inserts.empty()) {
      track = &t;
    }
  }
  REQUIRE(track != nullptr);
  const Id tid = track->id;
  const Id sid = track->inserts.front().id;
  const auto slot = [&]() -> const PluginSlot& { return p.findTrack(tid)->inserts.front(); };
  UndoStack undo;
  const auto apply = [&](auto&& fn) {
    Transaction tx(p, "midi");
    fn(tx);
    if (auto cmd = tx.finish()) {
      undo.push(std::move(cmd));
    }
  };
  apply([&](Transaction& tx) { edits::addMidiControl(tx, tid, sid, {-1, 74, 10}); });
  apply([&](Transaction& tx) { edits::addMidiControl(tx, tid, sid, {-1, 74, 11}); });
  REQUIRE(slot().midi.size() == 1);
  CHECK(slot().midi[0].param == 11);
  apply([&](Transaction& tx) { edits::addMidiControl(tx, tid, sid, {3, 74, 12}); });
  CHECK(slot().midi.size() == 2);
  // Fora da faixa: não entra.
  apply([&](Transaction& tx) { edits::addMidiControl(tx, tid, sid, {16, 1, 1}); });
  apply([&](Transaction& tx) { edits::addMidiControl(tx, tid, sid, {0, 128, 1}); });
  CHECK(slot().midi.size() == 2);
  apply([&](Transaction& tx) { edits::removeMidiControl(tx, tid, sid, 0); });
  REQUIRE(slot().midi.size() == 1);
  CHECK(slot().midi[0].channel == 3);
  while (undo.canUndo()) {
    undo.undo(p);
  }
  CHECK(slot().midi.empty());
}

// O arquivo como o formato 3 o gravava: fluxos sem "width", "height" e
// "frameRate" (projeto sem vídeo).
// O arquivo como o formato 4 o gravava: clips de vídeo sem "video".
void toFormat4(std::string& j) {
  j = std::regex_replace(j, std::regex(R"("format": 6)"), R"("format": 4)");
  const std::regex video(R"re(,\s*"video":\s*\{)re");
  for (std::smatch m; std::regex_search(j, m, video);) {
    const auto at = static_cast<std::size_t>(m.position(0));
    std::size_t end = at + static_cast<std::size_t>(m.length(0)) - 1;  // a chave que abre
    for (int depth = 0; end < j.size(); ++end) {
      depth += j[end] == '{' ? 1 : j[end] == '}' ? -1 : 0;
      if (depth == 0) {
        break;
      }
    }
    j.erase(at, end - at + 1);
  }
}

void toFormat3(std::string& j) {
  toFormat4(j);
  j = std::regex_replace(j, std::regex(R"("format": 4)"), R"("format": 3)");
  j = std::regex_replace(
      j, std::regex(R"re(,\s*"width":\s*0,\s*"height":\s*0,\s*"frameRate":\s*\[\s*0,\s*1\s*\])re"),
      "");
}

// O arquivo como o formato 2 o gravava: sem "input", "armed", "monitor" nas
// trilhas e sem "kind" nos clips (projeto sem clips MIDI).
void toFormat2(std::string& j) {
  toFormat3(j);
  j = std::regex_replace(j, std::regex(R"("format": 3)"), R"("format": 2)");
  j = std::regex_replace(j, std::regex(R"("input":\s*\{[^}]*\},\s*)"), "");
  j = std::regex_replace(j, std::regex(R"("armed":\s*(true|false),\s*)"), "");
  j = std::regex_replace(j, std::regex(R"("monitor":\s*(true|false),\s*)"), "");
  j = std::regex_replace(j, std::regex(R"re("kind":\s*"audio",\s*("media"))re"), "$1");
}

// Apaga as entradas "midi": [...] dos slots, com a vírgula que vem depois.
void eraseMidi(std::string& j) {
  for (std::size_t at = j.find("\"midi\": ["); at != std::string::npos;
       at = j.find("\"midi\": [")) {
    const std::size_t end = j.find(',', j.find(']', at));
    j.erase(at, end - at + 1);
  }
}

TEST_CASE("formato 1 abre como 2: slots sem controladores MIDI") {
  Project p = makeTestProject();
  for (Track& t : p.tracks) {
    for (PluginSlot& s : t.inserts) {
      s.midi = {{-1, 1, 5}, {9, 64, 7}};
    }
  }
  SerializedProject s2 = serializeProject(p, "C:/proj");
  toFormat2(s2.json);
  REQUIRE(s2.json.find("\"format\": 2") != std::string::npos);
  Project loaded;
  std::string error;
  REQUIRE_MESSAGE(parseWithStates(s2, &loaded, &error), error);
  CHECK(loaded == p);

  // O mesmo arquivo como o formato 1 o gravava: sem "format":2 e sem "midi".
  SerializedProject s1 = s2;
  std::string& j = s1.json;
  j.replace(j.find("\"format\": 2"), 11, "\"format\": 1");
  eraseMidi(j);
  REQUIRE(j.find("\"midi\"") == std::string::npos);
  Project old;
  REQUIRE_MESSAGE(parseWithStates(s1, &old, &error), error);
  for (Track& t : p.tracks) {
    for (PluginSlot& slot : t.inserts) {
      slot.midi.clear();
    }
  }
  CHECK(old == p);

  // Formato 2 sem "midi" é arquivo inválido; controlador fora da faixa também.
  SerializedProject bad = s2;
  eraseMidi(bad.json);
  CHECK_FALSE(parseWithStates(bad, &old, &error));
  bad = s2;
  bad.json.replace(bad.json.find("\"controller\": 64"), 16, "\"controller\": 200");
  CHECK_FALSE(parseWithStates(bad, &old, &error));
}
// --- Etapa 5 ------------------------------------------------------------------

namespace {

// Compasso (0..) e posição dentro dele, em semínimas.
struct BarPosition {
  std::int64_t bar = 0;
  double beat = 0.0;
};

BarPosition barPosition(const TempoMap& m, Flicks t) {
  BarPosition b;
  const double start = m.barStartQuarters(t, &b.bar);
  b.beat = m.quartersAt(t) - start;
  return b;
}

}  // namespace

TEST_CASE("formato 2 abre como 3: clips de áudio, trilhas sem entrada, automação em leitura") {
  Project p = makeTestProject();
  SerializedProject s3 = serializeProject(p, "C:/proj");
  toFormat3(s3.json);
  REQUIRE(s3.json.find("\"format\": 3") != std::string::npos);
  SerializedProject s2 = s3;
  toFormat2(s2.json);
  REQUIRE(s2.json.find("\"armed\"") == std::string::npos);
  REQUIRE(s2.json.find("\"input\"") == std::string::npos);
  Project old;
  std::string error;
  REQUIRE_MESSAGE(parseWithStates(s2, &old, &error), error);
  CHECK(old == p);

  // Formato 2 não tem os modos de gravação; formato 3 sem "armed" é inválido.
  SerializedProject bad = s2;
  bad.json.replace(bad.json.find("\"mode\": \"read\""), 14, "\"mode\": \"touch\"");
  CHECK_FALSE(parseWithStates(bad, &old, &error));
  bad = s3;
  bad.json = std::regex_replace(bad.json, std::regex(R"("armed":\s*(true|false),\s*)"), "");
  CHECK_FALSE(parseWithStates(bad, &old, &error));
}

TEST_CASE("clips MIDI: notas, modos de automação e entrada salvam e abrem iguais") {
  Project p = makeTestProject();
  Transaction tx(p, "midi");
  const Id track = p.tracks[0].id;
  const Id clip = edits::addMidiClip(tx, track, 2 * kSec, 4 * kSec);
  REQUIRE(clip != kNoId);
  edits::addNote(tx, clip, {kNoId, 0, kSec / 2, 60, 100, 0});
  edits::addNote(tx, clip, {kNoId, kSec, kSec / 4, 64, 1, 15});
  edits::setTrackInput(tx, track, {InputKind::Audio, 2, true});
  edits::setArmed(tx, track, true);
  edits::setMonitor(tx, track, true);
  const Id lane = edits::ensureLane(tx, track, {AutomationTargetKind::Pan, kNoId, 0, {}});
  edits::setLaneMode(tx, track, lane, AutomationMode::Latch);
  // Bus não tem entrada nem arma; trilha de bus não recebe clip MIDI.
  const Id bus = tracksOfKind(p, TrackKind::Bus)[0];
  edits::setArmed(tx, bus, true);
  CHECK_FALSE(p.findTrack(bus)->armed);
  CHECK(edits::addMidiClip(tx, bus, 0, kSec) == kNoId);
  tx.finish();

  const SerializedProject s = serializeProject(p, "C:/proj");
  CHECK(s.json.find("\"kind\": \"midi\"") != std::string::npos);
  CHECK(s.json.find("\"latch\"") != std::string::npos);
  Project loaded;
  std::string error;
  REQUIRE_MESSAGE(parseWithStates(s, &loaded, &error), error);
  CHECK(loaded == p);
  CHECK(serializeProject(loaded, "C:/proj").json == s.json);

  // Nota fora da faixa, id de nota repetido e clip MIDI com mídia: o arquivo
  // é recusado. (O projeto estragado direto na memória, sem passar pelas edições.)
  const auto refused = [&](const char* what, auto&& spoil) {
    Project bad = p;
    Id t = kNoId;
    std::size_t index = 0;
    REQUIRE(bad.findClip(clip, &t, &index));
    spoil(bad.findTrack(t)->clips[index]);
    Project out;
    CHECK_FALSE_MESSAGE(parseWithStates(serializeProject(bad, "C:/proj"), &out, &error), what);
  };
  refused("velocidade 0", [](Clip& c) { c.notes[1].velocity = 0; });
  refused("tecla 128", [](Clip& c) { c.notes[0].key = 128; });
  refused("canal 16", [](Clip& c) { c.notes[0].channel = 16; });
  refused("duração 0", [](Clip& c) { c.notes[0].length = 0; });
  refused("id repetido", [](Clip& c) { c.notes[1].id = c.notes[0].id; });
  refused("com mídia", [&](Clip& c) { c.media = p.media[0].id; });
}

TEST_CASE(
    "expressão por nota e modulação polifônica (etapa 9): salvam e abrem; editar a nota leva a "
    "expressão junto; desfaz") {
  Project p = makeTestProject();
  UndoStack undo;
  const auto edit = [&](auto&& fn) {
    Transaction tx(p, "expressão");
    fn(tx);
    if (auto cmd = tx.finish()) {
      undo.push(std::move(cmd));
    }
  };
  const Id track = p.tracks[0].id;
  Id clip = kNoId;
  Id a = kNoId;
  Id slot = kNoId;
  edit([&](Transaction& tx) {
    clip = edits::addMidiClip(tx, track, 0, 4 * kSec);
    MidiNote n{kNoId, 0, 2 * kSec, 60, 100, 1, {}};
    // Fora da ordem, valor fora da faixa e um ponto depois do fim da nota.
    n.expression = {{kSec, NoteExpression::Pressure, 0.5},
                    {0, NoteExpression::Tuning, 100.0},
                    {3 * kSec, NoteExpression::Brightness, 0.5}};
    a = edits::addNote(tx, clip, n);
    PluginSlot s;
    s.format = "clap";
    s.name = "Sinte";
    slot = edits::insertPlugin(tx, track, 0, s);
    edits::setPolyMods(tx, track, slot,
                       {{NoteExpression::Pressure, 7, 0.75}, {NoteExpression::Tuning, 3, -2.0}});
  });
  const auto expr = [&]() -> const std::vector<NoteExpressionPoint>& {
    return p.clip(clip)->notes.at(0).expression;
  };
  REQUIRE(expr().size() == 2);
  CHECK(expr()[0] == NoteExpressionPoint{0, NoteExpression::Tuning, 48.0});
  CHECK(expr()[1] == NoteExpressionPoint{kSec, NoteExpression::Pressure, 0.5});
  const auto slotIn = [&](const Project& q) -> const PluginSlot* {
    for (const PluginSlot& x : q.findTrack(track)->inserts) {
      if (x.id == slot) {
        return &x;
      }
    }
    return nullptr;
  };
  const auto noteIn = [&](Project& q) -> MidiNote& {
    Id t = kNoId;
    std::size_t index = 0;
    REQUIRE(q.findClip(clip, &t, &index));
    return q.findTrack(t)->clips[index].notes.at(0);
  };
  const PluginSlot* s = slotIn(p);
  REQUIRE(s != nullptr);
  REQUIRE(s->polyMods.size() == 2);
  CHECK(s->polyMods[1].depth == -1.0);  // limitada a -1..1

  const SerializedProject saved = serializeProject(p, "C:/proj");
  CHECK(saved.json.find("\"pressure\"") != std::string::npos);
  CHECK(saved.json.find("\"polyMods\"") != std::string::npos);
  Project loaded;
  std::string error;
  REQUIRE_MESSAGE(parseWithStates(saved, &loaded, &error), error);
  CHECK(loaded == p);
  CHECK(serializeProject(loaded, "C:/proj").json == saved.json);

  // O formato 5 não tinha a expressão nem as rotas: a nota de 7 itens e as
  // rotas são recusadas / ignoradas; sem a expressão, abre.
  {
    SerializedProject five = saved;
    five.json.replace(five.json.find("\"format\": 6"), 11, "\"format\": 5");
    Project out;
    CHECK_FALSE(parseWithStates(five, &out, &error));
    Project plain = p;
    noteIn(plain).expression.clear();
    SerializedProject fiveOk = serializeProject(plain, "C:/proj");
    fiveOk.json.replace(fiveOk.json.find("\"format\": 6"), 11, "\"format\": 5");
    REQUIRE_MESSAGE(parseWithStates(fiveOk, &out, &error), error);
    CHECK(out.clip(clip)->notes[0].expression.empty());
    REQUIRE(slotIn(out) != nullptr);
    CHECK(slotIn(out)->polyMods.empty());
  }
  // Ponto inválido: o arquivo é recusado.
  const auto refused = [&](const char* what, auto&& spoil) {
    Project bad = p;
    spoil(noteIn(bad).expression[0]);
    Project out;
    CHECK_FALSE_MESSAGE(parseWithStates(serializeProject(bad, "C:/proj"), &out, &error), what);
  };
  refused("afinação 49", [](NoteExpressionPoint& x) { x.value = 49.0; });
  refused("tempo negativo", [](NoteExpressionPoint& x) { x.time = -1; });
  refused("depois da nota", [](NoteExpressionPoint& x) { x.time = 3 * kSec; });

  // Encurtar a nota tira os pontos que sobram; desfazer os traz de volta.
  const Project before = p;
  edit(
      [&](Transaction& tx) { edits::resizeNotes(tx, clip, std::vector<Id>{a}, -kSec - kSec / 2); });
  REQUIRE(expr().size() == 1);
  CHECK(expr()[0].kind == NoteExpression::Tuning);
  REQUIRE(undo.undo(p));
  CHECK(p == before);

  // Andamento pela metade: a nota e os pontos dobram no tempo.
  edit([&](Transaction& tx) { edits::setTempoPoint(tx, 0, 60.0, 4, 4); });
  CHECK(p.clip(clip)->notes[0].length == 4 * kSec);
  CHECK(expr()[1].time == 2 * kSec);
  REQUIRE(undo.undo(p));
  CHECK(p == before);

  // Desenhar: os pontos do tipo no trecho desenhado dão lugar aos novos; os
  // outros tipos ficam. Sem pontos, apaga o tipo.
  edit([&](Transaction& tx) {
    edits::drawNoteExpression(
        tx, clip, a, NoteExpression::Pressure,
        {{kSec / 2, NoteExpression::Tuning, 0.2}, {kSec + kSec / 2, NoteExpression::Tuning, 0.9}});
  });
  REQUIRE(expr().size() == 3);
  CHECK(expr()[0].kind == NoteExpression::Tuning);
  CHECK(expr()[1] == NoteExpressionPoint{kSec / 2, NoteExpression::Pressure, 0.2});
  CHECK(expr()[2] == NoteExpressionPoint{kSec + kSec / 2, NoteExpression::Pressure, 0.9});
  edit([&](Transaction& tx) {
    edits::drawNoteExpression(tx, clip, a, NoteExpression::Pressure, {});
  });
  REQUIRE(expr().size() == 1);
  REQUIRE(undo.undo(p));
  REQUIRE(undo.undo(p));
  CHECK(p == before);
}

TEST_CASE("editor de notas: desenhar, mover, apagar, velocidade e quantizar; desfaz exato") {
  Project p = makeEmptyProject();
  UndoStack undo;
  const auto edit = [&](auto&& fn) {
    Transaction tx(p, "notas");
    fn(tx);
    if (auto cmd = tx.finish()) {
      undo.push(std::move(cmd));
    }
  };
  Id track = kNoId;
  Id clip = kNoId;
  edit([&](Transaction& tx) {
    track = edits::addTrack(tx, TrackKind::Audio, "Instrumento", 0);
    clip = edits::addMidiClip(tx, track, kSec, 8 * kSec);
  });
  const Project empty = p;
  const auto notes = [&]() -> const std::vector<MidiNote>& { return p.clip(clip)->notes; };

  // Desenhar: 120 bpm, semínima = 0,5 s. Notas um pouco fora da grade.
  Id a = kNoId;
  Id b = kNoId;
  Id c = kNoId;
  edit([&](Transaction& tx) {
    a = edits::addNote(tx, clip, {kNoId, kSec / 2 + kSec / 50, kSec / 4, 60, 90, 0});
    b = edits::addNote(tx, clip, {kNoId, kSec - kSec / 40, kSec / 4, 62, 300, 0});
    c = edits::addNote(tx, clip, {kNoId, 2 * kSec, kSec / 4, 200, 50, 0});
  });
  REQUIRE(notes().size() == 3);
  CHECK(notes()[1].velocity == 127);  // limitada
  CHECK(notes()[2].key == 127);

  // Mover: o delta vale para todas e nenhuma sai da faixa.
  const std::vector<Id> ab{a, b};
  edit([&](Transaction& tx) { edits::moveNotes(tx, clip, ab, -10 * kSec, 100); });
  for (const MidiNote& n : notes()) {
    if (n.id == a || n.id == b) {
      CHECK(n.key <= 127);
    }
  }
  const auto find = [&](Id id) {
    return *std::find_if(notes().begin(), notes().end(),
                         [&](const MidiNote& n) { return n.id == id; });
  };
  CHECK(find(a).start == 0);  // a era a primeira: chegou à origem
  CHECK(find(b).start == kSec / 2 - kSec / 50 - kSec / 40);
  CHECK(find(b).key == 127);  // b (62) limita o delta a +65
  CHECK(find(a).key == 125);

  // Velocidade: igual para as escolhidas, ou somada.
  const std::vector<Id> just_c{c};
  edit([&](Transaction& tx) { edits::setNoteVelocity(tx, clip, just_c, 33); });
  CHECK(find(c).velocity == 33);
  edit([&](Transaction& tx) { edits::changeNoteVelocity(tx, clip, ab, -200); });
  CHECK(find(a).velocity == 1);

  // Quantizar em semicolcheia (1/4 de semínima = 0,125 s): a origem do clip
  // está em 1 s, que já está na grade.
  edit([&](Transaction& tx) { edits::quantizeNotes(tx, clip, {}, 0.25); });
  for (const MidiNote& n : notes()) {
    const double q = p.settings.tempo.quartersAt(p.clip(clip)->origin() + n.start);
    CHECK(std::fabs(q * 4.0 - std::round(q * 4.0)) < 1e-9);
  }

  // Duração mínima.
  edit([&](Transaction& tx) { edits::resizeNotes(tx, clip, just_c, -10 * kSec); });
  CHECK(find(c).length == edits::kMinNoteLength);

  // Cortar o clip: as notas da direita vão para a metade da direita.
  std::vector<Id> right;
  edit([&](Transaction& tx) {
    const std::vector<Id> sel{clip};
    right = edits::splitClips(tx, sel, 2 * kSec);
  });
  REQUIRE(right.size() == 1);
  const Clip* r = p.clip(right[0]);
  CHECK(r->origin() == p.clip(clip)->origin());
  for (const MidiNote& n : r->notes) {
    CHECK(r->origin() + n.start >= 2 * kSec);
  }
  CHECK(r->notes.size() + notes().size() == 3);

  // Apagar e desfazer tudo: volta ao clip vazio exato.
  edit([&](Transaction& tx) { edits::deleteNotes(tx, clip, ab); });
  while (undo.undoCount() > 1) {
    undo.undo(p);
  }
  CHECK(p == empty);
}

TEST_CASE(
    "critério 3: mudança de andamento no meio do projeto mantém as notas MIDI nos compassos "
    "certos") {
  Project p = makeEmptyProject();
  Transaction setup(p, "montagem");
  const Id track = edits::addTrack(setup, TrackKind::Audio, "Piano", 0);
  // 4/4 a 120 bpm: compasso = 2 s. Clip do compasso 1 ao 17, aparado no
  // começo (origem antes do início), com notas em cabeças de compasso,
  // contratempos e tercinas, atravessando o ponto onde o andamento vai mudar.
  Clip c;
  c.kind = ClipKind::Midi;
  c.start = 2 * kSec;
  c.sourceOffset = kSec / 2;
  c.length = 32 * kSec;
  for (int i = 0; i < 64; ++i) {
    MidiNote n;
    const Flicks bar = static_cast<Flicks>(i / 4) * 2 * kSec;
    const Flicks within = (i % 4 == 0)   ? 0
                          : (i % 4 == 1) ? kSec / 4              // colcheia
                          : (i % 4 == 2) ? kSec / 3              // tercina
                                         : 2 * kSec - kSec / 8;  // última fusa
    n.start = kSec / 2 + bar + within;
    n.length = kSec / 3;
    n.key = 36 + i;
    c.notes.push_back(n);
  }
  const Id clip = edits::addClip(setup, track, c);
  // Um clip de áudio de controle: fica no mesmo instante.
  Clip audio;
  audio.media = edits::addMedia(setup, testMedia("C:/a.wav", 60 * kSec));
  audio.start = 4 * kSec;
  audio.length = 10 * kSec;
  const Id audioClip = edits::addClip(setup, track, audio);
  setup.finish();

  const TempoMap before = p.settings.tempo;
  const Clip original = *p.clip(clip);
  std::vector<BarPosition> where;
  std::vector<double> lengths;
  for (const MidiNote& n : original.notes) {
    where.push_back(barPosition(before, original.origin() + n.start));
    lengths.push_back(before.quartersAt(original.origin() + n.end()) -
                      before.quartersAt(original.origin() + n.start));
  }
  const BarPosition clipStart = barPosition(before, original.start);
  const BarPosition clipEnd = barPosition(before, original.end());

  UndoStack undo;
  {
    // Andamento novo no compasso 9 (no meio do clip), depois o do começo também.
    Transaction tx(p, "andamento");
    const std::size_t i = edits::addTempoPoint(tx, before.barStart(9));
    edits::setTempoPoint(tx, i, 87.5, 4, 4);
    edits::setTempoPoint(tx, 0, 133.0, 4, 4);
    undo.push(tx.finish());
  }
  const TempoMap& after = p.settings.tempo;
  REQUIRE(after.points.size() == 2);
  std::int64_t pointBar = 0;
  after.barStartQuarters(after.points[1].time, &pointBar);
  CHECK(pointBar == 9);  // o ponto continua na cabeça do compasso 9

  const Clip& moved = *p.clip(clip);
  CHECK(moved.start != original.start);  // o clip andou no tempo...
  REQUIRE(moved.notes.size() == original.notes.size());
  for (std::size_t k = 0; k < moved.notes.size(); ++k) {
    const MidiNote& n = moved.notes[k];
    REQUIRE(n.id == original.notes[k].id);
    const BarPosition now = barPosition(after, moved.origin() + n.start);
    // ...mas cada nota fica no mesmo compasso, no mesmo tempo dele.
    CHECK_MESSAGE(now.bar == where[k].bar, "nota " << k);
    CHECK_MESSAGE(std::fabs(now.beat - where[k].beat) < 1e-6, "nota " << k);
    const double len =
        after.quartersAt(moved.origin() + n.end()) - after.quartersAt(moved.origin() + n.start);
    CHECK(std::fabs(len - lengths[k]) < 1e-6);
  }
  CHECK(barPosition(after, moved.start).bar == clipStart.bar);
  CHECK(std::fabs(barPosition(after, moved.start).beat - clipStart.beat) < 1e-6);
  CHECK(barPosition(after, moved.end()).bar == clipEnd.bar);
  CHECK(std::fabs(barPosition(after, moved.end()).beat - clipEnd.beat) < 1e-6);
  CHECK(p.clip(audioClip)->start == 4 * kSec);

  // Tirar o ponto do meio: as notas seguem nos compassos; desfazer volta exato.
  {
    Transaction tx(p, "tirar andamento");
    edits::removeTempoPoint(tx, 1);
    undo.push(tx.finish());
  }
  for (std::size_t k = 0; k < p.clip(clip)->notes.size(); ++k) {
    const Clip& now = *p.clip(clip);
    const BarPosition b = barPosition(p.settings.tempo, now.origin() + now.notes[k].start);
    CHECK(b.bar == where[k].bar);
    CHECK(std::fabs(b.beat - where[k].beat) < 1e-6);
  }
  undo.undo(p);
  undo.undo(p);
  CHECK(p.settings.tempo == before);
  CHECK(*p.clip(clip) == original);
}

TEST_CASE("gravação de automação: sobrescreve só o trecho, volta em rampa e afina os pontos") {
  const std::vector<AutomationPoint> old{{0, 0.2, CurveShape::Linear},
                                         {10 * kSec, 0.8, CurveShape::Linear}};
  std::vector<AutomationPoint> rec;
  for (int i = 0; i <= 40; ++i) {
    rec.push_back({2 * kSec + i * kSec / 20, 0.5, CurveShape::Linear});  // 2 s a 4 s, 0,5
  }
  const auto out = overwriteAutomation(old, 2 * kSec, 4 * kSec, rec, kSec / 2);
  CHECK(automationValue(out, kSec) == doctest::Approx(0.26));     // curva antiga
  CHECK(automationValue(out, 3 * kSec) == doctest::Approx(0.5));  // gravado
  CHECK(automationValue(out, 4 * kSec + kSec / 4) ==
        doctest::Approx((0.5 + automationValue(old, 4 * kSec + kSec / 2)) / 2));  // rampa
  CHECK(automationValue(out, 6 * kSec) == doctest::Approx(automationValue(old, 6 * kSec)));
  CHECK(std::is_sorted(
      out.begin(), out.end(),
      [](const AutomationPoint& a, const AutomationPoint& b) { return a.time < b.time; }));

  // Afinar: a reta constante de 41 pontos vira 2, o resto fica.
  const auto thin = thinAutomation(out, 1e-4);
  CHECK(thin.size() < out.size());
  CHECK(thin.size() <= 7);
  for (Flicks t = 0; t <= 12 * kSec; t += kSec / 10) {
    CHECK(automationValue(thin, t) == doctest::Approx(automationValue(out, t)).epsilon(1e-3));
  }

  // Faixa vazia: fica só o gravado (o último valor vale depois do fim).
  const auto fresh = overwriteAutomation({}, 2 * kSec, 4 * kSec, rec, kSec / 2);
  CHECK(fresh.size() == rec.size());
  CHECK(automationValue(fresh, 9 * kSec) == doctest::Approx(0.5));
}
// --- Etapa 6 ------------------------------------------------------------------

namespace {

Media testVideoMedia(const std::string& path, Flicks duration) {
  Media m = testMedia(path, duration);
  MediaStream v;
  v.kind = MediaStream::Kind::Video;
  v.index = 1;
  v.duration = duration;
  v.width = 1920;
  v.height = 1080;
  v.frameRate = naar::frame_rates::k59_94;
  m.streams.insert(m.streams.begin(), v);
  m.streams[1].index = 0;
  return m;
}

// Vídeo e áudio do mesmo arquivo, vinculados, como a importação põe.
struct VideoProject {
  Project p = makeEmptyProject();
  Id video = kNoId;
  Id audio = kNoId;
  Id vclip = kNoId;
  Id aclip = kNoId;
};

VideoProject makeVideoProject() {
  VideoProject v;
  Transaction tx(v.p, "montagem");
  const Id media = edits::addMedia(tx, testVideoMedia("C:\\proj\\v.mp4", 10 * kSec));
  v.audio = edits::addTrack(tx, TrackKind::Audio, "Áudio 1", 0);
  v.video = edits::addTrack(tx, TrackKind::Video, "Vídeo 1", 5);
  Clip c;
  c.kind = ClipKind::Video;
  c.media = media;
  c.start = kSec;
  c.length = 4 * kSec;
  c.sourceOffset = kSec / 2;
  v.vclip = edits::addClip(tx, v.video, c);
  c.kind = ClipKind::Audio;
  v.aclip = edits::addClip(tx, v.audio, c);
  const Id both[] = {v.vclip, v.aclip};
  edits::linkClips(tx, both);
  tx.finish();
  return v;
}

}  // namespace

TEST_CASE("vídeo: trilhas de vídeo ficam antes das outras e só aceitam clips de vídeo") {
  VideoProject v = makeVideoProject();
  Project& p = v.p;
  // Pedida no fim, a trilha de vídeo entrou antes do áudio.
  REQUIRE(p.trackIndex(v.video) < p.trackIndex(v.audio));
  Transaction tx(p, "x");
  const Id v2 = edits::addTrack(tx, TrackKind::Video, "Vídeo 2", 99);
  const Id a2 = edits::addTrack(tx, TrackKind::Audio, "Áudio 2", 0);
  CHECK(p.trackIndex(v2) == p.trackIndex(v.video) + 1);
  CHECK(p.trackIndex(a2) > p.trackIndex(v2));
  Clip wrong = *p.clip(v.aclip);
  CHECK(edits::addClip(tx, v.video, wrong) == kNoId);
  wrong = *p.clip(v.vclip);
  CHECK(edits::addClip(tx, v.audio, wrong) == kNoId);
  const Media* m = p.findMedia(p.clip(v.vclip)->media);
  REQUIRE(m != nullptr);
  CHECK(m->clipStream(*p.clip(v.vclip))->kind == MediaStream::Kind::Video);
  CHECK(m->clipStream(*p.clip(v.aclip))->kind == MediaStream::Kind::Audio);
}

TEST_CASE("vídeo: clips vinculados se movem juntos e cada um fica no seu tipo de trilha") {
  VideoProject v = makeVideoProject();
  Project& p = v.p;
  {
    Transaction tx(p, "x");
    edits::addTrack(tx, TrackKind::Audio, "Áudio 2", 9);
    tx.finish();
  }
  REQUIRE(p.clip(v.vclip)->linkGroup != kNoId);
  UndoStack undo;
  Id track = kNoId;
  std::size_t idx = 0;
  {
    // Uma trilha abaixo: sem outra trilha de vídeo o deslocamento é o mesmo
    // para os vinculados, então nenhum troca de trilha; o tempo anda.
    Transaction tx(p, "mover");
    const Id sel[] = {v.vclip};
    edits::moveClips(tx, sel, kSec, 1);
    undo.push(tx.finish());
  }
  REQUIRE(p.findClip(v.aclip, &track, &idx));
  CHECK(track == v.audio);
  CHECK(p.clip(v.aclip)->start == 2 * kSec);
  {
    Transaction tx(p, "trilha");
    edits::addTrack(tx, TrackKind::Video, "Vídeo 2", 9);
    undo.push(tx.finish());
  }
  {
    Transaction tx(p, "mover");
    const Id sel[] = {v.vclip};
    edits::moveClips(tx, sel, 0, 1);
    undo.push(tx.finish());
  }
  REQUIRE(p.findClip(v.vclip, &track, &idx));
  CHECK(p.findTrack(track)->name == "Vídeo 2");
  CHECK(p.clip(v.vclip)->start == 2 * kSec);
  REQUIRE(p.findClip(v.aclip, &track, &idx));
  CHECK(p.findTrack(track)->name == "Áudio 2");

  // Cortar corta os dois; colar cria a trilha de vídeo que faltar.
  {
    Transaction tx(p, "cortar");
    const Id sel[] = {v.vclip};
    const auto right = edits::splitClips(tx, edits::withLinked(p, sel), 3 * kSec);
    CHECK(right.size() == 2);
    undo.push(tx.finish());
  }
  const edits::Clipboard cb = edits::copyClips(p, std::vector<Id>{v.vclip, v.aclip});
  {
    Transaction tx(p, "colar");
    const auto pasted = edits::pasteClips(tx, cb, v.audio, 20 * kSec, false);
    CHECK(pasted.size() == 2);
    for (const Id id : pasted) {
      REQUIRE(p.findClip(id, &track, &idx));
      CHECK((p.findTrack(track)->kind == TrackKind::Video) ==
            (p.clip(id)->kind == ClipKind::Video));
    }
    undo.push(tx.finish());
  }
  while (undo.canUndo()) {
    undo.undo(p);
  }
  CHECK(p.clip(v.vclip)->start == kSec);
}

TEST_CASE("vídeo: formato 6 salva e abre igual; o 4 e o 3 abrem como 6; trilha errada é recusada") {
  const VideoProject v = makeVideoProject();
  const SerializedProject s = serializeProject(v.p, "C:/proj");
  REQUIRE(s.json.find("\"format\": 6") != std::string::npos);
  REQUIRE(s.json.find("\"video\"") != std::string::npos);
  Project loaded;
  std::string error;
  REQUIRE_MESSAGE(parseWithStates(s, &loaded, &error), error);
  CHECK(loaded == v.p);

  // Formato 4: clips de vídeo sem "video" abrem com as propriedades padrão.
  SerializedProject s4 = s;
  toFormat4(s4.json);
  REQUIRE(s4.json.find("\"video\": {") == std::string::npos);
  REQUIRE(s4.json.find("\"format\": 4") != std::string::npos);
  Project from4;
  REQUIRE_MESSAGE(parseWithStates(s4, &from4, &error), error);
  CHECK(from4 == v.p);

  // Projeto de áudio do formato 3: fluxos sem tamanho nem taxa.
  const Project audio = makeTestProject();
  SerializedProject s3 = serializeProject(audio, "C:/proj");
  toFormat3(s3.json);
  REQUIRE(s3.json.find("\"frameRate\": [0") == std::string::npos);
  Project old;
  REQUIRE_MESSAGE(parseWithStates(s3, &old, &error), error);
  CHECK(old == audio);
  // No formato 3 não existia clip de vídeo.
  SerializedProject bad3 = s;
  bad3.json.replace(bad3.json.find("\"format\": 6"), 11, "\"format\": 3");
  CHECK_FALSE(parseWithStates(bad3, &old, &error));

  // Clip de vídeo em trilha de áudio.
  SerializedProject bad = s;
  const std::size_t at = bad.json.find("\"kind\": \"video\"", bad.json.find("\"clips\""));
  REQUIRE(at != std::string::npos);
  std::size_t audioAt = bad.json.find("\"kind\": \"audio\"", bad.json.find("\"clips\""));
  // Troca os tipos dos dois clips: cada um fica na trilha do outro tipo.
  REQUIRE(audioAt != std::string::npos);
  bad.json.replace(std::max(at, audioAt), 15,
                   at > audioAt ? "\"kind\": \"audio\"" : "\"kind\": \"video\"");
  bad.json.replace(std::min(at, audioAt), 15,
                   at > audioAt ? "\"kind\": \"video\"" : "\"kind\": \"audio\"");
  CHECK_FALSE(parseWithStates(bad, &old, &error));
  CHECK(error.find("trilha") != std::string::npos);
}
// --- Etapa 8: composição, OFX, transições, geradores ---------------------------

namespace {

OfxSlot testOfx(const char* id) {
  OfxSlot s;
  s.pluginId = id;
  s.versionMajor = 1;
  s.name = std::string("Efeito ") + id;
  s.path = "C:/OFX/teste.ofx.bundle/Contents/Win64/teste.ofx";
  return s;
}

// Clip de vídeo com tudo o que a etapa 8 grava: composição, dois efeitos com
// parâmetros, transição OFX, faixas de opacidade e de parâmetro; e um gerador
// na mesma trilha.
struct RichVideo {
  VideoProject v = makeVideoProject();
  Id fx = kNoId;
  Id fx2 = kNoId;
  Id transition = kNoId;
  Id lane = kNoId;
  Id generator = kNoId;
};

RichVideo makeRichVideo() {
  RichVideo r;
  Project& p = r.v.p;
  Transaction tx(p, "vídeo");
  VideoProps layout;
  layout.opacity = 0.75;
  layout.x = -120.5;
  layout.y = 40.0;
  layout.scale = 0.5;
  layout.rotation = 30.0;
  layout.cropLeft = 0.1;
  layout.cropBottom = 0.25;
  layout.blend = BlendMode::Screen;
  const Id clips[] = {r.v.vclip};
  edits::setVideoLayout(tx, clips, layout);
  OfxSlot a = testOfx("net.naar.ofxtest.filter");
  a.params = {{"valor", {0.25}, ""}, {"texto", {}, "olá"}};
  r.fx = edits::addOfxEffect(tx, r.v.vclip, 0, a);
  r.fx2 = edits::addOfxEffect(tx, r.v.vclip, 9, testOfx("org.exemplo.cor"));
  edits::setOfxParam(tx, r.v.vclip, r.fx2, {"cor", {0.1, 0.2, 0.3, 1.0}, ""});
  VideoTransition tr;
  tr.kind = TransitionKind::Ofx;
  tr.plugin = testOfx("net.naar.ofxtest.transition");
  r.transition = edits::setTransition(tx, r.v.vclip, tr);
  AutomationTarget op;
  op.kind = AutomationTargetKind::Opacity;
  const Id opLane = edits::ensureClipLane(tx, r.v.vclip, op);
  edits::setClipLanePoints(tx, r.v.vclip, opLane,
                           {{0, 0.0, CurveShape::Linear}, {kSec, 1.0, CurveShape::Smooth}});
  AutomationTarget param;
  param.kind = AutomationTargetKind::OfxParam;
  param.slot = r.fx;
  param.name = "valor";
  r.lane = edits::ensureClipLane(tx, r.v.vclip, param);
  edits::setClipLanePoints(tx, r.v.vclip, r.lane, {{kSec / 2, 0.5, CurveShape::Linear}});
  r.generator = edits::addGeneratorClip(tx, r.v.video, 6 * kSec, 2 * kSec,
                                        testOfx("net.naar.ofxtest.generator"));
  tx.finish();
  return r;
}

const Clip* clipNamed(const Project& p, Id id) {
  const Clip* c = p.clip(id);
  REQUIRE(c != nullptr);
  return c;
}

}  // namespace

TEST_CASE(
    "vídeo (etapa 8): composição, efeitos, gerador, transição e automação salvam e abrem iguais") {
  const RichVideo r = makeRichVideo();
  const Clip* c = clipNamed(r.v.p, r.v.vclip);
  CHECK(c->video.opacity == 0.75);
  CHECK(c->video.blend == BlendMode::Screen);
  REQUIRE(c->video.effects.size() == 2);
  CHECK(c->video.effects[0].id == r.fx);
  CHECK(c->video.effects[1].params.size() == 1);
  CHECK(c->video.transition.plugin.id == r.transition);
  CHECK(c->video.automation.size() == 2);
  const Clip* g = clipNamed(r.v.p, r.generator);
  CHECK(g->kind == ClipKind::Generator);
  CHECK(g->media == kNoId);
  CHECK(g->video.generator.id != kNoId);

  const SerializedProject s = serializeProject(r.v.p, "C:/proj");
  Project loaded;
  std::string error;
  REQUIRE_MESSAGE(parseWithStates(s, &loaded, &error), error);
  CHECK(loaded == r.v.p);

  // O formato 4 não tinha gerador.
  SerializedProject old = s;
  old.json.replace(old.json.find("\"format\": 6"), 11, "\"format\": 4");
  CHECK_FALSE(parseWithStates(old, &loaded, &error));

  const auto refused = [&](const std::string& from, const std::string& to) {
    SerializedProject bad = s;
    const std::size_t at = bad.json.find(from);
    REQUIRE_MESSAGE(at != std::string::npos, from);
    bad.json.replace(at, from.size(), to);
    Project out;
    std::string err;
    CHECK_MESSAGE(!parseWithStates(bad, &out, &err), from << " -> " << to);
  };
  refused("\"opacity\": 0.75", "\"opacity\": 1.5");
  refused("\"scale\": 0.5", "\"scale\": 0");
  refused("\"blend\": \"screen\"", "\"blend\": \"burn\"");
  refused("\"kind\": \"ofx\"", "\"kind\": \"wipe\"");
  refused("\"kind\": \"ofxParam\"", "\"kind\": \"volume2\"");
  // Faixa de parâmetro que aponta para um efeito que não existe.
  refused(std::format("\"slot\": {}", r.fx), "\"slot\": 999999");
}

TEST_CASE(
    "vídeo (etapa 9): contexto geral e entradas ligadas a trilhas salvam e abrem; o 5 sem elas") {
  RichVideo r = makeRichVideo();
  Project& p = r.v.p;
  Id mask = kNoId;
  Id mix = kNoId;
  {
    Transaction tx(p, "entradas");
    mask = edits::addTrack(tx, TrackKind::Video, "Máscara", 0);
    OfxSlot m = testOfx("net.naar.ofxtest.mix");
    m.general = true;
    m.inputs = {{"Matte", kNoId}};
    mix = edits::addOfxEffect(tx, r.v.vclip, 9, m);
    edits::setOfxInputs(tx, r.v.vclip, mix, true, {{"Matte", mask}, {"Extra", kNoId}});
    tx.finish();
  }
  const Clip* c = clipNamed(p, r.v.vclip);
  REQUIRE(c->video.effects.size() == 3);
  const OfxSlot& fx = c->video.effects[2];
  CHECK(fx.id == mix);
  CHECK(fx.general);
  CHECK(fx.inputs == std::vector<OfxInput>{{"Matte", mask}, {"Extra", kNoId}});

  const SerializedProject s = serializeProject(p, "C:/proj");
  REQUIRE(s.json.find("\"general\": true") != std::string::npos);
  Project loaded;
  std::string error;
  REQUIRE_MESSAGE(parseWithStates(s, &loaded, &error), error);
  CHECK(loaded == p);

  // O formato 5 não tinha o contexto geral: os campos não são lidos.
  SerializedProject five = s;
  five.json.replace(five.json.find("\"format\": 6"), 11, "\"format\": 5");
  Project from5;
  REQUIRE_MESSAGE(parseWithStates(five, &from5, &error), error);
  const Clip* c5 = clipNamed(from5, r.v.vclip);
  REQUIRE(c5->video.effects.size() == 3);
  CHECK_FALSE(c5->video.effects[2].general);
  CHECK(c5->video.effects[2].inputs.empty());

  // Desligar o contexto geral apaga as entradas.
  {
    Transaction tx(p, "desliga");
    edits::setOfxInputs(tx, r.v.vclip, mix, false, {});
    tx.finish();
  }
  CHECK_FALSE(clipNamed(p, r.v.vclip)->video.effects[2].general);
  CHECK(clipNamed(p, r.v.vclip)->video.effects[2].inputs.empty());
}

TEST_CASE("vídeo (etapa 9): efeito, gerador e transição isolados salvam, abrem e desfazem") {
  RichVideo r = makeRichVideo();
  Project& p = r.v.p;
  UndoStack undo;
  const Clip* before = clipNamed(p, r.v.vclip);
  REQUIRE(!before->video.effects.empty());
  const Id fx = before->video.effects[0].id;
  CHECK_FALSE(before->video.effects[0].isolated);
  {
    Transaction tx(p, "isola");
    edits::setOfxIsolated(tx, r.v.vclip, fx, true);
    undo.push(tx.finish());
  }
  CHECK(clipNamed(p, r.v.vclip)->video.effects[0].isolated);

  const SerializedProject s = serializeProject(p, "C:/proj");
  REQUIRE(s.json.find("\"isolated\": true") != std::string::npos);
  Project loaded;
  std::string error;
  REQUIRE_MESSAGE(parseWithStates(s, &loaded, &error), error);
  CHECK(loaded == p);
  CHECK(clipNamed(loaded, r.v.vclip)->video.effects[0].isolated);

  // O formato 5 não tinha o isolamento: o efeito volta para o processo.
  SerializedProject five = s;
  five.json.replace(five.json.find("\"format\": 6"), 11, "\"format\": 5");
  Project from5;
  REQUIRE_MESSAGE(parseWithStates(five, &from5, &error), error);
  CHECK_FALSE(clipNamed(from5, r.v.vclip)->video.effects[0].isolated);

  REQUIRE(undo.undo(p));
  CHECK_FALSE(clipNamed(p, r.v.vclip)->video.effects[0].isolated);
  REQUIRE(undo.redo(p));
  CHECK(clipNamed(p, r.v.vclip)->video.effects[0].isolated);

  // O mesmo para o gerador e a transição OFX (os slots do clip).
  const Id genSlot = clipNamed(p, r.generator)->video.generator.id;
  {
    Transaction tx(p, "isola o gerador e a transição");
    edits::setOfxIsolated(tx, r.generator, genSlot, true);
    edits::setOfxIsolated(tx, r.v.vclip, r.transition, true);
    tx.finish();
  }
  CHECK(clipNamed(p, r.generator)->video.generator.isolated);
  CHECK(clipNamed(p, r.v.vclip)->video.transition.plugin.isolated);
  Project again;
  REQUIRE_MESSAGE(parseWithStates(serializeProject(p, "C:/proj"), &again, &error), error);
  CHECK(again == p);
}

TEST_CASE("vídeo (etapa 8): copiar, duplicar e cortar dão ids novos aos efeitos e às faixas") {
  RichVideo r = makeRichVideo();
  Project& p = r.v.p;
  UndoStack undo;
  std::vector<Id> created;
  {
    Transaction tx(p, "duplicar");
    const Id one[] = {r.v.vclip};
    created = edits::duplicateClips(tx, one);
    undo.push(tx.finish());
  }
  const Clip* orig = clipNamed(p, r.v.vclip);
  const Clip* copy = nullptr;
  for (const Id id : created) {
    if (p.clip(id)->kind == ClipKind::Video) {
      copy = p.clip(id);
    }
  }
  REQUIRE(copy != nullptr);
  REQUIRE(copy->video.effects.size() == 2);
  CHECK(copy->video.effects[0].id != orig->video.effects[0].id);
  CHECK(copy->video.effects[0].params == orig->video.effects[0].params);
  CHECK(copy->video.transition.plugin.id != orig->video.transition.plugin.id);
  for (const AutomationLane& l : copy->video.automation) {
    CHECK(std::none_of(orig->video.automation.begin(), orig->video.automation.end(),
                       [&](const AutomationLane& o) { return o.id == l.id; }));
    if (l.target.kind == AutomationTargetKind::OfxParam) {
      CHECK(l.target.slot == copy->video.effects[0].id);
    }
  }
  // O projeto continua válido (ids únicos) depois de salvar e abrir.
  {
    const SerializedProject s = serializeProject(p, "C:/proj");
    Project loaded;
    std::string error;
    REQUIRE_MESSAGE(parseWithStates(s, &loaded, &error), error);
  }
  {
    Transaction tx(p, "cortar");
    const Id one[] = {r.v.vclip};
    const std::vector<Id> right = edits::splitClips(tx, one, 3 * kSec);
    undo.push(tx.finish());
    REQUIRE_FALSE(right.empty());
    const Clip* half = nullptr;
    for (const Id id : right) {
      if (p.clip(id)->kind == ClipKind::Video) {
        half = p.clip(id);
      }
    }
    REQUIRE(half != nullptr);
    CHECK(half->video.transition.kind == TransitionKind::Cut);
    CHECK(half->video.effects[0].id != clipNamed(p, r.v.vclip)->video.effects[0].id);
    CHECK(half->video.automation.size() == 2);
  }
  {
    const SerializedProject s = serializeProject(p, "C:/proj");
    Project loaded;
    std::string error;
    REQUIRE_MESSAGE(parseWithStates(s, &loaded, &error), error);
  }
  while (undo.canUndo()) {
    undo.undo(p);
  }
  CHECK(p == makeRichVideo().v.p);
}

TEST_CASE("vídeo (etapa 8): limites da composição; apagar efeito apaga as faixas dele") {
  RichVideo r = makeRichVideo();
  Project& p = r.v.p;
  {
    Transaction tx(p, "limites");
    VideoProps wild;
    wild.opacity = 2.0;
    wild.scale = -1.0;
    wild.x = std::numeric_limits<double>::quiet_NaN();
    wild.cropLeft = 0.7;
    wild.cropRight = 0.7;
    const Id one[] = {r.v.vclip};
    edits::setVideoLayout(tx, one, wild);
    tx.finish();
  }
  const VideoProps& v = clipNamed(p, r.v.vclip)->video;
  CHECK(v.opacity == 1.0);
  CHECK(v.scale == edits::kMinScale);
  CHECK(v.x == 0.0);
  CHECK(v.cropLeft + v.cropRight <= edits::kMaxCrop + 1e-12);
  CHECK(v.effects.size() == 2);  // a composição não mexe nos efeitos
  {
    Transaction tx(p, "apagar efeito");
    edits::removeOfxEffect(tx, r.v.vclip, r.fx);
    tx.finish();
  }
  const VideoProps& after = clipNamed(p, r.v.vclip)->video;
  CHECK(after.effects.size() == 1);
  CHECK(std::none_of(
      after.automation.begin(), after.automation.end(),
      [&](const AutomationLane& l) { return l.target.kind == AutomationTargetKind::OfxParam; }));
  // Faixa de clip só toca ou desliga; numa trilha de áudio não existe.
  {
    Transaction tx(p, "modo");
    const Id lane = clipNamed(p, r.v.vclip)->video.automation.front().id;
    edits::setClipLaneMode(tx, r.v.vclip, lane, AutomationMode::Write);
    tx.finish();
  }
  CHECK(clipNamed(p, r.v.vclip)->video.automation.front().mode == AutomationMode::Read);
  {
    Transaction tx(p, "faixa no áudio");
    AutomationTarget op;
    op.kind = AutomationTargetKind::Opacity;
    CHECK(edits::ensureClipLane(tx, r.v.aclip, op) == kNoId);
    CHECK(edits::addOfxEffect(tx, r.v.aclip, 0, testOfx("x")) == kNoId);
    CHECK(edits::addGeneratorClip(tx, r.v.audio, 0, kSec, testOfx("x")) == kNoId);
  }
}
