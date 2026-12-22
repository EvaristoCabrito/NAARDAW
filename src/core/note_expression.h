#pragma once

// Expressão por nota (etapa 9): o que uma nota MIDI pode variar enquanto
// soa, sem afetar as outras. Vai aos plugins como Note Expression (VST3) e
// como CLAP_EVENT_NOTE_EXPRESSION, e pode modular parâmetros por nota
// (modulação polifônica do CLAP).

#include <cstdint>

namespace naar {

enum class NoteExpression : std::uint8_t {
  Tuning,      // semitons, -48..48 (a faixa do MPE)
  Volume,      // ganho linear, 0..4 (1 = sem mudança)
  Pan,         // 0..1 (0,5 = centro)
  Pressure,    // 0..1
  Brightness,  // 0..1 (o CC74 do MPE)
};
inline constexpr int kNoteExpressionCount = 5;

struct NoteExpressionRange {
  double low = 0.0;
  double high = 1.0;
  double neutral = 0.0;  // o valor sem expressão
};

constexpr NoteExpressionRange noteExpressionRange(NoteExpression e) noexcept {
  switch (e) {
    case NoteExpression::Tuning:
      return {-48.0, 48.0, 0.0};
    case NoteExpression::Volume:
      return {0.0, 4.0, 1.0};
    case NoteExpression::Pan:
      return {0.0, 1.0, 0.5};
    case NoteExpression::Pressure:
    case NoteExpression::Brightness:
      break;
  }
  return {0.0, 1.0, 0.0};
}

// O quanto a expressão saiu do neutro, em -1..1 da faixa até a ponta: a
// fonte da modulação polifônica.
constexpr double noteExpressionAmount(NoteExpression e, double value) noexcept {
  const NoteExpressionRange r = noteExpressionRange(e);
  const double span = value >= r.neutral ? r.high - r.neutral : r.neutral - r.low;
  return span > 0.0 ? (value - r.neutral) / span : 0.0;
}

const char* noteExpressionName(NoteExpression e) noexcept;
// Chave nos arquivos: "tuning", "volume", "pan", "pressure", "brightness".
const char* noteExpressionKey(NoteExpression e) noexcept;
bool parseNoteExpressionKey(const char* key, NoteExpression* out) noexcept;

}  // namespace naar
