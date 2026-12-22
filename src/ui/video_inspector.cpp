#include "ui/video_inspector.h"

#include <imgui.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <format>
#include <optional>
#include <span>

#include "core/curve.h"
#include "model/edits.h"
#include "platform/win/d3d11_device.h"
#include "render/timeline.h"
#include "video/video_timeline.h"

namespace naar::ui {

namespace edits = model::edits;
using model::Id;
using model::kNoId;

namespace {

constexpr Flicks kGeneratorLength = 5 * kFlicksPerSecond;

std::string lower(std::string_view s) {
  std::string out(s);
  std::transform(out.begin(), out.end(), out.begin(),
                 [](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });
  return out;
}

const char* contextName(video::EffectHost::Context c) {
  switch (c) {
    case video::EffectHost::Context::Generator:
      return "gerador";
    case video::EffectHost::Context::Transition:
      return "transição";
    default:
      return "filtro";
  }
}

const ofx::PluginInfo* findPlugin(const std::vector<ofx::PluginInfo>& effects,
                                  const model::OfxSlot& slot) {
  for (const ofx::PluginInfo& p : effects) {
    if (p.id == slot.pluginId && p.versionMajor == slot.versionMajor) {
      return &p;
    }
  }
  return nullptr;
}

const model::AutomationLane* laneOf(const model::Clip& c, const model::AutomationTarget& target) {
  for (const model::AutomationLane& l : c.video.automation) {
    if (l.target == target) {
      return &l;
    }
  }
  return nullptr;
}

// Ponto em `t` (troca o que estiver a menos de `tol`).
std::vector<model::AutomationPoint> upsert(std::vector<model::AutomationPoint> points, Flicks t,
                                           double value, Flicks tol) {
  std::erase_if(points,
                [&](const model::AutomationPoint& p) { return std::abs(p.time - t) < tol; });
  model::AutomationPoint p;
  p.time = t;
  p.value = value;
  const auto it =
      std::lower_bound(points.begin(), points.end(), t,
                       [](const model::AutomationPoint& a, Flicks time) { return a.time < time; });
  points.insert(it, p);
  return points;
}

int components(const ofx::ParamInfo& p) {
  return std::max(p.dimension, 0);
}

bool numeric(const ofx::ParamInfo& p) {
  switch (p.kind) {
    case ofx::ParamKind::Integer:
    case ofx::ParamKind::Double:
    case ofx::ParamKind::Boolean:
    case ofx::ParamKind::Choice:
    case ofx::ParamKind::Rgba:
    case ofx::ParamKind::Rgb:
    case ofx::ParamKind::Double2D:
    case ofx::ParamKind::Integer2D:
    case ofx::ParamKind::Double3D:
    case ofx::ParamKind::Integer3D:
      return true;
    default:
      return false;
  }
}

}  // namespace

// --- Painel ------------------------------------------------------------------------

void VideoInspector::draw(Session& s, EditorState& e, const model::Clip& c,
                          const std::vector<ofx::PluginInfo>& effects) {
  if (openClip_ != c.id) {
    open_.clear();
    openClip_ = c.id;
    liveId_ = 0;
  }
  ImGui::PushID("video");
  layoutSection(s, e, c);
  if (c.kind == model::ClipKind::Generator) {
    ImGui::SeparatorText("Gerador");
    const model::OfxSlot& g = c.video.generator;
    ImGui::PushID("gerador");
    bool on = !g.bypass;
    const Id clip = c.id;
    const Id slot = g.id;
    if (ImGui::Checkbox("##ligado", &on)) {
      s.edit("Gerador", [&](model::Transaction& tx) { edits::setOfxBypass(tx, clip, slot, !on); });
    }
    ImGui::SameLine();
    ImGui::TextUnformatted(g.name.c_str());
    slotParams(s, c, g, Context::Generator, effects);
    ImGui::PopID();
  }
  effectsSection(s, c, effects);
  transitionSection(s, c, effects);
  ImGui::PopID();
}

void VideoInspector::layoutSection(Session& s, EditorState& e, const model::Clip& c) {
  ImGui::SeparatorText("Composição");
  const model::VideoProps& v = c.video;
  const Flicks t = s.position() - c.origin();
  const std::vector<Id> sel = e.selectedClips;

  // Opacidade: animável (faixa Opacity do clip, 0..1).
  model::AutomationTarget opacityTarget;
  opacityTarget.kind = model::AutomationTargetKind::Opacity;
  const model::AutomationLane* opacityLane = laneOf(c, opacityTarget);
  double opacity = opacityLane != nullptr && !opacityLane->points.empty()
                       ? curveAt(opacityLane->points, t)
                       : v.opacity;
  {
    const ImGuiID id = ImGui::GetID("Opacidade");
    if (liveId_ == id && !liveValues_.empty()) {
      opacity = liveValues_[0];
    }
    float pct = static_cast<float>(opacity * 100.0);
    const bool changed = ImGui::SliderFloat("Opacidade", &pct, 0.0f, 100.0f, "%.0f %%",
                                            ImGuiSliderFlags_AlwaysClamp);
    if (ImGui::IsItemActive()) {
      liveId_ = id;
      liveValues_ = {pct / 100.0};
    }
    if (ImGui::IsItemDeactivatedAfterEdit() || (changed && !ImGui::IsItemActive())) {
      liveId_ = 0;
      const double value = pct / 100.0;
      const Id clip = c.id;
      if (opacityLane != nullptr) {
        const Flicks tol = framesToFlicks(1, s.project().settings.frameRate) / 2;
        auto pts = upsert(opacityLane->points, t, value, tol);
        const Id lane = opacityLane->id;
        s.edit("Opacidade", [&](model::Transaction& tx) {
          edits::setClipLanePoints(tx, clip, lane, std::move(pts));
        });
      } else {
        model::VideoProps layout = v;
        layout.opacity = value;
        s.edit("Opacidade",
               [&](model::Transaction& tx) { edits::setVideoLayout(tx, sel, layout); });
      }
    }
    keyframes(s, c, opacityTarget, 1, nullptr, {opacity});
  }

  // Transformação e recorte: valem para toda a seleção.
  model::VideoProps layout = v;
  bool commit = false;
  const auto drag = [&](const char* label, double* value, float speed, double lo, double hi,
                        const char* fmt) {
    const ImGuiID id = ImGui::GetID(label);
    double shown = liveId_ == id && !liveValues_.empty() ? liveValues_[0] : *value;
    ImGui::DragScalar(label, ImGuiDataType_Double, &shown, speed, &lo, &hi, fmt,
                      ImGuiSliderFlags_AlwaysClamp);
    if (ImGui::IsItemActive()) {
      liveId_ = id;
      liveValues_ = {shown};
    }
    if (ImGui::IsItemDeactivatedAfterEdit()) {
      liveId_ = 0;
      *value = shown;
      commit = true;
    }
  };
  drag("X", &layout.x, 1.0f, -edits::kMaxOffset, edits::kMaxOffset, "%.0f px");
  drag("Y", &layout.y, 1.0f, -edits::kMaxOffset, edits::kMaxOffset, "%.0f px");
  double scalePct = layout.scale * 100.0;
  drag("Escala", &scalePct, 0.5f, edits::kMinScale * 100.0, edits::kMaxScale * 100.0, "%.1f %%");
  layout.scale = scalePct / 100.0;
  drag("Rotação", &layout.rotation, 0.5f, -3600.0, 3600.0, "%.1f°");
  if (ImGui::TreeNode("Recorte")) {
    const double maxPct = edits::kMaxCrop * 100.0;
    double l = layout.cropLeft * 100.0;
    double r = layout.cropRight * 100.0;
    double tp = layout.cropTop * 100.0;
    double b = layout.cropBottom * 100.0;
    drag("Esquerda", &l, 0.2f, 0.0, maxPct, "%.1f %%");
    drag("Direita", &r, 0.2f, 0.0, maxPct, "%.1f %%");
    drag("Topo", &tp, 0.2f, 0.0, maxPct, "%.1f %%");
    drag("Base", &b, 0.2f, 0.0, maxPct, "%.1f %%");
    layout.cropLeft = l / 100.0;
    layout.cropRight = r / 100.0;
    layout.cropTop = tp / 100.0;
    layout.cropBottom = b / 100.0;
    ImGui::TreePop();
  }
  if (ImGui::BeginCombo("Mistura", model::blendModeName(layout.blend))) {
    for (const model::BlendMode m : {model::BlendMode::Normal, model::BlendMode::Add,
                                     model::BlendMode::Multiply, model::BlendMode::Screen}) {
      if (ImGui::Selectable(model::blendModeName(m), m == layout.blend)) {
        layout.blend = m;
        commit = true;
      }
    }
    ImGui::EndCombo();
  }
  if (ImGui::SmallButton("Restaurar posição")) {
    layout.x = 0.0;
    layout.y = 0.0;
    layout.scale = 1.0;
    layout.rotation = 0.0;
    layout.cropLeft = layout.cropTop = layout.cropRight = layout.cropBottom = 0.0;
    commit = true;
  }
  if (commit) {
    edits::sanitize(layout);
    s.edit("Composição do clip",
           [&](model::Transaction& tx) { edits::setVideoLayout(tx, sel, layout); });
  }
}

void VideoInspector::effectsSection(Session& s, const model::Clip& c,
                                    const std::vector<ofx::PluginInfo>& effects) {
  ImGui::SeparatorText("Efeitos OFX");
  const Id clip = c.id;
  const std::size_t n = c.video.effects.size();
  for (std::size_t i = 0; i < n; ++i) {
    const model::OfxSlot& fx = c.video.effects[i];
    const Id slot = fx.id;
    ImGui::PushID(static_cast<int>(slot));
    bool on = !fx.bypass;
    if (ImGui::Checkbox("##ligado", &on)) {
      s.edit("Ligar efeito",
             [&](model::Transaction& tx) { edits::setOfxBypass(tx, clip, slot, !on); });
    }
    ImGui::SameLine();
    const bool expanded = ImGui::TreeNodeEx(fx.name.c_str(), ImGuiTreeNodeFlags_DefaultOpen);
    ImGui::SameLine(ImGui::GetContentRegionMax().x - ImGui::GetFrameHeight() * 3.3f);
    ImGui::BeginDisabled(i == 0);
    if (ImGui::SmallButton("^")) {
      s.edit("Mover efeito",
             [&](model::Transaction& tx) { edits::moveOfxEffect(tx, clip, slot, i - 1); });
    }
    ImGui::EndDisabled();
    ImGui::SameLine();
    ImGui::BeginDisabled(i + 1 >= n);
    if (ImGui::SmallButton("v")) {
      s.edit("Mover efeito",
             [&](model::Transaction& tx) { edits::moveOfxEffect(tx, clip, slot, i + 1); });
    }
    ImGui::EndDisabled();
    ImGui::SameLine();
    bool removed = false;
    if (ImGui::SmallButton("x")) {
      s.edit("Remover efeito",
             [&](model::Transaction& tx) { edits::removeOfxEffect(tx, clip, slot); });
      removed = true;
    }
    if (expanded) {
      if (!removed) {
        inputsUi(s, c, fx, effects);
        slotParams(s, c, fx, fx.general ? Context::General : Context::Filter, effects);
      }
      ImGui::TreePop();
    }
    ImGui::PopID();
    if (removed) {
      break;  // c mudou
    }
  }
  model::OfxSlot chosen;
  if (ImGui::Button("+ Efeito")) {
    search_.fill('\0');
    ImGui::OpenPopup("efeito");
  }
  if (pluginMenu("efeito", Context::Filter, effects, &chosen)) {
    s.edit("Adicionar efeito", [&](model::Transaction& tx) {
      edits::addOfxEffect(tx, clip, c.video.effects.size(), chosen);
    });
  }
}

namespace {

// As entradas extras de um efeito no contexto geral, sem trilha.
std::vector<model::OfxInput> unlinkedInputs(const ofx::PluginInfo::Context& general) {
  std::vector<model::OfxInput> out;
  for (std::size_t k = 1; k < general.inputs.size(); ++k) {
    out.push_back({general.inputs[k].name, kNoId});
  }
  return out;
}

}  // namespace

void VideoInspector::inputsUi(Session& s, const model::Clip& c, const model::OfxSlot& fx,
                              const std::vector<ofx::PluginInfo>& effects) {
  const ofx::PluginInfo* plugin = findPlugin(effects, fx);
  const ofx::PluginInfo::Context* general =
      plugin != nullptr ? plugin->find(Context::General) : nullptr;
  if (general == nullptr || general->inputs.size() < 2) {
    return;  // sem entradas extras
  }
  const Id clip = c.id;
  const Id slot = fx.id;
  if (plugin->find(Context::Filter) != nullptr) {
    // O plugin também é filtro: as entradas extras são uma escolha.
    bool on = fx.general;
    if (ImGui::Checkbox("Entradas de outras trilhas", &on)) {
      std::vector<model::OfxInput> inputs =
          on ? unlinkedInputs(*general) : std::vector<model::OfxInput>{};
      s.edit("Entradas do efeito",
             [&](model::Transaction& tx) { edits::setOfxInputs(tx, clip, slot, on, inputs); });
      return;  // fx mudou
    }
  }
  if (!fx.general) {
    return;
  }
  const model::Project& p = s.project();
  const model::Track* own = nullptr;
  for (const model::Track& t : p.tracks) {
    for (const model::Clip& x : t.clips) {
      if (x.id == clip) {
        own = &t;
      }
    }
  }
  for (std::size_t k = 1; k < general->inputs.size(); ++k) {
    const ofx::InputInfo& in = general->inputs[k];
    Id current = kNoId;
    for (const model::OfxInput& i : fx.inputs) {
      if (i.clip == in.name) {
        current = i.track;
      }
    }
    const model::Track* linked = p.findTrack(current);
    const std::string label =
        std::format("{}{}", in.label.empty() ? in.name : in.label, in.optional ? "" : " *");
    std::optional<Id> chosen;
    ImGui::PushID(in.name.c_str());
    if (ImGui::BeginCombo(label.c_str(), linked != nullptr ? linked->name.c_str() : "(nenhuma)")) {
      if (ImGui::Selectable("(nenhuma)", linked == nullptr)) {
        chosen = kNoId;
      }
      for (const model::Track& t : p.tracks) {
        if (t.kind != model::TrackKind::Video || &t == own) {
          continue;
        }
        ImGui::PushID(static_cast<int>(t.id));
        if (ImGui::Selectable(t.name.c_str(), t.id == current)) {
          chosen = t.id;
        }
        ImGui::PopID();
      }
      ImGui::EndCombo();
    }
    if (ImGui::IsItemHovered()) {
      ImGui::SetTooltip(
          "A imagem da trilha no mesmo instante, com os filtros do clip dela. "
          "Uma trilha muda ainda dá a imagem.");
    }
    ImGui::PopID();
    if (chosen) {
      std::vector<model::OfxInput> inputs = fx.inputs;
      const auto it = std::find_if(inputs.begin(), inputs.end(),
                                   [&](const model::OfxInput& i) { return i.clip == in.name; });
      if (it != inputs.end()) {
        it->track = *chosen;
      } else {
        inputs.push_back({in.name, *chosen});
      }
      s.edit("Entrada do efeito",
             [&](model::Transaction& tx) { edits::setOfxInputs(tx, clip, slot, true, inputs); });
      return;  // fx mudou
    }
  }
}

void VideoInspector::transitionSection(Session& s, const model::Clip& c,
                                       const std::vector<ofx::PluginInfo>& effects) {
  ImGui::SeparatorText("Transição de entrada");
  const model::VideoTransition& tr = c.video.transition;
  const Id clip = c.id;
  const std::string current = tr.kind == model::TransitionKind::Ofx
                                  ? tr.plugin.name
                                  : std::string(model::transitionKindName(tr.kind));
  bool openOfx = false;
  if (ImGui::BeginCombo("Tipo", current.c_str())) {
    for (const model::TransitionKind k :
         {model::TransitionKind::Cut, model::TransitionKind::Dissolve,
          model::TransitionKind::FadeToBlack}) {
      if (ImGui::Selectable(model::transitionKindName(k), tr.kind == k)) {
        model::VideoTransition next;
        next.kind = k;
        s.edit("Transição", [&](model::Transaction& tx) { edits::setTransition(tx, clip, next); });
      }
    }
    if (ImGui::Selectable("Plugin OFX...")) {
      openOfx = true;
    }
    ImGui::EndCombo();
  }
  if (openOfx) {
    search_.fill('\0');
    ImGui::OpenPopup("transicao");
  }
  model::OfxSlot chosen;
  if (pluginMenu("transicao", Context::Transition, effects, &chosen)) {
    model::VideoTransition next;
    next.kind = model::TransitionKind::Ofx;
    next.plugin = chosen;
    s.edit("Transição", [&](model::Transaction& tx) { edits::setTransition(tx, clip, next); });
  }
  if (tr.kind != model::TransitionKind::Cut) {
    ImGui::TextDisabled("Dura a sobreposição com o clip anterior da trilha.");
  }
  if (tr.kind == model::TransitionKind::Ofx) {
    ImGui::PushID("transicao_params");
    slotParams(s, c, tr.plugin, Context::Transition, effects);
    ImGui::PopID();
  }
}

void VideoInspector::generatorButton(Session& s, EditorState& e, Id track,
                                     const std::vector<ofx::PluginInfo>& effects) {
  if (ImGui::Button("+ Gerador")) {
    search_.fill('\0');
    ImGui::OpenPopup("gerador");
  }
  model::OfxSlot chosen;
  if (pluginMenu("gerador", Context::Generator, effects, &chosen)) {
    Id made = kNoId;
    const Flicks at = s.position();
    s.edit("Adicionar gerador", [&](model::Transaction& tx) {
      made = edits::addGeneratorClip(tx, track, at, kGeneratorLength, chosen);
    });
    if (made != kNoId) {
      e.select(made, false);
    }
  }
}

bool VideoInspector::pluginMenu(const char* id, Context context,
                                const std::vector<ofx::PluginInfo>& effects, model::OfxSlot* out) {
  bool picked = false;
  if (!ImGui::BeginPopup(id)) {
    return false;
  }
  ImGui::SetNextItemWidth(260.0f);
  if (ImGui::IsWindowAppearing()) {
    ImGui::SetKeyboardFocusHere();
  }
  ImGui::InputTextWithHint("##busca", "Buscar", search_.data(), search_.size());
  const std::string query = lower(search_.data());
  int shown = 0;
  if (ImGui::BeginChild("lista", ImVec2(320.0f, 280.0f))) {
    for (const ofx::PluginInfo& p : effects) {
      // Os filtros incluem os efeitos só do contexto geral (etapa 9).
      const ofx::PluginInfo::Context* general =
          context == Context::Filter ? p.find(Context::General) : nullptr;
      if (p.find(context) == nullptr && general == nullptr) {
        continue;
      }
      const std::string name = p.label.empty() ? p.id : p.label;
      if (!query.empty() && lower(name).find(query) == std::string::npos &&
          lower(p.grouping).find(query) == std::string::npos) {
        continue;
      }
      ++shown;
      const std::string item =
          p.grouping.empty() ? name : std::format("{}  ({})", name, p.grouping);
      ImGui::PushID(&p);
      if (ImGui::Selectable(item.c_str())) {
        out->pluginId = p.id;
        out->versionMajor = p.versionMajor;
        out->name = name;
        out->path = p.path;
        if (p.find(context) == nullptr && general != nullptr) {
          out->general = true;
          out->inputs = unlinkedInputs(*general);
        }
        picked = true;
        ImGui::CloseCurrentPopup();
      }
      if (!p.description.empty() && ImGui::IsItemHovered()) {
        ImGui::SetTooltip("%s", p.description.c_str());
      }
      ImGui::PopID();
    }
    if (shown == 0) {
      ImGui::TextDisabled("Nenhum plugin OFX de %s.", contextName(context));
    }
  }
  ImGui::EndChild();
  ImGui::EndPopup();
  return picked;
}

// --- Parâmetros --------------------------------------------------------------------

VideoInspector::Open& VideoInspector::editorFor(Session& s, const model::Clip& c,
                                                const model::OfxSlot& slot, Context context) {
  Open& o = open_[slot.id];
  if (o.editor != nullptr && o.made == slot) {
    return o;
  }
  if (o.editor == nullptr && !o.error.empty() && o.made == slot) {
    return o;  // já falhou com este estado
  }
  o.made = slot;
  o.error.clear();
  o.editor.reset();
  const model::Project& p = s.project();
  int width = p.settings.width;
  int height = p.settings.height;
  Rational rate = p.settings.frameRate;
  if ((context == Context::Filter || context == Context::General) &&
      c.kind == model::ClipKind::Video) {
    const model::Media* m = p.findMedia(c.media);
    if (const model::MediaStream* st = m != nullptr ? m->clipStream(c) : nullptr) {
      width = st->width > 0 ? st->width : width;
      height = st->height > 0 ? st->height : height;
      rate = st->frameRate.num > 0 ? st->frameRate : rate;
    }
  }
  const std::int64_t frames = std::max<std::int64_t>(1, flicksToFrames(c.length, rate));
  o.editor =
      s.ofxHost().edit(render::effectRef(slot, c), context, width, height, rate, frames, &o.error);
  return o;
}

void VideoInspector::commitParam(Session& s, const model::Clip& c, const model::OfxSlot& slot,
                                 Open& open, const ofx::ParamInfo& info,
                                 const video::ParamSetting& value) {
  const Id clip = c.id;
  const Id slotId = slot.id;
  const Flicks t = s.position() - c.origin();

  // Animado: o valor vira quadro-chave no cursor.
  if (numeric(info)) {
    bool animated = false;
    for (int k = 0; k < components(info); ++k) {
      model::AutomationTarget target{model::AutomationTargetKind::OfxParam, slotId,
                                     static_cast<std::uint32_t>(k), info.name};
      animated = animated || laneOf(c, target) != nullptr;
    }
    if (animated) {
      const Flicks tol = framesToFlicks(1, s.project().settings.frameRate) / 2;
      s.edit("Quadro-chave", [&](model::Transaction& tx) {
        for (int k = 0; k < components(info) && k < static_cast<int>(value.numbers.size()); ++k) {
          model::AutomationTarget target{model::AutomationTargetKind::OfxParam, slotId,
                                         static_cast<std::uint32_t>(k), info.name};
          const model::AutomationLane* old = laneOf(c, target);
          const Id lane = edits::ensureClipLane(tx, clip, target);
          edits::setClipLanePoints(
              tx, clip, lane,
              upsert(old != nullptr ? old->points : std::vector<model::AutomationPoint>{}, t,
                     info.toUnit(k, value.numbers[static_cast<std::size_t>(k)]), tol));
        }
      });
      return;
    }
  }

  // O plugin recebe InstanceChanged e devolve tudo o que ficou diferente do
  // padrão (ele pode mexer em outros parâmetros).
  std::vector<video::ParamSetting> values;
  if (open.editor != nullptr) {
    const double frame =
        static_cast<double>(flicksToFrames(std::max<Flicks>(t, 0), s.project().settings.frameRate));
    values = info.kind == ofx::ParamKind::PushButton ? open.editor->press(info.name, frame)
                                                     : open.editor->set(value, frame);
  } else if (info.kind != ofx::ParamKind::PushButton) {
    values = {value};
  }
  s.edit("Parâmetro do efeito", [&](model::Transaction& tx) {
    for (const model::OfxParamValue& old : slot.params) {
      const bool kept =
          std::any_of(values.begin(), values.end(),
                      [&](const video::ParamSetting& v) { return v.name == old.name; });
      if (!kept && open.editor != nullptr) {
        edits::resetOfxParam(tx, clip, slotId, old.name);
      }
    }
    for (const video::ParamSetting& v : values) {
      edits::setOfxParam(tx, clip, slotId, model::OfxParamValue{v.name, v.numbers, v.text});
    }
  });
  keepEditor(s, clip, slotId, open);
}

namespace {

// O slot do clip com o id (gerador, transição ou efeito).
const model::OfxSlot* slotOf(const model::Clip& c, Id slot) {
  for (const model::OfxSlot* sl : {&c.video.generator, &c.video.transition.plugin}) {
    if (sl->id == slot) {
      return sl;
    }
  }
  for (const model::OfxSlot& sl : c.video.effects) {
    if (sl.id == slot) {
      return &sl;
    }
  }
  return nullptr;
}

}  // namespace

void VideoInspector::keepEditor(Session& s, Id clip, Id slot, Open& open) {
  if (const model::Clip* now = s.project().clip(clip)) {
    if (const model::OfxSlot* sl = slotOf(*now, slot)) {
      open.made = *sl;
    }
  }
}

// --- Overlays (etapa 9) ------------------------------------------------------------

void VideoInspector::commitOverlay(Session& s, Id clip, Id slotId) {
  const auto it = open_.find(slotId);
  const model::Clip* c = s.project().clip(clip);
  const model::OfxSlot* slot = c != nullptr ? slotOf(*c, slotId) : nullptr;
  if (it == open_.end() || it->second.editor == nullptr || slot == nullptr) {
    return;
  }
  Open& open = it->second;
  const std::vector<video::ParamSetting> values = open.editor->values();
  const std::vector<ofx::ParamInfo> params = open.editor->params();
  const Flicks t = s.position() - c->origin();
  const Flicks tol = framesToFlicks(1, s.project().settings.frameRate) / 2;

  // O que mudou em relação ao projeto: valor fixo, ou quadro-chave no cursor
  // se o parâmetro tem faixa de automação.
  struct Key {
    model::AutomationTarget target;
    std::vector<model::AutomationPoint> points;
  };
  std::vector<model::OfxParamValue> set;
  std::vector<std::string> reset;
  std::vector<Key> keys;
  const auto animatedLane = [&](const std::string& name, int k) {
    return laneOf(
        *c, {model::AutomationTargetKind::OfxParam, slotId, static_cast<std::uint32_t>(k), name});
  };
  for (const video::ParamSetting& v : values) {
    const model::OfxParamValue* stored = slot->param(v.name);
    if (stored != nullptr && stored->numbers == v.numbers && stored->text == v.text) {
      continue;
    }
    const auto info = std::find_if(params.begin(), params.end(),
                                   [&](const ofx::ParamInfo& i) { return i.name == v.name; });
    bool animated = false;
    if (info != params.end() && numeric(*info)) {
      for (int k = 0; k < components(*info); ++k) {
        animated = animated || animatedLane(v.name, k) != nullptr;
      }
    }
    if (!animated) {
      set.push_back({v.name, v.numbers, v.text});
      continue;
    }
    for (int k = 0; k < components(*info) && k < static_cast<int>(v.numbers.size()); ++k) {
      const model::AutomationLane* old = animatedLane(v.name, k);
      keys.push_back(
          {{model::AutomationTargetKind::OfxParam, slotId, static_cast<std::uint32_t>(k), v.name},
           upsert(old != nullptr ? old->points : std::vector<model::AutomationPoint>{}, t,
                  info->toUnit(k, v.numbers[static_cast<std::size_t>(k)]), tol)});
    }
  }
  for (const model::OfxParamValue& old : slot->params) {
    const bool kept = std::any_of(values.begin(), values.end(),
                                  [&](const video::ParamSetting& v) { return v.name == old.name; });
    if (!kept) {
      reset.push_back(old.name);
    }
  }
  if (set.empty() && reset.empty() && keys.empty()) {
    return;
  }
  s.edit("Overlay do efeito", [&](model::Transaction& tx) {
    for (const std::string& name : reset) {
      edits::resetOfxParam(tx, clip, slotId, name);
    }
    for (model::OfxParamValue& v : set) {
      edits::setOfxParam(tx, clip, slotId, std::move(v));
    }
    for (Key& k : keys) {
      const Id lane = edits::ensureClipLane(tx, clip, k.target);
      edits::setClipLanePoints(tx, clip, lane, std::move(k.points));
    }
  });
  keepEditor(s, clip, slotId, open);
}

bool VideoInspector::drawOverlay(Session& s, Open& open, double frame, int w, int h) {
  platform::GraphicsDevice* g = s.graphics();
  if (g == nullptr) {
    return false;
  }
  const bool resized = open.overlayWidth != w || open.overlayHeight != h;
  if (!resized && open.overlayTime == frame && open.overlayDrawn &&
      !open.editor->overlayChanged()) {
    return true;  // a textura ainda vale
  }
  open.overlayDrawn = false;
  if (!open.editor->drawOverlay(frame, w, h, &overlayPixels_, &open.overlayError)) {
    return false;
  }
  open.overlayError.clear();
  if (open.overlayTexture == nullptr || resized) {
    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = static_cast<UINT>(w);
    desc.Height = static_cast<UINT>(h);
    desc.MipLevels = 1;
    desc.ArraySize = 1;
    desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    desc.SampleDesc.Count = 1;
    desc.Usage = D3D11_USAGE_DYNAMIC;
    desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    open.overlayTexture.Reset();
    open.overlaySrv.Reset();
    if (FAILED(g->device()->CreateTexture2D(&desc, nullptr, open.overlayTexture.GetAddressOf())) ||
        FAILED(g->device()->CreateShaderResourceView(open.overlayTexture.Get(), nullptr,
                                                     open.overlaySrv.GetAddressOf()))) {
      open.overlayTexture.Reset();
      open.overlaySrv.Reset();
      open.overlayError = std::format("sem textura de {}x{} para o overlay", w, h);
      return false;
    }
  }
  {
    const platform::DeviceLock lock(g->multithread());
    D3D11_MAPPED_SUBRESOURCE mapped{};
    if (FAILED(
            g->context()->Map(open.overlayTexture.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped))) {
      open.overlayError = "a textura do overlay não abriu";
      return false;
    }
    const std::size_t row = static_cast<std::size_t>(w) * 4;
    for (int y = 0; y < h; ++y) {
      std::copy_n(
          overlayPixels_.data() + static_cast<std::size_t>(y) * row, row,
          static_cast<std::uint8_t*>(mapped.pData) + static_cast<std::size_t>(y) * mapped.RowPitch);
    }
    g->context()->Unmap(open.overlayTexture.Get(), 0);
  }
  open.overlayWidth = w;
  open.overlayHeight = h;
  open.overlayTime = frame;
  open.overlayDrawn = true;
  return true;
}

void VideoInspector::overlay(Session& s, const model::Clip& c, float x, float y, float w, float h) {
  const Flicks now = s.position();
  if (c.id != openClip_ || now < c.start || now >= c.start + c.length || w < 1.0f || h < 1.0f) {
    penSlot_ = kNoId;
    return;
  }
  const model::Project& p = s.project();
  const int projectW = std::max(p.settings.width, 1);
  const int projectH = std::max(p.settings.height, 1);
  video::Layout layout;
  layout.x = c.video.x;
  layout.y = c.video.y;
  layout.scale = c.video.scale;
  layout.rotation = c.video.rotation;
  const double frame = static_cast<double>(
      flicksToFrames(std::max<Flicks>(now - c.origin(), 0), p.settings.frameRate));

  // Os overlays mostrados, de baixo (gerador, primeiro efeito) para cima.
  struct Shown {
    Id slot = kNoId;
    Open* open = nullptr;
    video::Placement place;
    int w = 1;
    int h = 1;
  };
  std::vector<Shown> shown;
  std::vector<const model::OfxSlot*> slots;
  if (c.kind == model::ClipKind::Generator) {
    slots.push_back(&c.video.generator);
  }
  for (const model::OfxSlot& fx : c.video.effects) {
    slots.push_back(&fx);
  }
  ImDrawList* dl = ImGui::GetWindowDrawList();
  dl->PushClipRect(ImVec2(x, y), ImVec2(x + w, y + h), true);
  for (const model::OfxSlot* slot : slots) {
    const auto it = open_.find(slot->id);
    if (slot->bypass || it == open_.end()) {
      continue;
    }
    Open& open = it->second;
    if (open.editor == nullptr || !(open.made == *slot) || !open.showOverlay ||
        !open.editor->hasOverlay()) {
      continue;
    }
    Shown sh;
    sh.slot = slot->id;
    sh.open = &open;
    sh.place = video::placement(layout, open.editor->width(), open.editor->height(), projectW,
                                projectH, projectW, projectH);
    // Os cantos da imagem na tela.
    std::array<ImVec2, 4> corners;
    const double uv[4][2] = {{0, 0}, {1, 0}, {1, 1}, {0, 1}};
    for (int k = 0; k < 4; ++k) {
      double px = 0.0;
      double py = 0.0;
      sh.place.toCanvas(uv[k][0], uv[k][1], &px, &py);
      corners[static_cast<std::size_t>(k)] = ImVec2(x + static_cast<float>(px * w / projectW),
                                                    y + static_cast<float>(py * h / projectH));
    }
    const auto length = [](ImVec2 a, ImVec2 b) {
      return std::hypot(static_cast<double>(b.x - a.x), static_cast<double>(b.y - a.y));
    };
    sh.w = static_cast<int>(std::clamp(std::lround(length(corners[0], corners[1])), 1L, 4096L));
    sh.h = static_cast<int>(std::clamp(std::lround(length(corners[0], corners[3])), 1L, 4096L));
    if (!drawOverlay(s, open, frame, sh.w, sh.h)) {
      continue;
    }
    const auto id =
        static_cast<ImTextureID>(reinterpret_cast<std::uintptr_t>(open.overlaySrv.Get()));
    dl->AddImageQuad(ImTextureRef(id), corners[0], corners[1], corners[2], corners[3]);
    shown.push_back(sh);
  }
  dl->PopClipRect();
  if (shown.empty()) {
    penSlot_ = kNoId;
    return;
  }

  // O mouse: a posição no quadro canônico de cada overlay.
  ImGui::SetCursorScreenPos(ImVec2(x, y));
  ImGui::InvisibleButton("##overlay", ImVec2(w, h));
  const ImVec2 m = ImGui::GetIO().MousePos;
  const bool moved = m.x != lastMouse_[0] || m.y != lastMouse_[1];
  lastMouse_ = {m.x, m.y};
  const auto pen = [&](const Shown& sh, ofx::PenEvent kind) {
    double u = 0.0;
    double v = 0.0;
    sh.place.toImage(static_cast<double>(m.x - x) * projectW / w,
                     static_cast<double>(m.y - y) * projectH / h, &u, &v);
    ofx::Editor& ed = *sh.open->editor;
    return ed.pen(kind, frame, sh.w, sh.h, u * ed.width(), (1.0 - v) * ed.height());
  };
  const auto held = std::find_if(shown.begin(), shown.end(),
                                 [&](const Shown& sh) { return sh.slot == penSlot_; });
  if (penSlot_ != kNoId && held == shown.end()) {
    penSlot_ = kNoId;  // o overlay sumiu no meio do arrasto
  }
  if (ImGui::IsItemActivated()) {
    for (auto sh = shown.rbegin(); sh != shown.rend(); ++sh) {
      if (pen(*sh, ofx::PenEvent::Down)) {
        penSlot_ = sh->slot;
        break;
      }
    }
  } else if (penSlot_ != kNoId && ImGui::IsItemDeactivated()) {
    const Id slot = penSlot_;
    penSlot_ = kNoId;
    pen(*held, ofx::PenEvent::Up);
    commitOverlay(s, c.id, slot);
  } else if (penSlot_ != kNoId && moved) {
    pen(*held, ofx::PenEvent::Motion);
  } else if (ImGui::IsItemHovered() && moved) {
    // Sem botão: o plugin pode destacar o que está sob o mouse.
    for (const Shown& sh : shown) {
      pen(sh, ofx::PenEvent::Motion);
    }
  }
}

void VideoInspector::slotParams(Session& s, const model::Clip& c, const model::OfxSlot& slot,
                                Context context, const std::vector<ofx::PluginInfo>& effects) {
  bool isolated = slot.isolated;
  if (ImGui::Checkbox("Isolado", &isolated)) {
    const Id clip = c.id;
    const Id id = slot.id;
    s.edit(isolated ? "Isolar o efeito" : "Efeito no processo do NAAR",
           [&](model::Transaction& tx) { edits::setOfxIsolated(tx, clip, id, isolated); });
    return;  // o slot mudou
  }
  if (ImGui::IsItemHovered()) {
    ImGui::SetTooltip(
        "O efeito roda num processo à parte (naar-ofxhost.exe): se o plugin cair "
        "ou travar, só a camada fica sem ele.");
  }
  Open& open = editorFor(s, c, slot, context);
  if (!open.error.empty()) {
    ImGui::TextColored(ImVec4(0.95f, 0.45f, 0.4f, 1), "Plugin não carregou: %s",
                       open.error.c_str());
  }
  if (open.editor != nullptr && !open.editor->lost().empty()) {
    ImGui::TextColored(ImVec4(0.95f, 0.45f, 0.4f, 1), "%s", open.editor->lost().c_str());
    if (ImGui::Button("Reabrir o editor")) {
      open_.erase(slot.id);  // o próximo quadro abre outro processo
      return;
    }
  }
  if (open.editor != nullptr && context != Context::Transition && open.editor->hasOverlay()) {
    ImGui::Checkbox("Overlay no vídeo", &open.showOverlay);
    if (ImGui::IsItemHovered()) {
      ImGui::SetTooltip("O plugin desenha sobre o vídeo e responde ao mouse.");
    }
    if (!open.overlayError.empty()) {
      ImGui::TextColored(ImVec4(0.95f, 0.45f, 0.4f, 1), "Overlay: %s", open.overlayError.c_str());
    }
  } else if (open.editor != nullptr && !open.editor->overlayError().empty()) {
    ImGui::TextColored(ImVec4(0.95f, 0.45f, 0.4f, 1), "Overlay recusado: %s",
                       open.editor->overlayError().c_str());
  }
  std::vector<ofx::ParamInfo> params;
  if (open.editor != nullptr) {
    params = open.editor->params();
  } else if (const ofx::PluginInfo* p = findPlugin(effects, slot)) {
    if (const ofx::PluginInfo::Context* ctx = p->find(context)) {
      params = ctx->params;
    }
  }
  const Flicks t = s.position() - c.origin();
  for (const ofx::ParamInfo& info : params) {
    if (info.secret || info.kind == ofx::ParamKind::Page) {
      continue;
    }
    if (info.kind == ofx::ParamKind::Group) {
      ImGui::SeparatorText(info.label.empty() ? info.name.c_str() : info.label.c_str());
      continue;
    }
    ImGui::PushID(info.name.c_str());
    ImGui::BeginDisabled(!info.enabled);
    const std::string label = info.label.empty() ? info.name : info.label;
    const model::OfxParamValue* stored = slot.param(info.name);
    video::ParamSetting value{info.name, info.defaults, info.defaultText};
    if (stored != nullptr) {
      value.numbers = stored->numbers;
      value.text = stored->text;
    }
    value.numbers.resize(static_cast<std::size_t>(components(info)), 0.0);
    bool anyLane = false;
    for (int k = 0; k < components(info) && numeric(info); ++k) {
      const model::AutomationTarget target{model::AutomationTargetKind::OfxParam, slot.id,
                                           static_cast<std::uint32_t>(k), info.name};
      if (const model::AutomationLane* l = laneOf(c, target); l != nullptr && !l->points.empty()) {
        value.numbers[static_cast<std::size_t>(k)] = info.fromUnit(k, curveAt(l->points, t));
        anyLane = true;
      }
    }
    (void)anyLane;
    const ImGuiID id = ImGui::GetID("##valor");
    if (liveId_ == id && liveValues_.size() == value.numbers.size()) {
      value.numbers = liveValues_;
    }
    bool changed = false;
    bool instant = false;  // muda sem arrastar (caixa, lista, botão)
    const int dims = components(info);
    std::array<double, 4> v{};
    for (int k = 0; k < std::min(dims, 4); ++k) {
      v[static_cast<std::size_t>(k)] = value.numbers[static_cast<std::size_t>(k)];
    }
    switch (info.kind) {
      case ofx::ParamKind::Integer:
      case ofx::ParamKind::Double:
      case ofx::ParamKind::Double2D:
      case ofx::ParamKind::Integer2D:
      case ofx::ParamKind::Double3D:
      case ofx::ParamKind::Integer3D: {
        const double lo = info.low.empty() ? 0.0 : info.low[0];
        const double hi = info.high.empty() ? 1.0 : info.high[0];
        const float speed = static_cast<float>(std::max((hi - lo) / 300.0, 1e-4));
        const std::string fmt = info.integer ? "%.0f" : std::format("%.{}f", info.digits);
        ImGui::DragScalarN("##valor", ImGuiDataType_Double, v.data(), std::min(dims, 4), speed, &lo,
                           &hi, fmt.c_str());
        changed = ImGui::IsItemDeactivatedAfterEdit();
        if (ImGui::IsItemActive()) {
          liveId_ = id;
          liveValues_.assign(v.begin(), v.begin() + std::min(dims, 4));
        }
        if (info.integer) {
          for (double& x : v) {
            x = std::round(x);
          }
        }
        break;
      }
      case ofx::ParamKind::Boolean: {
        bool b = v[0] != 0.0;
        if (ImGui::Checkbox("##valor", &b)) {
          v[0] = b ? 1.0 : 0.0;
          changed = instant = true;
        }
        break;
      }
      case ofx::ParamKind::Choice: {
        const auto index = static_cast<std::size_t>(std::max(0.0, v[0]));
        const char* name = index < info.options.size() ? info.options[index].c_str() : "?";
        if (ImGui::BeginCombo("##valor", name)) {
          for (std::size_t i = 0; i < info.options.size(); ++i) {
            if (ImGui::Selectable(info.options[i].c_str(), i == index)) {
              v[0] = static_cast<double>(i);
              changed = instant = true;
            }
          }
          ImGui::EndCombo();
        }
        break;
      }
      case ofx::ParamKind::Rgba:
      case ofx::ParamKind::Rgb: {
        std::array<float, 4> col{};
        for (int k = 0; k < dims && k < 4; ++k) {
          col[static_cast<std::size_t>(k)] = static_cast<float>(v[static_cast<std::size_t>(k)]);
        }
        const bool edited =
            info.kind == ofx::ParamKind::Rgba
                ? ImGui::ColorEdit4("##valor", col.data(), ImGuiColorEditFlags_Float)
                : ImGui::ColorEdit3("##valor", col.data(), ImGuiColorEditFlags_Float);
        for (int k = 0; k < dims && k < 4; ++k) {
          v[static_cast<std::size_t>(k)] = col[static_cast<std::size_t>(k)];
        }
        if (ImGui::IsItemActive()) {
          liveId_ = id;
          liveValues_.assign(v.begin(), v.begin() + std::min(dims, 4));
        }
        changed = ImGui::IsItemDeactivatedAfterEdit() || (edited && !ImGui::IsItemActive());
        break;
      }
      case ofx::ParamKind::StrChoice: {
        // Rótulo da opção cujo valor é o texto de agora.
        const auto it = std::find(info.optionValues.begin(), info.optionValues.end(), value.text);
        const auto index = static_cast<std::size_t>(it - info.optionValues.begin());
        const std::string shown = index < info.options.size() ? info.options[index] : value.text;
        if (ImGui::BeginCombo("##valor", shown.c_str())) {
          for (std::size_t i = 0; i < info.optionValues.size(); ++i) {
            const std::string& lbl =
                i < info.options.size() ? info.options[i] : info.optionValues[i];
            if (ImGui::Selectable(lbl.c_str(), i == index)) {
              value.text = info.optionValues[i];
              changed = instant = true;
            }
          }
          ImGui::EndCombo();
        }
        break;
      }
      case ofx::ParamKind::String:
      case ofx::ParamKind::Custom: {
        std::array<char, 1024> buf{};
        value.text.copy(buf.data(), buf.size() - 1);
        if (info.multiline) {
          ImGui::InputTextMultiline("##valor", buf.data(), buf.size(),
                                    ImVec2(0, ImGui::GetTextLineHeight() * 4));
        } else {
          ImGui::InputText("##valor", buf.data(), buf.size());
        }
        if (ImGui::IsItemDeactivatedAfterEdit()) {
          value.text = buf.data();
          changed = instant = true;
        }
        break;
      }
      case ofx::ParamKind::PushButton:
        if (ImGui::Button(label.c_str())) {
          changed = instant = true;
        }
        break;
      default:
        break;
    }
    if (info.kind != ofx::ParamKind::PushButton) {
      ImGui::SameLine();
      ImGui::TextUnformatted(label.c_str());
    }
    if (!info.hint.empty() && ImGui::IsItemHovered()) {
      ImGui::SetTooltip("%s", info.hint.c_str());
    }
    if (changed) {
      liveId_ = 0;
      for (int k = 0; k < std::min(dims, 4); ++k) {
        value.numbers[static_cast<std::size_t>(k)] = v[static_cast<std::size_t>(k)];
      }
      (void)instant;
      commitParam(s, c, slot, open, info, value);
    }
    if (info.animates && numeric(info) && info.kind != ofx::ParamKind::Choice &&
        info.kind != ofx::ParamKind::Boolean) {
      keyframes(
          s, c,
          model::AutomationTarget{model::AutomationTargetKind::OfxParam, slot.id, 0, info.name},
          dims, &info, value.numbers);
    }
    ImGui::EndDisabled();
    ImGui::PopID();
  }
}

// --- Quadros-chave -----------------------------------------------------------------

void VideoInspector::keyframes(Session& s, const model::Clip& c, model::AutomationTarget target,
                               int dims, const ofx::ParamInfo* info,
                               const std::vector<double>& value) {
  const Id clip = c.id;
  const Flicks t = s.position() - c.origin();
  const Flicks tol = framesToFlicks(1, s.project().settings.frameRate) / 2;
  const auto unit = [&](int k) {
    const double v = k < static_cast<int>(value.size()) ? value[static_cast<std::size_t>(k)] : 0.0;
    return info != nullptr ? info->toUnit(k, v) : std::clamp(v, 0.0, 1.0);
  };
  std::vector<const model::AutomationLane*> lanes;
  for (int k = 0; k < dims; ++k) {
    target.param = static_cast<std::uint32_t>(k);
    if (const model::AutomationLane* l = laneOf(c, target)) {
      lanes.push_back(l);
    }
  }
  ImGui::PushID("chaves");
  if (lanes.empty()) {
    if (ImGui::SmallButton("Animar")) {
      s.edit("Animar parâmetro", [&](model::Transaction& tx) {
        for (int k = 0; k < dims; ++k) {
          target.param = static_cast<std::uint32_t>(k);
          const Id lane = edits::ensureClipLane(tx, clip, target);
          edits::setClipLanePoints(tx, clip, lane, {model::AutomationPoint{t, unit(k)}});
        }
      });
    }
    if (ImGui::IsItemHovered()) {
      ImGui::SetTooltip("Quadro-chave no cursor; o valor passa a seguir a curva do clip");
    }
    ImGui::PopID();
    return;
  }
  // Chaves de todos os componentes, em ordem.
  std::vector<Flicks> keys;
  for (const model::AutomationLane* l : lanes) {
    for (const model::AutomationPoint& p : l->points) {
      keys.push_back(p.time);
    }
  }
  std::sort(keys.begin(), keys.end());
  keys.erase(std::unique(keys.begin(), keys.end()), keys.end());
  const bool here =
      std::any_of(keys.begin(), keys.end(), [&](Flicks k) { return std::abs(k - t) < tol; });
  ImGui::BeginDisabled(keys.empty() || keys.front() >= t - tol);
  if (ImGui::SmallButton("<")) {
    Flicks prev = keys.front();
    for (const Flicks k : keys) {
      if (k < t - tol) {
        prev = k;
      }
    }
    s.locate(c.origin() + prev);
  }
  ImGui::EndDisabled();
  ImGui::SameLine();
  if (ImGui::SmallButton(here ? "Tirar chave" : "Pôr chave")) {
    s.edit("Quadro-chave", [&](model::Transaction& tx) {
      for (int k = 0; k < dims; ++k) {
        target.param = static_cast<std::uint32_t>(k);
        const model::AutomationLane* old = laneOf(c, target);
        const Id lane = edits::ensureClipLane(tx, clip, target);
        std::vector<model::AutomationPoint> pts =
            old != nullptr ? old->points : std::vector<model::AutomationPoint>{};
        if (here) {
          std::erase_if(
              pts, [&](const model::AutomationPoint& p) { return std::abs(p.time - t) < tol; });
        } else {
          pts = upsert(std::move(pts), t, unit(k), tol);
        }
        edits::setClipLanePoints(tx, clip, lane, std::move(pts));
      }
    });
  }
  ImGui::SameLine();
  ImGui::BeginDisabled(keys.empty() || keys.back() <= t + tol);
  if (ImGui::SmallButton(">")) {
    for (const Flicks k : keys) {
      if (k > t + tol) {
        s.locate(c.origin() + k);
        break;
      }
    }
  }
  ImGui::EndDisabled();
  ImGui::SameLine();
  if (ImGui::SmallButton("Parar de animar")) {
    // O valor de agora fica fixo.
    const model::OfxSlot* owner = nullptr;
    for (const model::OfxSlot* sl : {&c.video.generator, &c.video.transition.plugin}) {
      owner = sl->id == target.slot ? sl : owner;
    }
    for (const model::OfxSlot& sl : c.video.effects) {
      owner = sl.id == target.slot ? &sl : owner;
    }
    const std::vector<Id> sel{clip};
    s.edit("Parar de animar", [&](model::Transaction& tx) {
      for (const model::AutomationLane* l : lanes) {
        edits::removeClipLane(tx, clip, l->id);
      }
      if (target.kind == model::AutomationTargetKind::Opacity) {
        model::VideoProps layout = c.video;
        layout.opacity = value.empty() ? c.video.opacity : value[0];
        edits::setVideoLayout(tx, sel, layout);
      } else if (owner != nullptr && info != nullptr) {
        edits::setOfxParam(tx, clip, owner->id, model::OfxParamValue{info->name, value, {}});
      }
    });
  }
  ImGui::SameLine();
  ImGui::TextDisabled("%zu chaves", keys.size());
  ImGui::PopID();
}

}  // namespace naar::ui
