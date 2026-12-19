#include "video/video_player.h"

#include <algorithm>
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

// --- Player -----------------------------------------------------------------------

VideoPlayer::VideoPlayer(std::function<void()> wake) : wake_(std::move(wake)) {}

VideoPlayer::~VideoPlayer() {
  stopAll();
}

void VideoPlayer::stopAll() {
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
  device_ = nullptr;
  hardware_ = hardware;
  if (device == nullptr || device->device() == nullptr) {
    return;
  }
  if (!converter_.create(device->device())) {
    log::error("Preview de vídeo indisponível: o conversor não foi criado");
    return;
  }
  device_ = device;
  cache_ = std::make_unique<FrameCache>(cacheBudget(*device));
  log::info(
      "Vídeo: cache de {} MB, decodificação {}", cache_->budget() / kMiB,
      hardware && device->videoSupport() ? "pela GPU quando o codec permite" : "por software");
}

void VideoPlayer::setTimeline(VideoTimeline timeline) {
  timeline_ = std::move(timeline);
  if (timeline_.frameRate.num <= 0 || timeline_.frameRate.den <= 0) {
    timeline_.frameRate = {30, 1};
  }
}

void VideoPlayer::setQuality(Quality q) {
  quality_ = q;
}

LocatedClip locateClip(const VideoTimeline& timeline, Flicks time) {
  for (const auto& track : timeline.tracks) {
    for (const VideoTimeline::Clip& c : track) {
      if (time >= c.start && time < c.start + c.length && c.frameRate.num > 0) {
        const Flicks src = time - c.start + c.sourceOffset;
        return {&c, std::max<std::int64_t>(flicksToFrames(src, c.frameRate), 0)};
      }
    }
  }
  return {};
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

void VideoPlayer::retireIdle() {
  const auto now = std::chrono::steady_clock::now();
  std::erase_if(workers_, [&](const auto& w) { return now - w.second->lastUse > kIdleDecoder; });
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
  const Located at = locate(frameTime);
  if (at.clip == nullptr) {
    shown_.reset();
    lastFrame_ = pf;
    if (tick_ % 64 == 0) {
      retireIdle();
    }
    return pic;
  }
  Worker* w = workerFor(*at.clip);
  std::int64_t sf = at.sourceFrame;
  if (const std::int64_t end = w->endFrame(); end > 0) {
    sf = std::min(sf, end - 1);
  }
  w->request(sf, kReadAhead, quality_, rolling);
  if (rolling) {
    // O próximo clip começa dentro da leitura antecipada: já pede os dele.
    const Flicks ahead = framesToFlicks(pf + kReadAhead, fps, Rounding::Up);
    const Located next = locate(ahead);
    if (next.clip != nullptr && next.clip->id != at.clip->id) {
      const Flicks from = std::max(next.clip->start, frameTime);
      const std::int64_t first = std::max<std::int64_t>(
          flicksToFrames(from - next.clip->start + next.clip->sourceOffset, next.clip->frameRate),
          0);
      workerFor(*next.clip)->request(first, kReadAhead, quality_, rolling);
    }
  }
  std::shared_ptr<const CachedFrame> f = cache_->find(FrameKey{at.clip->source, sf, quality_});
  pic.hasVideo = true;
  pic.clip = at.clip->id;
  pic.sourceFrame = sf;
  if (f != nullptr) {
    shown_ = std::move(f);
    pic.exact = true;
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
  const Located at = locate(framesToFlicks(flicksToFrames(time, fps), fps, Rounding::Up));
  if (at.clip == nullptr) {
    return true;
  }
  std::int64_t sf = at.sourceFrame;
  if (const auto it = workers_.find(at.clip->id); it != workers_.end()) {
    if (const std::int64_t end = it->second->endFrame(); end > 0) {
      sf = std::min(sf, end - 1);
    }
  }
  return cache_->contains(FrameKey{at.clip->source, sf, quality_});
}

VideoPlayer::Stats VideoPlayer::stats() const {
  Stats s;
  s.dropped = dropped_.load(std::memory_order_relaxed);
  s.presented = presented_.load(std::memory_order_relaxed);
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
  return s;
}

void VideoPlayer::resetStats() {
  dropped_.store(0, std::memory_order_relaxed);
  presented_.store(0, std::memory_order_relaxed);
}

}  // namespace naar::video
