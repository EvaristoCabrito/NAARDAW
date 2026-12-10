#pragma once

// Teclado do computador como teclado MIDI (etapa 1). Duas fileiras, como num
// piano: A S D F G H J K L Ç são as teclas brancas a partir de Dó, W E T Y U
// O P as pretas. Z/X descem e sobem a oitava; C/V a velocidade.
// Funções puras: a interface traduz a tecla física para a letra da posição
// no layout US (a posição, não o caractere, como nos teclados ABNT2).

#include <algorithm>
#include <optional>

namespace naar::ui::keyboard {

inline constexpr int kMinOctave = 0;
inline constexpr int kMaxOctave = 8;
inline constexpr int kDefaultOctave = 4;  // A = Dó 4 (nota 60)

// Semitom relativo ao Dó da oitava atual, ou nada se a tecla não toca.
// ';' é a tecla à direita do L (Ç no ABNT2).
inline std::optional<int> semitoneForKey(char key) {
  switch (key) {
    case 'A':
      return 0;
    case 'W':
      return 1;
    case 'S':
      return 2;
    case 'E':
      return 3;
    case 'D':
      return 4;
    case 'F':
      return 5;
    case 'T':
      return 6;
    case 'G':
      return 7;
    case 'Y':
      return 8;
    case 'H':
      return 9;
    case 'U':
      return 10;
    case 'J':
      return 11;
    case 'K':
      return 12;
    case 'O':
      return 13;
    case 'L':
      return 14;
    case 'P':
      return 15;
    case ';':
      return 16;
    default:
      return std::nullopt;
  }
}

// Nota MIDI (0..127) ou nada se ficar fora da faixa.
inline std::optional<int> noteForKey(char key, int octave) {
  const auto semitone = semitoneForKey(key);
  if (!semitone) {
    return std::nullopt;
  }
  const int note = (octave + 1) * 12 + *semitone;
  if (note < 0 || note > 127) {
    return std::nullopt;
  }
  return note;
}

inline int shiftOctave(int octave, int delta) {
  return std::clamp(octave + delta, kMinOctave, kMaxOctave);
}

// Velocidade em passos de 10, entre 10 e 127.
inline int shiftVelocity(int velocity, int delta) {
  return std::clamp(velocity + delta * 10, 10, 127);
}

}  // namespace naar::ui::keyboard
