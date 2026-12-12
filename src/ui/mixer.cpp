#include "ui/mixer.h"

#include <imgui.h>

#include <algorithm>
#include <string>

#include "ui/edit_actions.h"
#include "ui/live_control.h"

namespace naar::ui {

namespace edits = model::edits;
using model::Id;
using model::kNoId;

namespace {

float scale() {
  return ImGui::GetFontSize() / 16.0f;
}

float meterLevel(float peak) {
  return peak <= 0.0f ? 0.0f : model::volumeToNormalized(model::gainToDb(peak));
}

}  // namespace

void drawMeter(ImDrawList* dl, ImVec2 a, ImVec2 b, const Session::Meter& m) {
  dl->AddRectFilled(a, b, IM_COL32(16, 16, 18, 255));
  const float clipH = 4.0f * scale();
  const float w = (b.x - a.x - 1.0f) / 2.0f;
  const float h = b.y - a.y - clipH - 1.0f;
  const float zeroDb = model::volumeToNormalized(0.0f);
  for (int ch = 0; ch < 2; ++ch) {
    const float level = std::min(1.0f, meterLevel(ch == 0 ? m.left : m.right));
    const float x0 = a.x + static_cast<float>(ch) * (w + 1.0f);
    const float top = b.y - level * h;
    const float green = b.y - std::min(level, zeroDb * 0.9f) * h;
    dl->AddRectFilled(ImVec2(x0, green), ImVec2(x0 + w, b.y), IM_COL32(70, 200, 110, 255));
    if (top < green) {
      dl->AddRectFilled(ImVec2(x0, top), ImVec2(x0 + w, green), IM_COL32(230, 200, 60, 255));
    }
  }
  dl->AddRectFilled(a, ImVec2(b.x, a.y + clipH),
                    m.clipped ? IM_COL32(240, 60, 50, 255) : IM_COL32(50, 30, 30, 255));
  // Marca de 0 dB.
  const float y0 = b.y - zeroDb * h;
  dl->AddLine(ImVec2(a.x, y0), ImVec2(b.x, y0), IM_COL32(200, 200, 210, 120));
}

void MixerView::draw(Session& s, EditorState& e, bool* open) {
  if (!ImGui::Begin("Mixer", open, ImGuiWindowFlags_HorizontalScrollbar)) {
    ImGui::End();
    return;
  }
  for (const model::Track& t : s.project().tracks) {
    if (t.kind == model::TrackKind::Audio || t.kind == model::TrackKind::Bus) {
      strip(s, e, t, false);
      ImGui::SameLine();
    }
  }
  strip(s, e, s.project().master, true);
  ImGui::End();
}

void MixerView::strip(Session& s, EditorState& e, const model::Track& t, bool master) {
  const float k = scale();
  const float width = 96.0f * k;
  const Id id = t.id;
  ImGui::PushID(static_cast<int>(id));
  const bool selected = e.selectedTrack == id;
  if (selected) {
    ImGui::PushStyleColor(ImGuiCol_ChildBg, IM_COL32(44, 46, 58, 255));
  }
  ImGui::BeginChild("strip", ImVec2(width, 0.0f), ImGuiChildFlags_Borders);
  if (selected) {
    ImGui::PopStyleColor();
  }
  // Nome (selecionar).
  if (ImGui::Selectable(t.name.empty() ? "Master" : t.name.c_str(), selected)) {
    e.selectedTrack = id;
  }
  if (t.kind == model::TrackKind::Bus) {
    ImGui::TextDisabled("barramento");
  }
  // Inserts.
  const float rowW = ImGui::GetContentRegionAvail().x;
  for (const model::PluginSlot& slot : t.inserts) {
    ImGui::PushID(static_cast<int>(slot.id));
    const std::string err = s.slotError(slot.id);
    if (!err.empty()) {
      ImGui::PushStyleColor(ImGuiCol_Text, IM_COL32(240, 120, 100, 255));
    } else if (slot.bypass) {
      ImGui::PushStyleColor(ImGuiCol_Text, IM_COL32(130, 130, 140, 255));
    }
    if (ImGui::Button(slot.name.c_str(), ImVec2(rowW, 0))) {
      s.editorOpen(slot.id) ? s.closeEditor(slot.id) : s.openEditor(slot.id);
    }
    if (!err.empty() || slot.bypass) {
      ImGui::PopStyleColor();
    }
    if (ImGui::IsItemHovered()) {
      ImGui::SetTooltip("%s%s%s", slot.name.c_str(), slot.bypass ? " (desligado)" : "",
                        err.empty() ? "" : ("\n" + err).c_str());
    }
    if (ImGui::BeginPopupContextItem("slot")) {
      if (ImGui::MenuItem("Desligar", nullptr, slot.bypass)) {
        const Id sid = slot.id;
        const bool b = !slot.bypass;
        s.edit("Desligar plugin",
               [&](model::Transaction& tx) { edits::setPluginBypass(tx, id, sid, b); });
      }
      if (ImGui::MenuItem("Remover")) {
        s.removePlugin(id, slot.id);
      }
      ImGui::EndPopup();
    }
    ImGui::PopID();
  }
  ImGui::PushStyleColor(ImGuiCol_Button, IM_COL32(40, 40, 46, 255));
  ImGui::Button("+ plugin", ImVec2(rowW, 0));
  ImGui::PopStyleColor();
  if (ImGui::IsItemHovered()) {
    ImGui::SetTooltip("Arraste um plugin do navegador para cá");
  }
  if (ImGui::BeginDragDropTarget()) {
    if (const ImGuiPayload* p = ImGui::AcceptDragDropPayload(kDragPlugin)) {
      if (onPluginDrop) {
        onPluginDrop(*static_cast<const int*>(p->Data), id);
      }
    }
    ImGui::EndDragDropTarget();
  }
  // Envios.
  for (const model::Send& send : t.sends) {
    const model::Track* bus = s.project().findTrack(send.target);
    ImGui::PushID(static_cast<int>(send.id));
    float level = 0.0f;
    ImGui::SetNextItemWidth(rowW);
    const std::string fmt =
        (bus != nullptr ? bus->name : std::string("?")) + (send.preFader ? " (pré)" : "");
    const LiveEdit le = liveControl(
        "##send", model::volumeToNormalized(send.levelDb), &level, [&](const char* l, float* v) {
          return ImGui::SliderFloat(l, v, 0.0f, 1.0f, fmt.c_str(), ImGuiSliderFlags_NoInput);
        });
    applySendLevel(s, id, send.id, le, level);
    if (ImGui::IsItemHovered()) {
      ImGui::SetTooltip("Envio para %s: %s", bus != nullptr ? bus->name.c_str() : "?",
                        formatDb(model::normalizedToVolume(level)).c_str());
    }
    ImGui::PopID();
  }
  // Pan.
  if (!master) {
    float pan = 0.0f;
    ImGui::SetNextItemWidth(rowW);
    const LiveEdit le = liveControl("##pan", t.pan, &pan, [&](const char* l, float* v) {
      const int pct = static_cast<int>(std::lround(*v * 100.0f));
      const std::string text =
          pct == 0 ? "C" : (pct < 0 ? "E " : "D ") + std::to_string(std::abs(pct));
      return ImGui::SliderFloat(l, v, -1.0f, 1.0f, text.c_str(), ImGuiSliderFlags_NoInput);
    });
    if (resetClicked()) {
      applyPan(s, id, LiveEdit::Committed, 0.0f);
    } else {
      applyPan(s, id, le, pan);
    }
  }
  // Fader e medidor.
  // dB, mudo/solo e saída abaixo do fader.
  const float buttonsH = ImGui::GetFrameHeightWithSpacing() * (master ? 2.0f : 3.0f) +
                         ImGui::GetStyle().WindowPadding.y;
  const float faderH = std::max(80.0f * k, ImGui::GetContentRegionAvail().y - buttonsH);
  const float faderW = 28.0f * k;
  float vol = 0.0f;
  const LiveEdit le = liveControl("##vol", model::volumeToNormalized(t.volumeDb), &vol,
                                  [&](const char* l, float* v) {
                                    return ImGui::VSliderFloat(l, ImVec2(faderW, faderH), v, 0.0f,
                                                               1.0f, "", ImGuiSliderFlags_NoInput);
                                  });
  if (resetClicked()) {
    applyVolume(s, id, LiveEdit::Committed, model::volumeToNormalized(0.0f));
  } else {
    applyVolume(s, id, le, vol);
  }
  ImGui::SameLine();
  const ImVec2 mp = ImGui::GetCursorScreenPos();
  const float meterW = std::min(18.0f * k, rowW - faderW - ImGui::GetStyle().ItemSpacing.x);
  ImGui::InvisibleButton("##meter", ImVec2(meterW, faderH));
  if (ImGui::IsItemClicked()) {
    s.resetClip(id);
  }
  drawMeter(ImGui::GetWindowDrawList(), mp, ImVec2(mp.x + meterW, mp.y + faderH), s.meter(id));
  ImGui::TextUnformatted(formatDb(model::normalizedToVolume(vol)).c_str());
  // Mudo e solo.
  const float bw = (rowW - ImGui::GetStyle().ItemSpacing.x) / 2.0f;
  const auto toggle = [&](const char* label, bool on, ImU32 color) {
    if (on) {
      ImGui::PushStyleColor(ImGuiCol_Button, color);
    }
    const bool clicked = ImGui::Button(label, ImVec2(bw, 0));
    if (on) {
      ImGui::PopStyleColor();
    }
    return clicked;
  };
  if (toggle("M", t.mute, IM_COL32(200, 120, 40, 255))) {
    actions::toggleMute(s, id);
  }
  if (!master) {
    ImGui::SameLine();
    if (toggle("S", t.solo, IM_COL32(200, 180, 40, 255))) {
      actions::toggleSolo(s, id);
    }
    // Saída.
    const model::Track* out = s.project().findTrack(t.output);
    ImGui::SetNextItemWidth(rowW);
    if (ImGui::BeginCombo("##out", out != nullptr ? out->name.c_str() : "Master")) {
      if (ImGui::Selectable("Master", t.output == kNoId)) {
        s.edit("Saída", [&](model::Transaction& tx) { edits::setOutput(tx, id, kNoId); });
      }
      for (const model::Track& bus : s.project().tracks) {
        if (bus.kind != model::TrackKind::Bus || bus.id == id) {
          continue;
        }
        const bool cycle = edits::wouldCreateCycle(s.project(), id, bus.id);
        ImGui::BeginDisabled(cycle);
        if (ImGui::Selectable(bus.name.c_str(), t.output == bus.id)) {
          const Id b = bus.id;
          s.edit("Saída", [&](model::Transaction& tx) { edits::setOutput(tx, id, b); });
        }
        ImGui::EndDisabled();
      }
      ImGui::EndCombo();
    }
  }
  ImGui::EndChild();
  ImGui::PopID();
}

}  // namespace naar::ui
