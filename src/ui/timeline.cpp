#include "ui/timeline.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <format>

#include "model/edits.h"
#include "platform/win/paths.h"
#include "ui/edit_actions.h"

namespace naar::ui {

namespace edits = model::edits;
using model::Id;
using model::kNoId;

namespace {

constexpr double kMinPxPerSec = 0.2;
constexpr double kMaxPxPerSec = 48000.0;  // ~1 amostra por pixel

double seconds(Flicks t) {
  return static_cast<double>(t) / static_cast<double>(kFlicksPerSecond);
}
Flicks flicks(double s) {
  return static_cast<Flicks>(std::llround(s * static_cast<double>(kFlicksPerSecond)));
}

float scale() {
  return ImGui::GetFontSize() / 16.0f;
}

std::string mediaName(const model::Project& p, Id media) {
  const model::Media* m = p.findMedia(media);
  if (m == nullptr) {
    return "?";
  }
  return platform::toUtf8(platform::fromUtf8Path(m->path).filename().wstring());
}

const model::AutomationLane* findLane(const model::Track& t,
                                      const model::AutomationTarget& target) {
  for (const model::AutomationLane& l : t.automation) {
    if (l.target == target) {
      return &l;
    }
  }
  return nullptr;
}

// Valor de agora do alvo (linha guia de uma faixa ainda sem pontos).
double laneValue(Session& s, const model::Track& t, const model::AutomationTarget& target) {
  switch (target.kind) {
    case model::AutomationTargetKind::Pan:
      return model::panToNormalized(t.pan);
    case model::AutomationTargetKind::PluginParam:
      if (plugins::IPluginInstance* p = s.instance(target.slot)) {
        return p->paramValue(target.param);
      }
      return 0.5;
    case model::AutomationTargetKind::Opacity:
    case model::AutomationTargetKind::OfxParam:
      return 0.5;  // faixas de clip (etapa 8): não ficam na trilha
    case model::AutomationTargetKind::Volume:
      break;
  }
  return model::volumeToNormalized(t.volumeDb);
}

ImU32 laneColor(model::AutomationTargetKind kind) {
  switch (kind) {
    case model::AutomationTargetKind::Pan:
      return IM_COL32(120, 220, 120, 230);
    case model::AutomationTargetKind::PluginParam:
    case model::AutomationTargetKind::OfxParam:
      return IM_COL32(200, 140, 240, 230);
    case model::AutomationTargetKind::Opacity:
      return IM_COL32(120, 200, 250, 230);
    case model::AutomationTargetKind::Volume:
      break;
  }
  return IM_COL32(250, 200, 80, 230);
}

}  // namespace

// --- Geometria -------------------------------------------------------------------

float TimelineView::xAt(Flicks t) const {
  return lanesMin_.x + static_cast<float>((seconds(t) - viewStart_) * pxPerSec_);
}

Flicks TimelineView::timeAt(float x) const {
  return flicks(viewStart_ + static_cast<double>(x - lanesMin_.x) / pxPerSec_);
}

Flicks TimelineView::snap(const Session& s, const EditorState& e, Flicks t) const {
  if (!e.snap || ImGui::GetIO().KeyAlt) {
    return std::max<Flicks>(0, t);
  }
  return snapToGrid(s.project().settings.tempo, std::max<Flicks>(0, t), pxPerSec_);
}

int TimelineView::rowAt(float y) const {
  const float th = trackHeight_ * scale();
  for (int i = 0; i < static_cast<int>(rows_.size()); ++i) {
    const Row& r = rows_[static_cast<std::size_t>(i)];
    if (y >= r.y && y < r.y + th) {
      return i;
    }
  }
  return -1;
}

int TimelineView::laneIndex(const model::Project& p, Id track) const {
  const model::Track* target = p.findTrack(track);
  if (target == nullptr ||
      (target->kind != model::TrackKind::Audio && target->kind != model::TrackKind::Video)) {
    return -1;
  }
  int n = 0;
  for (const model::Track& t : p.tracks) {
    if (t.id == track) {
      return n;
    }
    n += t.kind == target->kind ? 1 : 0;
  }
  return -1;
}

TimelineView::Hit TimelineView::hitClip(const Session& s, ImVec2 p) const {
  Hit h;
  const int ri = rowAt(p.y);
  if (ri < 0 || p.x < lanesMin_.x || p.x > lanesMax_.x) {
    return h;
  }
  const Row& row = rows_[static_cast<std::size_t>(ri)];
  const model::Track* t = s.project().findTrack(row.track);
  if (t == nullptr || !row.clips) {
    return h;
  }
  const float k = scale();
  const float edge = 6.0f * k;
  for (auto it = t->clips.rbegin(); it != t->clips.rend(); ++it) {
    const model::Clip& c = *it;
    const float x0 = xAt(c.start);
    const float x1 = xAt(c.end());
    if (p.x < x0 - 1.0f || p.x > x1 + 1.0f) {
      continue;
    }
    h.clip = c.id;
    h.track = t->id;
    const float localY = p.y - row.y;
    const float fi = xAt(c.start + c.fadeIn.length);
    const float fo = xAt(c.end() - c.fadeOut.length);
    const bool fades = c.kind == model::ClipKind::Audio && localY < 12.0f * k;
    if (fades && std::fabs(p.x - fi) < edge && x1 - x0 > 2 * edge) {
      h.zone = Zone::FadeIn;
    } else if (fades && std::fabs(p.x - fo) < edge && x1 - x0 > 2 * edge) {
      h.zone = Zone::FadeOut;
    } else if (p.x - x0 < edge && x1 - x0 > 3 * edge) {
      h.zone = Zone::TrimStart;
    } else if (x1 - p.x < edge && x1 - x0 > 3 * edge) {
      h.zone = Zone::TrimEnd;
    } else {
      h.zone = Zone::Body;
    }
    return h;
  }
  return h;
}

bool TimelineView::hitTest(ImVec2 point, Flicks* time, Id* track) const {
  if (point.x < lanesMin_.x || point.x > lanesMax_.x || point.y < lanesMin_.y ||
      point.y > lanesMax_.y) {
    return false;
  }
  *time = std::max<Flicks>(0, timeAt(point.x));
  const int ri = rowAt(point.y);
  *track = ri >= 0 && rows_[static_cast<std::size_t>(ri)].clips
               ? rows_[static_cast<std::size_t>(ri)].track
               : kNoId;
  return true;
}

void TimelineView::zoom(double factor, Flicks around) {
  const float x = xAt(around);
  pxPerSec_ = std::clamp(pxPerSec_ * factor, kMinPxPerSec, kMaxPxPerSec);
  viewStart_ = std::max(0.0, seconds(around) - static_cast<double>(x - lanesMin_.x) / pxPerSec_);
}

void TimelineView::showTime(Flicks t) {
  const double width = static_cast<double>(lanesMax_.x - lanesMin_.x) / pxPerSec_;
  const double s = seconds(t);
  if (s < viewStart_ || s > viewStart_ + width * 0.95) {
    viewStart_ = std::max(0.0, s - width * 0.1);
  }
}

// --- Desenho ---------------------------------------------------------------------

void TimelineView::draw(Session& s, EditorState& e, bool* open) {
  if (!ImGui::Begin("Timeline", open,
                    ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse)) {
    ImGui::End();
    return;
  }
  const float k = scale();
  drawToolbar(s, e);
  const ImVec2 origin = ImGui::GetCursorScreenPos();
  const ImVec2 avail = ImGui::GetContentRegionAvail();
  headerWidth_ = 200.0f * k;
  rulerHeight_ = ImGui::GetFrameHeight() * 1.2f;
  const float scrollbarH = 12.0f * k;
  lanesMin_ = ImVec2(origin.x + headerWidth_, origin.y + rulerHeight_);
  lanesMax_ = ImVec2(origin.x + avail.x, origin.y + avail.y - scrollbarH);
  if (lanesMax_.x - lanesMin_.x < 40.0f || lanesMax_.y - lanesMin_.y < 20.0f) {
    ImGui::End();
    return;
  }

  const float th = trackHeight_ * k;
  // Trilhas de vídeo primeiro (o modelo as mantém antes das outras), depois
  // áudio e barramentos; o master fica no mixer.
  const auto shown = [](const model::Track& t) {
    return t.kind == model::TrackKind::Audio || t.kind == model::TrackKind::Bus ||
           t.kind == model::TrackKind::Video;
  };
  int count = 0;
  for (const model::Track& t : s.project().tracks) {
    count += shown(t) ? 1 : 0;
  }
  const float contentH = static_cast<float>(count) * th + th;  // espaço para soltar abaixo
  scrollY_ = std::clamp(scrollY_, 0.0f, std::max(0.0f, contentH - (lanesMax_.y - lanesMin_.y)));
  rows_.clear();
  float y = lanesMin_.y - scrollY_;
  for (const model::Track& t : s.project().tracks) {
    if (shown(t)) {
      rows_.push_back({t.id, y,
                       t.kind == model::TrackKind::Audio || t.kind == model::TrackKind::Video,
                       t.kind == model::TrackKind::Video});
      y += th;
    }
  }

  // Cursor seguindo a reprodução.
  const Flicks pos = s.position();
  if (s.playing() && e.followPlayhead && drag_ == DragKind::None) {
    const float px = xAt(pos);
    if (px > lanesMax_.x - 20.0f * k || px < lanesMin_.x) {
      viewStart_ = std::max(0.0, seconds(pos) - 20.0 * k / pxPerSec_);
    }
  }

  // Entrada da área das trilhas.
  ImGui::SetCursorScreenPos(lanesMin_);
  ImGui::InvisibleButton("##lanes", ImVec2(lanesMax_.x - lanesMin_.x, lanesMax_.y - lanesMin_.y),
                         ImGuiButtonFlags_MouseButtonLeft | ImGuiButtonFlags_MouseButtonRight);
  handleDrop(s, e);
  handleLanes(s, e);

  ImDrawList* dl = ImGui::GetWindowDrawList();
  dl->PushClipRect(lanesMin_, lanesMax_, true);
  dl->AddRectFilled(lanesMin_, lanesMax_, IM_COL32(24, 24, 28, 255));
  for (std::size_t i = 0; i < rows_.size(); ++i) {
    const Row& r = rows_[i];
    const bool sel = r.track == e.selectedTrack;
    const ImU32 bg = sel            ? IM_COL32(40, 42, 52, 255)
                     : (i % 2 == 0) ? IM_COL32(28, 28, 33, 255)
                                    : IM_COL32(31, 31, 37, 255);
    dl->AddRectFilled(ImVec2(lanesMin_.x, r.y), ImVec2(lanesMax_.x, r.y + th), bg);
    dl->AddLine(ImVec2(lanesMin_.x, r.y + th - 1), ImVec2(lanesMax_.x, r.y + th - 1),
                IM_COL32(16, 16, 18, 255));
  }
  drawGrid(s, dl);
  const Session::Loop& loop = s.loop();
  if (loop.end > loop.start) {
    dl->AddRectFilled(ImVec2(xAt(loop.start), lanesMin_.y), ImVec2(xAt(loop.end), lanesMax_.y),
                      loop.enabled ? IM_COL32(90, 140, 220, 28) : IM_COL32(120, 120, 120, 14));
  }
  drawClips(s, e, dl);
  drawAutomation(s, e, dl);
  if (drag_ == DragKind::Marquee) {
    const ImVec2 m = ImGui::GetIO().MousePos;
    const ImVec2 a(std::min(m.x, pressPos_.x), std::min(m.y, pressPos_.y));
    const ImVec2 b(std::max(m.x, pressPos_.x), std::max(m.y, pressPos_.y));
    dl->AddRectFilled(a, b, IM_COL32(120, 170, 255, 30));
    dl->AddRect(a, b, IM_COL32(120, 170, 255, 160));
  }
  const float px = xAt(pos);
  dl->AddLine(ImVec2(px, lanesMin_.y), ImVec2(px, lanesMax_.y), IM_COL32(255, 80, 70, 230),
              1.5f * k);
  dl->PopClipRect();

  drawRuler(s, e, dl);
  drawHeaders(s, e);
  drawScrollbar(s);
  clipMenu(s, e);
  laneMenu(s, e);

  ImGui::SetCursorScreenPos(origin);
  ImGui::Dummy(avail);
  ImGui::End();
}

void TimelineView::drawToolbar(Session& s, EditorState& e) {
  if (ImGui::Button("+ Áudio")) {
    actions::addTrack(s, e, model::TrackKind::Audio);
  }
  ImGui::SameLine();
  if (ImGui::Button("+ Barramento")) {
    actions::addTrack(s, e, model::TrackKind::Bus);
  }
  ImGui::SameLine();
  if (ImGui::Button("+ Vídeo")) {
    actions::addTrack(s, e, model::TrackKind::Video);
  }
  ImGui::SameLine();
  ImGui::Checkbox("Grade", &e.snap);
  ImGui::SameLine();
  ImGui::Checkbox("Ripple", &e.ripple);
  ImGui::SameLine();
  ImGui::Checkbox("Seguir", &e.followPlayhead);
  ImGui::SameLine();
  if (ImGui::Button("-")) {
    zoom(1.0 / 1.5, s.position());
  }
  ImGui::SameLine();
  if (ImGui::Button("+")) {
    zoom(1.5, s.position());
  }
  ImGui::SameLine();
  if (ImGui::Button("Tudo")) {
    const double end = std::max(10.0, seconds(s.project().endTime()) * 1.05);
    pxPerSec_ = std::clamp(static_cast<double>(lanesMax_.x - lanesMin_.x) / end, kMinPxPerSec,
                           kMaxPxPerSec);
    viewStart_ = 0.0;
  }
}

void TimelineView::drawGrid(Session& s, ImDrawList* dl) {
  const model::TempoMap& tempo = s.project().settings.tempo;
  const Flicks t0 = timeAt(lanesMin_.x);
  const Flicks t1 = timeAt(lanesMax_.x);
  const double step = gridQuarters(tempo, t0, pxPerSec_);
  const double q0 = tempo.quartersAt(std::max<Flicks>(0, t0));
  const double q1 = tempo.quartersAt(t1);
  for (double q = std::ceil(q0 / step) * step; q <= q1; q += step) {
    const Flicks t = tempo.timeAtQuarters(q);
    const bool bar = std::fabs(tempo.barStartQuarters(t) - q) < 1e-6;
    const float x = xAt(t);
    dl->AddLine(ImVec2(x, lanesMin_.y), ImVec2(x, lanesMax_.y),
                bar ? IM_COL32(70, 70, 82, 255) : IM_COL32(44, 44, 52, 255));
  }
}

void TimelineView::drawRuler(Session& s, EditorState& e, ImDrawList* dl) {
  const float k = scale();
  const ImVec2 a(lanesMin_.x, lanesMin_.y - rulerHeight_);
  const ImVec2 b(lanesMax_.x, lanesMin_.y);
  ImGui::SetCursorScreenPos(a);
  ImGui::InvisibleButton("##ruler", ImVec2(b.x - a.x, b.y - a.y),
                         ImGuiButtonFlags_MouseButtonLeft | ImGuiButtonFlags_MouseButtonRight);
  const ImGuiIO& io = ImGui::GetIO();
  if (ImGui::IsItemHovered()) {
    wheel(s);
  }
  // Marcador de andamento sob o mouse (metade de baixo da régua).
  const model::TempoMap& tempoMap = s.project().settings.tempo;
  int marker = -1;
  if (io.MousePos.y > a.y + (b.y - a.y) * 0.45f) {
    for (int i = 0; i < static_cast<int>(tempoMap.points.size()); ++i) {
      if (std::fabs(xAt(tempoMap.points[static_cast<std::size_t>(i)].time) - io.MousePos.x) <
          6.0f * k) {
        marker = i;
      }
    }
  }
  if (ImGui::IsItemClicked(ImGuiMouseButton_Left) && marker >= 0) {
    const model::TempoPoint& tp = tempoMap.points[static_cast<std::size_t>(marker)];
    tempoIndex_ = marker;
    tempoTime_ = tp.time;
    tempoBpm_ = tp.bpm;
    tempoNum_ = tp.numerator;
    tempoDen_ = tp.denominator;
    openTempo_ = true;
  } else if (ImGui::IsItemClicked(ImGuiMouseButton_Left)) {
    rulerLoopDrag_ = io.KeyShift;
    loopFrom_ = snap(s, e, timeAt(io.MousePos.x));
    if (!rulerLoopDrag_) {
      s.locate(loopFrom_);
    }
  }
  if (ImGui::IsItemClicked(ImGuiMouseButton_Right)) {
    tempoTime_ = std::max<Flicks>(0, timeAt(io.MousePos.x));
  }
  if (ImGui::IsItemActive() && ImGui::IsMouseDragging(ImGuiMouseButton_Left, 2.0f)) {
    const Flicks t = snap(s, e, timeAt(io.MousePos.x));
    if (rulerLoopDrag_) {
      // O loop só muda ao soltar (mudar o loop reposiciona a leitura do disco).
      dl->AddRectFilled(ImVec2(xAt(std::min(loopFrom_, t)), a.y),
                        ImVec2(xAt(std::max(loopFrom_, t)), b.y), IM_COL32(90, 140, 220, 90));
    } else if (!s.playing()) {
      s.locate(t);  // arrastar o cursor parado
      s.scrub(t);   // só com o scrub de áudio ligado nas configurações
    }
  }
  if (rulerLoopDrag_ && ImGui::IsMouseReleased(ImGuiMouseButton_Left)) {
    const Flicks t = snap(s, e, timeAt(io.MousePos.x));
    if (t != loopFrom_) {
      s.setLoop({true, std::min(loopFrom_, t), std::max(loopFrom_, t)});
    }
    rulerLoopDrag_ = false;
  }
  if (ImGui::BeginPopupContextItem("ruler_menu")) {
    Session::Loop l = s.loop();
    if (ImGui::MenuItem("Loop ligado", nullptr, l.enabled, l.end > l.start)) {
      l.enabled = !l.enabled;
      s.setLoop(l);
    }
    if (ImGui::MenuItem("Limpar loop")) {
      s.setLoop({});
    }
    ImGui::Separator();
    if (ImGui::MenuItem("Andamento e compasso aqui...")) {
      const model::TempoPoint& tp = tempoMap.at(tempoTime_);
      tempoIndex_ = -1;
      tempoBpm_ = tp.bpm;
      tempoNum_ = tp.numerator;
      tempoDen_ = tp.denominator;
      openTempo_ = true;
    }
    ImGui::EndPopup();
  }
  if (openTempo_) {
    ImGui::OpenPopup("tempo");
    openTempo_ = false;
  }
  tempoPopup(s);

  dl->PushClipRect(a, b, true);
  dl->AddRectFilled(a, b, IM_COL32(34, 34, 40, 255));
  const Session::Loop& loop = s.loop();
  if (loop.end > loop.start) {
    dl->AddRectFilled(ImVec2(xAt(loop.start), a.y), ImVec2(xAt(loop.end), b.y),
                      loop.enabled ? IM_COL32(90, 140, 220, 120) : IM_COL32(110, 110, 120, 70));
  }
  const model::TempoMap& tempo = s.project().settings.tempo;
  std::int64_t bar = 0;
  tempo.barStartQuarters(std::max<Flicks>(0, timeAt(a.x)), &bar);
  // Passo em compassos com pelo menos 48 px entre rótulos.
  std::int64_t every = 1;
  const double barPx = static_cast<double>(xAt(tempo.barStart(bar + 1)) - xAt(tempo.barStart(bar)));
  while (barPx * static_cast<double>(every) < 48.0 * k) {
    every *= 2;
  }
  for (std::int64_t n = bar - bar % every;; n += every) {
    const Flicks t = tempo.barStart(n);
    const float x = xAt(t);
    if (x > b.x) {
      break;
    }
    dl->AddLine(ImVec2(x, b.y - 8.0f * k), ImVec2(x, b.y), IM_COL32(160, 160, 170, 255));
    const std::string label = std::to_string(n + 1);
    dl->AddText(ImVec2(x + 3.0f * k, a.y + 2.0f * k), IM_COL32(190, 190, 200, 255), label.c_str());
  }
  // Pontos do mapa de andamento: marcador e "120 4/4".
  for (const model::TempoPoint& tp : tempo.points) {
    const float x = xAt(tp.time);
    if (x < a.x - 200.0f * k || x > b.x) {
      continue;
    }
    const float y = a.y + (b.y - a.y) * 0.5f;
    dl->AddTriangleFilled(ImVec2(x, y), ImVec2(x + 7.0f * k, y + 4.0f * k), ImVec2(x, b.y - 1.0f),
                          IM_COL32(240, 170, 70, 255));
    const std::string label =
        std::format("{:g} {}/{}", std::round(tp.bpm * 100.0) / 100.0, tp.numerator, tp.denominator);
    dl->AddText(ImGui::GetFont(), ImGui::GetFontSize() * 0.85f, ImVec2(x + 9.0f * k, y),
                IM_COL32(240, 190, 120, 255), label.c_str());
  }
  const float px = xAt(s.position());
  dl->AddTriangleFilled(ImVec2(px - 5 * k, b.y - 9 * k), ImVec2(px + 5 * k, b.y - 9 * k),
                        ImVec2(px, b.y), IM_COL32(255, 80, 70, 255));
  dl->PopClipRect();
}

void TimelineView::tempoPopup(Session& s) {
  if (!ImGui::BeginPopup("tempo")) {
    return;
  }
  const float k = scale();
  const model::TempoMap& tempo = s.project().settings.tempo;
  std::int64_t bar = 0;
  tempo.barStartQuarters(tempoTime_, &bar);
  if (tempoIndex_ == 0) {
    ImGui::TextUnformatted("Andamento do começo");
  } else {
    ImGui::Text("Compasso %lld", static_cast<long long>(bar + 1));
  }
  ImGui::SetNextItemWidth(110.0f * k);
  ImGui::InputDouble("BPM", &tempoBpm_, 1.0, 10.0, "%.2f");
  tempoBpm_ = std::clamp(tempoBpm_, edits::kMinBpm, edits::kMaxBpm);
  ImGui::SetNextItemWidth(110.0f * k);
  ImGui::InputInt("Tempos", &tempoNum_);
  tempoNum_ = std::clamp(tempoNum_, 1, 64);
  ImGui::SetNextItemWidth(110.0f * k);
  const std::string den = std::to_string(tempoDen_);
  if (ImGui::BeginCombo("Figura", den.c_str())) {
    for (const int d : {1, 2, 4, 8, 16, 32}) {
      if (ImGui::Selectable(std::to_string(d).c_str(), d == tempoDen_)) {
        tempoDen_ = d;
      }
    }
    ImGui::EndCombo();
  }
  ImGui::TextDisabled("Os clips MIDI acompanham o andamento; o áudio fica no lugar.");
  if (ImGui::Button("Aplicar")) {
    const double bpm = tempoBpm_;
    const int num = tempoNum_;
    const int dn = tempoDen_;
    if (tempoIndex_ >= 0) {
      const auto index = static_cast<std::size_t>(tempoIndex_);
      s.edit("Andamento",
             [&](model::Transaction& tx) { edits::setTempoPoint(tx, index, bpm, num, dn); });
    } else {
      actions::setTempoAt(s, tempoTime_, bpm, num, dn);
    }
    ImGui::CloseCurrentPopup();
  }
  ImGui::SameLine();
  if (tempoIndex_ > 0 && ImGui::Button("Apagar ponto")) {
    const auto index = static_cast<std::size_t>(tempoIndex_);
    s.edit("Apagar andamento", [&](model::Transaction& tx) { edits::removeTempoPoint(tx, index); });
    ImGui::CloseCurrentPopup();
  }
  if (tempoIndex_ > 0) {
    ImGui::SameLine();
  }
  if (ImGui::Button("Cancelar")) {
    ImGui::CloseCurrentPopup();
  }
  ImGui::EndPopup();
}

void TimelineView::drawHeaders(Session& s, EditorState& e) {
  const float k = scale();
  const float th = trackHeight_ * k;
  const ImVec2 hMin(lanesMin_.x - headerWidth_, lanesMin_.y);
  const ImVec2 hMax(lanesMin_.x, lanesMax_.y);
  ImDrawList* dl = ImGui::GetWindowDrawList();
  ImGui::PushClipRect(hMin, hMax, true);
  for (const Row& r : rows_) {
    if (r.y + th < hMin.y || r.y > hMax.y) {
      continue;
    }
    const model::Track* t = s.project().findTrack(r.track);
    if (t == nullptr) {
      continue;
    }
    ImGui::PushID(static_cast<int>(t->id));
    const bool sel = t->id == e.selectedTrack;
    dl->AddRectFilled(ImVec2(hMin.x, r.y), ImVec2(hMax.x - 1, r.y + th - 1),
                      sel ? IM_COL32(52, 56, 72, 255) : IM_COL32(36, 36, 42, 255));
    if (t->kind == model::TrackKind::Bus) {
      dl->AddRectFilled(ImVec2(hMin.x, r.y), ImVec2(hMin.x + 4 * k, r.y + th - 1),
                        IM_COL32(200, 150, 70, 255));
    } else if (t->kind == model::TrackKind::Video) {
      dl->AddRectFilled(ImVec2(hMin.x, r.y), ImVec2(hMin.x + 4 * k, r.y + th - 1),
                        IM_COL32(170, 110, 210, 255));
    }
    ImGui::SetCursorScreenPos(ImVec2(hMin.x, r.y));
    ImGui::SetNextItemAllowOverlap();
    ImGui::InvisibleButton("##head", ImVec2(headerWidth_ - 1, th - 1),
                           ImGuiButtonFlags_MouseButtonLeft | ImGuiButtonFlags_MouseButtonRight);
    if (ImGui::IsItemClicked(ImGuiMouseButton_Left) ||
        ImGui::IsItemClicked(ImGuiMouseButton_Right)) {
      e.selectedTrack = t->id;
      if (t->kind == model::TrackKind::Audio) {
        s.setKeyboardTrack(t->id);
      }
    }
    if (ImGui::IsItemHovered() && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) {
      renameTrack_ = t->id;
      std::snprintf(renameBuf_, sizeof(renameBuf_), "%s", t->name.c_str());
      ImGui::OpenPopup("renomear");
    }
    if (ImGui::BeginDragDropTarget()) {
      if (const ImGuiPayload* pl = ImGui::AcceptDragDropPayload(kDragPlugin)) {
        if (onPluginDrop) {
          onPluginDrop(*static_cast<const int*>(pl->Data), t->id);
        }
      }
      ImGui::EndDragDropTarget();
    }
    if (ImGui::BeginPopupContextItem("track_menu")) {
      if (ImGui::MenuItem("Renomear...")) {
        renameTrack_ = t->id;
        std::snprintf(renameBuf_, sizeof(renameBuf_), "%s", t->name.c_str());
        ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
        ImGui::OpenPopup("renomear");
      } else {
        if (t->kind != model::TrackKind::Video && ImGui::BeginMenu("Saída")) {
          const Id track = t->id;
          if (ImGui::MenuItem("Master", nullptr, t->output == kNoId)) {
            s.edit("Saída", [&](model::Transaction& tx) { edits::setOutput(tx, track, kNoId); });
          }
          for (const model::Track& bus : s.project().tracks) {
            if (bus.kind != model::TrackKind::Bus || bus.id == track) {
              continue;
            }
            const bool cycle = edits::wouldCreateCycle(s.project(), track, bus.id);
            if (ImGui::MenuItem(bus.name.c_str(), nullptr, t->output == bus.id, !cycle)) {
              const Id busId = bus.id;
              s.edit("Saída", [&](model::Transaction& tx) { edits::setOutput(tx, track, busId); });
            }
          }
          ImGui::EndMenu();
        }
        if (t->kind == model::TrackKind::Audio &&
            ImGui::MenuItem("Receber o teclado", nullptr, s.keyboardTrack() == t->id)) {
          s.setKeyboardTrack(t->id);
        }
        ImGui::Separator();
        if (ImGui::MenuItem("Apagar trilha")) {
          e.selectedTrack = t->id;
          actions::deleteSelectedTrack(s, e);
        }
        ImGui::EndPopup();
      }
    }
    if (renameTrack_ == t->id && ImGui::BeginPopup("renomear")) {
      ImGui::SetKeyboardFocusHere();
      if (ImGui::InputText(
              "##nome", renameBuf_, sizeof(renameBuf_),
              ImGuiInputTextFlags_EnterReturnsTrue | ImGuiInputTextFlags_AutoSelectAll)) {
        const Id track = t->id;
        const std::string name = renameBuf_;
        s.edit("Renomear", [&](model::Transaction& tx) {
          if (model::Track* tr = tx.track(track)) {
            tr->name = name;
          }
        });
        renameTrack_ = kNoId;
        ImGui::CloseCurrentPopup();
      }
      ImGui::EndPopup();
    }

    // Nome e botões.
    dl->AddText(ImVec2(hMin.x + 8 * k, r.y + 4 * k), IM_COL32(220, 220, 228, 255), t->name.c_str());
    // Um plugin da trilha caiu: aviso no cabeçalho (Recarregar no inspetor).
    const bool fallen =
        std::any_of(t->inserts.begin(), t->inserts.end(),
                    [&](const model::PluginSlot& p) { return s.slotCrashed(p.id); });
    if (fallen) {
      dl->AddText(ImVec2(hMin.x + 8 * k, r.y + 8 * k + ImGui::GetTextLineHeight()),
                  IM_COL32(240, 120, 100, 255), "plugin caiu");
    }
    const float bw = ImGui::GetFrameHeight();
    const bool audioTrack = t->kind == model::TrackKind::Audio;
    const bool videoTrack = t->kind == model::TrackKind::Video;
    const int buttons = audioTrack ? 5 : videoTrack ? 1 : 3;
    float bx = hMax.x - static_cast<float>(buttons) * (bw + 2 * k) - 4 * k;
    const auto toggle = [&](const char* label, bool on, ImU32 color) {
      ImGui::SetCursorScreenPos(ImVec2(bx, r.y + 4 * k + ImGui::GetTextLineHeight()));
      if (on) {
        ImGui::PushStyleColor(ImGuiCol_Button, color);
      }
      const bool clicked = ImGui::Button(label, ImVec2(bw, bw));
      if (on) {
        ImGui::PopStyleColor();
      }
      bx += bw + 2 * k;
      return clicked;
    };
    if (toggle("M", t->mute, IM_COL32(200, 120, 40, 255))) {
      actions::toggleMute(s, t->id);
    }
    if (videoTrack && ImGui::IsItemHovered()) {
      ImGui::SetTooltip("Esconder a trilha no preview");
    }
    if (videoTrack) {
      ImGui::PopID();
      continue;
    }
    if (toggle("S", t->solo, IM_COL32(200, 180, 40, 255))) {
      actions::toggleSolo(s, t->id);
    }
    if (toggle("A", e.autoTrack == t->id, IM_COL32(70, 130, 200, 255))) {
      if (e.autoTrack == t->id) {
        e.autoTrack = kNoId;
      } else {
        e.autoTrack = t->id;
        if (e.autoTarget.kind == model::AutomationTargetKind::PluginParam) {
          e.autoTarget = {};  // parâmetro de plugin: escolhido no inspetor
        }
      }
    }
    if (ImGui::IsItemHovered()) {
      ImGui::SetTooltip("Editar automação");
    }
    if (audioTrack) {
      if (toggle("R", t->armed, IM_COL32(200, 50, 50, 255))) {
        actions::toggleArm(s, t->id);
      }
      if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip("Armar para gravar (entrada %d%s)", t->input.channel + 1,
                          t->input.stereo ? std::format("-{}", t->input.channel + 2).c_str() : "");
      }
      if (toggle("I", t->monitor, IM_COL32(60, 160, 120, 255))) {
        actions::toggleMonitor(s, t->id);
      }
      if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip("Monitorar a entrada (ouvir enquanto toca ou grava)");
      }
    }
    if (e.autoTrack == t->id && th > 2.6f * ImGui::GetFrameHeight()) {
      ImGui::SetCursorScreenPos(
          ImVec2(hMin.x + 8 * k, r.y + 8 * k + ImGui::GetTextLineHeight() + bw));
      ImGui::SetNextItemWidth(110 * k);
      if (e.autoTarget.kind == model::AutomationTargetKind::PluginParam) {
        ImGui::TextDisabled("parâmetro %u", e.autoTarget.param);
      } else {
        int kind = e.autoTarget.kind == model::AutomationTargetKind::Pan ? 1 : 0;
        if (ImGui::Combo("##alvo", &kind, "Volume\0Pan\0")) {
          e.autoTarget = {
              kind == 1 ? model::AutomationTargetKind::Pan : model::AutomationTargetKind::Volume,
              kNoId,
              0,
              {}};
        }
      }
    } else if (t->kind == model::TrackKind::Audio && s.keyboardTrack() == t->id) {
      dl->AddText(ImVec2(hMin.x + 8 * k, r.y + 8 * k + ImGui::GetTextLineHeight() + bw),
                  IM_COL32(130, 130, 145, 255), "teclado");
    }
    ImGui::PopID();
  }
  ImGui::PopClipRect();
}

void TimelineView::drawClips(Session& s, EditorState& e, ImDrawList* dl) {
  const model::Project& p = s.project();
  const float th = trackHeight_ * scale();
  const Flicks v0 = timeAt(lanesMin_.x);
  const Flicks v1 = timeAt(lanesMax_.x);
  std::vector<Id> moving;
  if (drag_ == DragKind::Move) {
    moving = edits::withLinked(p, e.selectedClips);
  }
  for (const Row& r : rows_) {
    if (!r.clips || r.y > lanesMax_.y || r.y + th < lanesMin_.y) {
      continue;
    }
    const model::Track* t = p.findTrack(r.track);
    for (const model::Clip& c : t->clips) {
      if (c.end() < v0 || c.start > v1) {
        continue;
      }
      Flicks start = c.start;
      Flicks length = c.length;
      if (drag_ == DragKind::TrimStart || drag_ == DragKind::TrimEnd) {
        const bool target = c.id == pressClip_ || (e.isSelected(pressClip_) && e.isSelected(c.id));
        if (target) {
          if (drag_ == DragKind::TrimStart) {
            const Flicks d = std::min(dragDelta_, c.length - edits::kMinClipLength);
            start += d;
            length -= d;
          } else {
            length = std::max(edits::kMinClipLength, length + dragDelta_);
          }
        }
      }
      drawClip(s, e, dl, c, r.y, start, length, false);
    }
  }
  // Fantasmas do arrasto.
  if (drag_ == DragKind::Move) {
    // Como edits::moveClips: um deslocamento só para todos, que para na
    // primeira e na última trilha do tipo de cada clip.
    const auto lanesOf = [&](bool video) {
      return static_cast<int>(std::count_if(
          rows_.begin(), rows_.end(), [&](const Row& r) { return r.clips && r.video == video; }));
    };
    int delta = dragTrackDelta_;
    for (const Id id : moving) {
      Id trackId = kNoId;
      std::size_t idx = 0;
      if (p.findClip(id, &trackId, &idx)) {
        const int ord = laneIndex(p, trackId);
        const bool video = p.findTrack(trackId)->kind == model::TrackKind::Video;
        delta = ord < 0 ? 0 : std::clamp(delta, -ord, lanesOf(video) - 1 - ord);
      }
    }
    for (const Id id : moving) {
      Id trackId = kNoId;
      std::size_t idx = 0;
      if (!p.findClip(id, &trackId, &idx)) {
        continue;
      }
      const bool video = p.findTrack(trackId)->kind == model::TrackKind::Video;
      const int target = laneIndex(p, trackId) + delta;
      for (const Row& r : rows_) {
        if (r.clips && r.video == video && laneIndex(p, r.track) == target) {
          const model::Clip& c = *p.clip(id);
          drawClip(s, e, dl, c, r.y, std::max<Flicks>(0, c.start + dragDelta_), c.length, true);
        }
      }
    }
  }
}

void TimelineView::drawClip(Session& s, EditorState& e, ImDrawList* dl, const model::Clip& c,
                            float rowY, Flicks start, Flicks length, bool ghost) {
  const float k = scale();
  const float th = trackHeight_ * k;
  const ImVec2 a(xAt(start), rowY + 2.0f * k);
  const ImVec2 b(std::max(xAt(start + length), a.x + 2.0f), rowY + th - 3.0f * k);
  const bool sel = e.isSelected(c.id);
  const bool midi = c.kind == model::ClipKind::Midi;
  const bool online = midi || c.kind == model::ClipKind::Generator || s.mediaOnline(c.media);
  if (ghost) {
    dl->AddRectFilled(a, b, IM_COL32(120, 180, 255, 40), 3.0f * k);
    dl->AddRect(a, b, IM_COL32(150, 200, 255, 220), 3.0f * k, 0, 1.5f * k);
    return;
  }
  const ImU32 fill = !online ? IM_COL32(90, 40, 40, 255)
                     : midi  ? (sel ? IM_COL32(96, 82, 140, 255) : IM_COL32(70, 60, 108, 255))
                     : sel   ? IM_COL32(58, 110, 120, 255)
                             : IM_COL32(44, 82, 92, 255);
  dl->AddRectFilled(a, b, fill, 3.0f * k);
  const float titleH = ImGui::GetTextLineHeight() + 2.0f * k;
  dl->PushClipRect(a, b, true);
  if (midi) {
    const std::string title = std::format("MIDI  {} notas", c.notes.size());
    dl->AddText(ImVec2(a.x + 4.0f * k, a.y + 1.0f), IM_COL32(235, 230, 245, 255), title.c_str());
    drawMidi(dl, c, ImVec2(a.x, a.y + titleH), b, start);
    dl->PopClipRect();
    dl->AddRect(a, b, sel ? IM_COL32(210, 190, 250, 255) : IM_COL32(26, 22, 40, 255), 3.0f * k, 0,
                sel ? 1.5f * k : 1.0f);
    return;
  }
  if (c.kind == model::ClipKind::Generator) {
    // Gerador OFX: sem mídia, o nome do plugin e os efeitos.
    dl->AddRectFilled(a, b, sel ? IM_COL32(150, 110, 60, 255) : IM_COL32(112, 82, 44, 255),
                      3.0f * k);
    std::string gtitle =
        c.video.generator.name.empty() ? c.video.generator.pluginId : c.video.generator.name;
    if (!c.video.effects.empty()) {
      gtitle += std::format("  +{} fx", c.video.effects.size());
    }
    dl->AddText(ImVec2(a.x + 4.0f * k, a.y + 1.0f), IM_COL32(250, 238, 220, 255), gtitle.c_str());
    dl->PopClipRect();
    dl->AddRect(a, b, sel ? IM_COL32(250, 210, 150, 255) : IM_COL32(48, 34, 18, 255), 3.0f * k, 0,
                sel ? 1.5f * k : 1.0f);
    return;
  }
  if (c.kind == model::ClipKind::Video) {
    std::string vtitle = mediaName(s.project(), c.media);
    if (c.linkGroup != kNoId) {
      vtitle += "  \xE2\x9B\x93";  // ⛓
    }
    dl->AddRectFilled(a, b, sel ? IM_COL32(112, 76, 132, 255) : IM_COL32(82, 56, 98, 255),
                      3.0f * k);
    if (online) {
      drawThumbnails(s, dl, c, ImVec2(a.x, a.y + titleH), b, start);
    } else {
      dl->AddRectFilled(a, b, IM_COL32(90, 40, 40, 255), 3.0f * k);
      dl->AddText(ImVec2(a.x + 4.0f * k, a.y + titleH), IM_COL32(255, 150, 140, 255),
                  "mídia offline");
    }
    dl->AddText(ImVec2(a.x + 4.0f * k, a.y + 1.0f), IM_COL32(240, 230, 245, 255), vtitle.c_str());
    dl->PopClipRect();
    dl->AddRect(a, b, sel ? IM_COL32(220, 180, 240, 255) : IM_COL32(34, 20, 40, 255), 3.0f * k, 0,
                sel ? 1.5f * k : 1.0f);
    return;
  }
  std::string title = mediaName(s.project(), c.media);
  if (c.gainDb != 0.0f) {
    title += "  " + formatDb(c.gainDb);
  }
  if (c.linkGroup != kNoId) {
    title += "  \xE2\x9B\x93";  // ⛓
  }
  dl->AddText(ImVec2(a.x + 4.0f * k, a.y + 1.0f), IM_COL32(230, 235, 240, 255), title.c_str());
  if (online) {
    drawWaveform(s, dl, c, ImVec2(a.x, a.y + titleH), b, start);
  } else {
    dl->AddText(ImVec2(a.x + 4.0f * k, a.y + titleH), IM_COL32(255, 150, 140, 255),
                "mídia offline");
  }
  // Fades: área escurecida e curva.
  const auto fadeShape = [&](bool in) {
    const model::Fade& f = in ? c.fadeIn : c.fadeOut;
    if (f.length <= 0) {
      return;
    }
    const float x0 = in ? a.x : xAt(start + length - f.length);
    const float x1 = in ? xAt(start + f.length) : b.x;
    constexpr int kSteps = 24;
    ImVec2 pts[kSteps + 1];
    for (int i = 0; i <= kSteps; ++i) {
      const double u = static_cast<double>(i) / kSteps;
      const double g = model::curveValue(f.curve, in ? u : 1.0 - u);
      pts[i] = ImVec2(x0 + (x1 - x0) * static_cast<float>(u),
                      b.y - static_cast<float>(g) * (b.y - a.y - titleH));
    }
    dl->AddPolyline(pts, kSteps + 1, IM_COL32(230, 230, 240, 200), 0, 1.2f * k);
  };
  fadeShape(true);
  fadeShape(false);
  dl->PopClipRect();
  dl->AddRect(a, b, sel ? IM_COL32(170, 230, 240, 255) : IM_COL32(20, 30, 34, 255), 3.0f * k, 0,
              sel ? 1.5f * k : 1.0f);
  // Alças de fade.
  const float hs = 4.0f * k;
  const float fi = drag_ == DragKind::FadeIn && c.id == pressClip_ ? xAt(start + fadeLength_)
                                                                   : xAt(start + c.fadeIn.length);
  const float fo = drag_ == DragKind::FadeOut && c.id == pressClip_
                       ? xAt(start + length - fadeLength_)
                       : xAt(start + length - c.fadeOut.length);
  if (b.x - a.x > 6 * hs) {
    dl->AddRectFilled(ImVec2(fi - hs, a.y), ImVec2(fi + hs, a.y + 2 * hs),
                      IM_COL32(230, 230, 240, 220));
    dl->AddRectFilled(ImVec2(fo - hs, a.y), ImVec2(fo + hs, a.y + 2 * hs),
                      IM_COL32(230, 230, 240, 220));
  }
}

void TimelineView::drawWaveform(Session& s, ImDrawList* dl, const model::Clip& c, ImVec2 a,
                                ImVec2 b, Flicks start) {
  const std::shared_ptr<const Peaks> peaks = s.peaks(c.media, c.stream);
  if (peaks == nullptr) {
    dl->AddText(ImVec2(a.x + 4.0f * scale(), a.y), IM_COL32(160, 190, 200, 200),
                "calculando picos...");
    return;
  }
  if (peaks->channels == 0 || b.y - a.y < 4.0f) {
    return;
  }
  const auto rate = static_cast<std::int64_t>(peaks->sampleRate);
  const float gain = model::dbToGain(c.gainDb);
  const bool stereo = peaks->channels == 2 && b.y - a.y > 40.0f * scale();
  const int lanes = stereo ? 2 : 1;
  const float laneH = (b.y - a.y) / static_cast<float>(lanes);
  const float x0 = std::max(a.x, lanesMin_.x);
  const float x1 = std::min(b.x, lanesMax_.x);
  const Flicks perPixel = flicks(1.0 / pxPerSec_);
  for (float x = std::floor(x0); x < x1; x += 1.0f) {
    const Flicks rel = timeAt(x) - start;
    if (rel < 0) {
      continue;
    }
    const Flicks src = c.sourceOffset + rel;
    const std::int64_t f0 = flicksToSamples(src, rate);
    const std::int64_t f1 = std::max(f0 + 1, flicksToSamples(src + perPixel, rate));
    const float g = gain * static_cast<float>(model::fadeInGain(c.fadeIn, rel) *
                                              model::fadeOutGain(c.fadeOut, c.length - rel));
    for (int lane = 0; lane < lanes; ++lane) {
      float lo = 0.0f;
      float hi = 0.0f;
      if (stereo) {
        peaks->range(lane, f0, f1, &lo, &hi);
      } else {
        float lo2 = 0.0f;
        float hi2 = 0.0f;
        peaks->range(0, f0, f1, &lo, &hi);
        peaks->range(1, f0, f1, &lo2, &hi2);
        lo = std::min(lo, lo2);
        hi = std::max(hi, hi2);
      }
      const float cy = a.y + laneH * (static_cast<float>(lane) + 0.5f);
      const float half = laneH * 0.48f;
      const float top = cy - std::clamp(hi * g, -1.0f, 1.0f) * half;
      const float bottom = cy - std::clamp(lo * g, -1.0f, 1.0f) * half;
      dl->AddLine(ImVec2(x, top), ImVec2(x, std::max(bottom, top + 1.0f)),
                  IM_COL32(150, 215, 225, 220));
    }
  }
}

void TimelineView::drawThumbnails(Session& s, ImDrawList* dl, const model::Clip& c, ImVec2 a,
                                  ImVec2 b, Flicks start) {
  const float h = b.y - a.y;
  if (h < 6.0f) {
    return;
  }
  const model::Media* m = s.project().findMedia(c.media);
  const model::MediaStream* st = m != nullptr ? m->clipStream(c) : nullptr;
  if (st == nullptr || st->width <= 0 || st->height <= 0) {
    return;
  }
  // Uma miniatura a cada w pixels do clip, presas ao começo do clip (não
  // tremem ao rolar); só as visíveis são pedidas.
  const float w =
      std::max(8.0f, h * static_cast<float>(st->width) / static_cast<float>(st->height));
  const float x0 = std::max(a.x, lanesMin_.x - w);
  const float x1 = std::min(b.x, lanesMax_.x);
  const float first = a.x + std::floor((x0 - a.x) / w) * w;
  for (float x = first; x < x1; x += w) {
    // A imagem mostra o quadro do começo da fatia.
    const Flicks rel = std::max<Flicks>(timeAt(x) - start, 0);
    const video::ThumbnailCache::Image img = s.thumbnail(c, c.sourceOffset + rel);
    const ImVec2 p0(x, a.y);
    const ImVec2 p1(std::min(x + w, b.x), b.y);
    if (img.srv == nullptr) {
      dl->AddRectFilled(p0, p1, IM_COL32(60, 44, 72, 255));
      continue;
    }
    // Corta a última fatia em vez de espremer.
    const float u1 = (p1.x - p0.x) / w;
    const auto id = static_cast<ImTextureID>(reinterpret_cast<std::uintptr_t>(img.srv));
    dl->AddImage(ImTextureRef(id), p0, p1, ImVec2(0, 0), ImVec2(u1, 1));
  }
}

void TimelineView::drawMidi(ImDrawList* dl, const model::Clip& c, ImVec2 a, ImVec2 b,
                            Flicks start) {
  if (c.notes.empty() || b.y - a.y < 4.0f) {
    return;
  }
  int lo = 127;
  int hi = 0;
  for (const model::MidiNote& n : c.notes) {
    lo = std::min(lo, n.key);
    hi = std::max(hi, n.key);
  }
  lo -= 2;
  hi += 2;
  const float rowH = (b.y - a.y - 2.0f) / static_cast<float>(hi - lo + 1);
  // `start` é o início desenhado (durante o aparar): a origem anda junto.
  const Flicks origin = c.origin() + (start - c.start);
  for (const model::MidiNote& n : c.notes) {
    const float x0 = std::max(xAt(origin + n.start), a.x);
    const float x1 = std::min(xAt(origin + n.end()), b.x);
    if (x1 < a.x || x0 > b.x) {
      continue;
    }
    const float y = b.y - 1.0f - static_cast<float>(n.key - lo + 1) * rowH;
    dl->AddRectFilled(ImVec2(x0, y), ImVec2(std::max(x1, x0 + 1.0f), y + std::max(rowH, 1.5f)),
                      IM_COL32(225, 215, 250, 230));
  }
}

void TimelineView::drawAutomation(Session& s, const EditorState& e, ImDrawList* dl) {
  const float k = scale();
  const float th = trackHeight_ * k;
  const float pad = 6.0f * k;
  for (const Row& r : rows_) {
    const model::Track* t = s.project().findTrack(r.track);
    if (t == nullptr || r.video) {
      continue;  // vídeo não tem volume nem pan (opacidade: etapa 8)
    }
    const auto yOf = [&](double v) {
      return r.y + pad + static_cast<float>(1.0 - v) * (th - 2.0f * pad);
    };
    // Faixas visíveis com pontos, mais a que está em edição.
    std::vector<model::AutomationTarget> targets;
    for (const model::AutomationLane& l : t->automation) {
      if (l.visible && !l.points.empty()) {
        targets.push_back(l.target);
      }
    }
    const bool editingTrack = e.autoTrack == t->id;
    if (editingTrack && std::find(targets.begin(), targets.end(), e.autoTarget) == targets.end()) {
      targets.push_back(e.autoTarget);
    }
    for (const model::AutomationTarget& target : targets) {
      const bool editing = editingTrack && target == e.autoTarget;
      const model::AutomationLane* lane = findLane(*t, target);
      std::vector<model::AutomationPoint> pts = editing && drag_ == DragKind::Point ? autoPoints_
                                                : lane != nullptr
                                                    ? lane->points
                                                    : std::vector<model::AutomationPoint>{};
      const ImU32 color = laneColor(target.kind);
      const ImU32 faint = (color & 0x00FFFFFF) | 0x70000000;
      const bool off = lane != nullptr && lane->mode == model::AutomationMode::Off;
      if (pts.empty()) {
        const float yv = yOf(laneValue(s, *t, target));
        dl->AddLine(ImVec2(lanesMin_.x, yv), ImVec2(lanesMax_.x, yv), faint, 1.0f);
        continue;
      }
      model::AutomationLane tmp;
      tmp.points = pts;
      std::vector<ImVec2> line;
      for (float x = lanesMin_.x; x <= lanesMax_.x; x += 3.0f) {
        line.emplace_back(x, yOf(model::automationValue(tmp, timeAt(x))));
      }
      dl->AddPolyline(line.data(), static_cast<int>(line.size()), editing && !off ? color : faint,
                      0, (editing ? 1.8f : 1.2f) * k);
      if (editing) {
        for (const model::AutomationPoint& p : pts) {
          dl->AddCircleFilled(ImVec2(xAt(p.time), yOf(p.value)), 3.5f * k, color);
        }
      }
    }
  }
}
void TimelineView::drawScrollbar(Session& s) {
  const float k = scale();
  const ImVec2 a(lanesMin_.x, lanesMax_.y);
  const ImVec2 b(lanesMax_.x, lanesMax_.y + 12.0f * k);
  const double width = static_cast<double>(lanesMax_.x - lanesMin_.x);
  const double viewLen = width / pxPerSec_;
  const double total = std::max(seconds(s.project().endTime()) + 10.0, viewStart_ + viewLen);
  ImGui::SetCursorScreenPos(a);
  ImGui::InvisibleButton("##hscroll", ImVec2(b.x - a.x, b.y - a.y));
  if (ImGui::IsItemActive()) {
    viewStart_ =
        std::clamp(viewStart_ + static_cast<double>(ImGui::GetIO().MouseDelta.x) * total / width,
                   0.0, std::max(0.0, total - viewLen));
  }
  ImDrawList* dl = ImGui::GetWindowDrawList();
  dl->AddRectFilled(a, b, IM_COL32(28, 28, 32, 255));
  const float tx0 = a.x + static_cast<float>(viewStart_ / total * width);
  const float tx1 =
      std::max(tx0 + 20.0f * k, a.x + static_cast<float>((viewStart_ + viewLen) / total * width));
  dl->AddRectFilled(ImVec2(tx0, a.y + 2 * k), ImVec2(std::min(tx1, b.x), b.y - 2 * k),
                    ImGui::IsItemActive() || ImGui::IsItemHovered() ? IM_COL32(120, 120, 135, 255)
                                                                    : IM_COL32(85, 85, 98, 255),
                    4.0f * k);
}

// --- Entrada ---------------------------------------------------------------------

void TimelineView::wheel(Session& s) {
  (void)s;
  const ImGuiIO& io = ImGui::GetIO();
  const float w = io.MouseWheel;
  const float width = lanesMax_.x - lanesMin_.x;
  if (io.MouseWheelH != 0.0f) {
    viewStart_ = std::max(0.0, viewStart_ - static_cast<double>(io.MouseWheelH) * 0.1 *
                                                static_cast<double>(width) / pxPerSec_);
  }
  if (w == 0.0f) {
    return;
  }
  if (io.KeyCtrl) {
    zoom(std::pow(1.25, static_cast<double>(w)), timeAt(io.MousePos.x));
  } else if (io.KeyShift) {
    viewStart_ = std::max(
        0.0, viewStart_ - static_cast<double>(w) * 0.1 * static_cast<double>(width) / pxPerSec_);
  } else if (io.KeyAlt) {
    trackHeight_ = std::clamp(trackHeight_ * std::pow(1.1f, w), 40.0f, 300.0f);
  } else {
    scrollY_ -= w * trackHeight_ * scale();
  }
}

void TimelineView::handleAutomation(Session& s, EditorState& e, const Row& row) {
  const model::Track* t = s.project().findTrack(row.track);
  if (t == nullptr) {
    return;
  }
  const float k = scale();
  const float th = trackHeight_ * k;
  const float pad = 6.0f * k;
  const ImVec2 m = ImGui::GetIO().MousePos;
  const model::AutomationLane* lane = findLane(*t, e.autoTarget);
  autoPoints_ = lane != nullptr ? lane->points : std::vector<model::AutomationPoint>{};
  const auto valueAt = [&](float y) {
    return std::clamp(1.0 - static_cast<double>(y - row.y - pad) / (th - 2.0f * pad), 0.0, 1.0);
  };
  int hitPoint = -1;
  for (int i = 0; i < static_cast<int>(autoPoints_.size()); ++i) {
    const model::AutomationPoint& p = autoPoints_[static_cast<std::size_t>(i)];
    const float py = row.y + pad + static_cast<float>(1.0 - p.value) * (th - 2.0f * pad);
    if (std::fabs(xAt(p.time) - m.x) < 7 * k && std::fabs(py - m.y) < 7 * k) {
      hitPoint = i;
    }
  }
  if (ImGui::IsMouseClicked(ImGuiMouseButton_Right)) {
    if (hitPoint >= 0) {
      autoPoints_.erase(autoPoints_.begin() + hitPoint);
      const Id track = t->id;
      const model::AutomationTarget target = e.autoTarget;
      std::vector<model::AutomationPoint> pts = autoPoints_;
      s.edit("Automação", [&](model::Transaction& tx) {
        const Id l = edits::ensureLane(tx, track, target);
        edits::setLanePoints(tx, track, l, std::move(pts));
      });
    }
    return;
  }
  if (hitPoint < 0) {
    model::AutomationPoint p;
    p.time = snap(s, e, timeAt(m.x));
    p.value = valueAt(m.y);
    const auto it = std::upper_bound(
        autoPoints_.begin(), autoPoints_.end(), p.time,
        [](Flicks time, const model::AutomationPoint& q) { return time < q.time; });
    hitPoint = static_cast<int>(it - autoPoints_.begin());
    autoPoints_.insert(it, p);
  }
  autoPoint_ = hitPoint;
  drag_ = DragKind::Point;
}

void TimelineView::handleLanes(Session& s, EditorState& e) {
  const ImGuiIO& io = ImGui::GetIO();
  const ImVec2 m = io.MousePos;
  const bool hovered = ImGui::IsItemHovered();
  const bool active = ImGui::IsItemActive();
  if (hovered) {
    wheel(s);
    if (drag_ == DragKind::None) {
      const Hit h = hitClip(s, m);
      if (h.zone == Zone::TrimStart || h.zone == Zone::TrimEnd || h.zone == Zone::FadeIn ||
          h.zone == Zone::FadeOut) {
        ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeEW);
      }
    }
  }
  const int ri = rowAt(m.y);
  if (hovered && (ImGui::IsMouseClicked(ImGuiMouseButton_Left) ||
                  ImGui::IsMouseClicked(ImGuiMouseButton_Right))) {
    if (ri >= 0 && rows_[static_cast<std::size_t>(ri)].track == e.autoTrack) {
      handleAutomation(s, e, rows_[static_cast<std::size_t>(ri)]);
      return;
    }
  }
  if (hovered && ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
    pressPos_ = m;
    pressCtrl_ = io.KeyCtrl;
    const Hit h = hitClip(s, m);
    pressClip_ = h.clip;
    pressZone_ = h.zone;
    pressTrack_ = ri >= 0 ? rows_[static_cast<std::size_t>(ri)].track : kNoId;
    if (h.clip != kNoId) {
      if (io.KeyCtrl) {
        e.toggle(h.clip);
      } else if (!e.isSelected(h.clip)) {
        e.select(h.clip, false);
      }
      e.selectedTrack = h.track;
      if (const model::Track* ht = s.project().findTrack(h.track);
          ht != nullptr && ht->kind == model::TrackKind::Audio) {
        s.setKeyboardTrack(h.track);
      }
      const model::Clip* hc = s.project().clip(h.clip);
      if (ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left) && hc != nullptr &&
          hc->kind == model::ClipKind::Midi) {
        e.openNotes(h.clip);
      }
    } else if (pressTrack_ != kNoId) {
      e.selectedTrack = pressTrack_;
    }
    drag_ = DragKind::Pending;
    if (ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left) && ri < 0) {
      actions::addTrack(s, e, model::TrackKind::Audio);
    }
  }
  if (drag_ == DragKind::Pending && active && ImGui::IsMouseDragging(ImGuiMouseButton_Left, 3.0f)) {
    switch (pressZone_) {
      case Zone::Body:
        drag_ = DragKind::Move;
        break;
      case Zone::TrimStart:
        drag_ = DragKind::TrimStart;
        break;
      case Zone::TrimEnd:
        drag_ = DragKind::TrimEnd;
        break;
      case Zone::FadeIn:
        drag_ = DragKind::FadeIn;
        break;
      case Zone::FadeOut:
        drag_ = DragKind::FadeOut;
        break;
      case Zone::None:
        drag_ = DragKind::Marquee;
        break;
    }
  }
  const model::Clip* c = pressClip_ != kNoId ? s.project().clip(pressClip_) : nullptr;
  if (active && c != nullptr) {
    const Flicks raw = timeAt(m.x) - timeAt(pressPos_.x);
    if (drag_ == DragKind::Move) {
      dragDelta_ = snap(s, e, c->start + raw) - c->start;
      // Só entre trilhas do mesmo tipo da que o clip pegado está.
      const model::Track* from = s.project().findTrack(pressTrack_);
      if (ri >= 0 && from != nullptr && rows_[static_cast<std::size_t>(ri)].clips &&
          rows_[static_cast<std::size_t>(ri)].video == (from->kind == model::TrackKind::Video)) {
        dragTrackDelta_ = laneIndex(s.project(), rows_[static_cast<std::size_t>(ri)].track) -
                          laneIndex(s.project(), pressTrack_);
      }
    } else if (drag_ == DragKind::TrimStart) {
      dragDelta_ = snap(s, e, c->start + raw) - c->start;
    } else if (drag_ == DragKind::TrimEnd) {
      dragDelta_ = snap(s, e, c->end() + raw) - c->end();
    } else if (drag_ == DragKind::FadeIn) {
      fadeLength_ = std::clamp<Flicks>(timeAt(m.x) - c->start, 0, c->length - c->fadeOut.length);
    } else if (drag_ == DragKind::FadeOut) {
      fadeLength_ = std::clamp<Flicks>(c->end() - timeAt(m.x), 0, c->length - c->fadeIn.length);
    }
  }
  if (drag_ == DragKind::Point && active && autoPoint_ >= 0 &&
      autoPoint_ < static_cast<int>(autoPoints_.size())) {
    const float k = scale();
    const float th = trackHeight_ * k;
    const float pad = 6.0f * k;
    const int ar = [&] {
      for (int i = 0; i < static_cast<int>(rows_.size()); ++i) {
        if (rows_[static_cast<std::size_t>(i)].track == e.autoTrack) {
          return i;
        }
      }
      return -1;
    }();
    if (ar >= 0) {
      const float top = rows_[static_cast<std::size_t>(ar)].y;
      model::AutomationPoint& p = autoPoints_[static_cast<std::size_t>(autoPoint_)];
      Flicks t = snap(s, e, timeAt(m.x));
      const auto idx = static_cast<std::size_t>(autoPoint_);
      if (idx > 0) {
        t = std::max(t, autoPoints_[idx - 1].time);
      }
      if (idx + 1 < autoPoints_.size()) {
        t = std::min(t, autoPoints_[idx + 1].time);
      }
      p.time = t;
      p.value =
          std::clamp(1.0 - static_cast<double>(m.y - top - pad) / (th - 2.0f * pad), 0.0, 1.0);
    }
  }
  if (drag_ != DragKind::None && ImGui::IsMouseReleased(ImGuiMouseButton_Left)) {
    finishDrag(s, e);
  }
  if (hovered && ImGui::IsMouseClicked(ImGuiMouseButton_Right)) {
    const Hit h = hitClip(s, m);
    if (h.clip != kNoId) {
      if (!e.isSelected(h.clip)) {
        e.select(h.clip, false);
      }
      menuClip_ = h.clip;
      ImGui::OpenPopup("clip_menu");
    } else {
      menuTrack_ = ri >= 0 && rows_[static_cast<std::size_t>(ri)].clips
                       ? rows_[static_cast<std::size_t>(ri)].track
                       : kNoId;
      menuTime_ = snap(s, e, timeAt(m.x));
      if (!s.playing()) {
        s.locate(menuTime_);
      }
      ImGui::OpenPopup("lane_menu");
    }
  }
}

void TimelineView::finishDrag(Session& s, EditorState& e) {
  const DragKind kind = drag_;
  drag_ = DragKind::None;
  switch (kind) {
    case DragKind::Pending:
      if (pressClip_ == kNoId) {
        if (!pressCtrl_) {
          e.selectedClips.clear();
        }
        s.locate(snap(s, e, timeAt(pressPos_.x)));
      } else if (!pressCtrl_) {
        e.select(pressClip_, false);
      }
      break;
    case DragKind::Move:
      if (dragDelta_ != 0 || dragTrackDelta_ != 0) {
        const std::vector<Id> sel = e.selectedClips;
        const Flicks d = dragDelta_;
        const int td = dragTrackDelta_;
        s.edit("Mover", [&](model::Transaction& tx) { edits::moveClips(tx, sel, d, td); });
      }
      break;
    case DragKind::TrimStart:
    case DragKind::TrimEnd: {
      if (dragDelta_ == 0) {
        break;
      }
      const std::vector<Id> targets =
          e.isSelected(pressClip_) ? e.selectedClips : std::vector<Id>{pressClip_};
      const Flicks d = dragDelta_;
      const bool ripple = e.ripple;
      s.edit("Aparar", [&](model::Transaction& tx) {
        if (kind == DragKind::TrimStart) {
          edits::trimStart(tx, targets, d, ripple);
        } else {
          edits::trimEnd(tx, targets, d, ripple);
        }
      });
      break;
    }
    case DragKind::FadeIn:
    case DragKind::FadeOut: {
      const model::Clip* c = s.project().clip(pressClip_);
      if (c == nullptr) {
        break;
      }
      const bool in = kind == DragKind::FadeIn;
      const model::Fade f{fadeLength_, in ? c->fadeIn.curve : c->fadeOut.curve};
      const Id clip = pressClip_;
      s.edit("Fade", [&](model::Transaction& tx) { edits::setFade(tx, clip, in, f); });
      break;
    }
    case DragKind::Marquee: {
      const ImVec2 m = ImGui::GetIO().MousePos;
      const float y0 = std::min(m.y, pressPos_.y);
      const float y1 = std::max(m.y, pressPos_.y);
      const Flicks t0 = timeAt(std::min(m.x, pressPos_.x));
      const Flicks t1 = timeAt(std::max(m.x, pressPos_.x));
      if (!pressCtrl_) {
        e.selectedClips.clear();
      }
      const float th = trackHeight_ * scale();
      for (const Row& r : rows_) {
        if (!r.clips || r.y + th < y0 || r.y > y1) {
          continue;
        }
        for (const model::Clip& c : s.project().findTrack(r.track)->clips) {
          if (c.end() > t0 && c.start < t1) {
            e.select(c.id, true);
          }
        }
      }
      break;
    }
    case DragKind::Point: {
      const Id track = e.autoTrack;
      const model::AutomationTarget target = e.autoTarget;
      std::vector<model::AutomationPoint> pts = autoPoints_;
      s.edit("Automação", [&](model::Transaction& tx) {
        const Id l = edits::ensureLane(tx, track, target);
        edits::setLanePoints(tx, track, l, std::move(pts));
      });
      autoPoint_ = -1;
      break;
    }
    default:
      break;
  }
  dragDelta_ = 0;
  dragTrackDelta_ = 0;
}

void TimelineView::handleDrop(Session& s, EditorState& e) {
  if (!ImGui::BeginDragDropTarget()) {
    return;
  }
  const ImVec2 m = ImGui::GetIO().MousePos;
  const int ri = rowAt(m.y);
  const Id track = ri >= 0 ? rows_[static_cast<std::size_t>(ri)].track : kNoId;
  const Flicks at = snap(s, e, timeAt(m.x));
  if (const ImGuiPayload* p = ImGui::AcceptDragDropPayload(kDragMedia)) {
    actions::placeMedia(s, e, *static_cast<const Id*>(p->Data), track, at);
  } else if (const ImGuiPayload* p2 = ImGui::AcceptDragDropPayload(kDragFile)) {
    const std::string path(static_cast<const char*>(p2->Data),
                           static_cast<std::size_t>(p2->DataSize));
    std::string errors;
    actions::importFiles(s, e, {platform::fromUtf8Path(path)}, track, at, &errors);
    if (!errors.empty()) {
      e.status = errors;
    }
  } else if (const ImGuiPayload* p3 = ImGui::AcceptDragDropPayload(kDragPlugin)) {
    if (onPluginDrop && track != kNoId) {
      onPluginDrop(*static_cast<const int*>(p3->Data), track);
    }
  }
  ImGui::EndDragDropTarget();
}

void TimelineView::clipMenu(Session& s, EditorState& e) {
  if (!ImGui::BeginPopup("clip_menu")) {
    return;
  }
  const model::Clip* c = s.project().clip(menuClip_);
  if (c == nullptr) {
    ImGui::CloseCurrentPopup();
    ImGui::EndPopup();
    return;
  }
  if (ImGui::MenuItem("Cortar no cursor")) {
    actions::splitAtCursor(s, e);
  }
  if (ImGui::MenuItem("Copiar")) {
    actions::copySelection(s, e);
  }
  if (ImGui::MenuItem("Duplicar")) {
    actions::duplicateSelection(s, e);
  }
  if (ImGui::MenuItem("Vincular", nullptr, false, e.selectedClips.size() > 1)) {
    actions::linkSelection(s, e);
  }
  if (ImGui::MenuItem("Desvincular", nullptr, false, c->linkGroup != kNoId)) {
    actions::unlinkSelection(s, e);
  }
  ImGui::Separator();
  for (const bool in : {true, false}) {
    if (ImGui::BeginMenu(in ? "Curva do fade de entrada" : "Curva do fade de saída")) {
      const model::Fade& f = in ? c->fadeIn : c->fadeOut;
      for (const model::CurveShape shape : {model::CurveShape::Linear, model::CurveShape::Smooth,
                                            model::CurveShape::Fast, model::CurveShape::Slow}) {
        if (ImGui::MenuItem(model::curveName(shape), nullptr, f.curve == shape)) {
          const model::Fade nf{f.length, shape};
          const Id clip = c->id;
          s.edit("Curva do fade",
                 [&](model::Transaction& tx) { edits::setFade(tx, clip, in, nf); });
          ImGui::EndMenu();
          ImGui::EndPopup();
          return;
        }
      }
      ImGui::EndMenu();
    }
  }
  ImGui::Separator();
  if (ImGui::MenuItem("Apagar")) {
    actions::deleteSelection(s, e);
  }
  ImGui::EndPopup();
}

void TimelineView::laneMenu(Session& s, EditorState& e) {
  if (!ImGui::BeginPopup("lane_menu")) {
    return;
  }
  if (ImGui::MenuItem("Colar aqui", nullptr, false, !e.clipboard.empty())) {
    actions::paste(s, e);
  }
  const model::Track* mt = s.project().findTrack(menuTrack_);
  if (ImGui::MenuItem("Novo clip MIDI aqui", nullptr, false,
                      mt != nullptr && mt->kind == model::TrackKind::Audio)) {
    actions::addMidiClip(s, e, menuTrack_, menuTime_, 4);
  }
  if (ImGui::MenuItem("Nova trilha de áudio")) {
    actions::addTrack(s, e, model::TrackKind::Audio);
  }
  if (ImGui::MenuItem("Nova trilha de vídeo")) {
    actions::addTrack(s, e, model::TrackKind::Video);
  }
  if (ImGui::MenuItem("Novo barramento")) {
    actions::addTrack(s, e, model::TrackKind::Bus);
  }
  ImGui::EndPopup();
}

}  // namespace naar::ui
