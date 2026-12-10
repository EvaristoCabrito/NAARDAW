#include "ui/app.h"

#include <imgui.h>

namespace naar::ui {
namespace {

constexpr float kBaseFontSize = 16.0f;

double toMiB(std::uint64_t bytes) {
  return static_cast<double>(bytes) / (1024.0 * 1024.0);
}

}  // namespace

void App::applyStyle(float dpiScale) {
  ImGuiStyle style;  // valores padrão, sem escala acumulada
  ImGui::StyleColorsDark(&style);
  style.WindowRounding = 4.0f;
  style.FrameRounding = 3.0f;
  style.GrabRounding = 3.0f;
  style.TabRounding = 3.0f;
  style.WindowBorderSize = 1.0f;
  style.FramePadding = ImVec2(6.0f, 4.0f);
  style.ItemSpacing = ImVec2(8.0f, 5.0f);

  ImVec4* c = style.Colors;
  c[ImGuiCol_WindowBg] = ImVec4(0.11f, 0.11f, 0.12f, 1.0f);
  c[ImGuiCol_ChildBg] = ImVec4(0.11f, 0.11f, 0.12f, 1.0f);
  c[ImGuiCol_PopupBg] = ImVec4(0.13f, 0.13f, 0.14f, 1.0f);
  c[ImGuiCol_MenuBarBg] = ImVec4(0.09f, 0.09f, 0.10f, 1.0f);
  c[ImGuiCol_TitleBg] = ImVec4(0.09f, 0.09f, 0.10f, 1.0f);
  c[ImGuiCol_TitleBgActive] = ImVec4(0.13f, 0.13f, 0.15f, 1.0f);
  c[ImGuiCol_DockingEmptyBg] = ImVec4(0.08f, 0.08f, 0.09f, 1.0f);
  c[ImGuiCol_Header] = ImVec4(0.20f, 0.22f, 0.26f, 1.0f);
  c[ImGuiCol_HeaderHovered] = ImVec4(0.26f, 0.29f, 0.35f, 1.0f);
  c[ImGuiCol_Tab] = ImVec4(0.14f, 0.14f, 0.16f, 1.0f);
  c[ImGuiCol_TabSelected] = ImVec4(0.22f, 0.24f, 0.29f, 1.0f);

  style.ScaleAllSizes(dpiScale);
  style.FontSizeBase = kBaseFontSize;
  style.FontScaleDpi = dpiScale;
  ImGui::GetStyle() = style;
}

void App::drawFrame(const PerfStats& stats) {
  if (ImGui::Shortcut(ImGuiMod_Ctrl | ImGuiMod_Shift | ImGuiKey_P, ImGuiInputFlags_RouteGlobal)) {
    perfPanelVisible_ = !perfPanelVisible_;
  }
  drawMenuBar();
  ImGui::DockSpaceOverViewport(0, ImGui::GetMainViewport());
  if (perfPanelVisible_) {
    drawPerfPanel(stats);
  }
}

void App::drawMenuBar() {
  if (!ImGui::BeginMainMenuBar()) {
    return;
  }
  if (ImGui::BeginMenu("Arquivo")) {
    if (ImGui::MenuItem("Sair", "Alt+F4")) {
      quitRequested_ = true;
    }
    ImGui::EndMenu();
  }
  if (ImGui::BeginMenu("Exibir")) {
    ImGui::MenuItem("Painel de desempenho", "Ctrl+Shift+P", &perfPanelVisible_);
    ImGui::EndMenu();
  }
  ImGui::EndMainMenuBar();
}

void App::drawPerfPanel(const PerfStats& s) {
  ImGui::SetNextWindowSize(ImVec2(380.0f * ImGui::GetStyle().FontScaleDpi, 0.0f),
                           ImGuiCond_FirstUseEver);
  if (!ImGui::Begin("Desempenho", &perfPanelVisible_)) {
    ImGui::End();
    return;
  }
  if (ImGui::BeginTable("perf", 2, ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingStretchProp)) {
    // Começa uma linha: rótulo na coluna 0, valor (escrito a seguir) na 1.
    auto label = [](const char* text) {
      ImGui::TableNextRow();
      ImGui::TableSetColumnIndex(0);
      ImGui::TextUnformatted(text);
      ImGui::TableSetColumnIndex(1);
    };
    auto section = [](const char* text) {
      ImGui::TableNextRow();
      ImGui::TableSetColumnIndex(0);
      ImGui::TextDisabled("%s", text);
    };

    section("Interface");
    label("Quadro (CPU) último");
    ImGui::Text("%.2f ms", s.frameCpuMsLast);
    label("Quadro (CPU) p50 / máx");
    ImGui::Text("%.2f / %.2f ms", s.frameCpuMsP50, s.frameCpuMsMax);
    label("Quadros desenhados");
    ImGui::Text("%llu", static_cast<unsigned long long>(s.framesDrawn));

    section("Processo");
    label("CPU (máquina / 1 núcleo)");
    if (s.cpuValid) {
      ImGui::Text("%.3f%% / %.2f%%", s.cpuPercentOfMachine, s.cpuPercentOfOneCore);
    } else {
      ImGui::TextUnformatted("medindo...");
    }
    label("RAM (conjunto de trabalho)");
    ImGui::Text("%.1f MB", toMiB(s.workingSetBytes));
    label("RAM (privada)");
    ImGui::Text("%.1f MB", toMiB(s.privateBytes));
    label("VRAM em uso / orçamento");
    ImGui::Text("%.1f / %.0f MB", toMiB(s.vramUsageBytes), toMiB(s.vramBudgetBytes));
    label("GPU");
    ImGui::TextUnformatted(s.gpuName.c_str());
    label("Log: registros perdidos");
    ImGui::Text("%llu", static_cast<unsigned long long>(s.logDropped));

    section("Áudio");
    if (s.audioRunning) {
      label("Dispositivo");
      ImGui::Text("%s (%s, %s)", s.audioDevice.c_str(), s.audioMode.c_str(),
                  s.audioSampleFormat.c_str());
      label("Taxa / período / latência");
      ImGui::Text("%u Hz / %u / %.2f ms", s.audioSampleRate, s.audioPeriodFrames, s.audioLatencyMs);
      label("Carga do callback (atual / máx)");
      ImGui::Text("%.1f%% / %.1f%%", s.audioLoadPercent, s.audioMaxLoadPercent);
      label("Falhas / sobrecargas");
      ImGui::Text("%llu / %llu", static_cast<unsigned long long>(s.audioUnderruns),
                  static_cast<unsigned long long>(s.audioOverloads));
      label("Chamadas do callback");
      ImGui::Text("%llu", static_cast<unsigned long long>(s.audioCallbacks));
    } else {
      label("Estado");
      ImGui::TextUnformatted("parado");
    }
    ImGui::EndTable();
  }
  ImGui::End();
}

}  // namespace naar::ui
