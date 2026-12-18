#pragma once

// Gravação em disco (etapa 5): uma fila por trilha armada (RecordSession,
// que o motor enche) e uma thread que esvazia as filas em arquivos WAV float
// de 32 bits, um por trilha. Arquivo que passa de 4 GiB vira RF64 no
// fechamento. Fila cheia é falha de disco (contada, critério 2).

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include "audio/record_session.h"
#include "model/project.h"

namespace naar::audio {

// WAV float 32 bits intercalado. O cabeçalho reserva espaço para o ds64 e
// é corrigido em close().
class WavWriter {
 public:
  WavWriter() = default;
  ~WavWriter();
  WavWriter(const WavWriter&) = delete;
  WavWriter& operator=(const WavWriter&) = delete;

  bool open(const std::filesystem::path& file, int channels, int sampleRate, std::string* error);
  bool write(const float* samples, std::size_t count);
  bool close(std::string* error);
  std::uint64_t frames() const { return samples_ / static_cast<std::uint64_t>(channels_); }
  // Arquivos a partir deste tamanho de dados viram RF64 (testes baixam).
  static void setRf64Threshold(std::uint64_t bytes) { rf64Threshold_ = bytes; }

 private:
  // Reescreve o cabeçalho e fecha; false se o disco recusou.
  bool finishFile() noexcept;

  std::FILE* file_ = nullptr;
  std::vector<char> buffer_;
  int channels_ = 1;
  int rate_ = 48000;
  std::uint64_t samples_ = 0;
  static inline std::uint64_t rf64Threshold_ = 0xFFFFFFFFull - 256;
};

class Recorder {
 public:
  struct Take {
    model::Id track = model::kNoId;
    int inputChannel = 0;
    bool stereo = true;
    std::filesystem::path file;
  };
  struct Result {
    model::Id track = model::kNoId;
    std::filesystem::path file;
    std::int64_t start = 0;  // amostras na timeline
    std::uint64_t frames = 0;
  };

  Recorder() = default;
  ~Recorder();
  Recorder(const Recorder&) = delete;
  Recorder& operator=(const Recorder&) = delete;

  // Cria os arquivos e as filas (ringSeconds de áudio cada) e liga a thread
  // do disco. Thread da interface, antes de entregar session() ao motor.
  // midi: grava também as notas ao vivo (pode não haver trilha de áudio).
  bool begin(std::vector<Take> takes, int sampleRate, double ringSeconds, bool midi,
             std::string* error);
  bool active() const { return session_ != nullptr; }
  RecordSession* session() { return session_.get(); }
  // Thread da interface: passa as notas gravadas até agora para out.
  void drainMidi(std::vector<RecordedMidi>& out);

  // Depois que o motor soltou a sessão: grava o que falta e fecha os
  // arquivos. Sem amostras gravadas, apaga os arquivos e devolve vazio.
  std::vector<Result> finish(std::string* error);

  // Telemetria da gravação em curso ou, depois de finish(), da última.
  struct Stats {
    std::uint64_t frames = 0;
    std::uint64_t overflows = 0;      // fila cheia: amostras perdidas
    std::uint64_t writeErrors = 0;    // o disco recusou a escrita
    std::uint64_t inputGaps = 0;      // a entrada faltou (silêncio no lugar)
    double peakFill = 0.0;            // maior ocupação de uma fila (fração)
    std::uint64_t midiOverflows = 0;  // notas perdidas (fila MIDI cheia)
    std::uint64_t diskFailures() const { return overflows + writeErrors; }
  };
  Stats stats() const;

 private:
  void run();
  bool drain();

  std::unique_ptr<RecordSession> session_;
  std::vector<Take> takes_;
  std::vector<std::unique_ptr<WavWriter>> writers_;
  std::vector<float> chunk_;
  std::thread thread_;
  std::atomic<bool> stop_{false};
  std::atomic<std::uint64_t> writeErrors_{0};
  Stats last_;
};

}  // namespace naar::audio
