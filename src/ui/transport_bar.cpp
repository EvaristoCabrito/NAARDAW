#include "ui/transport_bar.h"

#include <imgui.h>

#include <format>

#include "model/edits.h"
#include "ui/live_control.h"

namespace naar::ui {

void TransportBar::draw(Session& s, EditorState& e, const TransportStatus& st) {
  (void)e;
  const ImGuiWindowFlags flags = ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse |
                                 ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoCollapse;
  if (!ImGui::Begin("Transporte", nullptr, flags)) {
    ImGui::End();
    return;
  }
  const float k = ImGui::GetFontSize() / 16.0f;
  const ImVec2 big(44.0f * k, 0.0f);
  const bool playing = s.playing();
  if (playing) {
    ImGui::PushStyleColor(ImGuiCol_Button, IM_COL32(50, 120, 70, 255));
  }
  if (ImGui::Button(playing ? "Tocando" : "Tocar", ImVec2(70.0f * k, 0))) {
    s.togglePlay();
  }
  if (playing) {
    ImGui::PopStyleColor();
  }
  ImGui::SameLine();
  if (ImGui::Button("Parar", big)) {
    if (playing) {
      s.stop();
    } else {
      s.locate(0);  // parado: volta ao início
    }
  }
  ImGui::SameLine();
  const bool recording = s.recording();
  ImGui::PushStyleColor(ImGuiCol_Button,
                        recording ? IM_COL32(200, 40, 40, 255) : IM_COL32(110, 40, 40, 255));
  if (ImGui::Button(recording ? "Gravando" : "Gravar", ImVec2(70.0f * k, 0))) {
    if (recording) {
      s.stop();
    } else if (s.record(&recordError_)) {
      recordError_.clear();
    }
  }
  ImGui::PopStyleColor();
  if (ImGui::IsItemHovered()) {
    ImGui::SetTooltip("%s", recordError_.empty()
                                ? "Grava nas trilhas armadas (R) a partir do cursor"
                                : recordError_.c_str());
  }
  if (!recordError_.empty() && !recording) {
    ImGui::SameLine();
    ImGui::TextColored(ImVec4(0.95f, 0.5f, 0.4f, 1), "!");
    if (ImGui::IsItemHovered()) {
      ImGui::SetTooltip("%s", recordError_.c_str());
    }
  }
  ImGui::SameLine();
  Session::Loop loop = s.loop();
  const bool canLoop = loop.end > loop.start;
  if (loop.enabled) {
    ImGui::PushStyleColor(ImGuiCol_Button, IM_COL32(60, 100, 170, 255));
  }
  ImGui::BeginDisabled(!canLoop);
  if (ImGui::Button("Loop", big)) {
    loop.enabled = !loop.enabled;
    s.setLoop(loop);
  }
  ImGui::EndDisabled();
  if (loop.enabled) {
    ImGui::PopStyleColor();
  }
  if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
    ImGui::SetTooltip(canLoop ? "Liga e desliga o loop" : "Shift + arrastar na régua marca o loop");
  }
  ImGui::SameLine();
  bool metro = s.metronome();
  if (ImGui::Checkbox("Metrônomo", &metro)) {
    s.setMetronome(metro);
  }

  // Posição.
  const Flicks pos = s.position();
  const model::TempoMap& tempo = s.project().settings.tempo;
  ImGui::SameLine(0.0f, 24.0f * k);
  ImGui::PushFont(nullptr, ImGui::GetFontSize() * 1.35f);
  ImGui::TextUnformatted(formatTime(pos).c_str());
  ImGui::SameLine(0.0f, 16.0f * k);
  ImGui::TextColored(ImVec4(0.65f, 0.8f, 1.0f, 1.0f), "%s", formatBars(tempo, pos).c_str());
  ImGui::PopFont();

  // Andamento e compasso (o primeiro ponto do mapa).
  const model::TempoPoint& tp = tempo.points.front();
  ImGui::SameLine(0.0f, 24.0f * k);
  ImGui::SetNextItemWidth(80.0f * k);
  float bpm = 0.0f;
  const LiveEdit le =
      liveControl("BPM", static_cast<float>(tp.bpm), &bpm, [](const char* l, float* v) {
        return ImGui::DragFloat(l, v, 0.1f, 20.0f, 400.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
      });
  if (le == LiveEdit::Committed) {
    const int num = tp.numerator;
    const int den = tp.denominator;
    s.edit("Andamento", [&](model::Transaction& tx) {
      model::edits::setTempoPoint(tx, 0, static_cast<double>(bpm), num, den);
    });
  }
  ImGui::SameLine();
  ImGui::SetNextItemWidth(90.0f * k);
  const std::string sig = std::format("{}/{}", tp.numerator, tp.denominator);
  if (ImGui::BeginCombo("##compasso", sig.c_str())) {
    static constexpr int kSigs[][2] = {{2, 4}, {3, 4}, {4, 4}, {5, 4}, {6, 8}, {7, 8}, {12, 8}};
    for (const auto& sg : kSigs) {
      const std::string label = std::format("{}/{}", sg[0], sg[1]);
      if (ImGui::Selectable(label.c_str(), sg[0] == tp.numerator && sg[1] == tp.denominator)) {
        const int num = sg[0];
        const int den = sg[1];
        const double bpmNow = tp.bpm;
        s.edit("Compasso", [&](model::Transaction& tx) {
          model::edits::setTempoPoint(tx, 0, bpmNow, num, den);
        });
      }
    }
    ImGui::EndCombo();
  }

  // Teclado musical.
  if (st.musicalKeyboard != nullptr) {
    ImGui::SameLine(0.0f, 24.0f * k);
    ImGui::Checkbox("Teclado musical", st.musicalKeyboard);
    if (ImGui::IsItemHovered()) {
      ImGui::SetTooltip(
          "Ligado: A W S E D F T G Y H U J K O L P Ç tocam notas na trilha marcada; "
          "Z/X oitava, C/V velocidade.\nOs atalhos de uma letra ficam desligados.");
    }
    if (*st.musicalKeyboard) {
      ImGui::SameLine();
      ImGui::TextDisabled("oitava %d", st.octave);
    }
  }

  // Estado do áudio.
  ImGui::SameLine(0.0f, 24.0f * k);
  if (st.audioWaiting) {
    ImGui::TextColored(ImVec4(0.95f, 0.8f, 0.4f, 1), "Áudio: aguardando o dispositivo");
    if (ImGui::IsItemHovered()) {
      ImGui::SetTooltip("O dispositivo de áudio caiu. Ao reconectar, o som volta sozinho.");
    }
  } else if (!st.audioError.empty()) {
    ImGui::TextColored(ImVec4(0.95f, 0.45f, 0.4f, 1), "Áudio: %s", st.audioError.c_str());
  } else if (st.audioRunning) {
    const float load = st.audioLoadPercent;
    const ImVec4 color = load < 50.0f   ? ImVec4(0.6f, 0.85f, 0.6f, 1)
                         : load < 80.0f ? ImVec4(0.95f, 0.8f, 0.4f, 1)
                                        : ImVec4(0.95f, 0.45f, 0.4f, 1);
    ImGui::TextColored(color, "CPU %.0f%%", load);
    if (ImGui::IsItemHovered()) {
      ImGui::SetTooltip("Carga do callback de áudio (tempo de processamento / duração do bloco)");
    }
  } else {
    ImGui::TextDisabled("Áudio parado");
  }
  if (s.waitingForDisk()) {
    ImGui::SameLine();
    ImGui::TextColored(ImVec4(0.95f, 0.8f, 0.4f, 1), "carregando do disco...");
  }
  if (st.video) {
    ImGui::SameLine(0.0f, 16.0f * k);
    if (st.droppedFrames > 0) {
      ImGui::TextColored(ImVec4(0.95f, 0.6f, 0.3f, 1), "quadros perdidos: %llu",
                         static_cast<unsigned long long>(st.droppedFrames));
    } else {
      ImGui::TextDisabled("quadros perdidos: 0");
    }
  }
  const std::uint64_t underruns = s.engine().diskUnderruns();
  if (underruns > 0) {
    ImGui::SameLine();
    ImGui::TextColored(ImVec4(0.95f, 0.6f, 0.3f, 1), "disco atrasou %llu vez(es)",
                       static_cast<unsigned long long>(underruns));
  }
  ImGui::End();
}

}  // namespace naar::ui
