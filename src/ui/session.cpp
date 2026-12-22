#include "ui/session.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <format>
#include <cwchar>
#include <set>

#include "audio/graph_builder.h"
#include "audio/media_reader.h"
#include "audio/worker_pool.h"
#include "core/log.h"
#include "model/edits.h"
#include "model/project_file.h"
#include "platform/win/d3d11_device.h"
#include "platform/win/files.h"
#include "platform/win/paths.h"
#include "plugins/module_arch.h"
#include "render/timeline.h"
#include "sandbox/sandboxed_instance.h"

namespace naar::ui {

namespace fs = std::filesystem;
using model::Id;

struct Session::LiveSlot {
  Id id = model::kNoId;
  std::unique_ptr<plugins::IPluginInstance> plugin;
  std::unique_ptr<SlotListener> listener;
  std::unique_ptr<PluginEditorWindow> editor;
  std::string error;
  bool crashed = false;
  bool sandboxed = false;  // a instância roda em naar-plughost.exe
  bool x86 = false;        // plugin de 32 bits: sempre isolado, no naar-plughost32.exe
  // Reiniciar (latência ou barramentos mudaram) ou recarregar (o plugin
  // pediu): primeiro sai do grafo, depois mexe na instância.
  enum class Pending : std::uint8_t { None, Restart, Reload };
  Pending pending = Pending::None;
  std::uint64_t waitGeneration = 0;
};

class Session::SlotListener final : public plugins::IPluginListener {
 public:
  SlotListener(Session& session, LiveSlot& live) : session_(session), live_(live) {}
  void latencyChanged() override { request(LiveSlot::Pending::Restart); }
  void parametersChanged() override {}
  void busesChanged() override { request(LiveSlot::Pending::Restart); }
  void restartRequested() override { request(LiveSlot::Pending::Reload); }
  void editorResizeRequested(plugins::EditorSize size) override {
    if (live_.editor != nullptr) {
      live_.editor->resizeToEditor(size);
    }
  }

 private:
  void request(LiveSlot::Pending p) {
    if (p > live_.pending) {
      live_.pending = p;
      live_.waitGeneration = 0;
    }
    session_.graphDirty_ = true;
  }
  Session& session_;
  LiveSlot& live_;
};

namespace {

std::string utf8(const fs::path& p) {
  return platform::toUtf8(p.wstring());
}

std::vector<model::Track*> allTracks(model::Project& p) {
  std::vector<model::Track*> out;
  out.reserve(p.tracks.size() + 1);
  for (model::Track& t : p.tracks) {
    out.push_back(&t);
  }
  out.push_back(&p.master);
  return out;
}

std::uint64_t nowFileTime() {
  FILETIME ft;
  GetSystemTimeAsFileTime(&ft);
  return (static_cast<std::uint64_t>(ft.dwHighDateTime) << 32) | ft.dwLowDateTime;
}

// Dois blocos de silêncio aqui, antes de o plugin entrar no grafo: plugins que
// montam tabelas no primeiro process() (o Surge XT passa de um período inteiro
// nele) fazem isso na thread da interface, não na de áudio (D-048). Chamar com
// o plugin preparado e fora do grafo, ou com o áudio parado.
void warmUp(plugins::IPluginInstance& p, double rate, std::uint32_t maxBlock) {
  std::vector<float> buf(std::size_t{4} * maxBlock, 0.0f);
  const float* in[2] = {buf.data(), buf.data() + maxBlock};
  float* out[2] = {buf.data() + std::size_t{2} * maxBlock, buf.data() + std::size_t{3} * maxBlock};
  plugins::TransportInfo transport;
  transport.sampleRate = rate;
  plugins::ProcessBlock b;
  b.inputs = in;
  b.numInputChannels = 2;
  b.outputs = out;
  b.numOutputChannels = 2;
  b.numFrames = static_cast<int>(maxBlock);
  b.transport = &transport;
  for (int i = 0; i < 2; ++i) {
    p.process(b);
  }
}

bool prepareAndWarm(plugins::IPluginInstance& p, double rate, std::uint32_t maxBlock) {
  if (!p.prepare(rate, static_cast<int>(maxBlock), plugins::ProcessMode::Realtime)) {
    return false;
  }
  warmUp(p, rate, maxBlock);
  return true;
}

}  // namespace

Session::Session(fs::path dataDir, HWND owner, std::function<void()> wake,
                 std::function<bool()> ensureAudio, std::function<void()> beforePlugins)
    : dataDir_(std::move(dataDir)),
      owner_(owner),
      wake_(std::move(wake)),
      ensureAudio_(std::move(ensureAudio)),
      beforePlugins_(std::move(beforePlugins)),
      project_(model::makeEmptyProject()),
      disk_(engine_.clock()),
      video_(wake_) {
  untitledAutosave_ = untitledAutosaveFile(dataDir_);
  video_.setEffectHost(&ofxHost_);
}

Session::~Session() {
  try {
    shutdown();
  } catch (...) {
    // Destrutor não lança. Só falta de memória ao pôr os clips gravados chega
    // aqui; os arquivos gravados já estão fechados no disco.
    OutputDebugStringA("NAAR: exceção ao encerrar a sessão\n");
  }
}

std::string Session::displayName() const {
  return file_.empty() ? std::string("Sem título") : utf8(file_.stem());
}

// --- Projeto ---------------------------------------------------------------------

void Session::resetProject(model::Project project, fs::path file) {
  stop();
  autosaveWriter_.wait();
  // O salvamento automático do projeto que sai não vale mais (a interface já
  // perguntou se era para salvar).
  removeAutosave(autosaveFile());
  removeSessionRecord(dataDir_);
  for (auto& [id, live] : slots_) {
    live->editor.reset();
    buried_.push_back({std::move(live), engine_.requestedGeneration() + 1});
  }
  slots_.clear();
  project_ = std::move(project);
  undo_.clear();
  undo_.markSaved();
  file_ = std::move(file);
  forcedDirty_ = false;
  autosaveNeeded_ = false;
  recoveredFrom_.reset();
  cursor_ = 0;
  located_ = false;
  keyboardTrack_ = model::kNoId;
  for (const model::Track& t : project_.tracks) {
    if (t.kind == model::TrackKind::Audio) {
      keyboardTrack_ = t.id;
      break;
    }
  }
  mediaOnline_.clear();
  checkMedia();
  if (proxyMaker_ != nullptr) {
    proxyMaker_.reset();  // cancela o que era do projeto que saiu
  }
  proxyReady_.clear();
  dropMissingProxies();
  graphDirty_ = true;
  syncPlugins();
  rebuildGraph();
  if (prepared_) {
    relocate();
  }
}

void Session::newProject() {
  resetProject(model::makeEmptyProject(), {});
}

bool Session::open(const fs::path& file, std::string* error) {
  model::Project p;
  if (!loadProject(file, &p, error)) {
    return false;
  }
  resetProject(std::move(p), file);
  log::info("Projeto aberto: {}", utf8(file));
  return true;
}

bool Session::recover(const SessionRecord& record, std::string* error) {
  model::Project p;
  if (!loadProject(record.autosave, &p, error)) {
    return false;
  }
  resetProject(std::move(p), record.project);
  // O que foi recuperado ainda não está salvo em lugar nenhum além do
  // .autosave antigo, que só sai depois do primeiro salvamento desta sessão.
  forcedDirty_ = true;
  recoveredFrom_ = record;
  autosaveNeeded_ = true;
  nextAutosave_ = std::chrono::steady_clock::now() + autosaveInterval_;
  log::info("Projeto recuperado do salvamento automático: {}", utf8(record.autosave));
  return true;
}

void Session::captureStates() {
  for (model::Track* t : allTracks(project_)) {
    for (model::PluginSlot& s : t->inserts) {
      const auto it = slots_.find(s.id);
      if (it == slots_.end() || it->second->plugin == nullptr || it->second->crashed) {
        continue;
      }
      std::vector<std::uint8_t> bytes = it->second->plugin->saveState();
      if (bytes.empty()) {
        continue;
      }
      model::Blob blob(std::move(bytes));
      if (!(blob == s.state)) {
        // Fora do desfazer: o estado do plugin não é uma edição do projeto.
        s.state = std::move(blob);
      }
    }
  }
}

bool Session::save(std::string* error) {
  if (file_.empty()) {
    *error = "o projeto ainda não tem nome";
    return false;
  }
  captureStates();
  if (!saveProject(project_, file_, error)) {
    return false;
  }
  undo_.markSaved();
  forcedDirty_ = false;
  autosaveNeeded_ = false;
  autosaveWriter_.wait();
  removeAutosave(autosaveFile());
  removeSessionRecord(dataDir_);
  if (recoveredFrom_) {
    forgetSession(*recoveredFrom_);
    recoveredFrom_.reset();
  }
  log::info("Projeto salvo: {}", utf8(file_));
  return true;
}

bool Session::saveAs(const fs::path& file, std::string* error) {
  const fs::path oldAutosave = autosaveFile();
  const fs::path oldFile = file_;
  file_ = file;
  if (!save(error)) {
    file_ = oldFile;
    return false;
  }
  autosaveWriter_.wait();
  removeAutosave(oldAutosave);
  return true;
}

bool Session::commit(std::unique_ptr<model::Command> command) {
  if (command == nullptr) {
    return false;
  }
  if (exporter_ != nullptr) {
    // Exportando, a edição fica bloqueada (seção 11). A transação já mexeu no
    // modelo: volta ao estado de antes.
    command->revert(project_);
    return false;
  }
  undo_.push(std::move(command));
  graphDirty_ = true;
  if (!autosaveNeeded_) {
    autosaveNeeded_ = true;
    nextAutosave_ = std::chrono::steady_clock::now() + autosaveInterval_;
  }
  checkMedia();
  if (wake_) {
    wake_();
  }
  return true;
}

bool Session::undo() {
  if (exporter_ != nullptr || !undo_.undo(project_)) {
    return false;
  }
  graphDirty_ = true;
  autosaveNeeded_ = true;
  checkMedia();
  return true;
}

bool Session::redo() {
  if (exporter_ != nullptr || !undo_.redo(project_)) {
    return false;
  }
  graphDirty_ = true;
  autosaveNeeded_ = true;
  checkMedia();
  return true;
}

// --- Mídia -----------------------------------------------------------------------

void Session::checkMedia() {
  std::map<Id, bool> next;
  for (const model::Media& m : project_.media) {
    const auto it = mediaOnline_.find(m.id);
    // Só olha o disco para mídia nova ou que estava offline.
    next[m.id] = it != mediaOnline_.end() && it->second
                     ? true
                     : platform::fileStamp(platform::fromUtf8Path(m.path)).exists;
  }
  if (next != mediaOnline_) {
    graphDirty_ = true;
  }
  mediaOnline_ = std::move(next);
}

bool Session::mediaOnline(Id media) const {
  const auto it = mediaOnline_.find(media);
  return it != mediaOnline_.end() && it->second;
}

std::vector<Id> Session::offlineMedia() const {
  std::vector<Id> out;
  for (const auto& [id, online] : mediaOnline_) {
    if (!online) {
      out.push_back(id);
    }
  }
  return out;
}

Id Session::importMedia(model::Transaction& tx, const fs::path& file, std::string* error) {
  model::Media m;
  if (!audio::probeMedia(utf8(file), &m, error)) {
    return model::kNoId;
  }
  if (m.audioStream(0) == nullptr && m.videoStream(0) == nullptr) {
    *error = "o arquivo não tem áudio nem vídeo";
    return model::kNoId;
  }
  const Id id = model::edits::addMedia(tx, std::move(m));
  mediaOnline_[id] = true;
  autoProxy(id);
  return id;
}

bool Session::relinkMedia(Id media, const fs::path& file, std::string* error) {
  model::Media m;
  if (!audio::probeMedia(utf8(file), &m, error)) {
    return false;
  }
  const bool ok = edit("Localizar mídia", [&](model::Transaction& tx) {
    for (model::Media& old : tx.media()) {
      if (old.id == media) {
        m.id = old.id;
        old = m;
      }
    }
  });
  mediaOnline_.erase(media);
  checkMedia();
  return ok;
}

// --- Áudio -----------------------------------------------------------------------

void Session::prepareAudio(double sampleRate, std::uint32_t maxBlock, int workers) {
  // O motor e os plugins são preparados para pelo menos kPrepareBlock: trocar
  // o bloco do dispositivo dentro disso (ou reabrir o mesmo dispositivo depois
  // de uma desconexão) não prepara os plugins de novo (D-056).
  const std::uint32_t capacity = std::max(maxBlock, kPrepareBlock);
  const int threads = workers < 0 ? audio::WorkerPool::defaultThreads() : workers;
  if (prepared_ && engine_.sampleRate() == sampleRate && engine_.maxBlock() == capacity &&
      engine_.workerThreads() == threads) {
    return;
  }
  maxBlock = capacity;
  engine_.prepare(sampleRate, maxBlock, threads);
  if (!disk_.running() || disk_.sampleRate() != static_cast<int>(sampleRate)) {
    disk_.start(static_cast<int>(sampleRate));
  }
  prepared_ = true;
  for (auto& [id, live] : slots_) {
    if (live->plugin == nullptr) {
      continue;
    }
    live->plugin->release();
    if (!prepareAndWarm(*live->plugin, sampleRate, maxBlock)) {
      live->error = std::format("recusou {} Hz com bloco de {}", sampleRate, maxBlock);
    }
  }
  graphDirty_ = true;
  syncPlugins();
  rebuildGraph();
  relocate();
}

// --- Transporte --------------------------------------------------------------------

Flicks Session::position() const {
  if (playing_ && prepared_) {
    return samplesToFlicks(engine_.position(), static_cast<std::int64_t>(engine_.sampleRate()));
  }
  return cursor_;
}

void Session::locate(Flicks time) {
  if (recording()) {
    // Pular no meio da gravação termina a gravação.
    stop();
  }
  // A automação em gravação fecha o trecho antes do salto e abre outro depois.
  const bool writing = playing_ && !writers_.empty();
  if (writing) {
    finishAutomation();
  }
  cursor_ = std::max<Flicks>(0, time);
  if (!prepared_) {
    located_ = false;
    return;
  }
  const auto rate = static_cast<std::int64_t>(engine_.sampleRate());
  audio::LoopRange range;
  range.enabled = loop_.enabled && loop_.end > loop_.start;
  range.start = flicksToSamples(loop_.start, rate);
  range.end = flicksToSamples(loop_.end, rate);
  ++epoch_;
  const std::int64_t at = flicksToSamples(cursor_, rate);
  disk_.locate(epoch_, at, range);
  engine_.locate(epoch_, at, range);
  located_ = true;
  if (writing) {
    startAutomation();
  }
}

void Session::relocate() {
  locate(position());
}

void Session::play() {
  if (playing_ || exporter_ != nullptr) {
    return;
  }
  if (scrubbing_) {
    engine_.stop();
    scrubbing_ = false;
    located_ = false;
  }
  if (ensureAudio_ && !ensureAudio_()) {
    return;
  }
  if (!prepared_) {
    return;
  }
  if (!located_) {
    locate(cursor_);
  }
  engine_.play();
  playing_ = true;
  startAutomation();
  if (wake_) {
    wake_();
  }
}

void Session::stop() {
  if (!playing_) {
    return;
  }
  cursor_ = position();
  if (recording() && !recordStopping_) {
    engine_.stopRecording();
    recordStopping_ = true;
  }
  engine_.stop();
  playing_ = false;
  finishAutomation();
  if (recordStopping_) {
    finishRecording(true);
  }
}

fs::path Session::recordingsFolder() const {
  return (file_.empty() ? dataDir_ : model::projectDataDir(file_)) / L"gravacoes";
}

namespace {

// Nome de arquivo seguro a partir do nome da trilha.
std::wstring safeName(const std::string& name) {
  std::wstring w = platform::fromUtf8(name);
  for (wchar_t& c : w) {
    if (c < 32 || std::wcschr(L"<>:\"/\\|?*", c) != nullptr) {
      c = L'_';
    }
  }
  if (w.empty()) {
    w = L"Trilha";
  }
  return w;
}

}  // namespace

bool Session::record(std::string* error) {
  if (recording()) {
    return true;
  }
  if (exporter_ != nullptr) {
    *error = "exportando";
    return false;
  }
  if (ensureAudio_ && !ensureAudio_()) {
    *error = "o áudio não ligou";
    return false;
  }
  if (!prepared_) {
    *error = "o áudio não está pronto";
    return false;
  }
  SYSTEMTIME st{};
  GetLocalTime(&st);
  const std::wstring stamp = std::format(L"{:04}-{:02}-{:02} {:02}-{:02}-{:02}", st.wYear,
                                         st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond);
  std::vector<audio::Recorder::Take> takes;
  for (const model::Track& t : project_.tracks) {
    if (t.kind != model::TrackKind::Audio || !t.armed || t.input.kind != model::InputKind::Audio) {
      continue;
    }
    audio::Recorder::Take take;
    take.track = t.id;
    take.inputChannel = t.input.channel;
    take.stereo = t.input.stereo;
    take.file = recordingsFolder() / (safeName(t.name) + L" " + stamp + L".wav");
    takes.push_back(std::move(take));
  }
  midiTracks_.clear();
  for (const model::Track& t : project_.tracks) {
    if (t.kind == model::TrackKind::Audio && t.armed && t.input.kind == model::InputKind::Midi) {
      midiTracks_.push_back(t.id);
    }
  }
  if (takes.empty() && midiTracks_.empty()) {
    *error = "arme uma trilha com entrada de áudio ou MIDI (botão R)";
    return false;
  }
  const Flicks from = position();
  stop();
  if (!recorder_.begin(std::move(takes), static_cast<int>(engine_.sampleRate()), 5.0,
                       !midiTracks_.empty(), error)) {
    return false;
  }
  midiEvents_.clear();
  recordFrom_ = from;
  // Sem loop enquanto grava: a posição só anda para a frente.
  cursor_ = from;
  const auto rate = static_cast<std::int64_t>(engine_.sampleRate());
  ++epoch_;
  const std::int64_t at = flicksToSamples(cursor_, rate);
  disk_.locate(epoch_, at, audio::LoopRange{});
  engine_.locate(epoch_, at, audio::LoopRange{});
  located_ = true;
  lastRecorded_.clear();
  engine_.startRecording(recorder_.session());
  play();
  return true;
}

bool Session::finishRecording(bool wait) {
  if (!recordStopping_) {
    return false;
  }
  // O motor solta a sessão no próximo callback (ou já soltou, sem áudio).
  audio::RecordSession* released = engine_.takeFinishedRecording();
  for (int i = 0; released == nullptr && wait && i < 500; ++i) {
    Sleep(1);
    released = engine_.takeFinishedRecording();
  }
  if (released == nullptr) {
    return false;  // tick() tenta de novo
  }
  recordStopping_ = false;
  recorder_.drainMidi(midiEvents_);
  std::string error;
  const std::vector<audio::Recorder::Result> results = recorder_.finish(&error);
  if (!error.empty()) {
    log::error("Gravação: {}", error);
  }
  if (results.empty() && midiEvents_.empty()) {
    lastRecorded_.clear();
    return true;
  }
  const auto rate = static_cast<std::int64_t>(engine_.sampleRate());
  std::vector<Id> clips;
  edit("Gravar", [&](model::Transaction& tx) {
    addRecordedMidi(tx, clips);
    for (const audio::Recorder::Result& r : results) {
      std::string why;
      const Id media = importMedia(tx, r.file, &why);
      if (media == model::kNoId) {
        log::error("Gravação {}: {}", utf8(r.file.filename()), why);
        continue;
      }
      model::Clip c;
      c.media = media;
      // O começo antes do zero da timeline (latência maior que a posição) fica cortado.
      const std::int64_t cut = std::max<std::int64_t>(0, -r.start);
      if (static_cast<std::int64_t>(r.frames) <= cut) {
        continue;
      }
      c.start = samplesToFlicks(r.start + cut, rate);
      c.sourceOffset = samplesToFlicks(cut, rate);
      c.length = samplesToFlicks(static_cast<std::int64_t>(r.frames) - cut, rate);
      clips.push_back(model::edits::addClip(tx, r.track, c));
    }
  });
  lastRecorded_ = std::move(clips);
  return true;
}

void Session::addRecordedMidi(model::Transaction& tx, std::vector<Id>& clips) {
  if (midiEvents_.empty() || midiTracks_.empty()) {
    return;
  }
  const auto rate = static_cast<std::int64_t>(engine_.sampleRate());
  const Flicks from = recordFrom_;
  const Flicks to = std::max(cursor_, from + 1);
  // Cada nota liga com o próximo soltar da mesma tecla e canal; as que
  // ficaram presas acabam no stop. A expressão (MPE, etapa 9) vai à nota que
  // soa no canal (os canais 2 a 16 são de uma nota só; o 1 é o global) ou,
  // na pressão da tecla, à nota daquela tecla.
  struct Open {
    Flicks start;
    int velocity;
    std::vector<model::NoteExpressionPoint> expression;  // tempo absoluto
  };
  std::map<int, std::vector<Open>> open;
  std::vector<model::MidiNote> notes;
  const auto addNote = [&](const Open& o, Flicks end, int key, int channel) {
    const Flicks start = std::clamp(o.start, from, to);
    end = std::clamp(end, start, to);
    model::MidiNote n;
    n.start = start - from;
    n.length = std::max<Flicks>(end - start, samplesToFlicks(1, rate));
    n.key = key;
    n.channel = channel;
    n.velocity = o.velocity;
    for (model::NoteExpressionPoint p : o.expression) {
      p.time = std::max<Flicks>(p.time - start, 0);
      n.expression.push_back(p);
    }
    model::edits::sortExpression(n);
    notes.push_back(std::move(n));
  };
  // O MPE manda a expressão inicial antes do tocar: fica guardada no canal.
  using Point = model::NoteExpressionPoint;
  std::array<std::vector<Point>, 16> pending;
  const auto newestOn = [&](int channel) -> Open* {
    Open* best = nullptr;
    for (auto it = open.lower_bound(channel * 128);
         it != open.end() && it->first < channel * 128 + 128; ++it) {
      if (!it->second.empty() && (best == nullptr || it->second.back().start >= best->start)) {
        best = &it->second.back();
      }
    }
    return best;
  };
  for (const audio::RecordedMidi& m : midiEvents_) {
    using K = audio::RecordedMidi::Kind;
    const int slot = m.channel * 128 + m.key;
    const Flicks t = samplesToFlicks(m.pos, rate);
    if (m.kind != K::Note) {
      Point p;
      p.time = t;
      p.value = m.velocity;
      switch (m.kind) {
        case K::Bend:
          // ±48 semitons, a faixa padrão dos canais de nota do MPE.
          p.kind = NoteExpression::Tuning;
          p.value = (static_cast<double>(m.velocity) * 16383.0 - 8192.0) / 8192.0 * 48.0;
          break;
        case K::ChannelPressure:
        case K::KeyPressure:
          p.kind = NoteExpression::Pressure;
          break;
        case K::Brightness:
        case K::Note:
          p.kind = NoteExpression::Brightness;
          break;
      }
      const NoteExpressionRange range = noteExpressionRange(p.kind);
      p.value = std::clamp(p.value, range.low, range.high);
      Open* target = nullptr;
      if (m.kind == K::KeyPressure) {
        auto it = open.find(slot);
        target = it != open.end() && !it->second.empty() ? &it->second.back() : nullptr;
      } else if (m.channel != 0) {
        target = newestOn(m.channel);
        if (target == nullptr) {
          std::erase_if(pending[m.channel], [&](const Point& q) { return q.kind == p.kind; });
          pending[m.channel].push_back(p);
        }
      }
      if (target != nullptr) {
        target->expression.push_back(p);
      }
    } else if (m.on) {
      const int velocity = std::clamp(static_cast<int>(std::lround(m.velocity * 127.0f)), 1, 127);
      Open o{t, velocity, {}};
      for (Point p : pending[m.channel]) {
        p.time = t;
        o.expression.push_back(p);
      }
      pending[m.channel].clear();
      open[slot].push_back(std::move(o));
    } else if (auto it = open.find(slot); it != open.end() && !it->second.empty()) {
      const Open o = std::move(it->second.front());
      it->second.erase(it->second.begin());
      addNote(o, t, m.key, m.channel);
    }
  }
  for (const auto& [slot, list] : open) {
    for (const Open& o : list) {
      addNote(o, to, slot % 128, slot / 128);
    }
  }
  midiEvents_.clear();
  if (notes.empty()) {
    return;
  }
  for (const Id track : midiTracks_) {
    const Id clip = model::edits::addMidiClip(tx, track, from, to - from);
    if (clip == model::kNoId) {
      continue;
    }
    for (const model::MidiNote& n : notes) {
      model::edits::addNote(tx, clip, n);
    }
    clips.push_back(clip);
  }
}

// --- Gravação de automação -----------------------------------------------------

namespace {

// Sem toque por este tempo, o controle foi solto. Os parâmetros de plugin só
// avisam quando mudam (lastEdit), então esperam mais.
constexpr auto kTouchTimeout = std::chrono::milliseconds(150);
constexpr auto kPluginTouchTimeout = std::chrono::milliseconds(400);

}  // namespace

void Session::startAutomation() {
  writers_.clear();
  const Flicks at = cursor_;
  for (const model::Track* t : allTracks(project_)) {
    for (const model::AutomationLane& lane : t->automation) {
      if (lane.mode != model::AutomationMode::Write && lane.mode != model::AutomationMode::Touch &&
          lane.mode != model::AutomationMode::Latch) {
        continue;
      }
      AutoWriter w;
      w.track = t->id;
      w.target = lane.target;
      w.mode = lane.mode;
      if (lane.target.kind == model::AutomationTargetKind::PluginParam) {
        plugins::IPluginInstance* p = instance(lane.target.slot);
        w.lastEdit = p != nullptr ? p->lastEdit() : 0;
      }
      writers_.push_back(std::move(w));
    }
  }
  // Write grava do play ao stop, com o valor do controle.
  for (AutoWriter& w : writers_) {
    if (w.mode == model::AutomationMode::Write) {
      w.writing = true;
      w.from = at;
      w.lastStep = at;
      w.value = staticValue(w);
      w.hasValue = true;
      w.points.push_back({at, w.value, model::CurveShape::Linear});
      engine_.holdLane(w.track, w.target, true);
    }
  }
}

double Session::staticValue(const AutoWriter& w) {
  const model::Track* t = project_.findTrack(w.track);
  switch (w.target.kind) {
    case model::AutomationTargetKind::Volume:
      return t != nullptr ? model::volumeToNormalized(t->volumeDb) : 0.0;
    case model::AutomationTargetKind::Pan:
      return t != nullptr ? model::panToNormalized(t->pan) : 0.5;
    case model::AutomationTargetKind::PluginParam: {
      plugins::IPluginInstance* p = instance(w.target.slot);
      return p != nullptr ? p->paramValue(w.target.param) : 0.0;
    }
    case model::AutomationTargetKind::Opacity:
    case model::AutomationTargetKind::OfxParam:
      break;  // faixas de clip: não são gravadas tocando
  }
  return 0.0;
}

void Session::touchWriter(AutoWriter& w, double value, Flicks at) {
  w.touchedAt = std::chrono::steady_clock::now();
  w.value = std::clamp(value, 0.0, 1.0);
  w.hasValue = true;
  if (!w.touched) {
    w.touched = true;
    if (!w.writing) {
      // Touch e Latch começam a escrever no primeiro toque.
      w.writing = true;
      w.from = at;
      w.lastStep = at;
      w.points.clear();
      engine_.holdLane(w.track, w.target, true);
    }
  }
}

void Session::releaseWriter(AutoWriter& w, Flicks at) {
  if (!w.touched) {
    return;
  }
  w.touched = false;
  if (w.mode != model::AutomationMode::Touch || !w.writing) {
    return;  // Write e Latch seguem no último valor até o stop
  }
  // Touch: o trecho acaba aqui e a curva antiga volta (rampa de kAutomationGlide).
  w.points.push_back({std::max(at, w.from), w.value, model::CurveShape::Linear});
  w.segments.push_back({w.from, std::max(at, w.from), std::move(w.points)});
  w.points.clear();
  w.writing = false;
  engine_.holdLane(w.track, w.target, false);
}

void Session::automationTouch(Id track, const model::AutomationTarget& target, double value) {
  if (!playing_) {
    return;
  }
  for (AutoWriter& w : writers_) {
    if (w.track == track && w.target == target) {
      touchWriter(w, value, position());
    }
  }
}

void Session::automationRelease(Id track, const model::AutomationTarget& target) {
  for (AutoWriter& w : writers_) {
    if (w.track == track && w.target == target) {
      releaseWriter(w, position());
    }
  }
}

bool Session::automationWriting(Id track, const model::AutomationTarget& target) const {
  return std::any_of(writers_.begin(), writers_.end(), [&](const AutoWriter& w) {
    return w.writing && w.track == track && w.target == target;
  });
}

void Session::stepAutomation() {
  const Flicks now = position();
  const auto clock = std::chrono::steady_clock::now();
  for (AutoWriter& w : writers_) {
    const bool plugin = w.target.kind == model::AutomationTargetKind::PluginParam;
    if (plugin) {
      // O editor do plugin mexeu no parâmetro: conta como toque.
      plugins::IPluginInstance* p = instance(w.target.slot);
      if (p != nullptr) {
        const std::uint64_t edit = p->lastEdit();
        if (edit != w.lastEdit) {
          w.lastEdit = edit;
          if ((edit & 0xFFFFFFFFull) == w.target.param) {
            touchWriter(w, p->paramValue(w.target.param), now);
          }
        } else if (w.touched) {
          w.value = p->paramValue(w.target.param);
        }
      }
    }
    if (w.touched && clock - w.touchedAt > (plugin ? kPluginTouchTimeout : kTouchTimeout)) {
      releaseWriter(w, now);
    }
    if (!w.writing) {
      continue;
    }
    if (loop_.enabled && !w.points.empty() && now < w.points.back().time) {
      // O loop voltou: fecha o trecho no fim e abre outro do começo.
      const Flicks end = w.points.back().time;
      w.segments.push_back({w.from, end, std::move(w.points)});
      w.points.clear();
      w.from = now;
      w.lastStep = now;
    }
    // Um ponto quando o valor muda; parado, só o começo e o fim do trecho. O
    // valor anterior vale até o tick anterior (a rampa dura um tick).
    if (w.points.empty() || std::abs(w.points.back().value - w.value) > 1e-6) {
      if (!w.points.empty() && w.points.back().time < w.lastStep && w.lastStep < now) {
        w.points.push_back({w.lastStep, w.points.back().value, model::CurveShape::Linear});
      }
      w.points.push_back({std::max(now, w.from), w.value, model::CurveShape::Linear});
    }
    w.lastStep = now;
  }
}

void Session::finishAutomation() {
  if (writers_.empty()) {
    return;
  }
  const Flicks end = cursor_;
  for (AutoWriter& w : writers_) {
    if (w.writing) {
      const Flicks to = std::max(end, w.from);
      w.points.push_back({to, w.value, model::CurveShape::Linear});
      w.segments.push_back({w.from, to, std::move(w.points)});
      w.points.clear();
      w.writing = false;
      engine_.holdLane(w.track, w.target, false);
    }
  }
  std::vector<AutoWriter> done = std::move(writers_);
  writers_.clear();
  const bool any = std::any_of(done.begin(), done.end(),
                               [](const AutoWriter& w) { return !w.segments.empty(); });
  if (!any) {
    return;
  }
  edit("Gravar automação", [&](model::Transaction& tx) {
    for (AutoWriter& w : done) {
      for (AutoWriter::Segment& s : w.segments) {
        // Pontos fora de ordem (o mesmo instante repetido) saem; o último vale.
        std::vector<model::AutomationPoint> pts;
        for (const model::AutomationPoint& p : s.points) {
          if (!pts.empty() && p.time <= pts.back().time) {
            pts.back().value = p.value;
            continue;
          }
          pts.push_back(p);
        }
        model::edits::recordAutomation(tx, w.track, w.target, s.from, s.to, pts, kAutomationGlide);
      }
    }
  });
}

void Session::startCalibration() {
  if (calibrationState_ == Calibration::Running || !prepared_) {
    return;
  }
  if (ensureAudio_ && !ensureAudio_()) {
    calibrationState_ = Calibration::Failed;
    return;
  }
  // Um segundo de entrada depois do impulso.
  calibrationRun_ =
      std::make_unique<audio::CalibrationRun>(static_cast<std::size_t>(engine_.sampleRate()));
  calibrationState_ = Calibration::Running;
  engine_.calibrate(calibrationRun_.get());
}

void Session::checkCalibration() {
  if (calibrationState_ != Calibration::Running || calibrationRun_ == nullptr ||
      !calibrationRun_->done.load(std::memory_order_acquire)) {
    return;
  }
  std::int64_t value = 0;
  float peak = 0.0f;
  if (calibrationRun_->filled == calibrationRun_->buffer.size() &&
      audio::calibrationResult(*calibrationRun_, &value, &peak)) {
    calibrationValue_ = value;
    calibrationState_ = Calibration::Done;
    engine_.setInputCalibration(value);
    log::info("Calibração da entrada: {} amostras (pico {:.3f})", value, peak);
  } else {
    calibrationState_ = Calibration::Failed;
    log::warn("Calibração da entrada: o impulso não voltou pela entrada (pico {:.4f})", peak);
  }
  calibrationRun_.reset();
}

void Session::togglePlay() {
  if (playing_) {
    stop();
  } else {
    play();
  }
}

void Session::setLoop(Loop loop) {
  loop_ = loop;
  if (prepared_) {
    relocate();
  }
}

void Session::setKeyboardTrack(Id track) {
  if (track != keyboardTrack_) {
    keyboardTrack_ = track;
    graphDirty_ = true;
  }
}

// --- Plugins -----------------------------------------------------------------------

void Session::createInstance(LiveSlot& live, const model::PluginSlot& slot) {
  if (beforePlugins_) {
    beforePlugins_();
  }
  plugins::PluginDescription d;
  if (!plugins::parseFormatKey(slot.format, d.format)) {
    live.error = "formato desconhecido: " + slot.format;
    log::error("Plugin \"{}\" não carregou: {}", slot.name, live.error);
    return;
  }
  d.id = slot.pluginId;
  d.name = slot.name;
  d.vendor = slot.vendor;
  d.path = slot.path;
  std::string error;
  live.x86 = plugins::isModule32(d.format, platform::fromUtf8Path(d.path));
  live.sandboxed = slot.sandboxed || live.x86 || mustIsolate(slot.path);
  live.plugin = makeInstance(d, live.sandboxed, live.x86, &error);
  if (live.plugin == nullptr) {
    live.error = error.empty() ? "não carregou" : error;
    log::error("Plugin \"{}\" não carregou: {}", slot.name, live.error);
    return;
  }
  live.plugin->setListener(live.listener.get());
  if (prepared_ && !prepareAndWarm(*live.plugin, engine_.sampleRate(), engine_.maxBlock())) {
    live.error = "recusou o formato do áudio";
  }
  if (!slot.state.empty()) {
    if (!live.plugin->loadState(slot.state.bytes())) {
      live.error = "recusou o estado salvo";
      log::warn("Plugin \"{}\" recusou o estado salvo", slot.name);
    } else if (live.plugin->isPrepared()) {
      warmUp(*live.plugin, engine_.sampleRate(), engine_.maxBlock());  // o som do estado
    }
  }
}

std::unique_ptr<plugins::IPluginInstance> Session::makeInstance(const plugins::PluginDescription& d,
                                                                bool sandboxed, bool x86,
                                                                std::string* error) {
  if (sandboxed) {
    const fs::path plughost = plughost_.empty() ? sandbox::defaultPlughostExe() : plughost_;
    return sandbox::createSandboxedInstance(d, x86 ? sandbox::plughost32Beside(plughost) : plughost,
                                            error);
  }
  return plugins::createPluginInstance(d, error);
}

bool Session::mustIsolate(const std::string& modulePath) const {
  return forcedIsolation_ && forcedIsolation_(modulePath);
}

void Session::setIsolation(fs::path plughost, std::function<bool(const std::string&)> forced) {
  plughost_ = std::move(plughost);
  forcedIsolation_ = std::move(forced);
}

bool Session::usable(const LiveSlot& live) const {
  return live.plugin != nullptr && live.pending == LiveSlot::Pending::None && !live.crashed &&
         live.plugin->isPrepared();
}

void Session::syncPlugins() {
  std::set<Id> inModel;
  for (model::Track* t : allTracks(project_)) {
    for (const model::PluginSlot& s : t->inserts) {
      inModel.insert(s.id);
      if (const auto it = slots_.find(s.id); it != slots_.end()) {
        // "Isolado" mudou (pelo usuário ou desfazendo): abre de novo do outro jeito.
        LiveSlot& live = *it->second;
        const bool isolate = s.sandboxed || live.x86 || (live.sandboxed && mustIsolate(s.path));
        if (live.plugin != nullptr && isolate != live.sandboxed &&
            live.pending == LiveSlot::Pending::None) {
          live.pending = LiveSlot::Pending::Reload;
          live.waitGeneration = 0;
          graphDirty_ = true;
        }
        continue;
      }
      auto live = std::make_unique<LiveSlot>();
      live->id = s.id;
      live->listener = std::make_unique<SlotListener>(*this, *live);
      createInstance(*live, s);
      slots_[s.id] = std::move(live);
    }
  }
  for (auto it = slots_.begin(); it != slots_.end();) {
    if (inModel.contains(it->first)) {
      ++it;
      continue;
    }
    it->second->editor.reset();
    // Sai do grafo no próximo; a instância só morre quando o motor adotar
    // esse grafo.
    buried_.push_back({std::move(it->second), engine_.requestedGeneration() + 1});
    it = slots_.erase(it);
    graphDirty_ = true;
  }
}

plugins::IPluginInstance* Session::instance(Id slot) {
  const auto it = slots_.find(slot);
  return it == slots_.end() ? nullptr : it->second->plugin.get();
}

std::string Session::slotError(Id slot) const {
  const auto it = slots_.find(slot);
  if (it == slots_.end()) {
    return {};
  }
  if (it->second->crashed) {
    const std::uint32_t code = it->second->plugin->crashCode();
    if (code == plugins::kCrashHung) {
      return "plugin caiu: parou de responder";
    }
    if (code == plugins::kCrashProcessLost) {
      return "plugin caiu: o processo isolado fechou";
    }
    return std::format("plugin caiu (exceção 0x{:08X})", code);
  }
  return it->second->error;
}

bool Session::slotCrashed(Id slot) const {
  const auto it = slots_.find(slot);
  return it != slots_.end() && it->second->crashed;
}

bool Session::slotSandboxed(Id slot) const {
  const auto it = slots_.find(slot);
  return it != slots_.end() && it->second->sandboxed;
}

bool Session::slot32Bit(Id slot) const {
  const auto it = slots_.find(slot);
  return it != slots_.end() && it->second->x86;
}

void Session::setSandboxed(Id track, Id slot, bool sandboxed) {
  const auto it = slots_.find(slot);
  if (it == slots_.end()) {
    return;
  }
  // syncPlugins() vê a mudança e recarrega o plugin com o estado de agora.
  edit(sandboxed ? "Isolar plugin" : "Tirar plugin do isolamento", [&](model::Transaction& tx) {
    model::edits::setPluginSandboxed(tx, track, slot, sandboxed);
  });
}

void Session::reloadPlugin(Id slot) {
  const auto it = slots_.find(slot);
  if (it == slots_.end() || !it->second->crashed) {
    return;
  }
  LiveSlot& live = *it->second;
  live.pending = LiveSlot::Pending::Reload;
  live.waitGeneration = 0;
  graphDirty_ = true;
}

Id Session::insertPlugin(Id track, std::size_t index, const plugins::PluginDescription& d,
                         std::string* error) {
  if (beforePlugins_) {
    beforePlugins_();
  }
  auto live = std::make_unique<LiveSlot>();
  live->listener = std::make_unique<SlotListener>(*this, *live);
  live->x86 = plugins::isModule32(d.format, platform::fromUtf8Path(d.path));
  live->sandboxed = live->x86 || mustIsolate(d.path);
  live->plugin = makeInstance(d, live->sandboxed, live->x86, error);
  if (live->plugin == nullptr) {
    return model::kNoId;
  }
  live->plugin->setListener(live->listener.get());
  if (prepared_ && !prepareAndWarm(*live->plugin, engine_.sampleRate(), engine_.maxBlock())) {
    *error = std::format("o plugin recusou {} Hz com bloco de {}", engine_.sampleRate(),
                         engine_.maxBlock());
    return model::kNoId;
  }
  model::PluginSlot slot;
  slot.format = plugins::formatKey(d.format);
  slot.pluginId = d.id;
  slot.name = d.name;
  slot.vendor = d.vendor;
  slot.path = d.path;
  slot.sandboxed = live->sandboxed;
  Id id = model::kNoId;
  edit("Inserir plugin", [&](model::Transaction& tx) {
    id = model::edits::insertPlugin(tx, track, index, std::move(slot));
  });
  if (id == model::kNoId) {
    *error = "trilha inexistente";
    return model::kNoId;
  }
  live->id = id;
  slots_[id] = std::move(live);
  return id;
}

void Session::removePlugin(Id track, Id slot) {
  captureStates();  // desfazer traz o plugin de volta com o estado de agora
  edit("Remover plugin",
       [&](model::Transaction& tx) { model::edits::removePlugin(tx, track, slot); });
}

void Session::openEditor(Id slot) {
  const auto it = slots_.find(slot);
  if (it == slots_.end()) {
    return;
  }
  LiveSlot& live = *it->second;
  if (live.plugin == nullptr || !live.plugin->hasEditor() || live.crashed) {
    return;
  }
  if (live.plugin->editorInOwnWindow()) {
    // Isolado: a janela é do naar-plughost.exe, com a principal como dona.
    if (!live.plugin->openEditor(owner_, 1.0f) && !live.plugin->crashed()) {
      live.error = "o editor não abriu";
    }
    return;
  }
  if (live.editor != nullptr && live.editor->isOpen()) {
    SetForegroundWindow(live.editor->hwnd());
    return;
  }
  live.editor = std::make_unique<PluginEditorWindow>();
  const std::string title = live.plugin->description().name + " — NAAR";
  if (!live.editor->open(owner_, live.plugin.get(), title, [this] {
        if (wake_) {
          wake_();
        }
      })) {
    live.editor.reset();
    live.error = "o editor não abriu";
  }
}

void Session::closeEditor(Id slot) {
  const auto it = slots_.find(slot);
  if (it != slots_.end()) {
    it->second->editor.reset();
    if (it->second->plugin != nullptr && it->second->plugin->editorInOwnWindow()) {
      it->second->plugin->closeEditor();
    }
  }
}

bool Session::editorOpen(Id slot) const {
  const auto it = slots_.find(slot);
  if (it == slots_.end()) {
    return false;
  }
  const LiveSlot& live = *it->second;
  if (live.plugin != nullptr && live.plugin->editorInOwnWindow()) {
    return live.plugin->editorOpen();
  }
  return live.editor != nullptr && live.editor->isOpen();
}

// --- Vídeo -------------------------------------------------------------------------

void Session::setGraphics(platform::GraphicsDevice* device, bool hardwareDecode) {
  video_.setDevice(device, hardwareDecode);
  graphics_ = device;
  hardwareDecode_ = hardwareDecode;
  if (thumbs_ != nullptr) {
    thumbs_->setDevice(device != nullptr ? device->device() : nullptr);
  }
}

video::ThumbnailCache::Image Session::thumbnail(const model::Clip& clip, Flicks sourceTime) {
  const model::Media* m = project_.findMedia(clip.media);
  const model::MediaStream* st = m != nullptr ? m->clipStream(clip) : nullptr;
  if (st == nullptr || graphics_ == nullptr || !mediaOnline(clip.media)) {
    return {};
  }
  if (thumbs_ == nullptr) {
    thumbs_ = std::make_unique<video::ThumbnailCache>(dataDir_ / L"thumbs", wake_);
    thumbs_->setDevice(graphics_->device());
  }
  return thumbs_->get({m->path, st->index, m->quickHash, st->frameRate}, sourceTime);
}

void Session::rebuildVideo() {
  videoClips_ = 0;
  for (const model::Track& t : project_.tracks) {
    if (t.kind == model::TrackKind::Video) {
      videoClips_ += t.clips.size();
    }
  }
  video_.setTimeline(
      render::videoTimeline(project_, [this](Id m) { return mediaOnline(m); }, useProxies_));
}

// --- Proxies ---------------------------------------------------------------------

fs::path Session::proxyFolder() const {
  return file_.empty() ? dataDir_ / L"proxies" : model::projectDataDir(file_) / L"proxies";
}

void Session::setUseProxies(bool use) {
  if (use != useProxies_) {
    useProxies_ = use;
    graphDirty_ = true;
    if (wake_) {
      wake_();
    }
  }
}

bool Session::requestProxy(Id media) {
  const model::Media* m = project_.findMedia(media);
  const model::MediaStream* st = m != nullptr ? m->videoStream(0) : nullptr;
  if (st == nullptr || !m->proxyPath.empty() || !mediaOnline(media)) {
    return false;
  }
  if (proxyMaker_ == nullptr) {
    proxyMaker_ = std::make_unique<video::ProxyMaker>(wake_);
  }
  video::ProxyJob job;
  job.key = media;
  job.source = platform::fromUtf8Path(m->path);
  job.stream = st->index;
  // Nome pelo conteúdo: a mesma mídia em outro projeto não colide.
  job.output = proxyFolder() / std::format(L"{}_{:016x}_{}.mov", job.source.stem().wstring(),
                                           m->quickHash, st->index);
  std::error_code ec;
  if (fs::exists(job.output, ec)) {
    proxyReady_[media] = utf8(job.output);  // já feito antes
    collectProxies();
    return true;
  }
  proxyMaker_->request(std::move(job));
  return true;
}

void Session::autoProxy(Id media) {
  const model::Media* m = project_.findMedia(media);
  const model::MediaStream* st = m != nullptr ? m->videoStream(0) : nullptr;
  if (!autoProxies_ || st == nullptr) {
    return;
  }
  video::ProxyProbe probe;
  std::string error;
  if (video::probeProxy(platform::fromUtf8Path(m->path), st->index, &probe, &error) &&
      video::wantsProxy(probe)) {
    log::info("Proxy automático de {} ({}x{} {})", m->path, probe.width, probe.height, probe.codec);
    // A mídia ainda está na transação: o pedido sai no próximo tick.
    autoProxyPending_.push_back(media);
  }
}

std::optional<video::ProxyMaker::Status> Session::proxyStatus(Id media) const {
  if (proxyMaker_ != nullptr) {
    for (const video::ProxyMaker::Status& s : proxyMaker_->status()) {
      if (s.key == media) {
        return s;
      }
    }
  }
  if (proxyReady_.contains(media)) {
    video::ProxyMaker::Status s;
    s.key = media;
    s.state = video::ProxyMaker::State::Done;
    s.progress = 1.0;
    return s;
  }
  return std::nullopt;
}

// Proxies prontos para dentro do modelo. Não entra no desfazer: o proxy é
// derivado do original e vale para qualquer estado do projeto.
void Session::collectProxies() {
  if (!autoProxyPending_.empty()) {
    const std::vector<Id> pending = std::move(autoProxyPending_);
    autoProxyPending_.clear();
    for (const Id media : pending) {
      requestProxy(media);
    }
  }
  if (proxyMaker_ != nullptr) {
    for (const video::ProxyMaker::Status& s : proxyMaker_->status()) {
      if (s.state == video::ProxyMaker::State::Done) {
        proxyReady_.emplace(s.key, utf8(s.output));
      }
    }
  }
  bool changed = false;
  for (model::Media& m : project_.media) {
    const auto it = proxyReady_.find(m.id);
    if (it != proxyReady_.end() && m.proxyPath != it->second) {
      m.proxyPath = it->second;
      changed = true;
    }
  }
  if (changed) {
    forcedDirty_ = true;
    graphDirty_ = true;
  }
}

void Session::dropMissingProxies() {
  for (model::Media& m : project_.media) {
    std::error_code ec;
    if (!m.proxyPath.empty() && !fs::exists(platform::fromUtf8Path(m.proxyPath), ec)) {
      log::warn("Proxy sumiu, o preview usa o original: {}", m.proxyPath);
      m.proxyPath.clear();
    }
  }
}

void Session::scrub(Flicks time) {
  if (!audioScrub_ || playing_ || scrubbing_ || recording()) {
    return;
  }
  if (ensureAudio_ && !ensureAudio_()) {
    return;
  }
  if (!prepared_) {
    return;
  }
  locate(time);
  engine_.play();
  scrubbing_ = true;
  scrubEnd_ = std::chrono::steady_clock::now() + std::chrono::milliseconds(kScrubMs);
  if (wake_) {
    wake_();
  }
}

Flicks Session::audibleTime(std::int64_t steadyNs) const {
  if (!playing_ || !prepared_) {
    return cursor_;
  }
  const audio::Engine::AudioClock c = engine_.audioClock();
  const auto rate = static_cast<std::int64_t>(engine_.sampleRate());
  if (rate <= 0) {
    return position();
  }
  std::int64_t sample = c.sample;
  if (c.rolling) {
    // Desde o início do callback, até dois callbacks (se o dispositivo parar,
    // a imagem não corre sozinha).
    const std::int64_t limit = 2 * std::max<std::int64_t>(c.frames, 1);
    const std::int64_t ns = std::clamp<std::int64_t>(steadyNs - c.time, 0, 1'000'000'000);
    const std::int64_t elapsed = std::min(ns * rate / 1'000'000'000, limit);
    sample += elapsed - engine_.outputLatency();
  }
  return samplesToFlicks(std::max<std::int64_t>(sample, 0), rate);
}

// --- Grafo -------------------------------------------------------------------------

void Session::rebuildGraph() {
  audio::GraphBuildInput in;
  in.project = &project_;
  in.sampleRate = engine_.sampleRate();
  in.maxBlock = engine_.maxBlock();
  in.plugin = [this](Id slot) -> plugins::IPluginInstance* {
    const auto it = slots_.find(slot);
    return it != slots_.end() && usable(*it->second) ? it->second->plugin.get() : nullptr;
  };
  in.mediaOnline = [this](Id media) { return mediaOnline(media); };
  in.streamer = disk_.running() ? &disk_ : nullptr;
  in.keyboardTrack = keyboardTrack_;
  in.laneHeld = [this](Id track, const model::AutomationTarget& target) {
    return automationWriting(track, target);
  };
  engine_.setGraph(audio::buildGraph(in));
  rebuildVideo();
  builtRevision_ = undo_.revision();
  graphDirty_ = false;
  ++graphRebuilds_;
  for (auto& [id, live] : slots_) {
    if (live->pending != LiveSlot::Pending::None && live->waitGeneration == 0) {
      live->waitGeneration = engine_.requestedGeneration();
    }
  }
}

void Session::collectGarbage() {
  while (engine_.takeRetired() != nullptr) {
  }
  const std::uint64_t applied = engine_.appliedGeneration();
  std::erase_if(buried_, [&](Buried& b) {
    if (b.generation > applied) {
      return false;
    }
    if (b.slot->plugin != nullptr) {
      b.slot->plugin->setListener(nullptr);
      b.slot->plugin->release();
    }
    return true;
  });
}

void Session::processPending() {
  const std::uint64_t applied = engine_.appliedGeneration();
  for (auto& [id, live] : slots_) {
    if (live->pending == LiveSlot::Pending::None || live->waitGeneration == 0 ||
        live->waitGeneration > applied || live->plugin == nullptr) {
      continue;
    }
    if (live->pending == LiveSlot::Pending::Restart) {
      live->plugin->release();
      if (prepared_ && !prepareAndWarm(*live->plugin, engine_.sampleRate(), engine_.maxBlock())) {
        live->error = "recusou o formato do áudio";
      }
      log::info("Plugin \"{}\" preparado de novo (latência {} amostras)",
                live->plugin->description().name, live->plugin->latencySamples());
    } else {
      // Recarregar com o estado atual; caído, com o último salvo no projeto.
      const std::vector<std::uint8_t> state =
          live->crashed ? std::vector<std::uint8_t>{} : live->plugin->saveState();
      live->crashed = false;
      live->error.clear();
      live->editor.reset();
      live->plugin->setListener(nullptr);
      live->plugin->release();
      live->plugin.reset();
      model::PluginSlot slot;
      for (model::Track* t : allTracks(project_)) {
        for (model::PluginSlot& s : t->inserts) {
          if (s.id == id) {
            if (!state.empty()) {
              s.state = model::Blob(state);
            }
            slot = s;
          }
        }
      }
      createInstance(*live, slot);
    }
    live->pending = LiveSlot::Pending::None;
    live->waitGeneration = 0;
    graphDirty_ = true;
  }
}

// --- Salvamento automático -----------------------------------------------------------

fs::path Session::autosaveFile() const {
  return file_.empty() ? untitledAutosave_ : autosaveFileFor(file_);
}

void Session::writeAutosave() {
  captureStates();
  const fs::path target = autosaveFile();
  autosaveWriter_.write(model::serializeProject(project_, target.parent_path()), target);
  SessionRecord r;
  r.autosave = target;
  r.project = file_;
  r.savedAt = nowFileTime();
  writeSessionRecord(dataDir_, r);
  autosaveNeeded_ = false;
  autosavedRevision_ = undo_.revision();
  if (recoveredFrom_) {
    autosaveWriter_.wait();
    if (recoveredFrom_->autosave != target) {
      removeAutosave(recoveredFrom_->autosave);
    }
    std::error_code ec;
    fs::remove(recoveredFrom_->recordFile, ec);
    recoveredFrom_.reset();
  }
  log::info("Salvamento automático: {}", utf8(target));
}

void Session::maybeAutosave() {
  if (!autosaveNeeded_ || !dirty()) {
    return;
  }
  if (std::chrono::steady_clock::now() >= nextAutosave_) {
    writeAutosave();
    nextAutosave_ = std::chrono::steady_clock::now() + autosaveInterval_;
  }
}

void Session::autosaveNow() {
  writeAutosave();
  autosaveWriter_.wait();
}

// --- Laço --------------------------------------------------------------------------

bool Session::tick() {
  bool changed = false;
  if (exporter_ != nullptr) {
    // Exportando: os plugins estão na thread da exportação e o grafo ao vivo
    // fica sem eles até o fim.
    collectGarbage();
    for (auto& [id, live] : slots_) {
      if (live->plugin != nullptr) {
        live->plugin->idle();
      }
    }
    if (!exporter_->finished()) {
      return true;
    }
    finishExport();
    changed = true;
  }
  if (scrubbing_ && std::chrono::steady_clock::now() >= scrubEnd_) {
    // Fim do trecho: o motor para e o cursor volta para onde está o mouse.
    engine_.stop();
    scrubbing_ = false;
    if (!playing_) {
      locate(cursor_);
    }
  }
  if (recordStopping_ && finishRecording(false)) {
    changed = true;
  }
  if (recording() && !recordStopping_) {
    recorder_.drainMidi(midiEvents_);
  }
  if (playing_ && !writers_.empty()) {
    stepAutomation();
    changed = true;
  }
  if (calibrationState_ == Calibration::Running) {
    checkCalibration();
    changed = changed || calibrationState_ != Calibration::Running;
  }
  collectGarbage();
  processPending();
  collectProxies();
  for (auto& [id, live] : slots_) {
    if (live->plugin == nullptr) {
      continue;
    }
    changed |= live->plugin->idle();
    if (live->plugin->crashed() && !live->crashed) {
      live->crashed = true;
      live->editor.reset();
      graphDirty_ = true;
      changed = true;
      log::error("Plugin \"{}\" caiu (0x{:08X}); a trilha segue sem ele",
                 live->plugin->description().name, live->plugin->crashCode());
    }
  }
  if (graphDirty_ || undo_.revision() != builtRevision_) {
    syncPlugins();
    rebuildGraph();
    changed = true;
  }
  maybeAutosave();
  return changed || playing_;
}

unsigned Session::timerIntervalMs() const {
  if (exporter_ != nullptr) {
    return 50;  // progresso da exportação
  }
  bool editors = false;
  bool pending = !buried_.empty();
  for (const auto& [id, live] : slots_) {
    editors = editors || (live->editor != nullptr && live->editor->isOpen()) ||
              (live->plugin != nullptr && live->plugin->editorInOwnWindow() &&
               live->plugin->editorOpen());
    pending = pending || live->pending != LiveSlot::Pending::None;
  }
  if (scrubbing_) {
    return 10;  // o trecho termina no tempo
  }
  if (!autoProxyPending_.empty() || proxiesBusy()) {
    return 250;  // progresso e fim dos proxies
  }
  if (playing_ || editors || pending) {
    return 33;
  }
  if (!slots_.empty()) {
    return 250;  // latência, pedidos de reinício e quedas dos plugins
  }
  if (autosaveNeeded_ && dirty()) {
    return 1000;
  }
  return 0;
}

void Session::shutdown() {
  if (exporter_ != nullptr) {
    exporter_->cancel();
    finishExport();
  }
  stop();
  video_.setDevice(nullptr);
  thumbs_.reset();
  proxyMaker_.reset();
  graphics_ = nullptr;
  finishRecording(true);
  if (calibrationRun_ != nullptr) {
    // Sem áudio o motor já soltou; com áudio, a próxima chamada solta.
    engine_.calibrate(nullptr);
    for (int i = 0; i < 500 && !calibrationRun_->done.load(); ++i) {
      Sleep(1);
    }
  }
  for (auto& [id, live] : slots_) {
    live->editor.reset();
  }
  autosaveWriter_.wait();
  removeAutosave(autosaveFile());
  removeSessionRecord(dataDir_);
  disk_.stop();
  // O dispositivo já parou: nenhum grafo está em uso.
  for (auto& [id, live] : slots_) {
    if (live->plugin != nullptr) {
      live->plugin->setListener(nullptr);
      live->plugin->release();
    }
  }
  for (Buried& b : buried_) {
    if (b.slot->plugin != nullptr) {
      b.slot->plugin->setListener(nullptr);
      b.slot->plugin->release();
    }
  }
  engine_.setGraph(std::make_unique<audio::CompiledGraph>());
  collectGarbage();
  slots_.clear();
  buried_.clear();
  peaks_.reset();
}

// --- Medidores ---------------------------------------------------------------------

void Session::updateMeters() {
  const auto now = std::chrono::steady_clock::now();
  const float dt = metersAt_.time_since_epoch().count() == 0
                       ? 0.0f
                       : std::min(0.5f, std::chrono::duration<float>(now - metersAt_).count());
  metersAt_ = now;
  const float fall = std::pow(10.0f, -20.0f * dt / 20.0f);
  for (auto& [id, m] : meters_) {
    m.left *= fall;
    m.right *= fall;
  }
  audio::CompiledGraph* g = prepared_ ? engine_.currentGraph() : nullptr;
  if (g == nullptr) {
    return;
  }
  for (const auto& node : g->nodes) {
    const float l = node->peakL.exchange(0.0f, std::memory_order_relaxed);
    const float r = node->peakR.exchange(0.0f, std::memory_order_relaxed);
    Meter& m = meters_[node->trackId];
    m.left = std::max(m.left, l);
    m.right = std::max(m.right, r);
    m.clipped = m.clipped || l > 1.0f || r > 1.0f;
  }
}

Session::Meter Session::meter(Id track) const {
  const auto it = meters_.find(track);
  return it != meters_.end() ? it->second : Meter{};
}

void Session::resetClip(Id track) {
  meters_[track].clipped = false;
}

std::shared_ptr<const Peaks> Session::peaks(Id media, int stream) {
  const model::Media* m = project_.findMedia(media);
  if (m == nullptr || !mediaOnline(media)) {
    return nullptr;
  }
  if (peaks_ == nullptr) {
    peaks_ = std::make_unique<PeakCache>(dataDir_ / L"peaks", wake_);
  }
  return peaks_->get(m->path, stream, m->quickHash);
}

// --- Exportação -------------------------------------------------------------------

bool Session::startExport(const render::ExportSettings& settings, std::string* error) {
  if (exporter_ != nullptr) {
    *error = "já há uma exportação em curso";
    return false;
  }
  if (recording()) {
    *error = "pare a gravação antes de exportar";
    return false;
  }
  stop();
  exportResult_.reset();
  render::ExportJob job;
  job.project = project_;
  job.settings = settings;
  // Cópias por ponteiro: o std::map do MSVC aloca até para mover.
  job.mediaOnline = [online = std::make_shared<const std::map<Id, bool>>(mediaOnline_)](Id media) {
    const auto it = online->find(media);
    return it != online->end() && it->second;
  };
  if (graphics_ != nullptr) {
    job.device = graphics_->device();
    job.lock = graphics_->multithread();
  }
  job.effects = &ofxHost_;
  job.hardwareDecode = hardwareDecode_;
  job.workers = exportWorkers_;
  const int rate = render::exportSampleRate(job);

  // O motor ao vivo fica sem plugins até o fim: cada instância só roda numa
  // thread de cada vez.
  if (prepared_) {
    audio::GraphBuildInput in;
    in.project = &project_;
    in.sampleRate = engine_.sampleRate();
    in.maxBlock = engine_.maxBlock();
    in.plugin = [](Id) -> plugins::IPluginInstance* { return nullptr; };
    in.mediaOnline = [this](Id media) { return mediaOnline(media); };
    in.streamer = disk_.running() ? &disk_ : nullptr;
    engine_.setGraph(audio::buildGraph(in));
    for (int i = 0; i < 2000 && engine_.appliedGeneration() != engine_.requestedGeneration(); ++i) {
      Sleep(1);
    }
  }
  // Os plugins em modo offline (kOffline no VST3, render não tempo real no
  // CLAP), na taxa da exportação (seção 6, "Exportação").
  std::map<Id, plugins::IPluginInstance*> ready;
  for (auto& [id, live] : slots_) {
    if (live->plugin == nullptr || live->crashed || live->pending != LiveSlot::Pending::None) {
      continue;
    }
    live->plugin->release();
    if (live->plugin->prepare(rate, static_cast<int>(kPrepareBlock),
                              plugins::ProcessMode::Offline)) {
      ready[id] = live->plugin.get();
    } else {
      log::warn("Plugin \"{}\" recusou o render offline; a exportação segue sem ele",
                live->plugin->description().name);
    }
  }
  job.plugin = [ready = std::make_shared<const std::map<Id, plugins::IPluginInstance*>>(
                    std::move(ready))](Id slot) -> plugins::IPluginInstance* {
    const auto it = ready->find(slot);
    return it != ready->end() ? it->second : nullptr;
  };
  exporter_ = std::make_unique<render::Exporter>();
  if (!exporter_->start(std::move(job), error)) {
    exporter_->take();
    finishExport();
    exportResult_.reset();
    return false;
  }
  return true;
}

render::Exporter::Progress Session::exportProgress() const {
  return exporter_ != nullptr ? exporter_->progress() : render::Exporter::Progress{};
}

void Session::cancelExport() {
  if (exporter_ != nullptr) {
    exporter_->cancel();
  }
}

void Session::finishExport() {
  if (exporter_ == nullptr) {
    return;
  }
  exportResult_ = exporter_->take();
  exporter_.reset();
  // De volta ao tempo real, no formato do motor ao vivo.
  for (auto& [id, live] : slots_) {
    if (live->plugin == nullptr || live->crashed) {
      continue;
    }
    live->plugin->release();
    if (prepared_ && !prepareAndWarm(*live->plugin, engine_.sampleRate(), engine_.maxBlock())) {
      live->error = "recusou o formato do áudio";
    }
  }
  graphDirty_ = true;
  if (wake_) {
    wake_();
  }
}

std::optional<render::Exporter::Result> Session::takeExportResult() {
  std::optional<render::Exporter::Result> r = std::move(exportResult_);
  exportResult_.reset();
  return r;
}
}  // namespace naar::ui
