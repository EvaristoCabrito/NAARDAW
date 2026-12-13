// Modelo: edições, desfazer e arquivo .naar (Etapa 2).

#include <doctest/doctest.h>

#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <map>
#include <random>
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
  const Id lane = edits::ensureLane(tx, tracks[1], {AutomationTargetKind::PluginParam, slot, 3});
  edits::setLanePoints(tx, tracks[1], lane,
                       {{0, 0.25, CurveShape::Linear}, {2 * kSec, 0.75, CurveShape::Fast}});
  const Id vol = edits::ensureLane(tx, tracks[0], {AutomationTargetKind::Volume, kNoId, 0});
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
    switch (range(0, 22)) {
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
            {range(0, 1) == 1 ? AutomationTargetKind::Pan : AutomationTargetKind::Volume, kNoId,
             0});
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
    mutate("\"format\": 2", "\"format\": 3");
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
  const SerializedProject s2 = serializeProject(p, "C:/proj");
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