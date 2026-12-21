#pragma once

// Controles que mudam o áudio ao vivo enquanto arrastam e só gravam no
// projeto (um passo de desfazer) ao soltar. Fora do arrasto mostram o valor
// do modelo.

#include <imgui.h>

#include "audio/engine.h"
#include "model/edits.h"
#include "model/project.h"
#include "ui/editor_state.h"
#include "ui/session.h"

namespace naar::ui {

// Held: o controle está pego, sem mudar neste quadro (gravação de automação).
enum class LiveEdit : std::uint8_t { None, Changed, Committed, Held };

// widget(label, float*) desenha o controle e devolve true se mudou.
template <typename Widget>
LiveEdit liveControl(const char* label, float modelValue, float* value, Widget&& widget) {
  ImGuiStorage* st = ImGui::GetStateStorage();
  ImGui::PushID(label);
  const ImGuiID valueKey = ImGui::GetID("v");
  const ImGuiID dragKey = ImGui::GetID("d");
  ImGui::PopID();
  float v = st->GetBool(dragKey) ? st->GetFloat(valueKey, modelValue) : modelValue;
  const bool changed = widget(label, &v);
  const bool active = ImGui::IsItemActive();
  st->SetBool(dragKey, active);
  st->SetFloat(valueKey, v);
  *value = v;
  if (ImGui::IsItemDeactivatedAfterEdit()) {
    return LiveEdit::Committed;
  }
  if (changed) {
    return LiveEdit::Changed;
  }
  return active ? LiveEdit::Held : LiveEdit::None;
}

// Gravação de automação: o controle pego escreve na faixa do alvo enquanto o
// transporte anda. true se a faixa está sendo escrita (o valor fixo da
// trilha não muda ao soltar).
inline bool touchAutomation(Session& s, model::Id track, model::AutomationTargetKind kind,
                            LiveEdit e, double normalized) {
  const model::AutomationTarget target{kind, model::kNoId, 0, {}};
  if (e == LiveEdit::Changed || e == LiveEdit::Held) {
    s.automationTouch(track, target, normalized);
  }
  const bool writing = s.automationWriting(track, target);
  if (e == LiveEdit::Committed && writing) {
    s.automationTouch(track, target, normalized);
    s.automationRelease(track, target);
  }
  return writing;
}

// Volume de uma trilha: fader no espaço normalizado (lei do fader do modelo).
inline void applyVolume(Session& s, model::Id track, LiveEdit e, float normalized) {
  const float db = model::normalizedToVolume(normalized);
  const bool writing =
      touchAutomation(s, track, model::AutomationTargetKind::Volume, e, normalized);
  if (e == LiveEdit::Changed) {
    s.engine().setParam(track, audio::ParamKind::Volume, model::dbToGain(db));
  } else if (e == LiveEdit::Committed && !writing) {
    s.edit("Volume", [&](model::Transaction& tx) {
      if (model::Track* t = tx.track(track)) {
        t->volumeDb = db;
      }
    });
  }
}

inline void applyPan(Session& s, model::Id track, LiveEdit e, float pan) {
  const bool writing =
      touchAutomation(s, track, model::AutomationTargetKind::Pan, e, model::panToNormalized(pan));
  if (e == LiveEdit::Changed) {
    s.engine().setParam(track, audio::ParamKind::Pan, pan);
  } else if (e == LiveEdit::Committed && !writing) {
    s.edit("Pan", [&](model::Transaction& tx) {
      if (model::Track* t = tx.track(track)) {
        t->pan = pan;
      }
    });
  }
}

inline void applySendLevel(Session& s, model::Id track, model::Id send, LiveEdit e,
                           float normalized) {
  const float db = model::normalizedToVolume(normalized);
  if (e == LiveEdit::Changed) {
    s.engine().setParam(track, audio::ParamKind::SendLevel, model::dbToGain(db), send);
  } else if (e == LiveEdit::Committed) {
    s.edit("Nível do envio", [&](model::Transaction& tx) {
      if (model::Track* t = tx.track(track)) {
        for (model::Send& sd : t->sends) {
          if (sd.id == send) {
            sd.levelDb = db;
          }
        }
      }
    });
  }
}

// Volta ao padrão (0 dB, centro) com clique direito no controle.
inline bool resetClicked() {
  return ImGui::IsItemClicked(ImGuiMouseButton_Right);
}

}  // namespace naar::ui
