#pragma once

// Preview de vídeo (etapas 6 e 8, seções 7 e 9). A interface chama present()
// a cada quadro desenhado com o instante audível (o relógio é o áudio); o
// player vê o que cada trilha mostra naquele instante (shotAt), pega os
// quadros no cache, compõe as camadas na GPU (compositor.h) e pede às threads
// os próximos 8 quadros de cada camada. Tocando, um quadro que não ficou
// pronto a tempo conta como perdido e o anterior continua na tela; parado, o
// quadro exato chega assim que é decodificado e a interface é acordada para
// desenhá-lo.
//
// Uma thread com um decodificador por clip ativo; os quadros vão para um
// cache LRU na VRAM (frame_cache.h), compartilhado pelos clips da mesma
// mídia. Camadas com efeitos OFX, geradores e transições OFX têm uma thread
// própria (layer_processor.h) que guarda no mesmo cache a imagem já
// processada. Uma única camada que cobre o quadro sem mudança vai direto do
// cache para a tela, sem composição.

#include <atomic>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "core/time.h"
#include "video/frame_cache.h"
#include "video/compositor.h"
#include "video/effects.h"
#include "video/frame_converter.h"
#include "video/layer_processor.h"
#include "video/video_timeline.h"

namespace naar::platform {
class GraphicsDevice;
}

namespace naar::video {

class VideoPlayer {
 public:
  static constexpr int kReadAhead = 8;
  // Camadas com efeitos: cada quadro passa pela CPU e varia muito de tempo
  // (D-100), então a fila adiante é maior.
  static constexpr int kProcessAhead = 16;

  explicit VideoPlayer(std::function<void()> wake);
  ~VideoPlayer();
  VideoPlayer(const VideoPlayer&) = delete;
  VideoPlayer& operator=(const VideoPlayer&) = delete;

  // Dispositivo da interface (nullptr: solta tudo, como na perda do
  // dispositivo). hardware: false força a decodificação por software.
  void setDevice(platform::GraphicsDevice* device, bool hardware = true);
  // Host dos efeitos OFX (nullptr: as camadas seguem sem os efeitos). Vale
  // para as camadas criadas depois.
  void setEffectHost(EffectHost* host);
  void setTimeline(VideoTimeline timeline);
  void setQuality(Quality q);
  Quality quality() const { return quality_; }

  struct Picture {
    std::shared_ptr<const CachedFrame> frame;  // nullptr: preto
    bool hasVideo = false;                     // há clip de vídeo no instante
    bool exact = false;                        // frame é o quadro do instante
    bool composed = false;                     // frame saiu do compositor
    std::int64_t projectFrame = 0;
    std::uint64_t clip = 0;  // o clip de cima
    std::int64_t sourceFrame = 0;
  };
  // Na thread da interface, uma vez por quadro desenhado. rolling: o
  // transporte está andando (conta quadros perdidos).
  Picture present(Flicks time, bool rolling);

  // Todas as camadas de `time` já estão no cache (testes e medições).
  bool ready(Flicks time);

  struct Stats {
    std::uint64_t dropped = 0;
    std::uint64_t presented = 0;  // quadros do projeto mostrados tocando
    std::uint64_t composed = 0;   // quadros que passaram pelo compositor
    std::uint64_t cacheBytes = 0;
    std::uint64_t cacheBudget = 0;
    std::size_t cacheFrames = 0;
    int decoders = 0;
    int hardwareDecoders = 0;
    int processors = 0;  // threads de camadas com efeitos
    int pending = 0;     // quadros pedidos e ainda não decodificados
    bool hdr = false;
  };
  Stats stats() const;
  void resetStats();

 private:
  class Worker;
  class ProcessWorker;
  // Pede a leitura antecipada (request) e devolve o quadro no cache, se já
  // está lá. width e height: o tamanho da imagem da camada (proporção).
  struct Source {
    std::shared_ptr<const CachedFrame> frame;
    int width = 0;
    int height = 0;
  };
  Source plainSource(const VideoTimeline::Clip& clip, Flicks time, bool request, bool rolling);
  Source processedSource(const ProcessItem& item, Flicks time, bool request, bool rolling);
  Source clipSource(const VideoTimeline::Clip& clip, Flicks time, bool request, bool rolling);
  // As camadas do instante, de baixo para cima. false se falta algum quadro.
  bool layersAt(Flicks time, bool request, bool rolling, std::vector<Layer>* layers,
                std::vector<std::shared_ptr<const CachedFrame>>* hold, Shot* top);
  // Tocando: os clips que entram na leitura antecipada já começam a ler.
  void prefetch(std::int64_t projectFrame, Flicks frameTime);
  Worker* workerFor(const VideoTimeline::Clip& clip);
  ProcessWorker* processorFor(const ProcessItem& item);
  void retireIdle();
  void stopAll();

  std::function<void()> wake_;
  platform::GraphicsDevice* device_ = nullptr;
  bool hardware_ = true;
  EffectHost* effects_ = nullptr;
  std::unique_ptr<FrameCache> cache_;
  FrameConverter converter_;
  Compositor compositor_;
  VideoTimeline timeline_;
  Quality quality_ = Quality::Full;
  std::map<std::uint64_t, std::unique_ptr<Worker>> workers_;            // por clip
  std::map<std::uint64_t, std::unique_ptr<ProcessWorker>> processors_;  // por camada
  std::shared_ptr<const CachedFrame> shown_;
  std::int64_t lastFrame_ = -1;  // último quadro do projeto contado
  std::atomic<std::uint64_t> dropped_{0};
  std::atomic<std::uint64_t> presented_{0};
  std::atomic<std::uint64_t> composed_{0};
  std::uint64_t tick_ = 0;
};

}  // namespace naar::video
