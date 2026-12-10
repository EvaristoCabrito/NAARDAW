#include "ui/studio.h"

#include <imgui.h>
#include <ole2.h>
#include <yyjson.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <format>
#include <span>

#include "core/log.h"
#include "platform/win/files.h"
#include "platform/win/paths.h"
#include "plugins/vst3/vst3_instance.h"
#include "ui/computer_keyboard.h"

namespace naar::ui {

namespace fs = std::filesystem;
using plugins::PluginDescription;

namespace {

constexpr std::uint32_t kSampleRates[] = {0, 44100, 48000, 88200, 96000, 192000};
constexpr std::uint32_t kBlockSizes[] = {32, 64, 128, 256, 512, 1024, 2048};
constexpr auto kMeasureStep = std::chrono::milliseconds(120);

fs::path fromUtf8(const std::string& s) {
  const int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
  std::wstring w(static_cast<std::size_t>(n), L'\0');
  MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), w.data(), n);
  return fs::path(w);
}

std::string lower(std::string_view s) {
  std::string out(s);
  std::transform(out.begin(), out.end(), out.begin(),
                 [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
  return out;
}

bool contains(const std::string& haystackLower, const std::string& needleLower) {
  return needleLower.empty() || haystackLower.find(needleLower) != std::string::npos;
}

std::string sanitizeFileName(const std::string& name) {
  std::string out;
  for (const char c : name) {
    const bool ok = std::isalnum(static_cast<unsigned char>(c)) != 0 || c == '-' || c == '_';
    out += ok ? c : '_';
  }
  return out.empty() ? "plugin" : out;
}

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

const char* eventName(platform::DeviceEvent e) {
  switch (e) {
    case platform::DeviceEvent::DeviceLost:
      return "dispositivo desconectado";
    case platform::DeviceEvent::DefaultDeviceChanged:
      return "dispositivo padrão mudou";
    case platform::DeviceEvent::FormatChanged:
      return "formato mudou";
    default:
      return "nenhum";
  }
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
    OutputDebugStringA("NAAR: exceção ao encerrar a trilha de teste\n");
  }
}

void Studio::deviceNotify(void* context) {
  auto* self = static_cast<Studio*>(context);
  if (self->wake_) {
    self->wake_();
  }
}

void Studio::start(const AudioMeasureOptions& measure) {
  loadSettings(dataDir_ / L"settings.json", settings_);
  edited_ = settings_;

  scanner::ScanConfig config;
  config.cacheFile = dataDir_ / L"plugins.json";
  config.scanExe = platform::executablePath().parent_path() / L"naar-scan.exe";
  config.vst3Folders = scanner::defaultVst3Folders();
  for (const std::string& extra : settings_.extraVst3Folders) {
    config.vst3Folders.emplace_back(fromUtf8(extra));
  }
  scanner_ = std::make_unique<scanner::Scanner>(std::move(config));
  const bool cached = scanner_->loadCache();
  log::info("Cache de plugins: {}", cached ? "lido" : "ausente (primeira varredura)");
  // A abertura não varre: a conferência de módulos novos roda em segundo plano.
  scanner_->startBackground(false, [this] {
    if (wake_) {
      wake_();
    }
  });

  measure_ = measure;
  if (measure_.seconds > 0) {
    if (measure_.overrideMode) {
      settings_.audio.mode = measure_.mode;
    }
    if (measure_.blockSize != 0) {
      settings_.audio.blockSize = measure_.blockSize;
    }
    if (measure_.sampleRate != 0) {
      settings_.audio.sampleRate = measure_.sampleRate;
    }
    edited_ = settings_;
    if (!measure_.pluginPath.empty()) {
      std::vector<PluginDescription> list;
      std::string error;
      if (plugins::vst3::describeModule(platform::toUtf8(measure_.pluginPath), false, list,
                                        &error) &&
          !list.empty()) {
        loadPlugin(list.front());
      } else {
        log::error("Medição: o plugin não carregou: {}", error);
      }
    }
    if (!measure_.audible) {
      engine_.setGain(0.0f);
    }
    ensureAudio();
    if (device_ != nullptr) {
      device_->stats().reset();
    }
    measuring_ = true;
    measureEnd_ = std::chrono::steady_clock::now() + std::chrono::seconds(measure_.seconds);
    nextStep_ = std::chrono::steady_clock::now();
    log::info("Medição de áudio por {} s", measure_.seconds);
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
  editor_.close();
  if (plugin_ != nullptr) {
    removePlugin();
  }
  stopAudio();
  device_.reset();
  scanner_.reset();
  if (oleInitialized_) {
    OleUninitialize();
    oleInitialized_ = false;
  }
}

// --- Áudio ----------------------------------------------------------------

bool Studio::openAudio() {
  ensureOle();  // o WASAPI usa COM na thread da interface
  if (device_ == nullptr) {
    device_ = platform::createWasapiDevice(&Studio::deviceNotify, this);
  }
  device_->stop();
  engine_.setStreaming(false);
  device_->close();
  deviceError_.clear();
  std::string error;
  if (!device_->open(settings_.audio, &error)) {
    deviceError_ = error;
    log::error("Áudio: {}", error);
    return false;
  }
  const platform::AudioStreamFormat fmt = device_->format();
  engine_.prepare(fmt.sampleRate, fmt.maxBlock);
  if (plugin_ != nullptr) {
    preparePlugin(*plugin_);
  }
  engine_.setStreaming(true);
  if (!device_->start(&engine_, &error)) {
    engine_.setStreaming(false);
    deviceError_ = error;
    return false;
  }
  return true;
}

void Studio::stopAudio() {
  if (device_ != nullptr) {
    device_->stop();
    engine_.setStreaming(false);
    device_->close();
  }
  engine_.allNotesOff();
}

void Studio::ensureAudio() {
  audioWanted_ = true;
  if (device_ == nullptr || !device_->isRunning()) {
    openAudio();
  }
}

bool Studio::pollDevice() {
  if (device_ == nullptr) {
    return false;
  }
  const platform::DeviceEvent event = device_->takeEvent();
  if (event == platform::DeviceEvent::None) {
    return false;
  }
  log::warn("Áudio: {}; reabrindo o dispositivo", eventName(event));
  if (audioWanted_) {
    openAudio();  // para, refaz o formato e o plugin, e reinicia
  }
  return true;
}

// --- Plugin da trilha -----------------------------------------------------

bool Studio::preparePlugin(plugins::IPluginInstance& plugin) {
  double rate = 48000.0;
  int maxBlock = 1024;
  if (device_ != nullptr && device_->isOpen()) {
    rate = device_->format().sampleRate;
    maxBlock = static_cast<int>(device_->format().maxBlock);
  }
  if (!plugin.prepare(rate, maxBlock, plugins::ProcessMode::Realtime)) {
    pluginMessage_ = std::format("O plugin recusou {} Hz com bloco de {}", rate, maxBlock);
    return false;
  }
  return true;
}

void Studio::ensureOle() {
  // Plugins e seus editores usam arrastar e soltar e a área de transferência
  // (OLE). Só aqui, e não na abertura: a abertura não paga por isso.
  if (!oleInitialized_) {
    oleInitialized_ = SUCCEEDED(OleInitialize(nullptr));
  }
}

void Studio::loadPlugin(const PluginDescription& description) {
  ensureOle();
  std::string error;
  std::unique_ptr<plugins::IPluginInstance> instance =
      plugins::createPluginInstance(description, &error);
  if (instance == nullptr) {
    pluginMessage_ = "Não carregou: " + error;
    log::error("Plugin \"{}\" não carregou: {}", description.name, error);
    return;
  }
  removePlugin();
  instance->setListener(this);
  if (!audioWanted_ || device_ == nullptr || !device_->isRunning()) {
    audioWanted_ = true;
    openAudio();  // prepara a trilha com o formato do dispositivo
  }
  if (!preparePlugin(*instance)) {
    return;
  }
  engine_.setPlugin(instance.get());
  plugin_ = std::move(instance);
  pluginMessage_ = std::format("Carregado: {} ({})", plugin_->description().name,
                               plugins::formatName(plugin_->description().format));
  log::info("Trilha de teste: \"{}\" carregado", plugin_->description().name);
}

void Studio::removePlugin() {
  editor_.close();
  if (plugin_ == nullptr) {
    return;
  }
  if (!engine_.detachPlugin()) {
    // O áudio não confirmou: o plugin ainda pode estar em uso. Fica vivo.
    log::error("Plugin \"{}\" não pôde sair do áudio; ficará carregado",
               plugin_->description().name);
    static std::vector<std::unique_ptr<plugins::IPluginInstance>> stuck;
    stuck.push_back(std::move(plugin_));
    return;
  }
  while (engine_.takeRetired() != nullptr) {
  }
  plugin_->setListener(nullptr);
  plugin_->release();
  plugin_.reset();
}

void Studio::reprepare() {
  if (plugin_ == nullptr) {
    return;
  }
  if (!engine_.detachPlugin()) {
    return;
  }
  while (engine_.takeRetired() != nullptr) {
  }
  plugin_->release();
  if (preparePlugin(*plugin_)) {
    engine_.setPlugin(plugin_.get());
  }
  log::info("Plugin \"{}\" preparado de novo (latência {} amostras)", plugin_->description().name,
            plugin_->latencySamples());
}

void Studio::reloadWithState() {
  if (plugin_ == nullptr) {
    return;
  }
  const std::vector<std::uint8_t> state = plugin_->saveState();
  const PluginDescription description = plugin_->description();
  removePlugin();
  loadPlugin(description);
  if (plugin_ != nullptr) {
    const bool ok = plugin_->loadState(state);
    pluginMessage_ = ok ? std::format("Recarregado com o estado ({} bytes)", state.size())
                        : "Recarregado, mas o plugin recusou o estado";
  }
}

fs::path Studio::statePath() const {
  return dataDir_ / L"states" / (sanitizeFileName(plugin_->description().name) + ".bin");
}

void Studio::saveState() {
  if (plugin_ == nullptr) {
    return;
  }
  const std::vector<std::uint8_t> state = plugin_->saveState();
  const fs::path path = statePath();
  const bool ok =
      !state.empty() &&
      platform::writeFileAtomic(
          path, std::string_view(reinterpret_cast<const char*>(state.data()), state.size()));
  pluginMessage_ = ok ? std::format("Estado salvo: {} bytes em {}", state.size(),
                                    platform::toUtf8(path.wstring()))
                      : "Não foi possível salvar o estado";
}

void Studio::restoreState() {
  if (plugin_ == nullptr) {
    return;
  }
  const auto data = platform::readFile(statePath());
  if (!data) {
    pluginMessage_ = "Nenhum estado salvo para este plugin";
    return;
  }
  const std::span<const std::uint8_t> bytes(reinterpret_cast<const std::uint8_t*>(data->data()),
                                            data->size());
  pluginMessage_ = plugin_->loadState(bytes)
                       ? std::format("Estado restaurado ({} bytes)", data->size())
                       : "O plugin recusou o estado salvo";
}

void Studio::openEditor() {
  if (plugin_ == nullptr || editor_.isOpen()) {
    return;
  }
  const std::string title = plugin_->description().name + " — NAAR";
  if (!editor_.open(window_, plugin_.get(), title, [this] {
        if (wake_) {
          wake_();
        }
      })) {
    pluginMessage_ = "O editor não abriu";
  }
}

// --- Laço -----------------------------------------------------------------

bool Studio::wantsTimer() const {
  const bool audioRunning = device_ != nullptr && device_->isRunning();
  return plugin_ != nullptr || measuring_ || audioRunning ||
         (scanner_ != nullptr && scanner_->scanning());
}

bool Studio::idle() {
  bool changed = false;
  if (plugin_ != nullptr) {
    changed |= plugin_->idle();
  }
  if (needReload_) {
    needReload_ = false;
    needReprepare_ = false;
    reloadWithState();
    changed = true;
  }
  if (needReprepare_) {
    needReprepare_ = false;
    reprepare();
    changed = true;
  }
  changed |= pollDevice();
  if (device_ != nullptr && device_->isRunning()) {
    const auto peaks = engine_.takePeaks();
    meter_.peakLeft = std::max(peaks.peakLeft, meter_.peakLeft * 0.8f);
    meter_.peakRight = std::max(peaks.peakRight, meter_.peakRight * 0.8f);
    changed = true;
  }
  if (scanner_ != nullptr && scanner_->version() != listVersion_) {
    changed = true;
  }
  if (measuring_) {
    measureStep();
  }
  return changed;
}

AudioPerf Studio::audioPerf() const {
  AudioPerf p;
  if (device_ == nullptr || !device_->isOpen()) {
    return p;
  }
  const platform::AudioStreamFormat fmt = device_->format();
  platform::AudioDeviceStats& s = device_->stats();
  p.running = device_->isRunning();
  p.device = fmt.deviceName;
  p.mode = platform::shareModeName(fmt.mode);
  p.sampleFormat = fmt.sampleFormat;
  p.sampleRate = fmt.sampleRate;
  p.periodFrames = fmt.periodFrames;
  p.bufferFrames = fmt.bufferFrames;
  p.latencyMs = device_->latency().outputMs;
  p.loadPercent = s.loadPercent.load();
  p.maxLoadPercent = s.maxLoadPercent.load();
  p.callbacks = s.callbacks.load();
  p.underruns = s.underruns.load();
  p.overloads = s.overloads.load();
  p.nonFinite = engine_.nonFiniteBlocks();
  return p;
}

// --- Varredura ------------------------------------------------------------

void Studio::rebuildLists() {
  const std::string query = lower(search_.data());
  if (scanner_ != nullptr && scanner_->version() != listVersion_) {
    listVersion_ = scanner_->version();
    const scanner::PluginCache cache = scanner_->snapshot();
    plugins_.clear();
    problems_.clear();
    for (const scanner::ModuleEntry& m : cache.modules) {
      if (m.status == scanner::ModuleStatus::Ok) {
        plugins_.insert(plugins_.end(), m.plugins.begin(), m.plugins.end());
      } else {
        problems_.push_back(m);
      }
    }
    std::sort(plugins_.begin(), plugins_.end(),
              [](const PluginDescription& a, const PluginDescription& b) {
                return lower(a.name) < lower(b.name);
              });
    lastSearch_ = "\x01";  // força refazer o filtro
  }
  if (query == lastSearch_) {
    return;
  }
  lastSearch_ = query;
  filtered_.clear();
  for (std::size_t i = 0; i < plugins_.size(); ++i) {
    const PluginDescription& d = plugins_[i];
    if (contains(lower(d.name), query) || contains(lower(d.vendor), query) ||
        contains(lower(d.category), query)) {
      filtered_.push_back(i);
    }
  }
}

// --- Desenho --------------------------------------------------------------

void Studio::draw() {
  if (pollDevice() && wake_) {
    wake_();
  }
  rebuildLists();
  drawMenu();
  if (showBrowser_) {
    drawBrowser();
  }
  if (showTrack_) {
    drawTrack();
  }
  if (showAudio_) {
    drawAudio();
  }
  handleKeyboard();
}

void Studio::drawMenu() {
  if (!ImGui::BeginMainMenuBar()) {
    return;
  }
  if (ImGui::BeginMenu("Exibir")) {
    ImGui::Separator();
    ImGui::MenuItem("Plugins", nullptr, &showBrowser_);
    ImGui::MenuItem("Trilha de teste", nullptr, &showTrack_);
    ImGui::MenuItem("Áudio", nullptr, &showAudio_);
    ImGui::EndMenu();
  }
  ImGui::EndMainMenuBar();
}

void Studio::drawBrowser() {
  if (!ImGui::Begin("Plugins", &showBrowser_)) {
    ImGui::End();
    return;
  }
  ImGui::SetNextItemWidth(-FLT_MIN);
  ImGui::InputTextWithHint("##busca", "Buscar por nome, fabricante ou categoria", search_.data(),
                           search_.size());
  if (scanner_ != nullptr) {
    if (scanner_->scanning()) {
      ImGui::Text("Varrendo %u de %u: %s", scanner_->progressDone(), scanner_->progressTotal(),
                  scanner_->currentModule().c_str());
    } else {
      ImGui::Text("%zu plugins (%zu mostrados)", plugins_.size(), filtered_.size());
      ImGui::SameLine();
      if (ImGui::SmallButton("Procurar novos")) {
        scanner_->startBackground(false, [this] { wake_(); });
      }
      ImGui::SameLine();
      if (ImGui::SmallButton("Varrer tudo de novo")) {
        scanner_->startBackground(true, [this] { wake_(); });
      }
    }
  }
  const float problemsHeight =
      problems_.empty() ? 0.0f : ImGui::GetTextLineHeightWithSpacing() * 6.0f;
  if (ImGui::BeginTable("lista", 4,
                        ImGuiTableFlags_RowBg | ImGuiTableFlags_ScrollY |
                            ImGuiTableFlags_Resizable | ImGuiTableFlags_BordersInnerV,
                        ImVec2(0.0f, -problemsHeight))) {
    ImGui::TableSetupScrollFreeze(0, 1);
    ImGui::TableSetupColumn("Nome", ImGuiTableColumnFlags_WidthStretch, 3.0f);
    ImGui::TableSetupColumn("Fabricante", ImGuiTableColumnFlags_WidthStretch, 2.0f);
    ImGui::TableSetupColumn("Categoria", ImGuiTableColumnFlags_WidthStretch, 2.0f);
    ImGui::TableSetupColumn("Formato", ImGuiTableColumnFlags_WidthFixed);
    ImGui::TableHeadersRow();
    ImGuiListClipper clipper;
    clipper.Begin(static_cast<int>(filtered_.size()));
    while (clipper.Step()) {
      for (int row = clipper.DisplayStart; row < clipper.DisplayEnd; ++row) {
        const PluginDescription& d = plugins_[filtered_[static_cast<std::size_t>(row)]];
        ImGui::TableNextRow();
        ImGui::TableSetColumnIndex(0);
        ImGui::PushID(row);
        const bool loaded = plugin_ != nullptr && plugin_->description().id == d.id &&
                            plugin_->description().path == d.path;
        if (ImGui::Selectable(
                d.name.c_str(), loaded,
                ImGuiSelectableFlags_SpanAllColumns | ImGuiSelectableFlags_AllowDoubleClick) &&
            ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) {
          loadPlugin(d);
        }
        if (ImGui::IsItemHovered()) {
          ImGui::SetTooltip("%s\nDois cliques: carregar na trilha de teste", d.path.c_str());
        }
        ImGui::PopID();
        ImGui::TableSetColumnIndex(1);
        ImGui::TextUnformatted(d.vendor.c_str());
        ImGui::TableSetColumnIndex(2);
        ImGui::TextUnformatted(d.category.c_str());
        ImGui::TableSetColumnIndex(3);
        ImGui::TextUnformatted(plugins::formatName(d.format));
      }
    }
    ImGui::EndTable();
  }
  if (!problems_.empty()) {
    ImGui::SeparatorText("Lista de bloqueio e falhas");
    ImGui::BeginChild("problemas");
    for (std::size_t i = 0; i < problems_.size(); ++i) {
      const scanner::ModuleEntry& m = problems_[i];
      ImGui::PushID(static_cast<int>(i));
      if (ImGui::SmallButton("Tentar de novo")) {
        scanner_->forget(m.path);
        scanner_->startBackground(false, [this] { wake_(); });
      }
      ImGui::SameLine();
      ImGui::TextColored(m.status == scanner::ModuleStatus::Blocked ? ImVec4(0.95f, 0.45f, 0.35f, 1)
                                                                    : ImVec4(0.85f, 0.75f, 0.4f, 1),
                         "%s", platform::toUtf8(fromUtf8(m.path).filename().wstring()).c_str());
      ImGui::SameLine();
      ImGui::TextDisabled("%s", m.reason.c_str());
      ImGui::PopID();
    }
    ImGui::EndChild();
  }
  ImGui::End();
}

void Studio::drawTrack() {
  if (!ImGui::Begin("Trilha de teste", &showTrack_)) {
    ImGui::End();
    return;
  }
  if (plugin_ == nullptr) {
    ImGui::TextDisabled("Nenhum plugin. Dê dois cliques num plugin da lista.");
  } else {
    const PluginDescription& d = plugin_->description();
    ImGui::Text("%s", d.name.c_str());
    ImGui::SameLine();
    ImGui::TextDisabled("%s · %s · %s", d.vendor.c_str(), plugins::formatName(d.format),
                        d.isInstrument ? "instrumento" : "efeito");
    if (plugin_->crashed()) {
      ImGui::TextColored(ImVec4(0.95f, 0.4f, 0.35f, 1),
                         "O plugin caiu (exceção 0x%08X). A trilha toca silêncio.",
                         plugin_->crashCode());
    }
    ImGui::BeginDisabled(!plugin_->hasEditor() || plugin_->crashed());
    if (editor_.isOpen() ? ImGui::Button("Fechar editor") : ImGui::Button("Abrir editor")) {
      editor_.isOpen() ? editor_.close() : openEditor();
    }
    ImGui::EndDisabled();
    ImGui::SameLine();
    if (ImGui::Button("Remover")) {
      removePlugin();
      pluginMessage_.clear();
    }
    if (plugin_ != nullptr) {
      ImGui::BeginDisabled(plugin_->crashed());
      if (ImGui::Button("Salvar estado")) {
        saveState();
      }
      ImGui::SameLine();
      if (ImGui::Button("Restaurar estado")) {
        restoreState();
      }
      ImGui::SameLine();
      if (ImGui::Button("Recarregar com o estado")) {
        reloadWithState();
      }
      ImGui::EndDisabled();
    }
    if (plugin_ != nullptr) {
      const std::uint32_t tail = plugin_->tailSamples();
      ImGui::Text("Parâmetros: %u · Latência: %u amostras · Cauda: %s", plugin_->paramCount(),
                  plugin_->latencySamples(),
                  tail == 0xFFFFFFFFu ? "infinita" : std::to_string(tail).c_str());
      if (ImGui::CollapsingHeader("Parâmetros")) {
        const std::uint32_t shown = std::min<std::uint32_t>(plugin_->paramCount(), 64);
        for (std::uint32_t i = 0; i < shown; ++i) {
          const plugins::ParamInfo info = plugin_->paramInfo(i);
          if (info.readOnly) {
            continue;
          }
          auto value = static_cast<float>(plugin_->paramValue(info.id));
          const std::string text = plugin_->paramText(info.id, value);
          ImGui::PushID(static_cast<int>(info.id));
          ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x * 0.55f);
          if (ImGui::SliderFloat(info.name.c_str(), &value, 0.0f, 1.0f, text.c_str())) {
            plugin_->setParam(info.id, value);
          }
          ImGui::PopID();
        }
        if (plugin_->paramCount() > shown) {
          ImGui::TextDisabled("(mais %u no editor do plugin)", plugin_->paramCount() - shown);
        }
      }
    }
  }
  if (!pluginMessage_.empty()) {
    ImGui::TextWrapped("%s", pluginMessage_.c_str());
  }
  ImGui::SeparatorText("Teclado do computador");
  ImGui::TextWrapped(
      "A W S E D F T G Y H U J K O L P Ç tocam notas; Z/X: oitava; C/V: velocidade.");
  ImGui::Text("Oitava %d · Velocidade %d", octave_, velocity_);
  int held = 0;
  for (const int n : heldByKey_) {
    held += n >= 0 ? 1 : 0;
  }
  ImGui::SameLine();
  ImGui::TextDisabled("· %d notas presas", held);
  ImGui::End();
}

void Studio::drawAudio() {
  if (!ImGui::Begin("Áudio", &showAudio_)) {
    ImGui::End();
    return;
  }
  const bool running = device_ != nullptr && device_->isRunning();
  bool wanted = audioWanted_;
  if (ImGui::Checkbox("Áudio ligado", &wanted)) {
    audioWanted_ = wanted;
    if (wanted) {
      openAudio();
    } else {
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
  int mode = edited_.audio.mode == platform::ShareMode::Exclusive ? 1 : 0;
  ImGui::RadioButton("Compartilhado", &mode, 0);
  ImGui::SameLine();
  ImGui::RadioButton("Exclusivo", &mode, 1);
  edited_.audio.mode = mode == 1 ? platform::ShareMode::Exclusive : platform::ShareMode::Shared;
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
  if (ImGui::Button("Aplicar")) {
    settings_.audio = edited_.audio;
    saveSettings(dataDir_ / L"settings.json", settings_);
    if (audioWanted_) {
      openAudio();
    }
  }
  if (!deviceError_.empty()) {
    ImGui::TextColored(ImVec4(0.95f, 0.45f, 0.35f, 1), "%s", deviceError_.c_str());
  }
  float gain = engine_.gain();
  if (ImGui::SliderFloat("Volume", &gain, 0.0f, 1.0f, "%.2f")) {
    engine_.setGain(gain);
  }
  if (running) {
    const AudioPerf p = audioPerf();
    ImGui::Text("%s · %s · %s", p.device.c_str(), p.mode.c_str(), p.sampleFormat.c_str());
    ImGui::Text("%u Hz · período %u · buffer %u · latência %.2f ms", p.sampleRate, p.periodFrames,
                p.bufferFrames, p.latencyMs);
    ImGui::Text("Carga %.1f%% (máx %.1f%%) · falhas %llu · sobrecargas %llu", p.loadPercent,
                p.maxLoadPercent, static_cast<unsigned long long>(p.underruns),
                static_cast<unsigned long long>(p.overloads));
    ImGui::ProgressBar(std::min(meter_.peakLeft, 1.0f), ImVec2(-FLT_MIN, 0), "E");
    ImGui::ProgressBar(std::min(meter_.peakRight, 1.0f), ImVec2(-FLT_MIN, 0), "D");
    if (p.nonFinite > 0) {
      ImGui::TextColored(ImVec4(0.95f, 0.7f, 0.3f, 1),
                         "Aviso: %llu blocos com NaN ou infinito foram zerados",
                         static_cast<unsigned long long>(p.nonFinite));
    }
  } else {
    ImGui::TextDisabled("Parado. Liga sozinho ao carregar um plugin ou tocar uma tecla.");
  }
  ImGui::End();
}

void Studio::handleKeyboard() {
  ImGuiIO& io = ImGui::GetIO();
  // Sem foco na janela principal ou digitando num campo: solta tudo.
  if (io.WantTextInput || io.AppFocusLost) {
    bool any = false;
    for (int& n : heldByKey_) {
      if (n >= 0) {
        engine_.noteOff(n);
        n = -1;
        any = true;
      }
    }
    if (any && wake_) {
      wake_();
    }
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
    if (held < 0 && ImGui::IsKeyDown(k.key) && !io.KeyCtrl && !io.KeyAlt) {
      if (const auto note = keyboard::noteForKey(k.letter, octave_)) {
        ensureAudio();
        engine_.noteOn(*note, static_cast<float>(velocity_) / 127.0f);
        held = *note;
      }
    } else if (held >= 0 && !ImGui::IsKeyDown(k.key)) {
      engine_.noteOff(held);
      held = -1;
    }
  }
}

// --- Medição --------------------------------------------------------------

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
  if (measureNote_ >= 0) {
    engine_.noteOff(measureNote_);
  }
  measureNote_ = kArp[measureStep_ % 6];
  engine_.noteOn(measureNote_, 0.8f);
  if (plugin_ != nullptr && plugin_->paramCount() > 0) {
    const plugins::ParamInfo info = plugin_->paramInfo(0);
    plugin_->setParam(info.id, 0.5 + 0.5 * std::sin(measureStep_ * 0.1));
  }
  ++measureStep_;
}

void Studio::finishMeasurement(bool completed) {
  measuring_ = false;
  const AudioPerf p = audioPerf();
  const double elapsed =
      measure_.seconds -
      std::chrono::duration<double>(measureEnd_ - std::chrono::steady_clock::now()).count();
  yyjson_mut_doc* doc = yyjson_mut_doc_new(nullptr);
  yyjson_mut_val* root = yyjson_mut_obj(doc);
  yyjson_mut_doc_set_root(doc, root);
  yyjson_mut_obj_add_int(doc, root, "audio_seconds", measure_.seconds);
  yyjson_mut_obj_add_bool(doc, root, "audio_completed", completed);
  yyjson_mut_obj_add_real(doc, root, "audio_elapsed_seconds",
                          completed ? measure_.seconds : std::max(0.0, elapsed));
  yyjson_mut_obj_add_bool(doc, root, "audio_audible", measure_.audible);
  yyjson_mut_obj_add_bool(doc, root, "audio_running", p.running);
  yyjson_mut_obj_add_strcpy(doc, root, "audio_error", deviceError_.c_str());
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
                            plugin_ != nullptr ? plugin_->description().name.c_str() : "");
  yyjson_mut_obj_add_bool(doc, root, "plugin_crashed", plugin_ != nullptr && plugin_->crashed());
  std::size_t len = 0;
  char* text = yyjson_mut_write(doc, YYJSON_WRITE_PRETTY_TWO_SPACES, &len);
  const fs::path out = measure_.out.empty() ? dataDir_ / L"medicao-audio.json" : measure_.out;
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

}  // namespace naar::ui
