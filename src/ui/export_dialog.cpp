#include "ui/export_dialog.h"

#include <imgui.h>
#include <shellapi.h>
#include <shlobj.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <format>

#include "platform/win/file_dialog.h"
#include "platform/win/paths.h"

namespace naar::ui {

namespace fs = std::filesystem;

namespace {

struct RateChoice {
  const char* name;
  Rational rate;
};
constexpr std::array<RateChoice, 9> kRates{{
    {"A do projeto", {0, 1}},
    {"23,976", frame_rates::k23_976},
    {"24", frame_rates::k24},
    {"25", frame_rates::k25},
    {"29,97", frame_rates::k29_97},
    {"30", frame_rates::k30},
    {"50", frame_rates::k50},
    {"59,94", frame_rates::k59_94},
    {"60", frame_rates::k60},
}};

fs::path documentsFolder() {
  PWSTR path = nullptr;
  fs::path out;
  if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_Documents, 0, nullptr, &path))) {
    out = path;
  }
  CoTaskMemFree(path);
  return out;
}

std::string duration(double seconds) {
  const long long s = std::llround(seconds);
  return std::format("{}:{:02}", s / 60, s % 60);
}

}  // namespace

void ExportDialog::open(const Session& session) {
  if (session.exporting() || active()) {
    return;
  }
  if (!encoders_.valid()) {
    // O teste dos codificadores leva até um segundo: fora da thread da interface.
    encoders_ = std::async(std::launch::async, [] { return &render::detectEncoders(); }).share();
  }
  const fs::path& project = session.file();
  const fs::path folder = project.empty() ? documentsFolder() : project.parent_path();
  const std::wstring name = project.empty() ? L"Sem título" : project.stem().wstring();
  file_ = folder / (name + platform::fromUtf8(render::presetInfo(preset_).extension));
  const model::ProjectSettings& ps = session.project().settings;
  width_ = ps.width;
  height_ = ps.height;
  error_.clear();
  result_.clear();
  showOptions_ = true;
  openPopup_ = true;
}

void ExportDialog::setPreset(render::Preset p) {
  preset_ = p;
  file_.replace_extension(platform::fromUtf8(render::presetInfo(p).extension));
}

bool ExportDialog::presetAvailable(render::Preset p, std::string* why) const {
  if (p != render::Preset::WebH264 && p != render::Preset::WebHevc) {
    return true;
  }
  if (!encoders_.valid() ||
      encoders_.wait_for(std::chrono::seconds(0)) != std::future_status::ready) {
    *why = "Procurando os codificadores da máquina...";
    return false;
  }
  const render::EncoderSupport& e = *encoders_.get();
  const bool ok = !(p == render::Preset::WebH264 ? e.h264 : e.hevc).name.empty();
  if (!ok) {
    *why = p == render::Preset::WebH264 ? "Nenhum codificador H.264 funciona nesta máquina."
                                        : "Nenhum codificador HEVC funciona nesta máquina.";
  }
  return ok;
}

bool ExportDialog::rangeOf(const Session& session, const EditorState& editor, Range range,
                           Flicks* start, Flicks* end) const {
  switch (range) {
    case Range::Project:
      *start = 0;
      *end = session.project().endTime();
      break;
    case Range::Loop:
      *start = session.loop().start;
      *end = session.loop().end;
      break;
    case Range::Selection:
      *start = INT64_MAX;
      *end = 0;
      for (const model::Id id : editor.selectedClips) {
        if (const model::Clip* c = session.project().clip(id)) {
          *start = std::min(*start, c->start);
          *end = std::max(*end, c->end());
        }
      }
      break;
  }
  return *end > *start;
}

void ExportDialog::chooseFile(HWND owner) {
  const render::PresetInfo& p = render::presetInfo(preset_);
  const std::wstring ext = platform::fromUtf8(p.extension + 1);
  const std::vector<platform::FileFilter> filters = {
      {platform::fromUtf8(p.name), L"*" + platform::fromUtf8(p.extension)}};
  if (const auto chosen = platform::saveFileDialog(owner, L"Exportar", filters, ext, file_)) {
    file_ = *chosen;
  }
}

void ExportDialog::draw(Session& session, const EditorState& editor) {
  if (openPopup_) {
    ImGui::OpenPopup("Exportar");
    openPopup_ = false;
  }
  if (showOptions_) {
    drawOptions(session, editor);
  }
  if (showProgress_) {
    drawProgress(session);
  }
}

void ExportDialog::drawOptions(Session& session, const EditorState& editor) {
  bool keepOpen = true;
  if (!ImGui::BeginPopupModal("Exportar", &keepOpen, ImGuiWindowFlags_AlwaysAutoResize)) {
    if (!ImGui::IsPopupOpen("Exportar")) {
      showOptions_ = false;
    }
    return;
  }
  const render::PresetInfo& info = render::presetInfo(preset_);
  ImGui::SetNextItemWidth(260.0f);
  if (ImGui::BeginCombo("Predefinição", info.name)) {
    for (const render::PresetInfo& p : render::presets()) {
      std::string why;
      const bool ok = presetAvailable(p.id, &why);
      ImGui::BeginDisabled(!ok);
      if (ImGui::Selectable(p.name, p.id == preset_)) {
        setPreset(p.id);
      }
      ImGui::EndDisabled();
      if (!ok && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
        ImGui::SetTooltip("%s", why.c_str());
      }
    }
    ImGui::EndCombo();
  }
  std::string why;
  const bool available = presetAvailable(preset_, &why);
  if (preset_ == render::Preset::WebH264 || preset_ == render::Preset::WebHevc) {
    if (available) {
      const render::EncoderChoice& e =
          preset_ == render::Preset::WebH264 ? encoders_.get()->h264 : encoders_.get()->hevc;
      ImGui::TextDisabled("Codificador: %s (%s)", e.name.c_str(),
                          e.hardware ? "placa de vídeo" : "Media Foundation do Windows");
    } else {
      ImGui::TextDisabled("%s", why.c_str());
    }
  }

  ImGui::SeparatorText("Arquivo");
  const std::string path = platform::toUtf8(file_.wstring());
  ImGui::PushTextWrapPos(480.0f);
  ImGui::TextUnformatted(path.c_str());
  ImGui::PopTextWrapPos();
  if (preset_ == render::Preset::Stems) {
    ImGui::TextDisabled("Um arquivo por trilha ou barramento: \"%s - 01 Trilha.wav\"...",
                        platform::toUtf8(file_.stem().wstring()).c_str());
  }
  if (ImGui::Button("Escolher...")) {
    wantFile_ = true;
  }

  ImGui::SeparatorText("Intervalo");
  Flicks a = 0;
  Flicks b = 0;
  const auto radio = [&](const char* label, Range r) {
    const bool usable = rangeOf(session, editor, r, &a, &b);
    ImGui::BeginDisabled(!usable);
    if (ImGui::RadioButton(label, range_ == r)) {
      range_ = r;
    }
    ImGui::EndDisabled();
    if (!usable && range_ == r) {
      range_ = Range::Project;
    }
  };
  radio("Projeto inteiro", Range::Project);
  ImGui::SameLine();
  radio("Região de loop", Range::Loop);
  ImGui::SameLine();
  radio("Seleção", Range::Selection);

  if (info.video) {
    ImGui::SeparatorText("Vídeo");
    const model::ProjectSettings& ps = session.project().settings;
    const std::string sizeLabel = std::format("Tamanho do projeto ({}x{})", ps.width, ps.height);
    ImGui::Checkbox(sizeLabel.c_str(), &projectSize_);
    if (!projectSize_) {
      ImGui::SetNextItemWidth(120.0f);
      ImGui::InputInt("Largura", &width_, 2, 64);
      ImGui::SameLine();
      ImGui::SetNextItemWidth(120.0f);
      ImGui::InputInt("Altura", &height_, 2, 64);
      width_ = std::clamp(width_, 16, 8192);
      height_ = std::clamp(height_, 16, 8192);
    }
    ImGui::SetNextItemWidth(160.0f);
    if (ImGui::BeginCombo("Quadros por segundo",
                          kRates[static_cast<std::size_t>(rateIndex_)].name)) {
      for (std::size_t i = 0; i < kRates.size(); ++i) {
        if (ImGui::Selectable(kRates[i].name, rateIndex_ == static_cast<int>(i))) {
          rateIndex_ = static_cast<int>(i);
        }
      }
      ImGui::EndCombo();
    }
  }
  if (preset_ == render::Preset::AudioWav) {
    ImGui::SeparatorText("Áudio");
    static constexpr const char* kBits[] = {"16 bits (dither TPDF)", "24 bits", "32 bits float"};
    ImGui::SetNextItemWidth(200.0f);
    ImGui::Combo("Amostra", &wavBits_, kBits, 3);
  }
  ImGui::SeparatorText("Fim");
  ImGui::SetNextItemWidth(200.0f);
  ImGui::SliderFloat("Cauda (s)", &tailSeconds_, 0.0f, 30.0f, "%.1f");
  static constexpr const char* kAfter[] = {"Nada", "Abrir a pasta", "Tocar no player padrão"};
  auto after = static_cast<int>(after_);
  ImGui::SetNextItemWidth(200.0f);
  if (ImGui::Combo("Ao terminar", &after, kAfter, 3)) {
    after_ = static_cast<After>(after);
  }
  if (!error_.empty()) {
    ImGui::TextColored(ImVec4(0.95f, 0.45f, 0.4f, 1.0f), "%s", error_.c_str());
  }
  ImGui::Separator();
  ImGui::BeginDisabled(!available);
  // Enter exporta, a não ser que um campo esteja sendo editado.
  const bool enter = available && !ImGui::IsAnyItemActive() &&
                     (ImGui::IsKeyPressed(ImGuiKey_Enter, false) ||
                      ImGui::IsKeyPressed(ImGuiKey_KeypadEnter, false));
  if (ImGui::Button("Exportar") || enter) {
    render::ExportSettings s;
    s.preset = preset_;
    s.output = file_;
    rangeOf(session, editor, range_, &s.start, &s.end);
    s.tail = static_cast<Flicks>(static_cast<double>(tailSeconds_) * kFlicksPerSecond);
    if (info.video && !projectSize_) {
      s.width = width_;
      s.height = height_;
    }
    s.frameRate = kRates[static_cast<std::size_t>(rateIndex_)].rate;
    s.wav = wavBits_ == 0   ? render::WavFormat::Pcm16
            : wavBits_ == 2 ? render::WavFormat::Float32
                            : render::WavFormat::Pcm24;
    std::string error;
    if (session.startExport(s, &error)) {
      showOptions_ = false;
      showProgress_ = true;
      result_.clear();
      ImGui::CloseCurrentPopup();
    } else {
      error_ = error;
    }
  }
  ImGui::EndDisabled();
  ImGui::SameLine();
  if (ImGui::Button("Cancelar") || !keepOpen) {
    showOptions_ = false;
    ImGui::CloseCurrentPopup();
  }
  ImGui::EndPopup();
}

void ExportDialog::drawProgress(Session& session) {
  if (!ImGui::IsPopupOpen("Exportando")) {
    ImGui::OpenPopup("Exportando");
  }
  if (!ImGui::BeginPopupModal("Exportando", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
    return;
  }
  if (session.exporting()) {
    const render::Exporter::Progress p = session.exportProgress();
    ImGui::ProgressBar(static_cast<float>(p.fraction), ImVec2(420.0f, 0.0f));
    ImGui::Text("Passou %s", duration(p.elapsedSeconds).c_str());
    if (p.remainingSeconds >= 0.0) {
      ImGui::SameLine();
      ImGui::Text(" ·  falta %s", duration(p.remainingSeconds).c_str());
    }
    if (ImGui::Button("Cancelar")) {
      session.cancelExport();
    }
  } else {
    if (const std::optional<render::Exporter::Result> r = session.takeExportResult()) {
      finished(*r);
    }
    ImGui::PushTextWrapPos(420.0f);
    ImGui::TextUnformatted(result_.c_str());
    ImGui::PopTextWrapPos();
    if (ImGui::Button("OK") || ImGui::IsKeyPressed(ImGuiKey_Enter)) {
      showProgress_ = false;
      ImGui::CloseCurrentPopup();
    }
  }
  ImGui::EndPopup();
}

void ExportDialog::finished(const render::Exporter::Result& r) {
  if (r.cancelled) {
    result_ = "Exportação cancelada.";
    return;
  }
  if (!r.ok) {
    result_ = "A exportação falhou: " + r.error;
    return;
  }
  result_ = std::format("Pronto em {} ({:.1f}x o tempo real).", duration(r.seconds),
                        r.seconds > 0.0 ? r.mediaSeconds / r.seconds : 0.0);
  if (r.files.empty()) {
    return;
  }
  const fs::path& first = r.files.front();
  if (after_ == After::OpenFolder) {
    const std::wstring args = L"/select,\"" + first.wstring() + L"\"";
    ShellExecuteW(nullptr, L"open", L"explorer.exe", args.c_str(), nullptr, SW_SHOWNORMAL);
  } else if (after_ == After::Play) {
    ShellExecuteW(nullptr, L"open", first.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
  }
}

}  // namespace naar::ui
