#include "video/video_player.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <chrono>
#include <condition_variable>
#include <thread>

#include "core/log.h"
#include "platform/win/d3d11_device.h"
#include "video/video_decoder.h"

namespace naar::video {
namespace {

constexpr std::uint64_t kMiB = 1024ull * 1024ull;
constexpr std::size_t kMaxDecoders = 8;
constexpr auto kIdleDecoder = std::chrono::seconds(10);

// 25% da VRAM, no máximo 2 GB (seção 7). Sem memória dedicada (WARP), 256 MB.
std::uint64_t cacheBudget(const platform::GraphicsDevice& device) {
  const std::uint64_t dedicated = device.dedicatedVideoMemory();
  return std::clamp<std::uint64_t>(dedicated / 4, 256 * kMiB, 2048 * kMiB);
}

}  // namespace

// --- Worker: um decodificador e sua thread ---------------------------------------

class VideoPlayer::Worker {
 public:
  Worker(const VideoTimeline::Clip& clip, FrameCache* cache, FrameConverter* converter,
         platform::GraphicsDevice* device, bool hardware, std::function<void()> wake)
      : path_(clip.path),
        fileStream_(clip.fileStream),
        source_(clip.source),
        cache_(cache),
        converter_(converter),
        device_(device),
        hardware_(hardware),
        wake_(std::move(wake)),
        thread_([this] { run(); }) {}

  ~Worker() {
    {
      const std::lock_guard lock(mutex_);
      stop_ = true;
    }
    cv_.notify_all();
    thread_.join();
  }

  Worker(const Worker&) = delete;
  Worker& operator=(const Worker&) = delete;

  bool matches(const VideoTimeline::Clip& c) const {
    return c.path == path_ && c.fileStream == fileStream_ && c.source == source_;
  }

  // rolling: tocando (o relógio anda sozinho), e não parado ou buscando.
  void request(std::int64_t first, int count, Quality q, bool rolling) {
    {
      const std::lock_guard lock(mutex_);
      if (req_.first == first && req_.count == count && req_.quality == q &&
          req_.rolling == rolling) {
        return;
      }
      req_.first = first;
      req_.count = count;
      req_.quality = q;
      req_.rolling = rolling;
      ++req_.serial;
    }
    cv_.notify_all();
  }

  std::int64_t endFrame() const { return end_.load(std::memory_order_acquire); }
  bool hardware() const { return hardwareFrames_.load(std::memory_order_relaxed); }
  bool hdr() const { return hdr_.load(std::memory_order_relaxed); }
  int pending() const { return pending_.load(std::memory_order_relaxed); }

  std::chrono::steady_clock::time_point lastUse{};

 private:
  struct Request {
    std::int64_t first = -1;
    int count = 0;
    Quality quality = Quality::Full;
    bool rolling = false;
    std::uint64_t serial = 0;
  };

  void run() {
    log::setThreadName("video");
    VideoDecoder dec;
    VideoDecoder::Options options;
    options.device = device_->device();
    options.lock = device_->multithread();
    options.hardware = hardware_ && device_->videoSupport();
    std::string error;
    if (!dec.open(path_, fileStream_, options, &error)) {
      log::warn("Vídeo {}: {}", path_, error);
      end_.store(0, std::memory_order_release);
      if (wake_) {
        wake_();
      }
      std::unique_lock lock(mutex_);
      cv_.wait(lock, [&] { return stop_; });
      return;
    }
    hdr_.store(dec.hdr(), std::memory_order_relaxed);
    const Rational rate = dec.frameRate();
    // Distância a partir da qual pular para a frente vale mais que decodificar
    // em sequência, quando o arquivo não tem índice de quadros-chave.
    const std::int64_t farAhead =
        std::max<std::int64_t>(2 * rate.num / std::max<std::int64_t>(rate.den, 1), 8);
    // Tocando mais rápido do que decodifica, perseguir o relógio nunca o
    // alcança: nenhum quadro pedido fica pronto e a imagem para. Se o relógio
    // anda meio segundo e o atraso do decodificador não diminui (cresce, ou
    // fica igual: o decodificador no passo do relógio, mas sempre uma fração de
    // quadro atrás, nunca entrega o quadro a tempo), pula para um quadro-chave
    // à frente e espera o relógio chegar nele.
    const std::int64_t catchUpAfter =
        std::max<std::int64_t>(rate.num / std::max<std::int64_t>(2 * rate.den, 1), 4);
    std::vector<std::int64_t> keys;
    bool keysRead = false;
    std::int64_t behindFrom = -1;  // r.first quando o decodificador ficou atrás
    std::int64_t behindLag = 0;    // e o atraso dele, em quadros
    std::int64_t prevFirst = -1;
    std::int64_t catchUp = -1;  // quadro-chave à frente que se espera
    std::int64_t catchUpFrom = -1;
    std::int64_t lead = 0;  // distância mínima do salto; dobra quando chega tarde
    std::uint64_t handled = 0;
    std::int64_t seekTarget = -1;
    std::int64_t maxSeen = -1;
    for (;;) {
      Request r;
      {
        std::unique_lock lock(mutex_);
        cv_.wait(lock, [&] { return stop_ || req_.serial != handled; });
        if (stop_) {
          return;
        }
        r = req_;
      }
      const int div = qualityDivisor(r.quality);
      const int w = std::max(1, (dec.width() + div - 1) / div);
      const int h = std::max(1, (dec.height() + div - 1) / div);
      const auto keyOf = [&](std::int64_t i) { return FrameKey{source_, i, r.quality}; };
      // Parado, ou o relógio pulou (busca, outro clip): o atraso recomeça.
      if (!r.rolling || r.first < prevFirst || r.first - prevFirst > farAhead) {
        behindFrom = -1;
      }
      prevFirst = r.first;
      if (catchUp >= 0 && (!r.rolling || r.first >= catchUp || r.first < catchUpFrom)) {
        // O relógio chegou (a tempo, ou antes do quadro: na próxima, mais
        // longe), ou o usuário parou ou voltou.
        if (r.first >= catchUp && !cache_->contains(keyOf(catchUp))) {
          lead = 2 * (catchUp - catchUpFrom);
        }
        catchUp = -1;
      }
      std::int64_t first = catchUp >= 0 ? catchUp : r.first;
      std::int64_t last = 0;  // exclusivo
      std::int64_t missing = 0;
      const auto window = [&] {
        // Esperando o relógio, adianta mais quadros: o trecho liso depois do
        // salto dura mais.
        last = first + r.count +
               (catchUp >= 0 ? std::min(catchUp - catchUpFrom, std::int64_t{3} * r.count) : 0);
        if (const std::int64_t end = end_.load(std::memory_order_relaxed); end >= 0) {
          last = std::min(last, end);
        }
        missing = std::max<std::int64_t>(first, 0);
        while (missing < last && cache_->contains(keyOf(missing))) {
          ++missing;
        }
      };
      window();
      // Volta, ou pula para a frente quando há um quadro-chave depois da
      // posição atual: seek. Senão, segue decodificando em ordem.
      const std::int64_t pos = dec.nextFrame();
      bool seek = false;
      if (r.rolling && catchUp < 0 && missing == std::max<std::int64_t>(r.first, 0) &&
          missing < last && pos <= missing) {
        // O próprio quadro do relógio falta e o decodificador está atrás, ou
        // ainda nele (logo depois de uma busca, pos < 0: ainda sem medida).
        const std::int64_t lag = missing - pos;
        if (pos < 0) {
          // Sem medida: mantém a janela.
        } else if (behindFrom < 0 || r.first < behindFrom ||
                   (r.first - behindFrom >= catchUpAfter && lag < behindLag)) {
          behindFrom = r.first;  // começou agora, ou está alcançando: espera mais
          behindLag = lag;
        } else if (r.first - behindFrom >= catchUpAfter) {
          if (!keysRead) {
            keys = dec.keyframes();
            keysRead = true;
          }
          // Mira tão à frente quanto o atraso acumulado.
          const std::int64_t aim = r.first + std::max(r.first - behindFrom, lead);
          const auto k = std::lower_bound(keys.begin(), keys.end(), aim);
          const std::int64_t end = end_.load(std::memory_order_relaxed);
          if (k != keys.end() && (end < 0 || *k < end)) {
            catchUp = *k;
            catchUpFrom = r.first;
            first = catchUp;
            window();
            seek = true;
          }
          behindFrom = -1;
        }
      } else {
        behindFrom = -1;
      }
      pending_.store(static_cast<int>(std::max<std::int64_t>(last - missing, 0)),
                     std::memory_order_relaxed);
      if (missing >= last) {
        handled = r.serial;
        continue;
      }
      if (seek) {
        // Já decidido: o salto para a frente.
      } else if (pos < 0) {
        seek = missing < seekTarget;
      } else if (missing < pos) {
        seek = true;
      } else {
        const std::int64_t key = dec.keyframeAtOrBefore(missing);
        seek = key >= 0 ? key > pos : missing - pos > farAhead;
      }
      if (seek || dec.atEnd()) {
        dec.seek(missing);
        seekTarget = missing;
      }
      bool changed = false;
      std::int64_t i = -1;
      while (dec.decodeNext(&i)) {
        maxSeen = std::max(maxSeen, i);
        if (i >= missing && i < last && !cache_->contains(keyOf(i))) {
          std::shared_ptr<CachedFrame> f = cache_->acquire(device_->device(), keyOf(i), w, h);
          if (f != nullptr && dec.render(*converter_, device_->context(), f->rtv.Get(), w, h)) {
            hardwareFrames_.store(dec.hardwareFrames(), std::memory_order_relaxed);
            cache_->insert(std::move(f));
            pending_.store(static_cast<int>(std::max<std::int64_t>(last - i - 1, 0)),
                           std::memory_order_relaxed);
            if (i == r.first) {
              if (wake_) {
                wake_();
              }
            }
          }
        }
        {
          const std::lock_guard lock(mutex_);
          if (stop_) {
            return;
          }
          changed = req_.serial != r.serial;
        }
        if (changed || i >= last - 1) {
          break;
        }
      }
      if (dec.atEnd()) {
        // Fim do fluxo: os quadros além do último ficam no último.
        end_.store(maxSeen + 1, std::memory_order_release);
        if (wake_) {
          wake_();
        }
      }
      if (!changed) {
        handled = r.serial;
      }
    }
  }

  const std::string path_;
  const int fileStream_;
  const std::uint64_t source_;
  FrameCache* cache_;
  FrameConverter* converter_;
  platform::GraphicsDevice* device_;
  const bool hardware_;
  std::function<void()> wake_;

  std::mutex mutex_;
  std::condition_variable cv_;
  Request req_;
  bool stop_ = false;
  std::atomic<std::int64_t> end_{-1};
  std::atomic<bool> hardwareFrames_{false};
  std::atomic<bool> hdr_{false};
  std::atomic<int> pending_{0};
  std::thread thread_;  // por último: começa com o resto pronto
};

// --- ProcessWorker: uma camada com efeitos, gerador ou transição OFX ----------------
//
// Duas pistas, cada uma com o próprio processador (decodificador e instância
// do efeito): a pista k faz os quadros de índice par ou ímpar. A leitura da
// GPU, o efeito e o envio de uma correm junto com os da outra, e a camada
// sai no dobro do ritmo de um processador só (D-100). Cada pista decodifica
// todos os quadros no caminho, o que pela GPU custa pouco.

class VideoPlayer::ProcessWorker {
 public:
  static constexpr int kLanes = 2;

  ProcessWorker(ProcessItem item, FrameCache* cache, platform::GraphicsDevice* device,
                bool hardware, EffectHost* host, std::function<void()> wake)
      : item_(std::move(item)),
        cache_(cache),
        device_(device),
        hardware_(hardware),
        host_(host),
        wake_(std::move(wake)) {
    for (int lane = 0; lane < kLanes; ++lane) {
      threads_.emplace_back([this, lane] { run(lane); });
    }
  }

  ~ProcessWorker() {
    {
      const std::lock_guard lock(mutex_);
      stop_ = true;
    }
    cv_.notify_all();
    for (std::thread& t : threads_) {
      t.join();
    }
  }

  ProcessWorker(const ProcessWorker&) = delete;
  ProcessWorker& operator=(const ProcessWorker&) = delete;

  const ProcessItem& item() const { return item_; }

  // rolling: o transporte anda; um quadro que ainda não está pronto já vai
  // sair atrasado, então o trabalho começa adiante (D-100).
  void request(std::int64_t first, int count, Quality q, bool rolling) {
    {
      const std::lock_guard lock(mutex_);
      if (first_ == first && count_ == count && quality_ == q && rolling_ == rolling) {
        return;
      }
      first_ = first;
      count_ = count;
      quality_ = q;
      rolling_ = rolling;
      ++serial_;
    }
    cv_.notify_all();
  }

  int pending() const {
    int n = 0;
    for (const auto& p : pending_) {
      n += p.load(std::memory_order_relaxed);
    }
    return n;
  }
  bool hardware() const { return hardwareFrames_.load(std::memory_order_relaxed); }

  std::chrono::steady_clock::time_point lastUse{};

 private:
  void run(int lane) {
    log::setThreadName(lane == 0 ? "video-fx-0" : "video-fx-1");
    LayerProcessor proc(device_->device(), device_->multithread(),
                        hardware_ && device_->videoSupport(), host_, false);
    CpuImage image;
    std::uint64_t handled = 0;
    std::string lastError;
    double frameSeconds = 0.0;  // média móvel do tempo de um quadro nesta pista
    for (;;) {
      std::int64_t first = 0;
      int count = 0;
      Quality q = Quality::Full;
      bool rolling = false;
      std::uint64_t serial = 0;
      {
        std::unique_lock lock(mutex_);
        cv_.wait(lock, [&] { return stop_ || serial_ != handled; });
        if (stop_) {
          return;
        }
        first = first_;
        count = count_;
        q = quality_;
        rolling = rolling_;
        serial = serial_;
      }
      const int div = qualityDivisor(q);
      const std::int64_t end = first + count;
      // Tocando e sem o quadro do relógio: começa no quadro que o relógio vai
      // pedir quando este ficar pronto (o tempo de um quadro adiante).
      if (rolling && !cache_->contains(FrameKey{item_.key, first, q}) && frameSeconds > 0.0) {
        const double period = static_cast<double>(item_.timeOf(1) - item_.timeOf(0)) /
                              static_cast<double>(kFlicksPerSecond);
        if (period > 0.0) {
          first += static_cast<std::int64_t>(std::ceil(frameSeconds / period));
        }
      }
      std::int64_t i = std::max<std::int64_t>(first, 0);
      i += ((lane - i) % kLanes + kLanes) % kLanes;  // o primeiro quadro desta pista
      int left = static_cast<int>(std::max<std::int64_t>(end - i + kLanes - 1, 0) / kLanes);
      pending_[lane].store(left, std::memory_order_relaxed);
      bool changed = false;
      for (; i < end && !changed; i += kLanes) {
        const FrameKey key{item_.key, i, q};
        if (!cache_->contains(key)) {
          std::string error;
          const auto t0 = std::chrono::steady_clock::now();
          // O próximo quadro desta pista já começa na GPU durante os efeitos.
          // Tocando, mesmo além da janela: o relógio vai pedi-lo (D-100).
          const std::int64_t next = rolling || i + kLanes < end ? i + kLanes : -1;
          bool ok = proc.render(item_, i, div, &image, &error, next);
          std::shared_ptr<CachedFrame> f;
          if (ok) {
            f = cache_->acquire(device_->device(), key, image.width, image.height,
                                LayerProcessor::cacheFormat());
            ok = f != nullptr && proc.upload(image, f->texture.Get(), &error);
          }
          if (ok) {
            cache_->insert(std::move(f));
            const double s =
                std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
            frameSeconds = frameSeconds > 0.0 ? frameSeconds * 0.8 + s * 0.2 : s;
            hardwareFrames_.store(proc.hardwareFrames(), std::memory_order_relaxed);
            if (i < first + kLanes && wake_) {
              wake_();  // o primeiro quadro pedido: a tela pode estar esperando
            }
          } else if (error != lastError) {
            log::warn("Camada de vídeo com efeitos: {}", error);
            lastError = error;
          }
        }
        pending_[lane].store(--left, std::memory_order_relaxed);
        const std::lock_guard lock(mutex_);
        if (stop_) {
          return;
        }
        changed = serial_ != serial;
      }
      if (!changed) {
        handled = serial;
      }
    }
  }

  const ProcessItem item_;
  FrameCache* cache_;
  platform::GraphicsDevice* device_;
  const bool hardware_;
  EffectHost* host_;
  std::function<void()> wake_;

  std::mutex mutex_;
  std::condition_variable cv_;
  std::int64_t first_ = -1;
  int count_ = 0;
  Quality quality_ = Quality::Full;
  std::uint64_t serial_ = 0;
  bool rolling_ = false;
  bool stop_ = false;
  std::array<std::atomic<int>, kLanes> pending_{};
  std::atomic<bool> hardwareFrames_{false};
  std::vector<std::thread> threads_;  // por último: começam com o resto pronto
};

// --- Player -----------------------------------------------------------------------

VideoPlayer::VideoPlayer(std::function<void()> wake) : wake_(std::move(wake)) {}

VideoPlayer::~VideoPlayer() {
  stopAll();
}

void VideoPlayer::stopAll() {
  processors_.clear();
  workers_.clear();
  shown_.reset();
  if (cache_ != nullptr) {
    cache_->clear();
  }
}

void VideoPlayer::setDevice(platform::GraphicsDevice* device, bool hardware) {
  stopAll();
  cache_.reset();
  converter_.reset();
  compositor_.reset();
  device_ = nullptr;
  hardware_ = hardware;
  if (device == nullptr || device->device() == nullptr) {
    return;
  }
  if (!converter_.create(device->device()) || !compositor_.create(device->device())) {
    log::error("Preview de vídeo indisponível: o conversor ou o compositor não foi criado");
    return;
  }
  device_ = device;
  cache_ = std::make_unique<FrameCache>(cacheBudget(*device));
  log::info(
      "Vídeo: cache de {} MB, decodificação {}", cache_->budget() / kMiB,
      hardware && device->videoSupport() ? "pela GPU quando o codec permite" : "por software");
}

void VideoPlayer::setEffectHost(EffectHost* host) {
  if (host != effects_) {
    processors_.clear();
    effects_ = host;
  }
}

void VideoPlayer::setTimeline(VideoTimeline timeline) {
  timeline_ = std::move(timeline);
  if (timeline_.frameRate.num <= 0 || timeline_.frameRate.den <= 0) {
    timeline_.frameRate = {30, 1};
  }
  timeline_.width = std::max(timeline_.width, 2);
  timeline_.height = std::max(timeline_.height, 2);
}

void VideoPlayer::setQuality(Quality q) {
  quality_ = q;
}

VideoPlayer::Worker* VideoPlayer::workerFor(const VideoTimeline::Clip& clip) {
  auto it = workers_.find(clip.id);
  if (it != workers_.end() && !it->second->matches(clip)) {
    workers_.erase(it);
    it = workers_.end();
  }
  if (it == workers_.end()) {
    if (workers_.size() >= kMaxDecoders) {
      auto oldest = std::min_element(
          workers_.begin(), workers_.end(),
          [](const auto& a, const auto& b) { return a.second->lastUse < b.second->lastUse; });
      workers_.erase(oldest);
    }
    it = workers_
             .emplace(clip.id, std::make_unique<Worker>(clip, cache_.get(), &converter_, device_,
                                                        hardware_, wake_))
             .first;
  }
  it->second->lastUse = std::chrono::steady_clock::now();
  return it->second.get();
}

VideoPlayer::ProcessWorker* VideoPlayer::processorFor(const ProcessItem& item) {
  auto it = processors_.find(item.key);
  if (it == processors_.end()) {
    if (processors_.size() >= kMaxDecoders) {
      auto oldest = std::min_element(
          processors_.begin(), processors_.end(),
          [](const auto& a, const auto& b) { return a.second->lastUse < b.second->lastUse; });
      processors_.erase(oldest);
    }
    it = processors_
             .emplace(item.key, std::make_unique<ProcessWorker>(item, cache_.get(), device_,
                                                                hardware_, effects_, wake_))
             .first;
  }
  it->second->lastUse = std::chrono::steady_clock::now();
  return it->second.get();
}

void VideoPlayer::retireIdle() {
  const auto now = std::chrono::steady_clock::now();
  std::erase_if(workers_, [&](const auto& w) { return now - w.second->lastUse > kIdleDecoder; });
  std::erase_if(processors_, [&](const auto& w) { return now - w.second->lastUse > kIdleDecoder; });
}

VideoPlayer::Source VideoPlayer::plainSource(const VideoTimeline::Clip& clip, Flicks time,
                                             bool request, bool rolling) {
  Source s;
  std::int64_t sf = clip.sourceFrame(time);
  const auto it = workers_.find(clip.id);
  Worker* w = request ? workerFor(clip) : (it != workers_.end() ? it->second.get() : nullptr);
  if (w != nullptr) {
    if (const std::int64_t end = w->endFrame(); end > 0) {
      sf = std::min(sf, end - 1);
    }
    if (request) {
      w->request(sf, kReadAhead, quality_, rolling);
    }
  }
  s.frame = cache_->find(FrameKey{clip.source, sf, quality_});
  if (s.frame != nullptr) {
    const int div = qualityDivisor(quality_);
    s.width = clip.width > 0 ? clip.width : s.frame->width * div;
    s.height = clip.height > 0 ? clip.height : s.frame->height * div;
  }
  return s;
}

VideoPlayer::Source VideoPlayer::processedSource(const ProcessItem& item, Flicks time, bool request,
                                                 bool rolling) {
  Source s;
  const std::int64_t frame = item.frameAt(time);
  if (request) {
    processorFor(item)->request(frame, kProcessAhead, quality_, rolling);
  }
  s.frame = cache_->find(FrameKey{item.key, frame, quality_});
  if (s.frame != nullptr) {
    if (item.transition) {
      s.width = item.projectWidth;
      s.height = item.projectHeight;
    } else {
      const int div = qualityDivisor(quality_);
      s.width = item.clip.width > 0 ? item.clip.width : s.frame->width * div;
      s.height = item.clip.height > 0 ? item.clip.height : s.frame->height * div;
    }
  }
  return s;
}

VideoPlayer::Source VideoPlayer::clipSource(const VideoTimeline::Clip& clip, Flicks time,
                                            bool request, bool rolling) {
  if (clip.processed()) {
    Shot single;
    single.clip = &clip;
    return processedSource(processItem(timeline_, single, false), time, request, rolling);
  }
  return plainSource(clip, time, request, rolling);
}

bool VideoPlayer::layersAt(Flicks time, bool request, bool rolling, std::vector<Layer>* layers,
                           std::vector<std::shared_ptr<const CachedFrame>>* hold, Shot* top) {
  bool complete = true;
  for (auto t = timeline_.tracks.rbegin(); t != timeline_.tracks.rend(); ++t) {
    const Shot shot = shotAt(*t, time);
    if (!shot) {
      continue;
    }
    *top = shot;  // a última que mostra algo é a de cima
    if (shot.from != nullptr && shot.clip->transition == Transition::Ofx) {
      const Source s = processedSource(processItem(timeline_, shot, false), time, request, rolling);
      if (s.frame == nullptr) {
        complete = false;
        continue;
      }
      hold->push_back(s.frame);
      layers->push_back(
          composedLayer({s.frame->srv.Get(), s.width, s.height}, shot.clip->layout.blend));
      continue;
    }
    const Source b = clipSource(*shot.clip, time, request, rolling);
    Source a;
    if (shot.from != nullptr) {
      a = clipSource(*shot.from, time, request, rolling);
    }
    if (b.frame == nullptr || (shot.from != nullptr && a.frame == nullptr)) {
      complete = false;
      continue;
    }
    hold->push_back(b.frame);
    ImageRef from;
    if (a.frame != nullptr) {
      hold->push_back(a.frame);
      from = {a.frame->srv.Get(), a.width, a.height};
    }
    layers->push_back(shotLayer(shot, time, {b.frame->srv.Get(), b.width, b.height}, from));
  }
  return complete;
}

void VideoPlayer::prefetch(std::int64_t projectFrame, Flicks frameTime) {
  const Rational fps = timeline_.frameRate;
  const Flicks ahead = framesToFlicks(projectFrame + kReadAhead, fps, Rounding::Up);
  for (const auto& track : timeline_.tracks) {
    const Shot now = shotAt(track, frameTime);
    const Shot next = shotAt(track, ahead);
    if (!next || (now && next.clip == now.clip && next.from == now.from)) {
      continue;
    }
    // O próximo clip começa dentro da leitura antecipada: já pede os dele.
    const Flicks from = std::max(next.clip->start, frameTime);
    if (next.from != nullptr && next.clip->transition == Transition::Ofx) {
      // O clip que entra: começa no próprio início (não pula adiante).
      processedSource(processItem(timeline_, next, false), from, true, false);
    } else {
      clipSource(*next.clip, from, true, true);
    }
  }
}

VideoPlayer::Picture VideoPlayer::present(Flicks time, bool rolling) {
  ++tick_;
  Picture pic;
  if (device_ == nullptr || cache_ == nullptr) {
    return pic;
  }
  const Rational fps = timeline_.frameRate;
  const std::int64_t pf = flicksToFrames(time, fps);
  const Flicks frameTime = framesToFlicks(pf, fps, Rounding::Up);
  pic.projectFrame = pf;
  std::vector<Layer> layers;
  std::vector<std::shared_ptr<const CachedFrame>> hold;
  Shot top;
  const bool complete = layersAt(frameTime, true, rolling, &layers, &hold, &top);
  if (!top) {
    shown_.reset();
    lastFrame_ = pf;
    if (tick_ % 64 == 0) {
      retireIdle();
    }
    return pic;
  }
  if (rolling) {
    prefetch(pf, frameTime);
  }
  pic.hasVideo = true;
  pic.clip = top.clip->id;
  pic.sourceFrame = top.clip->sourceFrame(frameTime);
  if (complete) {
    const int div = qualityDivisor(quality_);
    const int w = std::max(1, (timeline_.width + div - 1) / div);
    const int h = std::max(1, (timeline_.height + div - 1) / div);
    if (layers.size() == 1 && isPlain(layers[0], w, h)) {
      shown_ = hold.front();  // a própria imagem do cache
      pic.exact = true;
    } else {
      const platform::DeviceLock guard(device_->multithread());
      if (auto f = compositor_.compose(device_->context(), w, h, timeline_.width, timeline_.height,
                                       layers)) {
        shown_ = std::move(f);
        pic.exact = true;
        pic.composed = true;
        composed_.fetch_add(1, std::memory_order_relaxed);
      }
    }
  }
  if (rolling && pf != lastFrame_) {
    presented_.fetch_add(1, std::memory_order_relaxed);
    if (!pic.exact) {
      dropped_.fetch_add(1, std::memory_order_relaxed);  // fica o quadro anterior
    }
  }
  lastFrame_ = pf;
  pic.frame = shown_;
  if (tick_ % 64 == 0) {
    retireIdle();
  }
  return pic;
}

bool VideoPlayer::ready(Flicks time) {
  if (cache_ == nullptr) {
    return false;
  }
  const Rational fps = timeline_.frameRate;
  const Flicks frameTime = framesToFlicks(flicksToFrames(time, fps), fps, Rounding::Up);
  std::vector<Layer> layers;
  std::vector<std::shared_ptr<const CachedFrame>> hold;
  Shot top;
  return layersAt(frameTime, false, false, &layers, &hold, &top);
}

VideoPlayer::Stats VideoPlayer::stats() const {
  Stats s;
  s.dropped = dropped_.load(std::memory_order_relaxed);
  s.presented = presented_.load(std::memory_order_relaxed);
  s.composed = composed_.load(std::memory_order_relaxed);
  if (cache_ != nullptr) {
    s.cacheBytes = cache_->bytes();
    s.cacheBudget = cache_->budget();
    s.cacheFrames = cache_->frames();
  }
  for (const auto& [id, w] : workers_) {
    ++s.decoders;
    s.hardwareDecoders += w->hardware() ? 1 : 0;
    s.pending += w->pending();
    s.hdr = s.hdr || w->hdr();
  }
  for (const auto& [key, p] : processors_) {
    ++s.processors;
    s.pending += p->pending();
  }
  return s;
}

void VideoPlayer::resetStats() {
  dropped_.store(0, std::memory_order_relaxed);
  presented_.store(0, std::memory_order_relaxed);
  composed_.store(0, std::memory_order_relaxed);
}

}  // namespace naar::video
