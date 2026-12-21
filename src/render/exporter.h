#pragma once

// Exportação offline (seção 11): uma thread própria com um motor de áudio,
// streaming de disco e grafo próprios, que roda o mais rápido que a CPU
// permite, e o vídeo decodificado do arquivo original.
//
// Sincronia (seção 9, "Na exportação"): para cada quadro de vídeo N da taxa
// de saída, o motor processa exatamente as amostras de [N, N + 1), com a
// borda de cada quadro na primeira amostra em ou depois do seu início. O
// áudio do arquivo é a soma desses trechos: sem deriva, por construção.
//
// O arquivo é escrito com nome temporário (".parcial") e só ganha o nome
// pedido ao terminar com sucesso; cancelar ou falhar apaga o temporário.

#include <atomic>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include "model/project.h"
#include "plugins/plugin_instance.h"
#include "render/presets.h"

namespace naar::video {
class EffectHost;
}

struct ID3D11Device;
struct ID3D11Multithread;

namespace naar::render {

struct ExportJob {
  model::Project project;  // cópia: a edição fica bloqueada, mas a thread não lê o modelo
  ExportSettings settings;
  // Instâncias dos slots, preparadas com ProcessMode::Offline (seção 6).
  std::function<plugins::IPluginInstance*(model::Id slot)> plugin;
  std::function<bool(model::Id media)> mediaOnline;
  // Vídeo: o dispositivo do programa e a trava dele.
  ID3D11Device* device = nullptr;
  ID3D11Multithread* lock = nullptr;
  bool hardwareDecode = true;
  // Efeitos OFX dos clips de vídeo (src/ofx). nullptr: clip com efeito é erro.
  video::EffectHost* effects = nullptr;
  int workers = -1;  // threads do motor; < 0: o padrão
};

// Taxa de amostragem da exportação: a do projeto, ou a que o codificador do
// áudio aceita mais perto dela (MP3).
int exportSampleRate(const ExportJob& job);

class Exporter {
 public:
  Exporter();
  ~Exporter();  // cancela e espera a thread
  Exporter(const Exporter&) = delete;
  Exporter& operator=(const Exporter&) = delete;

  // Thread da interface: confere as opções, prepara o motor e o grafo e
  // começa a thread. false: nada começou (error diz por quê).
  bool start(ExportJob job, std::string* error);
  // Começou e a thread ainda não acabou.
  bool running() const { return started_ && !done_.load(std::memory_order_acquire); }
  bool finished() const { return started_ && done_.load(std::memory_order_acquire); }
  void cancel() { cancel_.store(true, std::memory_order_relaxed); }

  struct Progress {
    double fraction = 0.0;
    double elapsedSeconds = 0.0;
    double remainingSeconds = -1.0;  // < 0: ainda não dá para estimar
  };
  Progress progress() const;

  struct Result {
    bool ok = false;
    bool cancelled = false;
    std::string error;
    std::vector<std::filesystem::path> files;
    double seconds = 0.0;       // tempo da exportação
    double mediaSeconds = 0.0;  // duração exportada
    std::string videoEncoder;
    bool hardwareEncoder = false;
    std::int64_t videoFrames = 0;
    int hardwareDecoders = 0;
    int sampleRate = 0;
  };
  // Depois de finished(): espera a thread e devolve o resultado.
  Result take();

 private:
  struct State;
  void run();

  std::unique_ptr<State> state_;
  std::thread thread_;
  bool started_ = false;
  std::atomic<bool> done_{false};
  std::atomic<bool> cancel_{false};
  std::atomic<std::int64_t> doneUnits_{0};
  std::int64_t totalUnits_ = 1;
  std::chrono::steady_clock::time_point startedAt_;
};

}  // namespace naar::render
