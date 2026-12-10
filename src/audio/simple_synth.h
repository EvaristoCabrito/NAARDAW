#pragma once

// Sintetizador mínimo da trilha de teste: dá sinal aos efeitos a partir do
// teclado do computador. Dente de serra suavizado, 16 vozes, envelope AR.
// Sem alocação: roda na thread de áudio.

#include <array>
#include <cmath>
#include <cstdint>

namespace naar::audio {

class SimpleSynth {
 public:
  static constexpr int kVoices = 16;

  void setSampleRate(double rate) noexcept { sampleRate_ = rate; }

  void noteOn(int note, float velocity) noexcept {
    Voice* target = nullptr;
    for (Voice& v : voices_) {
      if (v.note == note) {
        target = &v;  // mesma nota: reaproveita
        break;
      }
    }
    if (target == nullptr) {
      for (Voice& v : voices_) {
        if (v.level <= 0.0f && !v.held) {
          target = &v;
          break;
        }
      }
    }
    if (target == nullptr) {
      target = &voices_[next_];  // rouba a mais antiga
      next_ = (next_ + 1) % kVoices;
    }
    target->note = note;
    target->held = true;
    target->velocity = velocity;
    target->increment = static_cast<float>(440.0 * std::pow(2.0, (note - 69) / 12.0) / sampleRate_);
  }

  void noteOff(int note) noexcept {
    for (Voice& v : voices_) {
      if (v.note == note) {
        v.held = false;
      }
    }
  }

  void allNotesOff() noexcept {
    for (Voice& v : voices_) {
      v.held = false;
    }
  }

  // Soma a saída (mono) em out[0..frames).
  void render(float* out, int frames) noexcept {
    const float attack = 1.0f / static_cast<float>(0.005 * sampleRate_);
    const float release = 1.0f / static_cast<float>(0.15 * sampleRate_);
    for (Voice& v : voices_) {
      if (!v.held && v.level <= 0.0f) {
        continue;
      }
      for (int i = 0; i < frames; ++i) {
        v.level = v.held ? std::fmin(1.0f, v.level + attack) : std::fmax(0.0f, v.level - release);
        const float saw = 2.0f * v.phase - 1.0f;
        v.lowpass += 0.15f * (saw - v.lowpass);
        out[i] += v.lowpass * v.level * v.velocity * 0.15f;
        v.phase += v.increment;
        if (v.phase >= 1.0f) {
          v.phase -= 1.0f;
        }
      }
    }
  }

 private:
  struct Voice {
    int note = -1;
    bool held = false;
    float velocity = 0.0f;
    float level = 0.0f;
    float phase = 0.0f;
    float increment = 0.0f;
    float lowpass = 0.0f;
  };
  std::array<Voice, kVoices> voices_{};
  int next_ = 0;
  double sampleRate_ = 48000.0;
};

}  // namespace naar::audio
