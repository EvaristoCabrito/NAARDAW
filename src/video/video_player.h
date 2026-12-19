#pragma once

// Preview de vídeo (etapa 6, seções 7 e 9). A interface chama present() a
// cada quadro desenhado com o instante audível (o relógio é o áudio); o
// player escolhe o clip da trilha de vídeo mais alta naquele instante, pega
// o quadro no cache e pede às threads de decodificação os próximos 8. Tocando,
// um quadro que não ficou pronto a tempo conta como perdido e o anterior
// continua na tela; parado, o quadro exato chega assim que é decodificado e
// a interface é acordada para desenhá-lo.
//
// Uma thread com um decodificador por clip ativo; os quadros vão para um
// cache LRU na VRAM (frame_cache.h), compartilhado pelos clips da mesma
// mídia.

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
#include "video/frame_converter.h"

namespace naar::platform {
class GraphicsDevice;
}

namespace naar::video {

// Clips de vídeo do projeto, só o que o preview precisa.
struct VideoTimeline {
  struct Clip {
    std::uint64_t id = 0;
    std::uint64_t source = 0;  // chave do cache: mesma mídia e fluxo, mesma chave
    std::string path;          // UTF-8
    int fileStream = 0;        // índice do fluxo no arquivo
    Rational frameRate{0, 1};  // do fluxo
    Flicks start = 0;
    Flicks length = 0;
    Flicks sourceOffset = 0;
  };
  // Trilhas visíveis, de cima para baixo (a de cima cobre a de baixo).
  std::vector<std::vector<Clip>> tracks;
  Rational frameRate{30, 1};  // grade do projeto
};

// O clip que aparece no instante `time` (o da trilha mais alta que tem um
// clip ali) e o quadro da fonte nesse instante. O preview e a exportação
// escolhem a imagem do mesmo jeito.
struct LocatedClip {
  const VideoTimeline::Clip* clip = nullptr;  // nullptr: nenhum (preto)
  std::int64_t sourceFrame = 0;
};
LocatedClip locateClip(const VideoTimeline& timeline, Flicks time);

class VideoPlayer {
 public:
  static constexpr int kReadAhead = 8;

  explicit VideoPlayer(std::function<void()> wake);
  ~VideoPlayer();
  VideoPlayer(const VideoPlayer&) = delete;
  VideoPlayer& operator=(const VideoPlayer&) = delete;

  // Dispositivo da interface (nullptr: solta tudo, como na perda do
  // dispositivo). hardware: false força a decodificação por software.
  void setDevice(platform::GraphicsDevice* device, bool hardware = true);
  void setTimeline(VideoTimeline timeline);
  void setQuality(Quality q);
  Quality quality() const { return quality_; }

  struct Picture {
    std::shared_ptr<const CachedFrame> frame;  // nullptr: preto
    bool hasVideo = false;                     // há clip de vídeo no instante
    bool exact = false;                        // frame é o quadro do instante
    std::int64_t projectFrame = 0;
    std::uint64_t clip = 0;
    std::int64_t sourceFrame = 0;
  };
  // Na thread da interface, uma vez por quadro desenhado. rolling: o
  // transporte está andando (conta quadros perdidos).
  Picture present(Flicks time, bool rolling);

  // O quadro exato de `time` já está no cache (testes e medições).
  bool ready(Flicks time);

  struct Stats {
    std::uint64_t dropped = 0;
    std::uint64_t presented = 0;  // quadros do projeto mostrados tocando
    std::uint64_t cacheBytes = 0;
    std::uint64_t cacheBudget = 0;
    std::size_t cacheFrames = 0;
    int decoders = 0;
    int hardwareDecoders = 0;
    int pending = 0;  // quadros pedidos e ainda não decodificados
    bool hdr = false;
  };
  Stats stats() const;
  void resetStats();

 private:
  class Worker;
  using Located = LocatedClip;
  Located locate(Flicks time) const { return locateClip(timeline_, time); }
  Worker* workerFor(const VideoTimeline::Clip& clip);
  void retireIdle();
  void stopAll();

  std::function<void()> wake_;
  platform::GraphicsDevice* device_ = nullptr;
  bool hardware_ = true;
  std::unique_ptr<FrameCache> cache_;
  FrameConverter converter_;
  VideoTimeline timeline_;
  Quality quality_ = Quality::Full;
  std::map<std::uint64_t, std::unique_ptr<Worker>> workers_;  // por clip
  std::shared_ptr<const CachedFrame> shown_;
  std::int64_t lastFrame_ = -1;  // último quadro do projeto contado
  std::atomic<std::uint64_t> dropped_{0};
  std::atomic<std::uint64_t> presented_{0};
  std::uint64_t tick_ = 0;
};

}  // namespace naar::video
