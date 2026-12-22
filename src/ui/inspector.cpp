#include "ui/inspector.h"

#include <imgui.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <format>
#include <string>

#include "platform/win/paths.h"
#include "ui/edit_actions.h"
#include "ui/generic_editor.h"
#include "ui/live_control.h"

namespace naar::ui {

namespace edits = model::edits;
using model::Id;
using model::kNoId;

namespace {

std::string lower(std::string_view s) {
  std::string out(s);
  std::transform(out.begin(), out.end(), out.begin(),
                 [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
  return out;
}

double ms(Flicks t) {
  return static_cast<double>(t) * 1000.0 / static_cast<double>(kFlicksPerSecond);
}
Flicks fromMs(double v) {
  return static_cast<Flicks>(std::llround(v * static_cast<double>(kFlicksPerSecond) / 1000.0));
}

std::string targetName(Session& s, const model::Track& t, const model::AutomationTarget& target) {
  switch (target.kind) {
    case model::AutomationTargetKind::Volume:
      return "Volume";
    case model::AutomationTargetKind::Pan:
      return "Pan";
    case model::AutomationTargetKind::Opacity:
      return "Opacidade";
    case model::AutomationTargetKind::OfxParam:
      return target.name;
    case model::AutomationTargetKind::PluginParam:
      break;
  }
  std::string plugin = "?";
  for (const model::PluginSlot& slot : t.inserts) {
    if (slot.id == target.slot) {
      plugin = slot.name;
    }
  }
  std::string param = std::to_string(target.param);
  if (plugins::IPluginInstance* p = s.instance(target.slot)) {
    for (std::uint32_t i = 0; i < p->paramCount(); ++i) {
      const plugins::ParamInfo info = p->paramInfo(i);
      if (info.id == target.param) {
        param = info.name;
        break;
      }
    }
  }
  return plugin + ": " + param;
}

bool curveCombo(const char* label, model::CurveShape* shape) {
  bool changed = false;
  if (ImGui::BeginCombo(label, model::curveName(*shape))) {
    for (const model::CurveShape c : {model::CurveShape::Linear, model::CurveShape::Smooth,
                                      model::CurveShape::Fast, model::CurveShape::Slow}) {
      if (ImGui::Selectable(model::curveName(c), c == *shape)) {
        *shape = c;
        changed = true;
      }
    }
    ImGui::EndCombo();
  }
  return changed;
}

}  // namespace

void InspectorView::draw(Session& s, EditorState& e,
                         const std::vector<plugins::PluginDescription>& plugins,
                         const std::vector<ofx::PluginInfo>& effects, bool* open) {
  genericWindows(s);
  if (!ImGui::Begin("Inspetor", open)) {
    ImGui::End();
    return;
  }
  e.prune(s.project());
  // Controles com 55% da largura: o rótulo cabe à direita.
  ImGui::PushItemWidth(ImGui::GetContentRegionAvail().x * 0.55f);
  if (!e.selectedClips.empty()) {
    clipPanel(s, e, effects);
    ImGui::Spacing();
  }
  if (s.project().findTrack(e.selectedTrack) != nullptr) {
    trackPanel(s, e, plugins, effects);
  } else if (e.selectedClips.empty()) {
    ImGui::TextDisabled("Selecione um clip ou uma trilha.");
  }
  ImGui::PopItemWidth();
  ImGui::End();
}

void InspectorView::videoOverlay(Session& s, const EditorState& e, float x, float y, float w,
                                 float h) {
  if (e.selectedClips.size() != 1) {
    return;
  }
  const model::Clip* c = s.project().clip(e.selectedClips.front());
  if (c != nullptr &&
      (c->kind == model::ClipKind::Video || c->kind == model::ClipKind::Generator)) {
    video_.overlay(s, *c, x, y, w, h);
  }
}

void InspectorView::clipPanel(Session& s, EditorState& e,
                              const std::vector<ofx::PluginInfo>& effects) {
  const model::Clip* c = s.project().clip(e.selectedClips.front());
  if (c == nullptr) {
    return;
  }
  ImGui::SeparatorText(e.selectedClips.size() > 1
                           ? std::format("{} clips", e.selectedClips.size()).c_str()
                           : "Clip");
  const model::Media* m = s.project().findMedia(c->media);
  if (m != nullptr) {
    ImGui::TextWrapped(
        "%s", platform::toUtf8(platform::fromUtf8Path(m->path).filename().wstring()).c_str());
    if (ImGui::IsItemHovered()) {
      ImGui::SetTooltip("%s", m->path.c_str());
    }
    if (const model::MediaStream* st = m->clipStream(*c)) {
      if (c->kind == model::ClipKind::Video) {
        ImGui::TextDisabled("%d x %d · %.3f qps", st->width, st->height,
                            st->frameRate.den > 0 ? static_cast<double>(st->frameRate.num) /
                                                        static_cast<double>(st->frameRate.den)
                                                  : 0.0);
      } else {
        ImGui::TextDisabled("%d Hz · %d canais", st->sampleRate, st->channels);
      }
    }
    if (!s.mediaOnline(c->media)) {
      ImGui::TextColored(ImVec4(0.95f, 0.45f, 0.4f, 1), "Mídia offline");
    }
  }
  const model::TempoMap& tempo = s.project().settings.tempo;
  ImGui::Text("Início %s (%s)", formatTime(c->start).c_str(), formatBars(tempo, c->start).c_str());
  ImGui::Text("Duração %s", formatTime(c->length).c_str());
  if (c->linkGroup != kNoId) {
    ImGui::TextDisabled("Vinculado (grupo %llu)", static_cast<unsigned long long>(c->linkGroup));
  }
  if (c->kind == model::ClipKind::Midi) {
    // Ganho e fades não valem para clip MIDI: o volume é o da trilha e a
    // velocidade de cada nota.
    ImGui::Text("Clip MIDI · %zu notas", c->notes.size());
    if (ImGui::Button("Abrir no editor de notas")) {
      e.openNotes(c->id);
    }
    return;
  }
  if (c->kind == model::ClipKind::Video || c->kind == model::ClipKind::Generator) {
    if (c->linkGroup != kNoId) {
      if (ImGui::Button("Desvincular do áudio")) {
        actions::unlinkSelection(s, e);
      }
    } else if (c->kind == model::ClipKind::Video && e.selectedClips.size() > 1 &&
               ImGui::Button("Vincular a seleção")) {
      actions::linkSelection(s, e);
    }
    video_.draw(s, e, *c, effects);
    return;
  }

  // Ganho (vale para toda a seleção; grava ao soltar).
  float gain = 0.0f;
  const LiveEdit lg = liveControl("Ganho", c->gainDb, &gain, [&](const char* l, float* v) {
    return ImGui::SliderFloat(l, v, -48.0f, 24.0f, "%.1f dB", ImGuiSliderFlags_AlwaysClamp);
  });
  if (resetClicked()) {
    gain = 0.0f;
  }
  if (lg == LiveEdit::Committed || resetClicked()) {
    const std::vector<Id> sel = e.selectedClips;
    s.edit("Ganho do clip", [&](model::Transaction& tx) { edits::setClipGain(tx, sel, gain); });
  }

  // Fades.
  const Id clipId = c->id;
  for (const bool in : {true, false}) {
    ImGui::PushID(in ? "in" : "out");
    const model::Fade& f = in ? c->fadeIn : c->fadeOut;
    const model::Fade& other = in ? c->fadeOut : c->fadeIn;
    float len = static_cast<float>(ms(f.length));
    const float maxLen = static_cast<float>(ms(c->length - other.length));
    ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x * 0.27f);
    const LiveEdit le = liveControl("##len", len, &len, [&](const char* l, float* v) {
      return ImGui::DragFloat(l, v, 2.0f, 0.0f, maxLen, "%.0f ms", ImGuiSliderFlags_AlwaysClamp);
    });
    if (le == LiveEdit::Committed) {
      const model::Fade nf{std::clamp<Flicks>(fromMs(len), 0, c->length - other.length), f.curve};
      s.edit("Fade", [&](model::Transaction& tx) { edits::setFade(tx, clipId, in, nf); });
    }
    ImGui::SameLine();
    ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x * 0.38f);
    model::CurveShape shape = f.curve;
    if (curveCombo("##curva", &shape)) {
      const model::Fade nf{f.length, shape};
      s.edit("Curva do fade", [&](model::Transaction& tx) { edits::setFade(tx, clipId, in, nf); });
    }
    ImGui::SameLine();
    ImGui::TextUnformatted(in ? "Entrada" : "Saída");
    ImGui::PopID();
  }
}

void InspectorView::trackPanel(Session& s, EditorState& e,
                               const std::vector<plugins::PluginDescription>& plugins,
                               const std::vector<ofx::PluginInfo>& effects) {
  const model::Track& t = *s.project().findTrack(e.selectedTrack);
  const bool master = t.kind == model::TrackKind::Master;
  const Id id = t.id;
  ImGui::SeparatorText(master ? "Master" : model::trackKindName(t.kind));
  if (t.kind == model::TrackKind::Video) {
    // Clip gerador (plugin OFX no contexto de gerador) no cursor.
    video_.generatorButton(s, e, id, effects);
  }
  if (!master) {
    if (nameTrack_ != id || !ImGui::IsWindowFocused(ImGuiFocusedFlags_ChildWindows)) {
      std::snprintf(name_.data(), name_.size(), "%s", t.name.c_str());
      nameTrack_ = id;
    }
    ImGui::InputText("Nome", name_.data(), name_.size());
    if (ImGui::IsItemDeactivatedAfterEdit() && t.name != name_.data()) {
      const std::string name = name_.data();
      s.edit("Renomear", [&](model::Transaction& tx) {
        if (model::Track* tr = tx.track(id)) {
          tr->name = name;
        }
      });
    }
  }
  float vol = 0.0f;
  const LiveEdit lv = liveControl(
      "Volume", model::volumeToNormalized(t.volumeDb), &vol, [&](const char* l, float* v) {
        const std::string text = formatDb(model::normalizedToVolume(*v));
        return ImGui::SliderFloat(l, v, 0.0f, 1.0f, text.c_str(), ImGuiSliderFlags_NoInput);
      });
  if (resetClicked()) {
    applyVolume(s, id, LiveEdit::Committed, model::volumeToNormalized(0.0f));
  } else {
    applyVolume(s, id, lv, vol);
  }
  if (!master) {
    float pan = 0.0f;
    const LiveEdit lp = liveControl("Pan", t.pan, &pan, [&](const char* l, float* v) {
      return ImGui::SliderFloat(l, v, -1.0f, 1.0f, "%.2f", ImGuiSliderFlags_NoInput);
    });
    if (resetClicked()) {
      applyPan(s, id, LiveEdit::Committed, 0.0f);
    } else {
      applyPan(s, id, lp, pan);
    }
  }
  const Session::Meter m = s.meter(id);
  ImGui::Text("Pico E %s · D %s", formatDb(model::gainToDb(m.left)).c_str(),
              formatDb(model::gainToDb(m.right)).c_str());
  if (t.kind == model::TrackKind::Audio) {
    inputPanel(s, t);
  }
  insertsPanel(s, t, plugins);
  midiPanel(s, t);
  polyModPanel(s, t);
  if (!master) {
    sendsPanel(s, t);
  }
  automationPanel(s, e, t);
}

void InspectorView::inputPanel(Session& s, const model::Track& t) {
  ImGui::SeparatorText("Entrada");
  // Com o áudio parado a lista vai até 2 canais; a entrada real pode ter mais.
  const int channels = std::max(s.inputChannels(), 2);
  const auto label = [](const model::TrackInput& in) {
    if (in.kind == model::InputKind::Midi) {
      return std::string("MIDI (teclado e controladores)");
    }
    if (in.kind != model::InputKind::Audio) {
      return std::string("Nenhuma");
    }
    return in.stereo ? std::format("Entradas {}-{} (estéreo)", in.channel + 1, in.channel + 2)
                     : std::format("Entrada {} (mono)", in.channel + 1);
  };
  const Id id = t.id;
  const auto choose = [&](model::TrackInput in) {
    s.edit("Entrada da trilha",
           [&](model::Transaction& tx) { model::edits::setTrackInput(tx, id, in); });
  };
  if (ImGui::BeginCombo("Fonte##entrada", label(t.input).c_str())) {
    if (ImGui::Selectable("Nenhuma", t.input.kind == model::InputKind::None)) {
      choose({});
    }
    const model::TrackInput midi{model::InputKind::Midi, 0, false};
    if (ImGui::Selectable(label(midi).c_str(), t.input.kind == model::InputKind::Midi)) {
      choose(midi);
    }
    for (int c = 0; c + 1 < channels; c += 2) {
      const model::TrackInput in{model::InputKind::Audio, c, true};
      if (ImGui::Selectable(label(in).c_str(), t.input == in)) {
        choose(in);
      }
    }
    for (int c = 0; c < channels; ++c) {
      const model::TrackInput in{model::InputKind::Audio, c, false};
      if (ImGui::Selectable(label(in).c_str(), t.input == in)) {
        choose(in);
      }
    }
    ImGui::EndCombo();
  }
  bool armed = t.armed;
  if (ImGui::Checkbox("Armada (R)", &armed)) {
    actions::toggleArm(s, id);
  }
  ImGui::SameLine();
  bool monitor = t.monitor;
  if (ImGui::Checkbox("Monitorar (I)", &monitor)) {
    actions::toggleMonitor(s, id);
  }
  if (t.input.kind == model::InputKind::Midi) {
    ImGui::TextDisabled("Grava as notas tocadas num clip MIDI.");
  } else if (s.inputChannels() == 0) {
    ImGui::TextDisabled("Escolha a entrada no painel Áudio.");
  }
}

void InspectorView::insertsPanel(Session& s, const model::Track& t,
                                 const std::vector<plugins::PluginDescription>& plugins) {
  const Id id = t.id;
  ImGui::SeparatorText("Inserts");
  for (std::size_t i = 0; i < t.inserts.size(); ++i) {
    const model::PluginSlot& slot = t.inserts[i];
    const Id sid = slot.id;
    ImGui::PushID(static_cast<int>(sid));
    bool on = !slot.bypass;
    if (ImGui::Checkbox("##on", &on)) {
      s.edit("Desligar plugin",
             [&](model::Transaction& tx) { edits::setPluginBypass(tx, id, sid, !on); });
    }
    ImGui::SameLine();
    // Sem interface própria, dois cliques abrem o editor genérico.
    plugins::IPluginInstance* live = s.instance(sid);
    const bool generic = live != nullptr && !live->hasEditor();
    const bool open = generic ? genericOpen(sid) : s.editorOpen(sid);
    if (ImGui::Selectable(
            slot.name.c_str(), open, ImGuiSelectableFlags_AllowDoubleClick,
            ImVec2(ImGui::GetContentRegionAvail().x - 90.0f * ImGui::GetFontSize() / 16.0f, 0)) &&
        ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) {
      if (generic) {
        toggleGeneric(sid, slot.name);
      } else {
        open ? s.closeEditor(sid) : s.openEditor(sid);
      }
    }
    if (ImGui::IsItemHovered()) {
      ImGui::SetTooltip("%s · %s%s\nDois cliques: editor · Botão direito: opções",
                        slot.vendor.c_str(), slot.path.c_str(),
                        s.slot32Bit(sid) ? "\nPlugin de 32 bits, isolado em naar-plughost32.exe"
                        : s.slotSandboxed(sid) ? "\nIsolado em naar-plughost.exe"
                                               : "");
    }
    if (ImGui::BeginPopupContextItem("opcoes")) {
      // Um plugin de 32 bits só roda isolado: a opção fica marcada e travada.
      bool isolated = s.slotSandboxed(sid);
      if (ImGui::MenuItem("Isolado", nullptr, &isolated, !s.slot32Bit(sid))) {
        s.setSandboxed(id, sid, isolated);
      }
      ImGui::EndPopup();
    }
    ImGui::SameLine();
    ImGui::BeginDisabled(i == 0);
    if (ImGui::ArrowButton("##up", ImGuiDir_Up)) {
      s.edit("Mover plugin",
             [&](model::Transaction& tx) { edits::movePlugin(tx, id, sid, i - 1); });
    }
    ImGui::EndDisabled();
    ImGui::SameLine();
    ImGui::BeginDisabled(i + 1 == t.inserts.size());
    if (ImGui::ArrowButton("##down", ImGuiDir_Down)) {
      s.edit("Mover plugin",
             [&](model::Transaction& tx) { edits::movePlugin(tx, id, sid, i + 1); });
    }
    ImGui::EndDisabled();
    ImGui::SameLine();
    if (ImGui::SmallButton("x")) {
      s.removePlugin(id, sid);
      ImGui::PopID();
      return;  // a lista mudou
    }
    const std::string err = s.slotError(sid);
    if (!err.empty()) {
      ImGui::TextColored(ImVec4(0.95f, 0.45f, 0.4f, 1), "%s", err.c_str());
      if (s.slotCrashed(sid)) {
        ImGui::SameLine();
        if (ImGui::SmallButton("Recarregar")) {
          s.reloadPlugin(sid);
        }
        if (ImGui::IsItemHovered()) {
          ImGui::SetTooltip("Abre o plugin de novo com o último estado salvo no projeto");
        }
      }
    } else if (plugins::IPluginInstance* p = s.instance(sid)) {
      if (p->latencySamples() > 0) {
        ImGui::SameLine();
        ImGui::TextDisabled("%u amostras", p->latencySamples());
      }
    }
    ImGui::PopID();
  }
  if (ImGui::Button("+ Plugin")) {
    pluginSearch_.fill('\0');
    ImGui::OpenPopup("add_plugin");
  }
  if (ImGui::BeginDragDropTarget()) {
    if (const ImGuiPayload* p = ImGui::AcceptDragDropPayload(kDragPlugin)) {
      if (onPluginDrop) {
        onPluginDrop(*static_cast<const int*>(p->Data), id);
      }
    }
    ImGui::EndDragDropTarget();
  }
  ImGui::SameLine();
  ImGui::TextDisabled("ou arraste do navegador");
  if (ImGui::BeginPopup("add_plugin")) {
    if (ImGui::IsWindowAppearing()) {
      ImGui::SetKeyboardFocusHere();
    }
    ImGui::InputTextWithHint("##busca", "Buscar", pluginSearch_.data(), pluginSearch_.size());
    const std::string q = lower(pluginSearch_.data());
    ImGui::BeginChild("lista", ImVec2(320.0f * ImGui::GetFontSize() / 16.0f,
                                      240.0f * ImGui::GetFontSize() / 16.0f));
    for (const plugins::PluginDescription& d : plugins) {
      if (!q.empty() && lower(d.name).find(q) == std::string::npos &&
          lower(d.vendor).find(q) == std::string::npos) {
        continue;
      }
      ImGui::PushID(d.id.c_str());
      ImGui::PushID(static_cast<int>(d.format));
      if (ImGui::Selectable(d.name.c_str())) {
        if (onInsertPlugin) {
          onInsertPlugin(d, id);
        }
        ImGui::CloseCurrentPopup();
      }
      ImGui::SameLine();
      ImGui::TextDisabled("%s · %s", d.vendor.c_str(), plugins::formatName(d.format));
      ImGui::PopID();
      ImGui::PopID();
    }
    ImGui::EndChild();
    ImGui::EndPopup();
  }
}

void InspectorView::sendsPanel(Session& s, const model::Track& t) {
  const Id id = t.id;
  ImGui::SeparatorText("Envios");
  for (const model::Send& send : t.sends) {
    const model::Track* bus = s.project().findTrack(send.target);
    const Id sid = send.id;
    ImGui::PushID(static_cast<int>(sid));
    float level = 0.0f;
    ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x * 0.5f);
    const LiveEdit le = liveControl(
        "##nivel", model::volumeToNormalized(send.levelDb), &level, [&](const char* l, float* v) {
          const std::string text = formatDb(model::normalizedToVolume(*v));
          return ImGui::SliderFloat(l, v, 0.0f, 1.0f, text.c_str(), ImGuiSliderFlags_NoInput);
        });
    applySendLevel(s, id, sid, le, level);
    ImGui::SameLine();
    bool pre = send.preFader;
    if (ImGui::Checkbox("pré", &pre)) {
      s.edit("Envio pré/pós", [&](model::Transaction& tx) {
        if (model::Track* tr = tx.track(id)) {
          for (model::Send& sd : tr->sends) {
            if (sd.id == sid) {
              sd.preFader = pre;
            }
          }
        }
      });
    }
    ImGui::SameLine();
    ImGui::TextUnformatted(bus != nullptr ? bus->name.c_str() : "?");
    ImGui::SameLine();
    if (ImGui::SmallButton("x")) {
      s.edit("Remover envio", [&](model::Transaction& tx) { edits::removeSend(tx, id, sid); });
      ImGui::PopID();
      return;
    }
    ImGui::PopID();
  }
  if (ImGui::BeginCombo("##novo_envio", "Novo envio para...", ImGuiComboFlags_NoArrowButton)) {
    bool any = false;
    for (const model::Track& bus : s.project().tracks) {
      if (bus.kind != model::TrackKind::Bus || bus.id == id) {
        continue;
      }
      any = true;
      const bool cycle = edits::wouldCreateCycle(s.project(), id, bus.id);
      ImGui::BeginDisabled(cycle);
      if (ImGui::Selectable(bus.name.c_str())) {
        const Id b = bus.id;
        s.edit("Novo envio", [&](model::Transaction& tx) { edits::addSend(tx, id, b); });
      }
      ImGui::EndDisabled();
    }
    if (!any) {
      ImGui::TextDisabled("Crie um barramento primeiro");
    }
    ImGui::EndCombo();
  }
}

void InspectorView::automationPanel(Session& s, EditorState& e, const model::Track& t) {
  const Id id = t.id;
  ImGui::SeparatorText("Automação");
  // Os modos na ordem de model::AutomationMode.
  constexpr const char* kModes[] = {"Desligada", "Ler", "Escrever", "Toque", "Trava"};
  for (const model::AutomationLane& lane : t.automation) {
    const Id lid = lane.id;
    ImGui::PushID(static_cast<int>(lid));
    const auto modeIndex = static_cast<std::size_t>(lane.mode);
    ImGui::SetNextItemWidth(92.0f * ImGui::GetFontSize() / 16.0f);
    if (ImGui::BeginCombo("##modo", kModes[modeIndex])) {
      for (std::size_t m = 0; m < std::size(kModes); ++m) {
        if (ImGui::Selectable(kModes[m], m == modeIndex)) {
          const auto mode = static_cast<model::AutomationMode>(m);
          s.edit("Modo da automação",
                 [&](model::Transaction& tx) { edits::setLaneMode(tx, id, lid, mode); });
        }
      }
      ImGui::EndCombo();
    }
    if (ImGui::IsItemHovered()) {
      ImGui::SetTooltip(
          "Ler: toca a curva. Escrever: grava do play ao stop.\n"
          "Toque: grava enquanto o controle está pego e volta à curva ao soltar.\n"
          "Trava: grava do primeiro toque até o stop. Gravando: %s",
          s.automationWriting(id, lane.target) ? "sim" : "não");
    }
    ImGui::SameLine();
    const bool editing = e.autoTrack == id && e.autoTarget == lane.target;
    const std::string label =
        std::format("{} ({} pontos)", targetName(s, t, lane.target), lane.points.size());
    if (ImGui::Selectable(
            label.c_str(), editing, ImGuiSelectableFlags_None,
            ImVec2(ImGui::GetContentRegionAvail().x - 30.0f * ImGui::GetFontSize() / 16.0f, 0))) {
      e.autoTrack = editing ? kNoId : id;
      e.autoTarget = lane.target;
    }
    ImGui::SameLine();
    if (ImGui::SmallButton("x")) {
      if (editing) {
        e.autoTrack = kNoId;
      }
      s.edit("Apagar automação", [&](model::Transaction& tx) { edits::removeLane(tx, id, lid); });
      ImGui::PopID();
      return;
    }
    ImGui::PopID();
  }
  if (ImGui::Button("Volume")) {
    e.autoTrack = id;
    e.autoTarget = {model::AutomationTargetKind::Volume, kNoId, 0, {}};
  }
  if (t.kind != model::TrackKind::Master) {
    ImGui::SameLine();
    if (ImGui::Button("Pan")) {
      e.autoTrack = id;
      e.autoTarget = {model::AutomationTargetKind::Pan, kNoId, 0, {}};
    }
  }
  ImGui::SameLine();
  if (ImGui::Button("Parâmetro...")) {
    paramSearch_.fill('\0');
    ImGui::OpenPopup("param");
  }
  ImGui::TextDisabled("Clique na trilha para pôr pontos; botão direito apaga.");
  if (ImGui::BeginPopup("param")) {
    ImGui::InputTextWithHint("##busca", "Buscar parâmetro", paramSearch_.data(),
                             paramSearch_.size());
    const std::string q = lower(paramSearch_.data());
    ImGui::BeginChild("lista", ImVec2(340.0f * ImGui::GetFontSize() / 16.0f,
                                      260.0f * ImGui::GetFontSize() / 16.0f));
    bool any = false;
    for (const model::PluginSlot& slot : t.inserts) {
      plugins::IPluginInstance* p = s.instance(slot.id);
      if (p == nullptr) {
        continue;
      }
      any = true;
      ImGui::SeparatorText(slot.name.c_str());
      for (std::uint32_t i = 0; i < p->paramCount(); ++i) {
        const plugins::ParamInfo info = p->paramInfo(i);
        if (info.readOnly || (!q.empty() && lower(info.name).find(q) == std::string::npos)) {
          continue;
        }
        ImGui::PushID(static_cast<int>(slot.id));
        ImGui::PushID(static_cast<int>(info.id));
        if (ImGui::Selectable(info.name.c_str())) {
          e.autoTrack = id;
          e.autoTarget = {model::AutomationTargetKind::PluginParam, slot.id, info.id, {}};
          ImGui::CloseCurrentPopup();
        }
        ImGui::PopID();
        ImGui::PopID();
      }
    }
    if (!any) {
      ImGui::TextDisabled("Nenhum plugin carregado nesta trilha");
    }
    ImGui::EndChild();
    ImGui::EndPopup();
  }
}

namespace {

std::string paramName(const plugins::IPluginInstance& p, std::uint32_t id) {
  for (std::uint32_t i = 0; i < p.paramCount(); ++i) {
    const plugins::ParamInfo info = p.paramInfo(i);
    if (info.id == id) {
      return info.name;
    }
  }
  return std::format("parâmetro {}", id);
}

std::string channelText(int channel) {
  return channel < 0 ? std::string("qualquer canal") : std::format("canal {}", channel + 1);
}

}  // namespace

void InspectorView::midiPanel(Session& s, const model::Track& t) {
  if (t.inserts.empty()) {
    return;
  }
  const Id id = t.id;
  ImGui::SeparatorText("Controladores MIDI");
  bool any = false;
  for (const model::PluginSlot& slot : t.inserts) {
    const plugins::IPluginInstance* p = s.instance(slot.id);
    for (std::size_t i = 0; i < slot.midi.size(); ++i) {
      const model::MidiControl& m = slot.midi[i];
      any = true;
      ImGui::PushID(static_cast<int>(slot.id));
      ImGui::PushID(static_cast<int>(i));
      const std::string param =
          p != nullptr ? paramName(*p, m.param) : std::format("parâmetro {}", m.param);
      ImGui::Text("CC %d, %s -> %s: %s", m.controller, channelText(m.channel).c_str(),
                  slot.name.c_str(), param.c_str());
      ImGui::SameLine();
      if (ImGui::SmallButton("x")) {
        const Id sid = slot.id;
        s.edit("Apagar controlador MIDI",
               [&](model::Transaction& tx) { edits::removeMidiControl(tx, id, sid, i); });
        ImGui::PopID();
        ImGui::PopID();
        return;  // a lista mudou
      }
      ImGui::PopID();
      ImGui::PopID();
    }
  }
  if (!any) {
    ImGui::TextDisabled("Nenhum controlador ligado a parâmetros.");
  }
  if (ImGui::Button("Aprender...")) {
    learn_ = {};
    learn_.controllerMark = s.engine().lastController();
    editMarks_.clear();
    for (const model::PluginSlot& slot : t.inserts) {
      const plugins::IPluginInstance* p = s.instance(slot.id);
      editMarks_.emplace_back(slot.id, p != nullptr ? p->lastEdit() : 0);
    }
    learnSearch_.fill('\0');
    if (onLearnStart) {
      onLearnStart();
    }
    ImGui::OpenPopup("aprender");
  }
  learnPopup(s, t);
}

// Modulação polifônica (etapa 9): a expressão de cada nota modula, só nela,
// um parâmetro do instrumento que aceite isso (CLAP).
bool InspectorView::genericOpen(model::Id slot) const {
  return std::any_of(generic_.begin(), generic_.end(),
                     [&](const auto& g) { return g.first == slot; });
}

void InspectorView::toggleGeneric(model::Id slot, const std::string& name) {
  if (genericOpen(slot)) {
    std::erase_if(generic_, [&](const auto& g) { return g.first == slot; });
  } else {
    generic_.emplace_back(slot, name);
  }
}

void InspectorView::genericWindows(Session& s) {
  // Fecha a janela de um slot que sumiu ou caiu.
  std::erase_if(generic_, [&](const auto& g) { return s.instance(g.first) == nullptr; });
  model::Id closed = model::kNoId;
  for (const auto& [slot, name] : generic_) {
    plugins::IPluginInstance* p = s.instance(slot);
    bool open = true;
    const std::string title = std::format("{} — parâmetros###generico{}", name, slot);
    ImGui::SetNextWindowSize(ImVec2(360.0f * ImGui::GetFontSize() / 16.0f, 0.0f),
                             ImGuiCond_FirstUseEver);
    if (ImGui::Begin(title.c_str(), &open, ImGuiWindowFlags_NoSavedSettings)) {
      ImGui::PushItemWidth(ImGui::GetContentRegionAvail().x * 0.6f);
      genericEditor(*p);
      ImGui::PopItemWidth();
    }
    ImGui::End();
    if (!open) {
      closed = slot;
    }
  }
  std::erase_if(generic_, [&](const auto& g) { return g.first == closed; });
}

void InspectorView::polyModPanel(Session& s, const model::Track& t) {
  bool header = false;
  for (const model::PluginSlot& slot : t.inserts) {
    const plugins::IPluginInstance* p = s.instance(slot.id);
    if (p == nullptr || !p->description().isInstrument) {
      continue;
    }
    std::vector<plugins::ParamInfo> poly;
    for (std::uint32_t i = 0; i < p->paramCount(); ++i) {
      plugins::ParamInfo info = p->paramInfo(i);
      if (info.polyphonic) {
        poly.push_back(std::move(info));
      }
    }
    if (poly.empty() && slot.polyMods.empty()) {
      continue;
    }
    if (!header) {
      ImGui::SeparatorText("Modulação por nota");
      header = true;
    }
    ImGui::PushID(static_cast<int>(slot.id));
    std::vector<model::PolyModulation> mods = slot.polyMods;
    bool commit = false;
    for (std::size_t i = 0; i < mods.size() && !commit; ++i) {
      model::PolyModulation& m = mods[i];
      ImGui::PushID(static_cast<int>(i));
      ImGui::SetNextItemWidth(7.0f * ImGui::GetFontSize());
      if (ImGui::BeginCombo("##fonte", noteExpressionName(m.source))) {
        for (int k = 0; k < kNoteExpressionCount; ++k) {
          const auto kind = static_cast<NoteExpression>(k);
          if (ImGui::Selectable(noteExpressionName(kind), kind == m.source)) {
            m.source = kind;
            commit = true;
          }
        }
        ImGui::EndCombo();
      }
      ImGui::SameLine();
      ImGui::Text("-> %s", paramName(*p, m.param).c_str());
      ImGui::SameLine();
      const bool dragging = depthSlot_ == slot.id && depthIndex_ == i;
      float depth = dragging ? depth_ : static_cast<float>(m.depth);
      ImGui::SetNextItemWidth(8.0f * ImGui::GetFontSize());
      ImGui::SliderFloat("##profundidade", &depth, -1.0f, 1.0f, "%.2f");
      if (ImGui::IsItemActivated()) {
        depthSlot_ = slot.id;
        depthIndex_ = i;
      }
      if (ImGui::IsItemActive()) {
        depth_ = depth;
      }
      if (ImGui::IsItemDeactivated()) {
        depthSlot_ = kNoId;
        m.depth = depth;
        commit = ImGui::IsItemDeactivatedAfterEdit();
      }
      ImGui::SetItemTooltip("Quanto da faixa do parâmetro a expressão no máximo move");
      ImGui::SameLine();
      if (ImGui::SmallButton("x")) {
        mods.erase(mods.begin() + static_cast<std::ptrdiff_t>(i));
        commit = true;
      }
      ImGui::PopID();
    }
    if (!poly.empty()) {
      if (ImGui::SmallButton("Modular parâmetro...")) {
        ImGui::OpenPopup("poly");
      }
      if (ImGui::BeginPopup("poly")) {
        for (const plugins::ParamInfo& info : poly) {
          ImGui::PushID(static_cast<int>(info.id));
          if (ImGui::Selectable(info.name.c_str())) {
            mods.push_back({NoteExpression::Pressure, info.id, 0.5});
            commit = true;
          }
          ImGui::PopID();
        }
        ImGui::EndPopup();
      }
    }
    ImGui::PopID();
    if (commit) {
      const Id tid = t.id;
      const Id sid = slot.id;
      s.edit("Modulação por nota",
             [&](model::Transaction& tx) { edits::setPolyMods(tx, tid, sid, mods); });
      return;  // a lista mudou
    }
  }
}

void InspectorView::learnPopup(Session& s, const model::Track& t) {
  learning_ = ImGui::IsPopupOpen("aprender");
  if (!ImGui::BeginPopup("aprender")) {
    return;
  }
  // 1. Parâmetro: o último mexido no editor de um plugin desta trilha, ou da lista.
  for (auto& [sid, mark] : editMarks_) {
    const plugins::IPluginInstance* p = s.instance(sid);
    const std::uint64_t now = p != nullptr ? p->lastEdit() : 0;
    if (now != mark) {
      mark = now;
      learn_.slot = sid;
      learn_.param = static_cast<std::uint32_t>(now & 0xFFFFFFFFu);
      learn_.hasParam = true;
    }
  }
  ImGui::SeparatorText("1. Parâmetro");
  const model::PluginSlot* chosen = nullptr;
  for (const model::PluginSlot& slot : t.inserts) {
    if (slot.id == learn_.slot) {
      chosen = &slot;
    }
  }
  const plugins::IPluginInstance* chosenInst = chosen != nullptr ? s.instance(chosen->id) : nullptr;
  if (learn_.hasParam && chosen != nullptr && chosenInst != nullptr) {
    ImGui::Text("%s: %s", chosen->name.c_str(), paramName(*chosenInst, learn_.param).c_str());
  } else {
    ImGui::TextDisabled("Mexa num controle no editor do plugin, ou escolha na lista.");
  }
  ImGui::InputTextWithHint("##busca", "Buscar parâmetro", learnSearch_.data(), learnSearch_.size());
  const std::string q = lower(learnSearch_.data());
  ImGui::BeginChild("lista", ImVec2(340.0f * ImGui::GetFontSize() / 16.0f,
                                    180.0f * ImGui::GetFontSize() / 16.0f));
  for (const model::PluginSlot& slot : t.inserts) {
    const plugins::IPluginInstance* p = s.instance(slot.id);
    if (p == nullptr) {
      continue;
    }
    ImGui::SeparatorText(slot.name.c_str());
    for (std::uint32_t i = 0; i < p->paramCount(); ++i) {
      const plugins::ParamInfo info = p->paramInfo(i);
      if (info.readOnly || (!q.empty() && lower(info.name).find(q) == std::string::npos)) {
        continue;
      }
      ImGui::PushID(static_cast<int>(slot.id));
      ImGui::PushID(static_cast<int>(info.id));
      const bool selected = learn_.hasParam && learn_.slot == slot.id && learn_.param == info.id;
      if (ImGui::Selectable(info.name.c_str(), selected)) {
        learn_.slot = slot.id;
        learn_.param = info.id;
        learn_.hasParam = true;
      }
      ImGui::PopID();
      ImGui::PopID();
    }
  }
  ImGui::EndChild();

  // 2. Controlador: o primeiro CC que chegar depois de abrir (e os seguintes).
  ImGui::SeparatorText("2. Controlador");
  const std::uint32_t last = s.engine().lastController();
  if (last != 0 && last != learn_.controllerMark) {
    learn_.controllerMark = last;
    learn_.channel = static_cast<int>((last >> 8) & 0xFF);
    learn_.controller = static_cast<int>(last & 0xFF);
  }
  if (learn_.controller >= 0) {
    ImGui::Text("CC %d no canal %d", learn_.controller, learn_.channel + 1);
    ImGui::Checkbox("Vale em qualquer canal", &learn_.anyChannel);
  } else {
    ImGui::TextDisabled("Mexa num botão, fader ou pedal do controlador MIDI.");
  }

  ImGui::Separator();
  ImGui::BeginDisabled(!learn_.hasParam || learn_.controller < 0 || chosen == nullptr);
  if (ImGui::Button("Ligar")) {
    const Id tid = t.id;
    const Id sid = learn_.slot;
    const model::MidiControl m{learn_.anyChannel ? model::MidiControl::kAnyChannel : learn_.channel,
                               learn_.controller, learn_.param};
    s.edit("Ligar controlador MIDI",
           [&](model::Transaction& tx) { edits::addMidiControl(tx, tid, sid, m); });
    ImGui::CloseCurrentPopup();
  }
  ImGui::EndDisabled();
  ImGui::SameLine();
  if (ImGui::Button("Cancelar")) {
    ImGui::CloseCurrentPopup();
  }
  ImGui::EndPopup();
}
}  // namespace naar::ui
