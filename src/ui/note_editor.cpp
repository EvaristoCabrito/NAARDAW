#include "ui/note_editor.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <format>

#include "model/edits.h"
#include "ui/edit_actions.h"

namespace naar::ui {

namespace edits = model::edits;
using model::Id;
using model::kNoId;

namespace {

constexpr double kMinPxPerSec = 4.0;
constexpr double kMaxPxPerSec = 20000.0;

double secondsOf(Flicks t) {
  return static_cast<double>(t) / static_cast<double>(kFlicksPerSecond);
}

float scale() {
  return ImGui::GetFontSize() / 16.0f;
}

bool isBlack(int key) {
  const int n = key % 12;
  return n == 1 || n == 3 || n == 6 || n == 8 || n == 10;
}

bool contains(const std::vector<Id>& v, Id id) {
  return std::find(v.begin(), v.end(), id) != v.end();
}

// Azul (fraca) a laranja (forte).
ImU32 velocityColor(int velocity, bool selected) {
  const float v = static_cast<float>(velocity) / 127.0f;
  const auto mix = [&](float a, float b) { return static_cast<int>(a + (b - a) * v); };
  const int boost = selected ? 30 : 0;
  return IM_COL32(std::min(255, mix(70, 235) + boost), std::min(255, mix(120, 130) + boost),
                  std::min(255, mix(200, 60) + boost), 255);
}

const model::MidiNote* findNote(const model::Clip& c, Id id) {
  for (const model::MidiNote& n : c.notes) {
    if (n.id == id) {
      return &n;
    }
  }
  return nullptr;
}

}  // namespace

// --- Geometria --------------------------------------------------------------------

float NoteLayout::xAt(Flicks t) const {
  return x0 + static_cast<float>(secondsOf(t - viewStart) * pxPerSec);
}

Flicks NoteLayout::timeAt(float x) const {
  return viewStart + std::llround(static_cast<double>(x - x0) / pxPerSec *
                                  static_cast<double>(kFlicksPerSecond));
}

float NoteLayout::yOfKey(int key) const {
  return y0 + (topKey - static_cast<float>(key)) * keyHeight;
}

int NoteLayout::keyAt(float y) const {
  const float k = std::ceil(topKey - (y - y0) / keyHeight);
  return std::clamp(static_cast<int>(k), 0, 127);
}

float NoteLayout::yOfVelocity(int velocity) const {
  return velY1 - (velY1 - velY0) * static_cast<float>(velocity - 1) / 126.0f;
}

int NoteLayout::velocityAt(float y) const {
  const float v = 1.0f + (velY1 - y) / (velY1 - velY0) * 126.0f;
  return std::clamp(static_cast<int>(std::lround(v)), 1, 127);
}

float NoteLayout::yOfExpression(NoteExpression kind, double value) const {
  const NoteExpressionRange r = noteExpressionRange(kind);
  const double f = (std::clamp(value, r.low, r.high) - r.low) / (r.high - r.low);
  return velY1 - (velY1 - velY0) * static_cast<float>(f);
}

double NoteLayout::expressionAt(NoteExpression kind, float y) const {
  const NoteExpressionRange r = noteExpressionRange(kind);
  const double f = std::clamp(static_cast<double>((velY1 - y) / (velY1 - velY0)), 0.0, 1.0);
  return r.low + f * (r.high - r.low);
}

NoteHit hitNote(const NoteLayout& layout, const model::Clip& clip, float x, float y, float edge) {
  NoteHit hit;
  const Flicks origin = clip.origin();
  for (auto it = clip.notes.rbegin(); it != clip.notes.rend(); ++it) {
    const model::MidiNote& n = *it;
    const float top = layout.yOfKey(n.key);
    if (y < top || y >= top + layout.keyHeight) {
      continue;
    }
    const float a = layout.xAt(origin + n.start);
    const float b = std::max(layout.xAt(origin + n.end()), a + 3.0f);
    if (x < a || x > b) {
      continue;
    }
    hit.note = n.id;
    hit.zone = b - x <= edge && b - a > 2.0f * edge ? NoteZone::End : NoteZone::Body;
    return hit;
  }
  return hit;
}

Flicks gridFloor(const model::TempoMap& tempo, Flicks t, double gridQuarters) {
  const double q = tempo.quartersAt(t);
  return tempo.timeAtQuarters(std::floor(q / gridQuarters + 1e-9) * gridQuarters);
}

Flicks gridNearest(const model::TempoMap& tempo, Flicks t, double gridQuarters) {
  const double q = tempo.quartersAt(t);
  return tempo.timeAtQuarters(std::round(q / gridQuarters) * gridQuarters);
}

const char* keyName(int key, char (&buffer)[8]) {
  static constexpr const char* kNames[] = {"C",  "C#", "D",  "D#", "E",  "F",
                                           "F#", "G",  "G#", "A",  "A#", "B"};
  std::snprintf(buffer, sizeof(buffer), "%s%d", kNames[key % 12], key / 12 - 1);
  return buffer;
}

// --- Vista ------------------------------------------------------------------------

Flicks NoteEditorView::snapNearest(const Session& s, Flicks t) const {
  if (ImGui::GetIO().KeyAlt) {
    return t;
  }
  return gridNearest(s.project().settings.tempo, t, grid());
}

Flicks NoteEditorView::snapFloor(const Session& s, Flicks t) const {
  if (ImGui::GetIO().KeyAlt) {
    return t;
  }
  return gridFloor(s.project().settings.tempo, t, grid());
}

Flicks NoteEditorView::gridStep(const Session& s, Flicks at) const {
  const model::TempoMap& tempo = s.project().settings.tempo;
  return std::max<Flicks>(tempo.timeAtQuarters(tempo.quartersAt(at) + grid()) - at,
                          edits::kMinNoteLength);
}

void NoteEditorView::fit(const model::Project& p, const model::Clip& c) {
  (void)p;
  fitted_ = c.id;
  const double width = static_cast<double>(layout_.x1 - layout_.x0);
  const double seconds = std::max(secondsOf(c.length), 0.5);
  layout_.pxPerSec = std::clamp(width * 0.94 / seconds, kMinPxPerSec, kMaxPxPerSec);
  layout_.viewStart = c.start - std::llround(width * 0.03 / layout_.pxPerSec *
                                             static_cast<double>(kFlicksPerSecond));
  const float rows = (layout_.y1 - layout_.y0) / layout_.keyHeight;
  if (c.notes.empty()) {
    layout_.topKey = 84.0f;  // C6: a região do dó central no meio
    return;
  }
  int lo = 127;
  int hi = 0;
  for (const model::MidiNote& n : c.notes) {
    lo = std::min(lo, n.key);
    hi = std::max(hi, n.key);
  }
  const float middle = static_cast<float>(lo + hi) / 2.0f;
  layout_.topKey = std::max(static_cast<float>(hi) + 2.0f, middle + rows / 2.0f);
}

void NoteEditorView::draw(Session& s, EditorState& e, bool* open) {
  e.notesFocused = false;
  if (!ImGui::Begin("Notas", open,
                    ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse)) {
    ImGui::End();
    return;
  }
  e.notesFocused = ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows);
  const model::Clip* found = s.project().clip(e.noteClip);
  if (found == nullptr || found->kind != model::ClipKind::Midi) {
    ImGui::TextDisabled("Dois cliques num clip MIDI da timeline abrem as notas dele aqui.");
    ImGui::TextDisabled("Clip novo: botão direito numa trilha de áudio, \"Novo clip MIDI\".");
    ImGui::End();
    return;
  }
  // Cópia: uma edição neste quadro troca o clip no modelo.
  const model::Clip clip = *found;
  drawToolbar(s, e);

  const float k = scale();
  const ImVec2 origin = ImGui::GetCursorScreenPos();
  const ImVec2 avail = ImGui::GetContentRegionAvail();
  const float keysW = 46.0f * k;
  const float velH = 64.0f * k;
  const float gap = 4.0f * k;
  layout_.keyHeight = 12.0f * k;
  layout_.x0 = origin.x + keysW;
  layout_.y0 = origin.y;
  layout_.x1 = origin.x + avail.x;
  layout_.y1 = origin.y + avail.y - velH - gap;
  if (layout_.x1 - layout_.x0 < 40.0f || layout_.y1 - layout_.y0 < 3.0f * layout_.keyHeight) {
    ImGui::End();
    return;
  }
  if (fitted_ != clip.id) {
    fit(s.project(), clip);
  }
  const float rows = (layout_.y1 - layout_.y0) / layout_.keyHeight;
  layout_.topKey = std::clamp(layout_.topKey, std::min(rows - 1.0f, 127.0f), 127.0f);

  ImGui::SetCursorScreenPos(ImVec2(layout_.x0, layout_.y0));
  ImGui::InvisibleButton("##notas", ImVec2(layout_.x1 - layout_.x0, layout_.y1 - layout_.y0),
                         ImGuiButtonFlags_MouseButtonLeft | ImGuiButtonFlags_MouseButtonRight);
  handleNotes(s, e, clip);
  ImDrawList* dl = ImGui::GetWindowDrawList();
  drawNotes(s, e, clip, dl);
  drawKeys(dl, origin.x);

  layout_.velY0 = layout_.y1 + gap;
  layout_.velY1 = layout_.velY0 + velH;
  ImGui::SetCursorScreenPos(ImVec2(layout_.x0, layout_.velY0));
  ImGui::InvisibleButton("##velocidade", ImVec2(layout_.x1 - layout_.x0, velH));
  if (lane_ < 0) {
    handleVelocity(s, e, clip);
    drawVelocity(e, clip, dl);
  } else {
    handleExpression(s, e, clip);
    drawExpression(e, clip, dl);
  }
  dl->AddText(ImVec2(origin.x + 4.0f * k, layout_.velY0 + 2.0f * k), IM_COL32(150, 150, 160, 255),
              lane_ < 0 ? "Vel." : noteExpressionName(static_cast<NoteExpression>(lane_)));

  ImGui::SetCursorScreenPos(origin);
  ImGui::Dummy(avail);
  ImGui::End();
}

void NoteEditorView::drawToolbar(Session& s, EditorState& e) {
  const float k = scale();
  ImGui::SetNextItemWidth(110.0f * k);
  if (ImGui::BeginCombo("Grade", kNoteGrids[gridIndex_].name)) {
    for (int i = 0; i < static_cast<int>(std::size(kNoteGrids)); ++i) {
      if (ImGui::Selectable(kNoteGrids[i].name, i == gridIndex_)) {
        gridIndex_ = i;
      }
    }
    ImGui::EndCombo();
  }
  ImGui::SameLine();
  if (ImGui::Button("Quantizar")) {
    actions::quantizeNotes(s, e, grid());
  }
  if (ImGui::IsItemHovered()) {
    ImGui::SetTooltip("Leva o começo das notas escolhidas (ou de todas) à grade");
  }
  ImGui::SameLine();
  ImGui::SetNextItemWidth(120.0f * k);
  ImGui::SliderInt("Velocidade", &velocity_, 1, 127);
  if (ImGui::IsItemHovered()) {
    ImGui::SetTooltip("Velocidade das notas desenhadas");
  }
  ImGui::SameLine();
  ImGui::SetNextItemWidth(110.0f * k);
  if (ImGui::BeginCombo("Faixa", lane_ < 0
                                     ? "Velocidade"
                                     : noteExpressionName(static_cast<NoteExpression>(lane_)))) {
    if (ImGui::Selectable("Velocidade", lane_ < 0)) {
      lane_ = -1;
    }
    for (int i = 0; i < kNoteExpressionCount; ++i) {
      if (ImGui::Selectable(noteExpressionName(static_cast<NoteExpression>(i)), lane_ == i)) {
        lane_ = i;
      }
    }
    ImGui::EndCombo();
  }
  if (ImGui::IsItemHovered()) {
    ImGui::SetTooltip("O que a faixa de baixo mostra: a velocidade ou a expressão de cada nota");
  }
  ImGui::SameLine();
  if (ImGui::Button("-")) {
    layout_.pxPerSec = std::max(kMinPxPerSec, layout_.pxPerSec / 1.5);
  }
  ImGui::SameLine();
  if (ImGui::Button("+")) {
    layout_.pxPerSec = std::min(kMaxPxPerSec, layout_.pxPerSec * 1.5);
  }
  ImGui::SameLine();
  if (ImGui::Button("Clip inteiro")) {
    fitted_ = kNoId;
  }
  ImGui::SameLine();
  const model::Clip* c = s.project().clip(e.noteClip);
  if (c != nullptr) {
    ImGui::TextDisabled("%zu notas, %zu escolhidas", c->notes.size(), e.selectedNotes.size());
  }
}

void NoteEditorView::drawKeys(ImDrawList* dl, float keysX0) {
  const float k = scale();
  const ImVec2 a(keysX0, layout_.y0);
  const ImVec2 b(layout_.x0 - 1.0f, layout_.y1);
  dl->PushClipRect(a, ImVec2(b.x + 1.0f, b.y), true);
  dl->AddRectFilled(a, b, IM_COL32(30, 30, 34, 255));
  const int top = layout_.keyAt(layout_.y0);
  const int bottom = layout_.keyAt(layout_.y1);
  for (int key = bottom; key <= top; ++key) {
    const float y = layout_.yOfKey(key);
    const bool black = isBlack(key);
    dl->AddRectFilled(ImVec2(a.x, y),
                      ImVec2(black ? a.x + (b.x - a.x) * 0.62f : b.x, y + layout_.keyHeight - 1.0f),
                      black ? IM_COL32(25, 25, 28, 255) : IM_COL32(205, 205, 210, 255));
    if (key % 12 == 0 && layout_.keyHeight >= 9.0f * k) {
      char name[8];
      dl->AddText(ImVec2(b.x - ImGui::CalcTextSize(keyName(key, name)).x - 3.0f * k, y - 1.0f),
                  IM_COL32(40, 40, 48, 255), keyName(key, name));
    }
  }
  dl->PopClipRect();
}

void NoteEditorView::drawNotes(Session& s, EditorState& e, const model::Clip& c, ImDrawList* dl) {
  const float k = scale();
  const ImVec2 a(layout_.x0, layout_.y0);
  const ImVec2 b(layout_.x1, layout_.y1);
  dl->PushClipRect(a, b, true);
  dl->AddRectFilled(a, b, IM_COL32(26, 26, 31, 255));
  // Linhas das teclas: pretas mais escuras, dó marcado.
  const int top = layout_.keyAt(layout_.y0);
  const int bottom = layout_.keyAt(layout_.y1);
  for (int key = bottom; key <= top; ++key) {
    const float y = layout_.yOfKey(key);
    if (isBlack(key)) {
      dl->AddRectFilled(ImVec2(a.x, y), ImVec2(b.x, y + layout_.keyHeight),
                        IM_COL32(21, 21, 25, 255));
    }
    dl->AddLine(ImVec2(a.x, y + layout_.keyHeight), ImVec2(b.x, y + layout_.keyHeight),
                key % 12 == 0 ? IM_COL32(52, 52, 62, 255) : IM_COL32(33, 33, 39, 255));
  }
  // Grade do mapa de andamento: compassos, tempos e a grade escolhida.
  const model::TempoMap& tempo = s.project().settings.tempo;
  double step = grid();
  while (static_cast<double>(layout_.xAt(tempo.timeAtQuarters(step)) - layout_.xAt(0)) < 6.0 * k &&
         step < 64.0) {
    step *= 2.0;
  }
  const Flicks t0 = std::max<Flicks>(0, layout_.timeAt(a.x));
  const double q0 = tempo.quartersAt(t0);
  const double q1 = tempo.quartersAt(layout_.timeAt(b.x));
  for (double q = std::ceil(q0 / step - 1e-9) * step; q <= q1; q += step) {
    const Flicks t = tempo.timeAtQuarters(q);
    const float x = layout_.xAt(t);
    const bool bar = std::fabs(tempo.barStartQuarters(t) - q) < 1e-6;
    const bool beat = std::fabs(q - std::round(q)) < 1e-9;
    dl->AddLine(ImVec2(x, a.y), ImVec2(x, b.y),
                bar    ? IM_COL32(85, 85, 100, 255)
                : beat ? IM_COL32(52, 52, 62, 255)
                       : IM_COL32(38, 38, 46, 255));
  }
  // Fora do clip: escurecido (as notas de lá não tocam).
  const float cs = layout_.xAt(c.start);
  const float ce = layout_.xAt(c.end());
  dl->AddRectFilled(a, ImVec2(std::max(a.x, cs), b.y), IM_COL32(0, 0, 0, 90));
  dl->AddRectFilled(ImVec2(std::min(b.x, ce), a.y), b, IM_COL32(0, 0, 0, 90));

  const Flicks origin = c.origin();
  const float h = layout_.keyHeight;
  const auto noteRect = [&](Flicks start, Flicks end, int key, ImU32 fill, ImU32 border) {
    const float x0 = layout_.xAt(start);
    const float x1 = std::max(layout_.xAt(end), x0 + 3.0f);
    const float y = layout_.yOfKey(key);
    dl->AddRectFilled(ImVec2(x0, y + 1.0f), ImVec2(x1, y + h - 1.0f), fill, 2.0f * k);
    dl->AddRect(ImVec2(x0, y + 1.0f), ImVec2(x1, y + h - 1.0f), border, 2.0f * k);
  };
  for (const model::MidiNote& n : c.notes) {
    const bool sel = contains(e.selectedNotes, n.id);
    Flicks start = origin + n.start;
    Flicks end = origin + n.end();
    int key = n.key;
    const bool moving = sel && (drag_ == Drag::Move || drag_ == Drag::Resize);
    if (moving) {
      // O lugar de antes, apagado; a prévia por cima.
      noteRect(start, end, key, IM_COL32(80, 80, 90, 90), IM_COL32(120, 120, 130, 120));
      if (drag_ == Drag::Move) {
        start += dragTime_;
        end += dragTime_;
        key = std::clamp(key + dragKey_, 0, 127);
      } else {
        end = std::max(end + dragTime_, start + edits::kMinNoteLength);
      }
    }
    const int velocity = drag_ == Drag::Velocity && (n.id == pressNote_ ||
                                                     (sel && contains(e.selectedNotes, pressNote_)))
                             ? dragVelocity_
                             : n.velocity;
    noteRect(start, end, key, velocityColor(velocity, sel),
             sel ? IM_COL32(255, 255, 255, 255) : IM_COL32(15, 15, 20, 255));
  }
  if (drag_ == Drag::Draw) {
    noteRect(drawStart_, dragTime_, drawKey_, velocityColor(velocity_, true),
             IM_COL32(255, 255, 255, 255));
  }
  if (drag_ == Drag::Marquee) {
    const ImVec2 m = ImGui::GetIO().MousePos;
    const ImVec2 ma(std::min(m.x, pressPos_.x), std::min(m.y, pressPos_.y));
    const ImVec2 mb(std::max(m.x, pressPos_.x), std::max(m.y, pressPos_.y));
    dl->AddRectFilled(ma, mb, IM_COL32(120, 170, 255, 30));
    dl->AddRect(ma, mb, IM_COL32(120, 170, 255, 160));
  }
  const float px = layout_.xAt(s.position());
  dl->AddLine(ImVec2(px, a.y), ImVec2(px, b.y), IM_COL32(255, 80, 70, 230), 1.5f * k);
  dl->PopClipRect();
}

void NoteEditorView::drawVelocity(EditorState& e, const model::Clip& c, ImDrawList* dl) {
  const float k = scale();
  const ImVec2 a(layout_.x0, layout_.velY0);
  const ImVec2 b(layout_.x1, layout_.velY1);
  dl->PushClipRect(a, b, true);
  dl->AddRectFilled(a, b, IM_COL32(24, 24, 29, 255));
  const Flicks origin = c.origin();
  for (const model::MidiNote& n : c.notes) {
    const bool sel = contains(e.selectedNotes, n.id);
    const bool dragged = drag_ == Drag::Velocity &&
                         (n.id == pressNote_ || (sel && contains(e.selectedNotes, pressNote_)));
    const int v = dragged ? dragVelocity_ : n.velocity;
    const float x = layout_.xAt(origin + n.start);
    const float y = layout_.yOfVelocity(v);
    dl->AddRectFilled(ImVec2(x, y), ImVec2(x + 3.0f * k, b.y), velocityColor(v, sel));
    dl->AddCircleFilled(ImVec2(x + 1.5f * k, y), 2.5f * k,
                        sel ? IM_COL32(255, 255, 255, 255) : velocityColor(v, false));
  }
  dl->PopClipRect();
}

void NoteEditorView::handleNotes(Session& s, EditorState& e, const model::Clip& c) {
  const ImGuiIO& io = ImGui::GetIO();
  const ImVec2 m = io.MousePos;
  const bool hovered = ImGui::IsItemHovered();
  const bool active = ImGui::IsItemActive();
  const float k = scale();
  const float edge = 5.0f * k;
  if (hovered) {
    const float w = io.MouseWheel;
    if (w != 0.0f) {
      if (io.KeyCtrl) {
        const Flicks around = layout_.timeAt(m.x);
        layout_.pxPerSec = std::clamp(layout_.pxPerSec * std::pow(1.25, static_cast<double>(w)),
                                      kMinPxPerSec, kMaxPxPerSec);
        layout_.viewStart =
            around - std::llround(static_cast<double>(m.x - layout_.x0) / layout_.pxPerSec *
                                  static_cast<double>(kFlicksPerSecond));
      } else if (io.KeyShift) {
        layout_.viewStart -= std::llround(static_cast<double>(w) * 0.1 *
                                          static_cast<double>(layout_.x1 - layout_.x0) /
                                          layout_.pxPerSec * static_cast<double>(kFlicksPerSecond));
      } else {
        layout_.topKey += w * 3.0f;
      }
    }
    if (io.MouseWheelH != 0.0f) {
      layout_.viewStart -= std::llround(static_cast<double>(io.MouseWheelH) * 0.1 *
                                        static_cast<double>(layout_.x1 - layout_.x0) /
                                        layout_.pxPerSec * static_cast<double>(kFlicksPerSecond));
    }
    if (drag_ == Drag::None && hitNote(layout_, c, m.x, m.y, edge).zone == NoteZone::End) {
      ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeEW);
    }
  }
  const Flicks origin = c.origin();
  if (hovered && ImGui::IsMouseClicked(ImGuiMouseButton_Right)) {
    const NoteHit hit = hitNote(layout_, c, m.x, m.y, edge);
    if (hit.note != kNoId) {
      const Id clip = c.id;
      const Id note = hit.note;
      s.edit("Apagar nota", [&](model::Transaction& tx) {
        edits::deleteNotes(tx, clip, std::span<const Id>(&note, 1));
      });
      e.prune(s.project());
    }
    return;
  }
  if (hovered && ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
    pressPos_ = m;
    pressCtrl_ = io.KeyCtrl;
    const NoteHit hit = hitNote(layout_, c, m.x, m.y, edge);
    pressNote_ = hit.note;
    pressZone_ = hit.zone;
    if (hit.note != kNoId) {
      if (io.KeyCtrl) {
        if (contains(e.selectedNotes, hit.note)) {
          std::erase(e.selectedNotes, hit.note);
        } else {
          e.selectedNotes.push_back(hit.note);
        }
      } else if (!contains(e.selectedNotes, hit.note)) {
        e.selectedNotes = {hit.note};
      }
      drag_ = Drag::Pending;
    } else if (io.KeyShift) {
      drag_ = Drag::Marquee;
    } else {
      drawKey_ = layout_.keyAt(m.y);
      drawStart_ = std::max(snapFloor(s, layout_.timeAt(m.x)), std::max<Flicks>(origin, 0));
      dragTime_ = drawStart_ + gridStep(s, drawStart_);
      drag_ = Drag::Draw;
    }
  }
  if (drag_ == Drag::Pending && active && ImGui::IsMouseDragging(ImGuiMouseButton_Left, 3.0f)) {
    drag_ = pressZone_ == NoteZone::End ? Drag::Resize : Drag::Move;
  }
  const model::MidiNote* pressed = findNote(c, pressNote_);
  if (active) {
    const Flicks raw = layout_.timeAt(m.x) - layout_.timeAt(pressPos_.x);
    if (drag_ == Drag::Move && pressed != nullptr) {
      const Flicks start = origin + pressed->start;
      dragTime_ = snapNearest(s, start + raw) - start;
      dragKey_ = layout_.keyAt(m.y) - layout_.keyAt(pressPos_.y);
    } else if (drag_ == Drag::Resize && pressed != nullptr) {
      const Flicks end = origin + pressed->end();
      dragTime_ = snapNearest(s, end + raw) - end;
    } else if (drag_ == Drag::Draw) {
      dragTime_ =
          std::max(snapNearest(s, layout_.timeAt(m.x)), drawStart_ + gridStep(s, drawStart_));
    }
  }
  if (drag_ != Drag::None && drag_ != Drag::Velocity && drag_ != Drag::Expression &&
      ImGui::IsMouseReleased(ImGuiMouseButton_Left)) {
    finish(s, e, c);
  }
}

void NoteEditorView::handleVelocity(Session& s, EditorState& e, const model::Clip& c) {
  const ImVec2 m = ImGui::GetIO().MousePos;
  const float k = scale();
  const auto valueAt = [&](float y) { return layout_.velocityAt(y); };
  if (ImGui::IsItemHovered() && ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
    // A barra mais perto do mouse (as escolhidas primeiro).
    const Flicks origin = c.origin();
    Id best = kNoId;
    float bestDist = 6.0f * k;
    bool bestSelected = false;
    for (const model::MidiNote& n : c.notes) {
      const float dist = std::fabs(layout_.xAt(origin + n.start) + 1.5f * k - m.x);
      const bool sel = contains(e.selectedNotes, n.id);
      if (dist < bestDist || (dist <= bestDist + 0.5f && sel && !bestSelected)) {
        best = n.id;
        bestDist = dist;
        bestSelected = sel;
      }
    }
    if (best != kNoId) {
      pressNote_ = best;
      dragVelocity_ = valueAt(m.y);
      drag_ = Drag::Velocity;
    }
  }
  if (drag_ != Drag::Velocity) {
    return;
  }
  if (ImGui::IsItemActive()) {
    dragVelocity_ = valueAt(m.y);
  }
  if (ImGui::IsMouseReleased(ImGuiMouseButton_Left)) {
    drag_ = Drag::None;
    const std::vector<Id> targets =
        contains(e.selectedNotes, pressNote_) ? e.selectedNotes : std::vector<Id>{pressNote_};
    const Id clip = c.id;
    const int v = dragVelocity_;
    s.edit("Velocidade",
           [&](model::Transaction& tx) { edits::setNoteVelocity(tx, clip, targets, v); });
  }
}

// A expressão de cada nota como degraus do início ao fim dela, a partir do
// valor neutro; o desenho em curso por cima.
void NoteEditorView::drawExpression(EditorState& e, const model::Clip& c, ImDrawList* dl) {
  const float k = scale();
  const auto kind = static_cast<NoteExpression>(lane_);
  const ImVec2 a(layout_.x0, layout_.velY0);
  const ImVec2 b(layout_.x1, layout_.velY1);
  dl->PushClipRect(a, b, true);
  dl->AddRectFilled(a, b, IM_COL32(24, 24, 29, 255));
  const float yNeutral = layout_.yOfExpression(kind, noteExpressionRange(kind).neutral);
  dl->AddLine(ImVec2(a.x, yNeutral), ImVec2(b.x, yNeutral), IM_COL32(60, 60, 70, 255));
  const Flicks origin = c.origin();
  for (const model::MidiNote& n : c.notes) {
    const bool sel = contains(e.selectedNotes, n.id);
    const ImU32 color = sel ? IM_COL32(255, 200, 120, 255) : IM_COL32(120, 160, 230, 200);
    const std::vector<model::NoteExpressionPoint>& points =
        drag_ == Drag::Expression && n.id == pressNote_ ? drawn_ : n.expression;
    double value = noteExpressionRange(kind).neutral;
    Flicks from = 0;
    const auto segment = [&](Flicks to) {
      const float y = layout_.yOfExpression(kind, value);
      dl->AddLine(ImVec2(layout_.xAt(origin + n.start + from), y),
                  ImVec2(layout_.xAt(origin + n.start + to), y), color, 2.0f * k);
    };
    for (const model::NoteExpressionPoint& p : points) {
      if (p.kind != kind) {
        continue;
      }
      segment(p.time);
      from = p.time;
      value = p.value;
    }
    segment(n.length);
  }
  dl->PopClipRect();
}

void NoteEditorView::handleExpression(Session& s, EditorState& e, const model::Clip& c) {
  const ImVec2 m = ImGui::GetIO().MousePos;
  const auto kind = static_cast<NoteExpression>(lane_);
  const Flicks origin = c.origin();
  // A nota sob o mouse no tempo (as escolhidas primeiro).
  const auto noteAt = [&](float x) -> const model::MidiNote* {
    const Flicks t = layout_.timeAt(x) - origin;
    const model::MidiNote* best = nullptr;
    for (const model::MidiNote& n : c.notes) {
      if (t >= n.start && t <= n.end() && (best == nullptr || contains(e.selectedNotes, n.id))) {
        best = &n;
      }
    }
    return best;
  };
  const bool hovered = ImGui::IsItemHovered();
  if (hovered && ImGui::IsMouseClicked(ImGuiMouseButton_Right)) {
    if (const model::MidiNote* n = noteAt(m.x)) {
      const Id clip = c.id;
      const Id note = n->id;
      s.edit("Apagar expressão",
             [&](model::Transaction& tx) { edits::drawNoteExpression(tx, clip, note, kind, {}); });
    }
    return;
  }
  if (hovered && ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
    if (const model::MidiNote* n = noteAt(m.x)) {
      pressNote_ = n->id;
      drawn_.clear();
      drag_ = Drag::Expression;
    }
  }
  if (drag_ != Drag::Expression) {
    return;
  }
  const model::MidiNote* note = nullptr;
  for (const model::MidiNote& n : c.notes) {
    if (n.id == pressNote_) {
      note = &n;
    }
  }
  if (note == nullptr) {
    drag_ = Drag::None;
    return;
  }
  if (ImGui::IsItemActive()) {
    // Um ponto por pixel no máximo, no tempo do mouse dentro da nota.
    const Flicks t =
        std::clamp<Flicks>(layout_.timeAt(m.x) - origin - note->start, 0, note->length);
    const double v = layout_.expressionAt(kind, m.y);
    if (drawn_.empty() ||
        std::fabs(layout_.xAt(origin + note->start + drawn_.back().time) - m.x) >= 1.0f) {
      drawn_.push_back({t, kind, v});
    } else {
      drawn_.back().value = v;
    }
  }
  if (ImGui::IsMouseReleased(ImGuiMouseButton_Left)) {
    drag_ = Drag::None;
    std::vector<model::NoteExpressionPoint> drawn = std::move(drawn_);
    drawn_.clear();
    std::stable_sort(drawn.begin(), drawn.end(),
                     [](const auto& x, const auto& y) { return x.time < y.time; });
    const Id clip = c.id;
    const Id id = note->id;
    s.edit("Expressão", [&](model::Transaction& tx) {
      edits::drawNoteExpression(tx, clip, id, kind, std::move(drawn));
    });
  }
}

void NoteEditorView::finish(Session& s, EditorState& e, const model::Clip& c) {
  const Drag kind = drag_;
  drag_ = Drag::None;
  const Id clip = c.id;
  const Flicks origin = c.origin();
  std::vector<Id> sel = e.selectedNotes;
  if (pressNote_ != kNoId && !contains(sel, pressNote_)) {
    sel.push_back(pressNote_);
  }
  switch (kind) {
    case Drag::Pending:
      if (!pressCtrl_ && pressNote_ != kNoId) {
        e.selectedNotes = {pressNote_};
      }
      break;
    case Drag::Move:
      if (dragTime_ != 0 || dragKey_ != 0) {
        const Flicks dt = dragTime_;
        const int dk = dragKey_;
        s.edit("Mover notas",
               [&](model::Transaction& tx) { edits::moveNotes(tx, clip, sel, dt, dk); });
      }
      break;
    case Drag::Resize:
      if (dragTime_ != 0) {
        const Flicks d = dragTime_;
        s.edit("Duração das notas",
               [&](model::Transaction& tx) { edits::resizeNotes(tx, clip, sel, d); });
      }
      break;
    case Drag::Draw: {
      const model::MidiNote n{kNoId,    drawStart_ - origin, dragTime_ - drawStart_,
                              drawKey_, velocity_,           0};
      Id id = kNoId;
      s.edit("Desenhar nota", [&](model::Transaction& tx) { id = edits::addNote(tx, clip, n); });
      if (id != kNoId) {
        if (!pressCtrl_) {
          e.selectedNotes.clear();
        }
        e.selectedNotes.push_back(id);
      }
      break;
    }
    case Drag::Marquee: {
      const ImVec2 m = ImGui::GetIO().MousePos;
      const Flicks t0 = layout_.timeAt(std::min(m.x, pressPos_.x));
      const Flicks t1 = layout_.timeAt(std::max(m.x, pressPos_.x));
      const int k0 = layout_.keyAt(std::max(m.y, pressPos_.y));
      const int k1 = layout_.keyAt(std::min(m.y, pressPos_.y));
      if (!pressCtrl_) {
        e.selectedNotes.clear();
      }
      for (const model::MidiNote& n : c.notes) {
        if (origin + n.end() > t0 && origin + n.start < t1 && n.key >= k0 && n.key <= k1 &&
            !contains(e.selectedNotes, n.id)) {
          e.selectedNotes.push_back(n.id);
        }
      }
      break;
    }
    default:
      break;
  }
  dragTime_ = 0;
  dragKey_ = 0;
  pressNote_ = kNoId;
}

}  // namespace naar::ui
