#include "ui/studio.h"

#include <imgui.h>
#include <imgui_internal.h>
#include <ole2.h>
#include <shellapi.h>
#include <shlobj.h>
#include <yyjson.h>

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cwctype>
#include <format>

#include "core/log.h"
#include "model/edits.h"
#include "model/project_file.h"
#include "platform/win/file_dialog.h"
#include "platform/win/files.h"
#include "platform/win/paths.h"
#include "naar_version.h"
#include "plugins/vst3/vst3_instance.h"
#include "sandbox/sandboxed_instance.h"
#include "ui/computer_keyboard.h"
#include "ui/edit_actions.h"

namespace naar::ui {

namespace fs = std::filesystem;
namespace edits = model::edits;
using model::Id;
using model::kNoId;
using plugins::PluginDescription;

namespace {

constexpr std::uint32_t kSampleRates[] = {0, 44100, 48000, 88200, 96000, 192000};
constexpr std::uint32_t kBlockSizes[] = {32, 64, 128, 256, 512, 1024, 2048};
constexpr auto kMeasureStep = std::chrono::milliseconds(120);

// Tecla física -> letra da posição no layout US (computer_keyboard.h).
struct KeyMap {
  ImGuiKey key;
  char letter;
};
constexpr KeyMap kNoteKeys[] = {
    {ImGuiKey_A, 'A'},         {ImGuiKey_W, 'W'}, {ImGuiKey_S, 'S'}, {ImGuiKey_E, 'E'},
    {ImGuiKey_D, 'D'},         {ImGuiKey_F, 'F'}, {ImGuiKey_T, 'T'}, {ImGuiKey_G, 'G'},
    {ImGuiKey_Y, 'Y'},         {ImGuiKey_H, 'H'}, {ImGuiKey_U, 'U'}, {ImGuiKey_J, 'J'},
    {ImGuiKey_K, 'K'},         {ImGuiKey_O, 'O'}, {ImGuiKey_L, 'L'}, {ImGuiKey_P, 'P'},
    {ImGuiKey_Semicolon, ';'},
};

const std::vector<platform::FileFilter>& projectFilters() {
  static const std::vector<platform::FileFilter> f = {{L"Projetos NAAR", L"*.naar"}};
  return f;
}

const std::vector<platform::FileFilter>& audioFilters() {
  static const std::vector<platform::FileFilter> f = {
      {L"Áudio", L"*.wav;*.w64;*.aif;*.aiff;*.flac;*.mp3;*.m4a;*.aac;*.ogg;*.oga;*.opus"},
      {L"Vídeo com áudio", L"*.mp4;*.mov;*.mkv;*.webm;*.mka"},
      {L"Todos os arquivos", L"*.*"}};
  return f;
}

bool writeJson(const fs::path& file, const std::string& json) {
  return platform::writeFileAtomic(file, json);
}

}  // namespace

Studio::Studio(HWND window, fs::path dataDir, std::function<void()> wake)
    : window_(window), dataDir_(std::move(dataDir)), wake_(std::move(wake)) {
  heldByKey_.fill(-1);
}

Studio::~Studio() {
  try {
    shutdown();
  } catch (...) {
    // Destrutor não lança. shutdown() só pode lançar por falta de memória ao
    // gravar uma medição interrompida; o programa já está fechando.
    OutputDebugStringA("NAAR: exceção ao encerrar o estúdio\n");
  }
}

void Studio::deviceNotify(void* context) {
  auto* self = static_cast<Studio*>(context);
  if (self->wake_) {
    self->wake_();
  }
}

void Studio::watcherNotify(void* context) {
  auto* self = static_cast<Studio*>(context);
  self->devicesChanged_.store(true);
  if (self->wake_) {
    self->wake_();
  }
}

// Thread do driver MIDI: só a fila sem lock do motor.
void Studio::midiReceived(void* context, std::int64_t timeNs, std::uint32_t message) noexcept {
  auto* engine = static_cast<audio::Engine*>(context);
  engine->pushMidi({timeNs, static_cast<std::uint8_t>(message & 0xFF),
                    static_cast<std::uint8_t>((message >> 8) & 0x7F),
                    static_cast<std::uint8_t>((message >> 16) & 0x7F)});
}

void Studio::devicesChanged() {
  devicesChanged_.store(true);
}

void Studio::start(const StudioOptions& options) {
  options_ = options;
  loadSettings(dataDir_ / L"settings.json", settings_);
  edited_ = settings_;
  shortcuts_.load(dataDir_ / L"atalhos.json");

  scanner::ScanConfig config;
  config.cacheFile = dataDir_ / L"plugins.json";
  config.scanExe = platform::executablePath().parent_path() / L"naar-scan.exe";
  config.vst3Folders = scanner::defaultVst3Folders();
  for (const std::string& extra : settings_.extraVst3Folders) {
    config.vst3Folders.emplace_back(platform::fromUtf8Path(extra));
  }
  config.clapFolders = scanner::defaultClapFolders();
  for (const std::string& extra : settings_.extraClapFolders) {
    config.clapFolders.emplace_back(platform::fromUtf8Path(extra));
  }
  config.lv2Folders = scanner::defaultLv2Folders();
  for (const std::string& extra : settings_.extraLv2Folders) {
    config.lv2Folders.emplace_back(platform::fromUtf8Path(extra));
  }
  config.ofxFolders = scanner::defaultOfxFolders();
  scanner_ = std::make_unique<scanner::Scanner>(std::move(config));
  const bool cached = scanner_->loadCache();
  log::info("Cache de plugins: {}", cached ? "lido" : "ausente (primeira varredura)");
  // A abertura não varre: a conferência de módulos novos roda em segundo plano.
  scanner_->startBackground(false, wake_);

  session_ = std::make_unique<Session>(
      dataDir_, window_, wake_, [this] { return ensureAudio(); }, [this] { ensureOle(); });
  session_->setAudioScrub(settings_.audioScrub);
  // Módulos da lista de bloqueio só abrem isolados (seção 6).
  session_->setIsolation(sandbox::defaultPlughostExe(), [this](const std::string& path) {
    const scanner::PluginCache cache = scanner_->snapshot();
    const scanner::ModuleEntry* m = cache.find(path);
    return m != nullptr && m->status == scanner::ModuleStatus::Blocked;
  });
  {
    AudioController::Host host;
    host.callback = &session_->engine();
    host.prepare = [this](const platform::AudioStreamFormat& f) {
      session_->prepareAudio(f.sampleRate, f.maxBlock);
    };
    host.setStreaming = [this](bool on) { session_->engine().setStreaming(on); };
    host.playing = [this] { return session_->playing(); };
    host.stopTransport = [this] { session_->stop(); };
    host.startTransport = [this] { session_->play(); };
    audio_ = std::make_unique<AudioController>(
        [this](platform::AudioApi api) {
          return api == platform::AudioApi::KernelStreaming
                     ? platform::createKernelStreamingDevice(&Studio::deviceNotify, this)
                     : platform::createWasapiDevice(&Studio::deviceNotify, this);
        },
        std::move(host));
  }
  if (options_.autosaveSeconds > 0) {
    session_->setAutosaveInterval(std::chrono::seconds(options_.autosaveSeconds));
  }

  browser_.wake = wake_;
  browser_.onImportFile = [this](const fs::path& f) {
    std::string errors;
    actions::importFiles(*session_, editor_, {f}, editor_.selectedTrack, session_->position(),
                         &errors);
    if (!errors.empty()) {
      message_ = errors;
    }
  };
  browser_.onInsertPlugin = [this](const PluginDescription& d) {
    insertPlugin(d, editor_.selectedTrack);
  };
  browser_.onRelink = [this](Id media) { defer([this, media] { relinkDialog(media); }); };
  const auto dropPlugin = [this](int index, Id track) {
    if (const PluginDescription* d = browser_.plugin(index)) {
      insertPlugin(*d, track);
    }
  };
  timeline_.onPluginDrop = dropPlugin;
  mixer_.onPluginDrop = dropPlugin;
  inspector_.onPluginDrop = dropPlugin;
  inspector_.onInsertPlugin = [this](const PluginDescription& d, Id track) {
    insertPlugin(d, track);
  };
  inspector_.onLearnStart = [this] { ensureAudio(); };
  {
    wchar_t* music = nullptr;
    fs::path folder;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_Music, 0, nullptr, &music))) {
      folder = music;
    }
    CoTaskMemFree(music);
    browser_.setFolder(folder);
  }

  if (!options_.recoverReport.empty()) {
    writeRecoverReport();
    return;
  }
  if (options_.measure.seconds > 0) {
    startMeasurement();
    return;
  }
  if (!options_.testEditsMedia.empty()) {
    testStep_ = 0;
    return;
  }
  crashed_ = findCrashedSessions(dataDir_);
  askRecover_ = !crashed_.empty();
  if (!options_.openFile.empty()) {
    openProjectFile(options_.openFile);
  }
}

void Studio::shutdown() {
  if (measuring_) {
    // Janela fechada no meio: grava o que foi medido, marcado como incompleto.
    finishMeasurement(false);
  }
  if (scanner_ != nullptr) {
    scanner_->cancel();
  }
  releaseNotes();
  stopAudio();
  watcher_.reset();
  audio_.reset();
  if (session_ != nullptr) {
    session_->shutdown();  // o dispositivo já parou
    session_.reset();
  }
  scanner_.reset();
  if (oleInitialized_) {
    OleUninitialize();
    oleInitialized_ = false;
  }
}

// --- Áudio ------------------------------------------------------------------------

void Studio::ensureOle() {
  // Plugins, seus editores e as caixas de arquivo usam COM e OLE (arrastar e
  // soltar, área de transferência). Só quando preciso: a abertura não paga.
  if (!oleInitialized_) {
    oleInitialized_ = SUCCEEDED(OleInitialize(nullptr));
  }
}

bool Studio::openAudio() {
  ensureOle();  // o WASAPI usa COM na thread da interface
  if (watcher_ == nullptr) {
    // Vigia permanente: um dispositivo que volta reabre o áudio que caiu.
    watcher_ = platform::createDeviceWatcher(&Studio::watcherNotify, this);
  }
  const bool ok = audio_->open(settings_.audio);
  if (ok) {
    openMidi();
  }
  return ok;
}

void Studio::stopAudio() {
  midi_.close();
  if (audio_ != nullptr) {
    audio_->close();
  }
}

bool Studio::audioRunning() const {
  return audio_ != nullptr && audio_->running();
}

bool Studio::ensureAudio() {
  audioWanted_ = true;
  switch (audio_->state()) {
    case AudioController::State::Running:
      return true;
    case AudioController::State::Lost:
      return false;  // esperando o dispositivo voltar
    default:
      return openAudio();
  }
}

bool Studio::pollDevice() {
  if (audio_ == nullptr) {
    return false;
  }
  bool changed = false;
  if (devicesChanged_.exchange(false)) {
    audio_->devicesChanged();
    devices_.clear();  // a lista do painel é lida de novo ao abrir
    if (audio_->running()) {
      // Uma entrada MIDI ligada pode ter chegado ou saído.
      std::vector<platform::MidiInputInfo> now = platform::listMidiInputs();
      const bool same = now.size() == midiList_.size() &&
                        std::equal(now.begin(), now.end(), midiList_.begin(),
                                   [](const auto& x, const auto& y) { return x.id == y.id; });
      if (!same) {
        openMidi();
      }
    }
    changed = true;
  }
  const AudioController::State before = audio_->state();
  changed |= audio_->poll();
  if (before != AudioController::State::Running && audio_->running()) {
    openMidi();
  }
  return changed;
}

void Studio::openMidi() {
  midiList_ = platform::listMidiInputs();
  std::vector<std::string> ids;
  for (const platform::MidiInputInfo& in : midiList_) {
    if (std::find(settings_.disabledMidiInputs.begin(), settings_.disabledMidiInputs.end(),
                  in.id) == settings_.disabledMidiInputs.end()) {
      ids.push_back(in.id);
    }
  }
  midiErrors_ = midi_.open(ids, &Studio::midiReceived, &session_->engine());
}
// --- Projeto ----------------------------------------------------------------------

bool Studio::confirmDiscard() {
  if (session_ == nullptr || !session_->dirty()) {
    return true;
  }
  const std::wstring text =
      L"Salvar as alterações em \"" + platform::fromUtf8(session_->displayName()) + L"\"?";
  const int answer = MessageBoxW(window_, text.c_str(), L"NAAR", MB_YESNOCANCEL | MB_ICONQUESTION);
  if (answer == IDCANCEL) {
    return false;
  }
  if (answer == IDYES) {
    return save();
  }
  return true;
}

void Studio::newProject() {
  if (!confirmDiscard()) {
    return;
  }
  session_->newProject();
  editor_ = EditorState{};
}

void Studio::openProject() {
  if (!confirmDiscard()) {
    return;
  }
  ensureOle();
  const auto files = platform::openFileDialog(window_, L"Abrir projeto", projectFilters(), false);
  if (!files.empty()) {
    openProjectFile(files.front());
  }
}

void Studio::openProjectFile(const fs::path& file) {
  std::string error;
  if (!session_->open(file, &error)) {
    message_ = "Não foi possível abrir o projeto:\n" + error;
    return;
  }
  editor_ = EditorState{};
  afterLoad();
}

void Studio::afterLoad() {
  // Mídia que sumiu: oferece localizar.
  askOffline_ = !session_->offlineMedia().empty();
  if (const Id kb = session_->keyboardTrack(); kb != kNoId) {
    editor_.selectedTrack = kb;
  }
}

bool Studio::save() {
  if (session_->file().empty()) {
    return saveAs();
  }
  std::string error;
  if (!session_->save(&error)) {
    message_ = "Não foi possível salvar:\n" + error;
    return false;
  }
  return true;
}

bool Studio::saveAs() {
  ensureOle();
  const fs::path initial = session_->file().empty()
                               ? fs::path(platform::fromUtf8(session_->displayName() + ".naar"))
                               : session_->file();
  const auto file =
      platform::saveFileDialog(window_, L"Salvar projeto", projectFilters(), L"naar", initial);
  if (!file) {
    return false;
  }
  std::string error;
  if (!session_->saveAs(*file, &error)) {
    message_ = "Não foi possível salvar:\n" + error;
    return false;
  }
  return true;
}

void Studio::importDialog() {
  ensureOle();
  const auto files = platform::openFileDialog(window_, L"Importar áudio", audioFilters(), true);
  if (files.empty()) {
    return;
  }
  std::string errors;
  actions::importFiles(*session_, editor_, files, editor_.selectedTrack, session_->position(),
                       &errors);
  if (!errors.empty()) {
    message_ = "Alguns arquivos não entraram:\n" + errors;
  }
}

void Studio::relinkDialog(Id media) {
  ensureOle();
  const model::Media* m = session_->project().findMedia(media);
  if (m == nullptr) {
    return;
  }
  const std::wstring title = L"Localizar " + platform::fromUtf8Path(m->path).filename().wstring();
  const auto files = platform::openFileDialog(window_, title, audioFilters(), false);
  if (files.empty()) {
    return;
  }
  std::string error;
  if (!session_->relinkMedia(media, files.front(), &error)) {
    message_ = "Não foi possível usar o arquivo:\n" + error;
  }
}

void Studio::insertPlugin(const PluginDescription& d, Id track) {
  if (session_->project().findTrack(track) == nullptr) {
    track = actions::addTrack(*session_, editor_, model::TrackKind::Audio);
  }
  const model::Track* t = session_->project().findTrack(track);
  ensureAudio();  // o plugin entra já preparado no formato do dispositivo
  std::string error;
  const Id slot = session_->insertPlugin(track, t->inserts.size(), d, &error);
  if (slot == kNoId) {
    message_ = std::format("\"{}\" não carregou:\n{}", d.name, error);
    return;
  }
  editor_.selectedTrack = track;
  if (d.isInstrument) {
    session_->setKeyboardTrack(track);
  }
}

void Studio::dropFiles(const std::vector<fs::path>& files, POINT point) {
  if (session_ == nullptr || files.empty()) {
    return;
  }
  // Um projeto solto: abre.
  for (const fs::path& f : files) {
    std::wstring ext = f.extension().wstring();
    std::transform(ext.begin(), ext.end(), ext.begin(), ::towlower);
    if (ext == L".naar") {
      defer([this, file = f.wstring()] {
        if (confirmDiscard()) {
          openProjectFile(fs::path(file));
        }
      });
      return;
    }
  }
  std::vector<fs::path> media;
  std::string errors;
  for (const fs::path& f : files) {
    if (actions::isImportable(f)) {
      media.push_back(f);
    } else {
      errors += platform::toUtf8(f.filename().wstring()) + ": formato não aceito\n";
    }
  }
  Flicks at = session_->position();
  Id track = kNoId;
  const ImVec2 p(static_cast<float>(point.x), static_cast<float>(point.y));
  if (!timeline_.hitTest(p, &at, &track)) {
    at = session_->position();
    track = kNoId;
  }
  if (!media.empty()) {
    actions::importFiles(*session_, editor_, media, track, at, &errors);
  }
  if (!errors.empty()) {
    message_ = "Alguns arquivos não entraram:\n" + errors;
  }
  if (wake_) {
    wake_();
  }
}

bool Studio::confirmClose() {
  if (options_.automatic) {
    return true;  // modos automáticos não perguntam
  }
  return confirmDiscard();
}

std::wstring Studio::windowTitle() const {
  std::wstring product = platform::fromUtf8(NAAR_PRODUCT_NAME);
  if (session_ == nullptr) {
    return product;
  }
  return platform::fromUtf8(session_->displayName()) + (session_->dirty() ? L"*" : L"") + L" — " +
         product;
}

void Studio::runDeferred() {
  if (runningDeferred_) {
    return;  // uma caixa já está aberta; o resto espera
  }
  runningDeferred_ = true;
  while (!deferred_.empty()) {
    auto fn = std::move(deferred_.front());
    deferred_.erase(deferred_.begin());
    fn();
  }
  runningDeferred_ = false;
  if (wake_) {
    wake_();
  }
}

// --- Laço -------------------------------------------------------------------------

unsigned Studio::timerIntervalMs() const {
  unsigned ms = session_ != nullptr ? session_->timerIntervalMs() : 0;
  const auto want = [&ms](unsigned v) { ms = ms == 0 ? v : std::min(ms, v); };
  if (measuring_ || testStep_ >= 0) {
    want(33);
  }
  if (audio_ != nullptr && audio_->state() == AudioController::State::Lost) {
    want(500);  // novas tentativas de reabrir
  } else if (audioRunning()) {
    want(1000);  // vigia do dispositivo (AudioController::poll)
  }
  if (inspector_.learning()) {
    want(100);  // o CC aprendido aparece na janela
  }
  if (audioRunning() && session_ != nullptr) {
    // Medidores caindo ou notas tocando: quadros até o silêncio.
    bool sound = false;
    for (const int n : heldByKey_) {
      sound = sound || n >= 0;
    }
    const Session::Meter m = session_->meter(session_->project().master.id);
    sound = sound || m.left > 1e-4f || m.right > 1e-4f;
    if (sound) {
      want(33);
    }
  }
  if (scanner_ != nullptr && scanner_->scanning()) {
    want(250);
  }
  return ms;
}

bool Studio::idle() {
  bool changed = false;
  if (session_ != nullptr) {
    changed |= session_->tick();
  }
  changed |= pollDevice();
  syncCalibration();
  if (audioRunning()) {
    changed = true;  // medidores
  }
  if (inspector_.learning()) {
    changed = true;
  }
  if (browser_.refreshPlugins(scanner_.get())) {
    changed = true;
  }
  if (measuring_) {
    measureStep();
  }
  if (testStep_ >= 0) {
    testEditsStep();
    changed = true;
  }
  return changed;
}

AudioPerf Studio::audioPerf() const {
  AudioPerf p;
  platform::IAudioDevice* dev = device();
  if (dev == nullptr || !dev->isOpen()) {
    return p;
  }
  const platform::AudioStreamFormat fmt = dev->format();
  platform::AudioDeviceStats& s = dev->stats();
  p.running = dev->isRunning();
  p.api = platform::audioApiName(audio_->config().api);
  p.reconnects = audio_->reconnects();
  p.device = fmt.deviceName;
  p.mode = platform::shareModeName(fmt.mode);
  p.sampleFormat = fmt.sampleFormat;
  p.sampleRate = fmt.sampleRate;
  p.periodFrames = fmt.periodFrames;
  p.bufferFrames = fmt.bufferFrames;
  p.latencyMs = dev->latency().outputMs;
  p.loadPercent = s.loadPercent.load();
  p.maxLoadPercent = s.maxLoadPercent.load();
  p.callbacks = s.callbacks.load();
  p.underruns = s.underruns.load();
  p.overloads = s.overloads.load();
  p.nonFinite = session_ != nullptr ? session_->engine().nonFiniteBlocks() : 0;
  return p;
}

// --- Desenho ----------------------------------------------------------------------

void Studio::setGraphics(platform::GraphicsDevice* device) {
  if (session_ != nullptr) {
    session_->setGraphics(device);
  }
}

bool Studio::wantsEveryFrame() const {
  return session_ != nullptr && session_->playing() && session_->hasVideo();
}

void Studio::setupLayout(unsigned dockspace) {
  if (layoutDone_) {
    return;
  }
  layoutDone_ = true;
  ImGuiDockNode* node = ImGui::DockBuilderGetNode(dockspace);
  if (node != nullptr && node->IsSplitNode()) {
    return;  // o usuário já tem um arranjo (imgui.ini)
  }
  const ImGuiViewport* vp = ImGui::GetMainViewport();
  ImGui::DockBuilderRemoveNode(dockspace);
  ImGui::DockBuilderAddNode(dockspace, ImGuiDockNodeFlags_DockSpace);
  ImGui::DockBuilderSetNodeSize(dockspace, vp->WorkSize);
  ImGuiID center = dockspace;
  ImGuiID top = 0;
  ImGuiID left = 0;
  ImGuiID right = 0;
  ImGuiID bottom = 0;
  const float k = ImGui::GetFontSize() / 16.0f;
  top = ImGui::DockBuilderSplitNode(
      center, ImGuiDir_Up,
      (ImGui::GetFrameHeightWithSpacing() * 1.6f + 8.0f * k) / std::max(1.0f, vp->WorkSize.y),
      nullptr, &center);
  left = ImGui::DockBuilderSplitNode(center, ImGuiDir_Left, 0.2f, nullptr, &center);
  right = ImGui::DockBuilderSplitNode(center, ImGuiDir_Right, 0.24f, nullptr, &center);
  bottom = ImGui::DockBuilderSplitNode(center, ImGuiDir_Down, 0.36f, nullptr, &center);
  const ImGuiID preview = ImGui::DockBuilderSplitNode(right, ImGuiDir_Up, 0.38f, nullptr, &right);
  if (ImGuiDockNode* t = ImGui::DockBuilderGetNode(top)) {
    t->LocalFlags |= ImGuiDockNodeFlags_NoTabBar | ImGuiDockNodeFlags_NoResizeY;
  }
  ImGui::DockBuilderDockWindow("Transporte", top);
  ImGui::DockBuilderDockWindow("Navegador", left);
  ImGui::DockBuilderDockWindow("Inspetor", right);
  ImGui::DockBuilderDockWindow("Áudio", right);
  ImGui::DockBuilderDockWindow("Mixer", bottom);
  ImGui::DockBuilderDockWindow("Notas", bottom);
  ImGui::DockBuilderDockWindow("Timeline", center);
  ImGui::DockBuilderDockWindow("Vídeo", preview);
  ImGui::DockBuilderFinish(dockspace);
}

void Studio::draw(unsigned dockspace) {
  if (session_ == nullptr) {
    return;
  }
  if (pollDevice() && wake_) {
    wake_();
  }
  setupLayout(dockspace);
  session_->updateMeters();
  // Antes de tudo: o quadro de vídeo do instante audível (seção 9).
  preview_.update(*session_);
  drawMenu();

  TransportStatus status;
  status.audioRunning = audioRunning();
  status.audioLoadPercent = status.audioRunning ? device()->stats().loadPercent.load() : 0.0f;
  status.audioWaiting = audio_->state() == AudioController::State::Lost;
  if (audio_->state() == AudioController::State::Failed) {
    status.audioError = audio_->error();
  }
  status.musicalKeyboard = &musicalKeyboard_;
  status.octave = octave_;
  if (session_->hasVideo()) {
    status.video = true;
    status.droppedFrames = session_->video().stats().dropped;
  }
  transport_.draw(*session_, editor_, status);
  if (showBrowser_) {
    browser_.draw(*session_, editor_, scanner_.get(), &showBrowser_);
  }
  if (showTimeline_) {
    timeline_.draw(*session_, editor_, &showTimeline_);
  }
  if (showInspector_) {
    inspector_.draw(*session_, editor_, browser_.plugins(), browser_.effects(), &showInspector_);
  }
  if (showMixer_) {
    mixer_.draw(*session_, editor_, &showMixer_);
  }
  if (showVideo_) {
    // Os overlays OFX usam os editores do inspetor: só com ele aberto.
    preview_.draw(*session_, &showVideo_, [this](float x, float y, float w, float h) {
      if (showInspector_) {
        inspector_.videoOverlay(*session_, editor_, x, y, w, h);
      }
    });
  }
  if (editor_.showNotes) {
    // Dois cliques num clip MIDI: mostra e põe na frente.
    editor_.showNotes = false;
    showNotes_ = true;
    ImGui::SetWindowFocus("Notas");
  }
  if (showNotes_) {
    notes_.draw(*session_, editor_, &showNotes_);
  } else {
    editor_.notesFocused = false;
  }
  if (showAudio_) {
    drawAudio();
  }
  drawModals();
  handleShortcuts();
  handleKeyboard();
  if (!editor_.status.empty()) {
    // Mensagens curtas das ações vão para o log; a barra de status é o título.
    log::info("{}", editor_.status);
    editor_.status.clear();
  }
}

void Studio::drawMenu() {
  if (!ImGui::BeginMainMenuBar()) {
    return;
  }
  const auto item = [this](Action a, bool enabled = true) {
    const std::string sc = shortcuts_.label(a);
    return ImGui::MenuItem(actionInfo(a).label, sc.empty() ? nullptr : sc.c_str(), false, enabled);
  };
  if (ImGui::BeginMenu("Arquivo")) {
    if (item(Action::New)) {
      defer([this] { newProject(); });
    }
    if (item(Action::Open)) {
      defer([this] { openProject(); });
    }
    if (item(Action::Save)) {
      defer([this] { save(); });
    }
    if (item(Action::SaveAs)) {
      defer([this] { saveAs(); });
    }
    ImGui::Separator();
    if (item(Action::Import)) {
      defer([this] { importDialog(); });
    }
    if (item(Action::Export, !session_->exporting())) {
      exportDialog_.open(*session_);
    }
    ImGui::Separator();
    if (ImGui::MenuItem("Sair", "Alt+F4")) {
      quit_ = true;
    }
    ImGui::EndMenu();
  }
  if (ImGui::BeginMenu("Editar")) {
    const model::UndoStack& h = session_->history();
    const std::string undoLabel =
        h.canUndo() ? std::format("Desfazer {}", *h.undoName()) : std::string("Desfazer");
    const std::string redoLabel =
        h.canRedo() ? std::format("Refazer {}", *h.redoName()) : std::string("Refazer");
    if (ImGui::MenuItem(undoLabel.c_str(), shortcuts_.label(Action::Undo).c_str(), false,
                        h.canUndo())) {
      session_->undo();
      editor_.prune(session_->project());
    }
    if (ImGui::MenuItem(redoLabel.c_str(), shortcuts_.label(Action::Redo).c_str(), false,
                        h.canRedo())) {
      session_->redo();
      editor_.prune(session_->project());
    }
    ImGui::Separator();
    const bool sel = !editor_.selectedClips.empty();
    if (item(Action::Split)) {
      actions::splitAtCursor(*session_, editor_);
    }
    if (item(Action::Copy, sel)) {
      actions::copySelection(*session_, editor_);
    }
    if (item(Action::Paste, !editor_.clipboard.empty())) {
      actions::paste(*session_, editor_);
    }
    if (item(Action::Duplicate, sel)) {
      actions::duplicateSelection(*session_, editor_);
    }
    if (item(Action::Delete, sel)) {
      actions::deleteSelection(*session_, editor_);
    }
    if (item(Action::SelectAll)) {
      actions::selectAll(*session_, editor_);
    }
    if (ImGui::MenuItem("Vincular clips", nullptr, false, editor_.selectedClips.size() > 1)) {
      actions::linkSelection(*session_, editor_);
    }
    if (ImGui::MenuItem("Desvincular clips", nullptr, false, sel)) {
      actions::unlinkSelection(*session_, editor_);
    }
    ImGui::Separator();
    ImGui::MenuItem(actionInfo(Action::Snap).label, shortcuts_.label(Action::Snap).c_str(),
                    &editor_.snap);
    ImGui::MenuItem(actionInfo(Action::Ripple).label, shortcuts_.label(Action::Ripple).c_str(),
                    &editor_.ripple);
    ImGui::EndMenu();
  }
  if (ImGui::BeginMenu("Trilha")) {
    if (ImGui::MenuItem("Nova trilha de áudio")) {
      actions::addTrack(*session_, editor_, model::TrackKind::Audio);
    }
    if (ImGui::MenuItem("Nova trilha de vídeo")) {
      actions::addTrack(*session_, editor_, model::TrackKind::Video);
    }
    if (ImGui::MenuItem("Novo barramento")) {
      actions::addTrack(*session_, editor_, model::TrackKind::Bus);
    }
    const bool has = session_->project().trackIndex(editor_.selectedTrack) >= 0;
    if (ImGui::MenuItem("Apagar trilha selecionada", nullptr, false, has)) {
      actions::deleteSelectedTrack(*session_, editor_);
    }
    ImGui::EndMenu();
  }
  if (ImGui::BeginMenu("Exibir")) {
    ImGui::MenuItem("Navegador", nullptr, &showBrowser_);
    ImGui::MenuItem("Timeline", nullptr, &showTimeline_);
    ImGui::MenuItem("Inspetor", nullptr, &showInspector_);
    ImGui::MenuItem("Mixer", nullptr, &showMixer_);
    ImGui::MenuItem("Vídeo", nullptr, &showVideo_);
    ImGui::MenuItem("Notas", nullptr, &showNotes_);
    ImGui::MenuItem("Áudio", nullptr, &showAudio_);
    ImGui::MenuItem(actionInfo(Action::MusicalKeyboard).label,
                    shortcuts_.label(Action::MusicalKeyboard).c_str(), &musicalKeyboard_);
    ImGui::Separator();
    if (ImGui::MenuItem("Editar atalhos (atalhos.json)")) {
      const fs::path file = dataDir_ / L"atalhos.json";
      ShellExecuteW(window_, L"open", file.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
    }
    if (ImGui::MenuItem("Recarregar atalhos")) {
      shortcuts_.load(dataDir_ / L"atalhos.json");
    }
    ImGui::EndMenu();
  }
  if (ImGui::BeginMenu("Ajuda")) {
    if (ImGui::MenuItem("Sobre o " NAAR_PRODUCT_NAME)) {
      askAbout_ = true;
    }
    ImGui::EndMenu();
  }
  ImGui::EndMainMenuBar();
}

void Studio::drawAudio() {
  if (!ImGui::Begin("Áudio", &showAudio_)) {
    ImGui::End();
    return;
  }
  const bool running = audioRunning();
  bool wanted = audioWanted_;
  if (ImGui::Checkbox("Áudio ligado", &wanted)) {
    audioWanted_ = wanted;
    if (wanted) {
      openAudio();
    } else {
      session_->stop();
      releaseNotes();
      stopAudio();
    }
  }
  // A lista de dispositivos só é lida ao abrir a caixa (COM e drivers custam
  // tempo; nada disso entra na abertura do programa).
  std::string current = edited_.audio.deviceId.empty() ? "Padrão do sistema" : "Dispositivo salvo";
  for (const platform::AudioDeviceInfo& d : devices_) {
    if (d.id == edited_.audio.deviceId) {
      current = d.name;
    }
  }
  if (ImGui::BeginCombo("Dispositivo", current.c_str())) {
    if (devices_.empty()) {
      ensureOle();
      devices_ = platform::listOutputDevices();
    }
    if (ImGui::Selectable("Padrão do sistema", edited_.audio.deviceId.empty())) {
      edited_.audio.deviceId.clear();
    }
    for (const platform::AudioDeviceInfo& d : devices_) {
      if (ImGui::Selectable(d.name.c_str(), d.id == edited_.audio.deviceId)) {
        edited_.audio.deviceId = d.id;
      }
    }
    ImGui::EndCombo();
  }
  ImGui::SameLine();
  if (ImGui::SmallButton("Atualizar")) {
    ensureOle();
    devices_ = platform::listOutputDevices();
  }
  // Caminho até o driver: WASAPI compartilhado, WASAPI exclusivo ou o pino
  // WaveRT direto (Kernel Streaming, sempre exclusivo).
  int path = edited_.audio.api == platform::AudioApi::KernelStreaming ? 2
             : edited_.audio.mode == platform::ShareMode::Exclusive   ? 1
                                                                      : 0;
  ImGui::RadioButton("Compartilhado", &path, 0);
  ImGui::SameLine();
  ImGui::RadioButton("Exclusivo", &path, 1);
  ImGui::SameLine();
  ImGui::RadioButton("Kernel Streaming", &path, 2);
  if (ImGui::IsItemHovered()) {
    ImGui::SetTooltip(
        "Fala direto com o driver (WaveRT), sem o WASAPI no meio.\n"
        "Menor latência possível; nem todo driver aceita.");
  }
  edited_.audio.api = path == 2 ? platform::AudioApi::KernelStreaming : platform::AudioApi::Wasapi;
  edited_.audio.mode = path == 1 ? platform::ShareMode::Exclusive : platform::ShareMode::Shared;
  const std::string rateLabel = edited_.audio.sampleRate == 0
                                    ? std::string("Do dispositivo")
                                    : std::format("{} Hz", edited_.audio.sampleRate);
  if (ImGui::BeginCombo("Taxa", rateLabel.c_str())) {
    for (const std::uint32_t r : kSampleRates) {
      const std::string label = r == 0 ? std::string("Do dispositivo") : std::format("{} Hz", r);
      if (ImGui::Selectable(label.c_str(), r == edited_.audio.sampleRate)) {
        edited_.audio.sampleRate = r;
      }
    }
    ImGui::EndCombo();
  }
  const std::string blockLabel = std::format("{} amostras", edited_.audio.blockSize);
  if (ImGui::BeginCombo("Bloco", blockLabel.c_str())) {
    for (const std::uint32_t b : kBlockSizes) {
      if (ImGui::Selectable(std::format("{} amostras", b).c_str(), b == edited_.audio.blockSize)) {
        edited_.audio.blockSize = b;
      }
    }
    ImGui::EndCombo();
  }
  ImGui::SeparatorText("Entrada");
  constexpr platform::InputSource kSources[] = {
      platform::InputSource::None, platform::InputSource::Device, platform::InputSource::Loopback};
  constexpr const char* kSourceNames[] = {"Nenhuma", "Dispositivo de entrada",
                                          "Loopback (o que toca na saída)"};
  const auto sourceIndex = static_cast<std::size_t>(edited_.audio.input);
  if (ImGui::BeginCombo("Fonte", kSourceNames[sourceIndex])) {
    for (std::size_t i = 0; i < std::size(kSources); ++i) {
      if (ImGui::Selectable(kSourceNames[i], i == sourceIndex)) {
        edited_.audio.input = kSources[i];
      }
    }
    ImGui::EndCombo();
  }
  if (edited_.audio.input == platform::InputSource::Device) {
    std::string inName =
        edited_.audio.inputDeviceId.empty() ? "Padrão do sistema" : "Dispositivo salvo";
    for (const platform::AudioDeviceInfo& d : inputDevices_) {
      if (d.id == edited_.audio.inputDeviceId) {
        inName = d.name;
      }
    }
    if (ImGui::BeginCombo("Entrada", inName.c_str())) {
      if (inputDevices_.empty()) {
        ensureOle();
        inputDevices_ = platform::listInputDevices();
      }
      if (ImGui::Selectable("Padrão do sistema", edited_.audio.inputDeviceId.empty())) {
        edited_.audio.inputDeviceId.clear();
      }
      for (const platform::AudioDeviceInfo& d : inputDevices_) {
        if (ImGui::Selectable(d.name.c_str(), d.id == edited_.audio.inputDeviceId)) {
          edited_.audio.inputDeviceId = d.id;
        }
      }
      ImGui::EndCombo();
    }
  }
  // Vale na hora, sem Aplicar (não mexe no dispositivo).
  if (ImGui::Checkbox("Scrub de áudio ao arrastar o cursor", &settings_.audioScrub)) {
    edited_.audioScrub = settings_.audioScrub;
    session_->setAudioScrub(settings_.audioScrub);
    saveSettings(dataDir_ / L"settings.json", settings_);
  }
  if (ImGui::IsItemHovered()) {
    ImGui::SetTooltip("Com o transporte parado, arrastar o cursor na régua toca trechos curtos");
  }
  if (ImGui::Button("Aplicar")) {
    settings_.audio = edited_.audio;
    saveSettings(dataDir_ / L"settings.json", settings_);
    if (audioWanted_) {
      const bool wasPlaying = session_->playing();
      session_->stop();
      if (openAudio() && wasPlaying) {
        session_->play();
      }
    }
  }
  if (audio_->state() == AudioController::State::Lost) {
    ImGui::TextColored(ImVec4(0.95f, 0.8f, 0.4f, 1),
                       "O dispositivo caiu. Esperando ele voltar (%s).", audio_->error().c_str());
  } else if (!audio_->error().empty()) {
    ImGui::TextColored(ImVec4(0.95f, 0.45f, 0.35f, 1), "%s", audio_->error().c_str());
  }
  if (running) {
    const AudioPerf p = audioPerf();
    ImGui::Text("%s · %s %s · %s", p.device.c_str(), p.api.c_str(), p.mode.c_str(),
                p.sampleFormat.c_str());
    ImGui::Text("%u Hz · período %u · buffer %u · latência %.2f ms", p.sampleRate, p.periodFrames,
                p.bufferFrames, p.latencyMs);
    ImGui::Text("Carga %.1f%% (máx %.1f%%) · falhas %llu · sobrecargas %llu", p.loadPercent,
                p.maxLoadPercent, static_cast<unsigned long long>(p.underruns),
                static_cast<unsigned long long>(p.overloads));
    const audio::Engine::LoadStats ls = session_->engine().loadStats();
    ImGui::Text("Callback: p50 %.1f%% · p99 %.1f%% · máx %.1f%%", ls.p50, ls.p99, ls.max);
    if (p.nonFinite > 0) {
      ImGui::TextColored(ImVec4(0.95f, 0.7f, 0.3f, 1),
                         "Aviso: %llu blocos com NaN ou infinito foram zerados",
                         static_cast<unsigned long long>(p.nonFinite));
    }
    if (p.reconnects > 0) {
      ImGui::TextDisabled("Reconectado %d vez(es) nesta sessão", p.reconnects);
    }
    drawInput();
  } else {
    ImGui::TextDisabled("Parado. Liga sozinho ao tocar ou ao carregar um plugin.");
  }
  drawMidi();
  ImGui::End();
}

void Studio::syncCalibration() {
  platform::IAudioDevice* dev = device();
  if (session_ == nullptr || dev == nullptr || !dev->isOpen()) {
    appliedCalibration_.clear();
    if (session_ != nullptr) {
      session_->setInputChannels(0);
    }
    return;
  }
  const platform::AudioStreamFormat fmt = dev->format();
  session_->setInputChannels(static_cast<int>(fmt.inputChannels));
  // A gravação MIDI põe a nota onde se ouvia a timeline: depois da saída.
  session_->engine().setOutputLatency(dev->latency().outputSamples);
  const std::string key = calibrationKey(settings_.audio, fmt.sampleRate);
  if (calibrating_ && session_->calibrationState() != Session::Calibration::Running) {
    calibrating_ = false;
    if (session_->calibrationState() == Session::Calibration::Done) {
      settings_.setCalibration(key, session_->calibrationValue());
      edited_.inputCalibrations = settings_.inputCalibrations;
      saveSettings(dataDir_ / L"settings.json", settings_);
      appliedCalibration_ = key;  // o motor já usa o valor medido
    }
  }
  if (key != appliedCalibration_) {
    const Settings::InputCalibration* c = settings_.findCalibration(key);
    session_->setInputCalibration(c != nullptr ? c->samples : 0);
    appliedCalibration_ = key;
  }
}

void Studio::drawInput() {
  platform::IAudioDevice* dev = device();
  const platform::AudioStreamFormat fmt = dev->format();
  if (fmt.inputChannels == 0) {
    if (!fmt.inputError.empty()) {
      ImGui::TextColored(ImVec4(0.95f, 0.7f, 0.3f, 1), "Entrada: %s", fmt.inputError.c_str());
    }
    return;
  }
  const double rate = fmt.sampleRate > 0 ? static_cast<double>(fmt.sampleRate) : 48000.0;
  const platform::AudioLatency lat = dev->latency();
  ImGui::Text("Entrada: %s · %u canais · latência informada %.2f ms", fmt.inputName.c_str(),
              fmt.inputChannels, lat.inputMs);
  const std::int64_t trip = session_->engine().inputRoundTrip();
  const std::int64_t cal = session_->engine().inputCalibration();
  if (trip >= 0) {
    // A monitoração ouve a entrada com esta latência (ida e volta + PDC).
    const audio::CompiledGraph* g = session_->engine().currentGraph();
    const std::int64_t pdc = g != nullptr ? static_cast<std::int64_t>(g->totalLatency) : 0;
    ImGui::Text("Monitoração: %.2f ms (ida e volta %lld + calibração %lld + PDC %lld amostras)",
                static_cast<double>(trip + cal + pdc) * 1000.0 / rate, static_cast<long long>(trip),
                static_cast<long long>(cal), static_cast<long long>(pdc));
  } else {
    ImGui::TextDisabled("Medindo a ida e volta da entrada...");
  }
  const bool busy = session_->calibrationState() == Session::Calibration::Running;
  ImGui::BeginDisabled(busy || trip < 0);
  if (ImGui::Button("Calibrar")) {
    calibrating_ = true;
    session_->startCalibration();
  }
  ImGui::EndDisabled();
  if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
    ImGui::SetTooltip(
        "Ligue a saída na entrada com um cabo (ou use o loopback) e clique.\n"
        "Toca um clique curto e mede onde ele volta: a gravação cai na amostra certa.\n"
        "O WASAPI compartilhado pode mudar o atraso ao religar: calibre de novo.");
  }
  ImGui::SameLine();
  switch (session_->calibrationState()) {
    case Session::Calibration::Running:
      ImGui::TextDisabled("Medindo...");
      break;
    case Session::Calibration::Done:
      ImGui::Text("Calibrado: %lld amostras", static_cast<long long>(cal));
      break;
    case Session::Calibration::Failed:
      ImGui::TextColored(ImVec4(0.95f, 0.45f, 0.35f, 1),
                         "O clique não voltou pela entrada. Confira o cabo e o volume.");
      break;
    case Session::Calibration::Idle:
      ImGui::TextDisabled(
          settings_.findCalibration(calibrationKey(settings_.audio, fmt.sampleRate)) != nullptr
              ? "Calibração salva: %lld amostras"
              : "Sem calibração para este dispositivo",
          static_cast<long long>(cal));
      break;
  }
  if (session_->recording()) {
    const audio::Recorder::Stats st = session_->recordStats();
    ImGui::Text("Gravando: %.1f s · fila %.0f%% · falhas de disco %llu",
                static_cast<double>(st.frames) / rate, st.peakFill * 100.0,
                static_cast<unsigned long long>(st.diskFailures()));
  }
}

void Studio::drawMidi() {
  ImGui::SeparatorText("Entradas MIDI");
  if (midiList_.empty()) {
    ImGui::TextDisabled(audioRunning() ? "Nenhuma entrada MIDI conectada."
                                       : "Abrem com o áudio ligado.");
    return;
  }
  const std::vector<platform::MidiInputs::PortState> open = midi_.ports();
  for (const platform::MidiInputInfo& in : midiList_) {
    auto& off = settings_.disabledMidiInputs;
    const auto it = std::find(off.begin(), off.end(), in.id);
    bool on = it == off.end();
    if (ImGui::Checkbox(in.id.c_str(), &on)) {
      if (on) {
        off.erase(it);
      } else {
        off.push_back(in.id);
      }
      edited_.disabledMidiInputs = off;
      saveSettings(dataDir_ / L"settings.json", settings_);
      if (audioRunning()) {
        openMidi();
      }
    }
    for (const platform::MidiInputs::PortState& p : open) {
      if (p.id == in.id) {
        ImGui::SameLine();
        ImGui::TextDisabled("%llu mensagens", static_cast<unsigned long long>(p.messages));
      }
    }
  }
  for (const std::string& e : midiErrors_) {
    ImGui::TextColored(ImVec4(0.95f, 0.45f, 0.35f, 1), "%s", e.c_str());
  }
  ImGui::TextDisabled("As notas vão para a trilha do teclado (a do último instrumento).");
}

void Studio::drawModals() {
  exportDialog_.draw(*session_, editor_);
  if (exportDialog_.takeFileRequest()) {
    defer([this] { exportDialog_.chooseFile(window_); });
  }
  if (askRecover_) {
    ImGui::OpenPopup("Recuperar projeto");
    askRecover_ = false;
  }
  if (askOffline_) {
    ImGui::OpenPopup("Mídia offline");
    askOffline_ = false;
  }
  if (askAbout_) {
    ImGui::OpenPopup("Sobre o " NAAR_PRODUCT_NAME);
    askAbout_ = false;
  }
  if (!message_.empty() && !ImGui::IsPopupOpen("Aviso")) {
    ImGui::OpenPopup("Aviso");
  }
  if (ImGui::BeginPopupModal("Recuperar projeto", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
    ImGui::TextUnformatted("O NAAR fechou sem salvar. Há um salvamento automático:");
    for (std::size_t i = 0; i < crashed_.size(); ++i) {
      const SessionRecord& r = crashed_[i];
      ImGui::PushID(static_cast<int>(i));
      const std::string name = r.project.empty() ? std::string("Sem título")
                                                 : platform::toUtf8(r.project.filename().wstring());
      ImGui::BulletText("%s", name.c_str());
      ImGui::SameLine();
      if (ImGui::Button("Recuperar")) {
        std::string error;
        if (session_->recover(r, &error)) {
          editor_ = EditorState{};
          afterLoad();
        } else {
          message_ = "Não foi possível recuperar:\n" + error;
        }
        crashed_.clear();
        ImGui::CloseCurrentPopup();
      }
      ImGui::SameLine();
      if (ImGui::Button("Descartar")) {
        forgetSession(r);
        crashed_.erase(crashed_.begin() + static_cast<std::ptrdiff_t>(i));
        if (crashed_.empty()) {
          ImGui::CloseCurrentPopup();
        }
        ImGui::PopID();
        break;
      }
      ImGui::PopID();
    }
    if (!crashed_.empty() && ImGui::Button("Agora não")) {
      ImGui::CloseCurrentPopup();  // os registros ficam para a próxima abertura
    }
    ImGui::EndPopup();
  }
  if (ImGui::BeginPopupModal("Mídia offline", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
    const std::vector<Id> offline = session_->offlineMedia();
    ImGui::TextUnformatted("Estes arquivos não foram encontrados:");
    for (const Id id : offline) {
      const model::Media* m = session_->project().findMedia(id);
      if (m == nullptr) {
        continue;
      }
      ImGui::PushID(static_cast<int>(id));
      ImGui::BulletText("%s", m->path.c_str());
      ImGui::SameLine();
      if (ImGui::SmallButton("Localizar...")) {
        defer([this, id] { relinkDialog(id); });
      }
      ImGui::PopID();
    }
    if (offline.empty() || ImGui::Button("Continuar sem eles")) {
      ImGui::CloseCurrentPopup();
    }
    ImGui::EndPopup();
  }
  if (ImGui::BeginPopupModal("Sobre o " NAAR_PRODUCT_NAME, nullptr,
                             ImGuiWindowFlags_AlwaysAutoResize)) {
    ImGui::TextUnformatted(NAAR_PRODUCT_NAME " by " NAAR_COMPANY_NAME);
    ImGui::TextUnformatted("Versão " NAAR_VERSION);
    ImGui::TextDisabled("DAW e editor de vídeo para Windows.");
    if (ImGui::Button("OK") || ImGui::IsKeyPressed(ImGuiKey_Enter) ||
        ImGui::IsKeyPressed(ImGuiKey_Escape)) {
      ImGui::CloseCurrentPopup();
    }
    ImGui::EndPopup();
  }
  if (ImGui::BeginPopupModal("Aviso", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
    ImGui::TextUnformatted(message_.c_str());
    if (ImGui::Button("OK") || ImGui::IsKeyPressed(ImGuiKey_Enter)) {
      message_.clear();
      ImGui::CloseCurrentPopup();
    }
    ImGui::EndPopup();
  }
}

void Studio::handleShortcuts() {
  const ImGuiIO& io = ImGui::GetIO();
  if (io.WantTextInput || ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId)) {
    return;
  }
  const bool letters = !musicalKeyboard_;
  const auto pressed = [&](Action a) { return shortcuts_.pressed(a, letters); };
  Session& s = *session_;
  if (pressed(Action::MusicalKeyboard)) {
    musicalKeyboard_ = !musicalKeyboard_;
    if (!musicalKeyboard_) {
      releaseNotes();
    }
  }
  if (pressed(Action::Export)) {
    exportDialog_.open(s);
  }
  if (pressed(Action::PlayStop)) {
    s.togglePlay();
  }
  if (pressed(Action::Undo)) {
    s.undo();
    editor_.prune(s.project());
  }
  if (pressed(Action::Redo)) {
    s.redo();
    editor_.prune(s.project());
  }
  if (pressed(Action::Split)) {
    actions::splitAtCursor(s, editor_);
  }
  if (pressed(Action::Delete)) {
    actions::deleteSelection(s, editor_);
  }
  if (pressed(Action::Copy)) {
    actions::copySelection(s, editor_);
  }
  if (pressed(Action::Paste)) {
    actions::paste(s, editor_);
  }
  if (pressed(Action::Duplicate)) {
    actions::duplicateSelection(s, editor_);
  }
  if (pressed(Action::SelectAll)) {
    actions::selectAll(s, editor_);
  }
  if (pressed(Action::Save)) {
    defer([this] { save(); });
  }
  if (pressed(Action::SaveAs)) {
    defer([this] { saveAs(); });
  }
  if (pressed(Action::Open)) {
    defer([this] { openProject(); });
  }
  if (pressed(Action::New)) {
    defer([this] { newProject(); });
  }
  if (pressed(Action::Import)) {
    defer([this] { importDialog(); });
  }
  if (s.project().findTrack(editor_.selectedTrack) != nullptr) {
    if (pressed(Action::Mute)) {
      actions::toggleMute(s, editor_.selectedTrack);
    }
    if (pressed(Action::Solo)) {
      actions::toggleSolo(s, editor_.selectedTrack);
    }
  }
  if (pressed(Action::Loop)) {
    Session::Loop loop = s.loop();
    if (loop.end <= loop.start && !editor_.selectedClips.empty()) {
      // Sem loop marcado: o trecho dos clips selecionados.
      loop.start = INT64_MAX;
      loop.end = 0;
      for (const Id id : editor_.selectedClips) {
        if (const model::Clip* c = s.project().clip(id)) {
          loop.start = std::min(loop.start, c->start);
          loop.end = std::max(loop.end, c->end());
        }
      }
      loop.enabled = true;
    } else {
      loop.enabled = !loop.enabled && loop.end > loop.start;
    }
    s.setLoop(loop);
  }
  if (pressed(Action::ZoomIn)) {
    timeline_.zoomAroundCursor(s, 1.5);
  }
  if (pressed(Action::ZoomOut)) {
    timeline_.zoomAroundCursor(s, 1.0 / 1.5);
  }
  if (pressed(Action::Home)) {
    s.locate(0);
    timeline_.showTime(0);
  }
  if (pressed(Action::End)) {
    s.locate(s.project().endTime());
    timeline_.showTime(s.project().endTime());
  }
  if (pressed(Action::Snap)) {
    editor_.snap = !editor_.snap;
  }
  if (pressed(Action::Ripple)) {
    editor_.ripple = !editor_.ripple;
  }
}

void Studio::releaseNotes() {
  bool any = false;
  for (int& n : heldByKey_) {
    if (n >= 0) {
      if (session_ != nullptr) {
        session_->engine().noteOff(n);
      }
      n = -1;
      any = true;
    }
  }
  if (any && wake_) {
    wake_();
  }
}

void Studio::handleKeyboard() {
  ImGuiIO& io = ImGui::GetIO();
  // Teclado musical desligado, sem foco na janela ou digitando num campo:
  // solta tudo.
  if (!musicalKeyboard_ || io.WantTextInput || io.AppFocusLost) {
    releaseNotes();
    return;
  }
  if (io.KeyCtrl || io.KeyAlt) {
    return;
  }
  if (ImGui::IsKeyPressed(ImGuiKey_Z, false)) {
    octave_ = keyboard::shiftOctave(octave_, -1);
  }
  if (ImGui::IsKeyPressed(ImGuiKey_X, false)) {
    octave_ = keyboard::shiftOctave(octave_, +1);
  }
  if (ImGui::IsKeyPressed(ImGuiKey_C, false)) {
    velocity_ = keyboard::shiftVelocity(velocity_, -1);
  }
  if (ImGui::IsKeyPressed(ImGuiKey_V, false)) {
    velocity_ = keyboard::shiftVelocity(velocity_, +1);
  }
  for (const KeyMap& k : kNoteKeys) {
    int& held = heldByKey_[static_cast<unsigned char>(k.letter)];
    if (held < 0 && ImGui::IsKeyDown(k.key)) {
      if (const auto note = keyboard::noteForKey(k.letter, octave_)) {
        if (ensureAudio()) {
          session_->engine().noteOn(*note, static_cast<float>(velocity_) / 127.0f);
          held = *note;
        }
      }
    } else if (held >= 0 && !ImGui::IsKeyDown(k.key)) {
      session_->engine().noteOff(held);
      held = -1;
    }
  }
}

// --- Medição --------------------------------------------------------------------

void Studio::startMeasurement() {
  const AudioMeasureOptions& m = options_.measure;
  if (m.overrideMode) {
    settings_.audio.mode = m.mode;
  }
  if (m.overrideApi) {
    settings_.audio.api = m.api;
  }
  if (m.blockSize != 0) {
    settings_.audio.blockSize = m.blockSize;
  }
  if (m.sampleRate != 0) {
    settings_.audio.sampleRate = m.sampleRate;
  }
  edited_ = settings_;
  // Com um projeto (ex.: plugins.naar, critério 2 da etapa 3): ele toca em
  // laço do começo ao fim do último clip durante toda a medição.
  if (!options_.openFile.empty()) {
    ensureOle();
    openProjectFile(options_.openFile);
    Flicks end = 0;
    for (const model::Track& t : session_->project().tracks) {
      for (const model::Clip& c : t.clips) {
        end = std::max(end, c.end());
      }
    }
    if (!m.audible) {
      const Id master = session_->project().master.id;
      session_->edit("Medição muda", [&](model::Transaction& tx) {
        tx.track(master)->volumeDb = model::kMinVolumeDb;
      });
    }
    if (end > 0) {
      session_->setLoop({true, 0, end});
    }
    measureProject_ = session_->displayName();
  }
  Id track = kNoId;
  session_->edit("Medição", [&](model::Transaction& tx) {
    track = edits::addTrack(tx, model::TrackKind::Audio, "Medição", 0);
    if (!m.audible) {
      // Fader em silêncio: a cadeia inteira processa, nada sai no alto-falante.
      tx.track(track)->volumeDb = model::kMinVolumeDb;
    }
  });
  session_->setKeyboardTrack(track);
  const bool audioOpen = ensureAudio();
  if (!m.pluginPath.empty()) {
    ensureOle();
    std::vector<PluginDescription> list;
    std::string error;
    if (plugins::vst3::describeModule(platform::toUtf8(m.pluginPath), false, list, &error) &&
        !list.empty()) {
      measureSlot_ = session_->insertPlugin(track, 0, list.front(), &error);
    }
    if (measureSlot_ == kNoId) {
      log::error("Medição: o plugin não carregou: {}", error);
    }
  }
  session_->tick();  // grafo com o plugin
  if (!measureProject_.empty()) {
    session_->play();
  }
  if (platform::IAudioDevice* dev = device()) {
    dev->stats().reset();
  }
  measuring_ = true;
  measureEnd_ = std::chrono::steady_clock::now() + std::chrono::seconds(m.seconds);
  nextStep_ = std::chrono::steady_clock::now();
  log::info("Medição de áudio por {} s", m.seconds);
  if (!audioOpen) {
    // Sem saída (ocupada por outro programa, sem dispositivo): grava o motivo
    // e fecha já, em vez de deixar a janela aberta a medição inteira à toa.
    log::warn("Medição de áudio: o dispositivo não abriu; terminando");
    finishMeasurement(false);
  }
}

void Studio::measureStep() {
  const auto now = std::chrono::steady_clock::now();
  if (now >= measureEnd_) {
    finishMeasurement(true);
    return;
  }
  if (now < nextStep_) {
    return;
  }
  nextStep_ = now + kMeasureStep;
  // Arpejo de Dó maior e varredura do parâmetro 0: exercita as filas de
  // notas e de parâmetros enquanto o áudio roda.
  static constexpr int kArp[] = {60, 64, 67, 72, 67, 64};
  audio::Engine& engine = session_->engine();
  if (measureNote_ >= 0) {
    engine.noteOff(measureNote_);
  }
  measureNote_ = kArp[measureStep_ % 6];
  engine.noteOn(measureNote_, 0.8f);
  if (plugins::IPluginInstance* p = session_->instance(measureSlot_);
      p != nullptr && p->paramCount() > 0) {
    const plugins::ParamInfo info = p->paramInfo(0);
    p->setParam(info.id, 0.5 + 0.5 * std::sin(measureStep_ * 0.1));
  }
  ++measureStep_;
}

void Studio::finishMeasurement(bool completed) {
  measuring_ = false;
  const AudioMeasureOptions& m = options_.measure;
  const AudioPerf p = audioPerf();
  const double elapsed =
      m.seconds -
      std::chrono::duration<double>(measureEnd_ - std::chrono::steady_clock::now()).count();
  plugins::IPluginInstance* plugin =
      session_ != nullptr ? session_->instance(measureSlot_) : nullptr;
  yyjson_mut_doc* doc = yyjson_mut_doc_new(nullptr);
  yyjson_mut_val* root = yyjson_mut_obj(doc);
  yyjson_mut_doc_set_root(doc, root);
  yyjson_mut_obj_add_int(doc, root, "audio_seconds", m.seconds);
  yyjson_mut_obj_add_bool(doc, root, "audio_completed", completed);
  yyjson_mut_obj_add_real(doc, root, "audio_elapsed_seconds",
                          completed ? m.seconds : std::max(0.0, elapsed));
  yyjson_mut_obj_add_bool(doc, root, "audio_audible", m.audible);
  yyjson_mut_obj_add_bool(doc, root, "audio_running", p.running);
  yyjson_mut_obj_add_strcpy(doc, root, "audio_error",
                            audio_ != nullptr ? audio_->error().c_str() : "");
  yyjson_mut_obj_add_strcpy(doc, root, "audio_api", p.api.c_str());
  if (session_ != nullptr) {
    const audio::Engine::LoadStats ls = session_->engine().loadStats();
    yyjson_mut_obj_add_real(doc, root, "audio_load_p50_percent", ls.p50);
    yyjson_mut_obj_add_real(doc, root, "audio_load_p99_percent", ls.p99);
  }
  if (!measureProject_.empty() && session_ != nullptr) {
    // Plugins do projeto: quantos carregaram (os outros ficam com erro no slot).
    int slots = 0;
    int loaded = 0;
    for (const model::Track& t : session_->project().tracks) {
      for (const model::PluginSlot& s : t.inserts) {
        ++slots;
        loaded += session_->instance(s.id) != nullptr ? 1 : 0;
      }
    }
    yyjson_mut_obj_add_strcpy(doc, root, "audio_project", measureProject_.c_str());
    yyjson_mut_obj_add_int(doc, root, "audio_project_plugins", slots);
    yyjson_mut_obj_add_int(doc, root, "audio_project_plugins_loaded", loaded);
    yyjson_mut_obj_add_bool(doc, root, "audio_project_playing", session_->playing());
  }
  yyjson_mut_obj_add_int(doc, root, "audio_reconnects", p.reconnects);
  yyjson_mut_obj_add_strcpy(doc, root, "audio_device", p.device.c_str());
  yyjson_mut_obj_add_strcpy(doc, root, "audio_mode", p.mode.c_str());
  yyjson_mut_obj_add_strcpy(doc, root, "audio_sample_format", p.sampleFormat.c_str());
  yyjson_mut_obj_add_uint(doc, root, "audio_sample_rate", p.sampleRate);
  yyjson_mut_obj_add_uint(doc, root, "audio_period_frames", p.periodFrames);
  yyjson_mut_obj_add_uint(doc, root, "audio_buffer_frames", p.bufferFrames);
  yyjson_mut_obj_add_real(doc, root, "audio_latency_ms", p.latencyMs);
  yyjson_mut_obj_add_uint(doc, root, "audio_callbacks", p.callbacks);
  yyjson_mut_obj_add_uint(doc, root, "audio_underruns", p.underruns);
  yyjson_mut_obj_add_uint(doc, root, "audio_overloads", p.overloads);
  yyjson_mut_obj_add_real(doc, root, "audio_max_load_percent", p.maxLoadPercent);
  yyjson_mut_obj_add_uint(doc, root, "audio_nonfinite_blocks", p.nonFinite);
  yyjson_mut_obj_add_strcpy(doc, root, "plugin",
                            plugin != nullptr ? plugin->description().name.c_str() : "");
  yyjson_mut_obj_add_bool(doc, root, "plugin_crashed", plugin != nullptr && plugin->crashed());
  std::size_t len = 0;
  char* text = yyjson_mut_write(doc, YYJSON_WRITE_PRETTY_TWO_SPACES, &len);
  const fs::path out = m.out.empty() ? dataDir_ / L"medicao-audio.json" : m.out;
  if (text != nullptr) {
    platform::writeFileAtomic(out, std::string_view(text, len));
    std::free(text);
  }
  yyjson_mut_doc_free(doc);
  log::info("Medição de áudio{}: {} chamadas, {} falhas, {} sobrecargas, carga máx {:.1f}%",
            completed ? "" : " (interrompida)", p.callbacks, p.underruns, p.overloads,
            p.maxLoadPercent);
  quit_ = true;
}

// --- Testes do salvamento automático (critério 5) ---------------------------------

void Studio::testEditsStep() {
  // Uma edição por passo, como um usuário: importar, cortar, mover, volume,
  // barramento com envio, automação, fade e ganho. Depois o salvamento
  // automático e o projeto esperado em --test-ready.
  Session& s = *session_;
  const auto audioTrack = [&] {
    for (const model::Track& t : s.project().tracks) {
      if (t.kind == model::TrackKind::Audio) {
        return t.id;
      }
    }
    return kNoId;
  };
  const auto firstClip = [&] {
    const Id t = audioTrack();
    const model::Track* tr = s.project().findTrack(t);
    return tr != nullptr && !tr->clips.empty() ? tr->clips.front().id : kNoId;
  };
  switch (testStep_) {
    case 0: {
      std::string errors;
      actions::importFiles(s, editor_, {options_.testEditsMedia}, kNoId, 0, &errors);
      if (!errors.empty()) {
        log::error("--test-edits: {}", errors);
      }
      break;
    }
    case 1:
      s.locate(kFlicksPerSecond / 2);
      editor_.selectedClips = {firstClip()};
      actions::splitAtCursor(s, editor_);
      break;
    case 2: {
      const Id c = firstClip();
      s.edit("Mover", [&](model::Transaction& tx) {
        edits::moveClips(tx, std::span<const Id>(&c, 1), kFlicksPerSecond / 4, 0);
      });
      break;
    }
    case 3: {
      const Id t = audioTrack();
      s.edit("Volume", [&](model::Transaction& tx) { tx.track(t)->volumeDb = -4.5f; });
      break;
    }
    case 4: {
      const Id t = audioTrack();
      Id bus = kNoId;
      s.edit("Barramento", [&](model::Transaction& tx) {
        bus = edits::addTrack(tx, model::TrackKind::Bus, "Reverb", 1);
      });
      s.edit("Envio", [&](model::Transaction& tx) { edits::addSend(tx, t, bus); });
      break;
    }
    case 5: {
      const Id t = audioTrack();
      s.edit("Automação", [&](model::Transaction& tx) {
        const Id lane = edits::ensureLane(tx, t, model::AutomationTarget{});
        edits::setLanePoints(tx, t, lane,
                             {{0, 0.8, model::CurveShape::Linear},
                              {kFlicksPerSecond, 0.4, model::CurveShape::Smooth}});
      });
      break;
    }
    case 6: {
      const Id c = firstClip();
      s.edit("Fade", [&](model::Transaction& tx) {
        edits::setFade(tx, c, true, {kFlicksPerSecond / 10, model::CurveShape::Fast});
      });
      s.edit("Ganho", [&](model::Transaction& tx) {
        edits::setClipGain(tx, std::span<const Id>(&c, 1), -3.0f);
      });
      break;
    }
    case 7: {
      s.autosaveNow();
      const model::SerializedProject sp = model::serializeProject(s.project(), {});
      if (!options_.testReady.empty()) {
        writeJson(options_.testReady, sp.json);
      }
      log::info("--test-edits: salvamento automático gravado; esperando o processo morrer");
      break;
    }
    default:
      return;  // continua aberto até ser morto
  }
  ++testStep_;
}

void Studio::writeRecoverReport() {
  std::string report;
  const std::vector<SessionRecord> crashed = findCrashedSessions(dataDir_);
  std::string error =
      crashed.empty() ? std::string("nenhuma sessão para recuperar") : std::string();
  if (!crashed.empty() && session_->recover(crashed.front(), &error)) {
    report = model::serializeProject(session_->project(), {}).json;
  } else {
    log::error("--recover-report: {}", error);
    report = "{\"erro\":\"" + error + "\"}";
  }
  writeJson(options_.recoverReport, report);
  quit_ = true;
}

}  // namespace naar::ui
