#include "audio/disk_streamer.h"

#include <windows.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <format>

#include "audio/media_reader.h"
#include "core/log.h"

namespace naar::audio {

struct DiskStreamer::MemAudio {
  std::vector<float> left;
  std::vector<float> right;
};

struct DiskStreamer::Entry {
  StreamRequest request;
  std::shared_ptr<ClipStream> stream;
  std::unique_ptr<AudioDecoder> decoder;
  std::shared_ptr<MemAudio> memory;
  bool sourceChecked = false;
  bool failed = false;
};

namespace {
constexpr std::int64_t kChunk = 8192;
}  // namespace

DiskStreamer::DiskStreamer(EngineClock& clock) : clock_(clock) {}

DiskStreamer::~DiskStreamer() {
  stop();
}

void DiskStreamer::start(int sampleRate) {
  stop();
  rate_ = sampleRate;
  {
    const std::lock_guard lock(mutex_);
    quit_ = false;
    // Os rings dependem da taxa: começa do zero.
    uiStreams_.clear();
    pendingClips_.emplace();
    pendingLocate_.reset();
  }
  entries_.clear();
  memory_.clear();
  epoch_ = 0;
  thread_ = std::thread([this] { run(); });
}

void DiskStreamer::stop() {
  if (!thread_.joinable()) {
    return;
  }
  {
    const std::lock_guard lock(mutex_);
    quit_ = true;
  }
  wake_.notify_all();
  thread_.join();
  entries_.clear();
}

std::vector<std::shared_ptr<ClipStream>> DiskStreamer::setClips(
    std::vector<StreamRequest> requests) {
  std::vector<std::pair<StreamRequest, std::shared_ptr<ClipStream>>> next;
  std::vector<std::shared_ptr<ClipStream>> out;
  next.reserve(requests.size());
  out.reserve(requests.size());
  for (StreamRequest& r : requests) {
    std::shared_ptr<ClipStream> stream;
    for (auto& [old, s] : uiStreams_) {
      if (s && old == r) {
        stream = std::move(s);
        break;
      }
    }
    if (!stream) {
      stream = std::make_shared<ClipStream>();
    }
    out.push_back(stream);
    next.emplace_back(std::move(r), std::move(stream));
  }
  uiStreams_ = next;
  {
    const std::lock_guard lock(mutex_);
    pendingClips_ = std::move(next);
  }
  wake_.notify_all();
  return out;
}

void DiskStreamer::locate(std::uint32_t epoch, std::int64_t origin, LoopRange loop) {
  {
    const std::lock_guard lock(mutex_);
    pendingLocate_ = Locate{epoch, PlaybackMap{origin, loop}};
  }
  wake_.notify_all();
}

void DiskStreamer::applyPending() {
  std::optional<std::vector<std::pair<StreamRequest, std::shared_ptr<ClipStream>>>> clips;
  {
    const std::lock_guard lock(mutex_);
    clips.swap(pendingClips_);
    if (pendingLocate_ && clock_.epoch.load(std::memory_order_acquire) == pendingLocate_->epoch) {
      epoch_ = pendingLocate_->epoch;
      map_ = pendingLocate_->map;
      pendingLocate_.reset();
    }
  }
  if (!clips) {
    return;
  }
  std::vector<std::unique_ptr<Entry>> next;
  next.reserve(clips->size());
  for (auto& [request, stream] : *clips) {
    std::unique_ptr<Entry> entry;
    for (auto& e : entries_) {
      if (e && e->stream == stream) {
        entry = std::move(e);
        break;
      }
    }
    if (!entry) {
      entry = std::make_unique<Entry>();
      entry->request = request;
      entry->stream = stream;
    }
    next.push_back(std::move(entry));
  }
  entries_ = std::move(next);
  std::erase_if(memory_, [](const auto& m) { return m.second.expired(); });
}

bool DiskStreamer::soundsWithin(const StreamRequest& r, std::int64_t ka, std::int64_t kb) const {
  std::int64_t k = ka;
  int guard = 0;
  while (k < kb && guard++ < 100000) {
    const std::int64_t pos = map_.positionAt(k);
    const std::int64_t run = std::min(kb - k, map_.runLength(k));
    if (pos < r.end && pos + run > r.start) {
      return true;
    }
    k += std::max<std::int64_t>(run, 1);
  }
  return false;
}

std::shared_ptr<DiskStreamer::MemAudio> DiskStreamer::memoryAudio(const StreamRequest& r) {
  const std::string key = std::format("{}|{}|{}", r.path, r.stream, rate_);
  for (auto& [k, weak] : memory_) {
    if (k == key) {
      if (auto m = weak.lock()) {
        return m;
      }
    }
  }
  AudioDecoder dec;
  std::string error;
  if (!dec.open(r.path, r.stream, rate_, &error)) {
    return nullptr;
  }
  const auto limit = static_cast<std::int64_t>(kInMemorySeconds * rate_);
  if (dec.lengthFrames() <= 0 || dec.lengthFrames() >= limit) {
    return nullptr;
  }
  auto m = std::make_shared<MemAudio>();
  const auto frames = static_cast<std::size_t>(dec.lengthFrames() + rate_ / 10);
  m->left.resize(frames);
  m->right.resize(frames);
  const int got = dec.read(m->left.data(), m->right.data(), static_cast<int>(frames));
  m->left.resize(static_cast<std::size_t>(got));
  m->right.resize(static_cast<std::size_t>(got));
  memory_.emplace_back(key, m);
  return m;
}

void DiskStreamer::fillFromSource(Entry& e, std::int64_t sourceFrame, float* l, float* r, int n) {
  if (!e.sourceChecked) {
    e.sourceChecked = true;
    e.memory = memoryAudio(e.request);
    if (!e.memory) {
      e.decoder = std::make_unique<AudioDecoder>();
      std::string error;
      if (!e.decoder->open(e.request.path, e.request.stream, rate_, &error)) {
        e.failed = true;
        openErrors_.fetch_add(1);
        log::warn("Disco: não foi possível abrir \"{}\": {}", e.request.path, error);
      }
    }
  }
  int got = 0;
  if (e.memory) {
    const auto size = static_cast<std::int64_t>(e.memory->left.size());
    if (sourceFrame < size) {
      got = static_cast<int>(std::min<std::int64_t>(n, size - sourceFrame));
      std::copy_n(e.memory->left.data() + sourceFrame, got, l);
      std::copy_n(e.memory->right.data() + sourceFrame, got, r);
    }
  } else if (!e.failed) {
    if (e.decoder->position() != sourceFrame) {
      e.decoder->seek(sourceFrame);
    }
    got = e.decoder->read(l, r, n);
  }
  std::fill(l + got, l + n, 0.0f);
  std::fill(r + got, r + n, 0.0f);
}

void DiskStreamer::produce(Entry& e, std::int64_t frames) {
  ClipStream& s = *e.stream;
  const StreamRequest& req = e.request;
  std::int64_t k = s.writeK();
  while (frames > 0) {
    std::int64_t n = std::min({frames, s.capacity() - k % s.capacity(), map_.runLength(k)});
    const std::int64_t pos = map_.positionAt(k);
    float* l = s.leftAt(k);
    float* r = s.rightAt(k);
    if (pos + n <= req.start || pos >= req.end) {
      std::fill_n(l, n, 0.0f);
      std::fill_n(r, n, 0.0f);
    } else {
      const std::int64_t pre = std::max<std::int64_t>(0, req.start - pos);
      const std::int64_t inEnd = std::min(pos + n, req.end);
      const std::int64_t inLen = inEnd - (pos + pre);
      std::fill_n(l, pre, 0.0f);
      std::fill_n(r, pre, 0.0f);
      fillFromSource(e, pos + pre - req.start + req.sourceOffset, l + pre, r + pre,
                     static_cast<int>(inLen));
      std::fill(l + pre + inLen, l + n, 0.0f);
      std::fill(r + pre + inLen, r + n, 0.0f);
    }
    s.commit(n);
    k += n;
    frames -= n;
  }
}

void DiskStreamer::run() {
  SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_ABOVE_NORMAL);
  SetThreadDescription(GetCurrentThread(), L"NAAR disco");
  const auto ringFrames = static_cast<std::int64_t>(kRingSeconds * rate_);
  const auto preload = static_cast<std::int64_t>(kPreloadSeconds * rate_);
  const std::int64_t margin = rate_ / 20;  // 50 ms à frente do motor
  for (;;) {
    {
      std::unique_lock lock(mutex_);
      if (quit_) {
        break;
      }
    }
    applyPending();
    bool worked = false;
    if (epoch_ != 0) {
      const bool onEpoch = clock_.epoch.load(std::memory_order_acquire) == epoch_;
      const std::int64_t kNow = onEpoch ? clock_.k.load(std::memory_order_acquire) : 0;
      const bool readyAlready = clock_.readyEpoch.load(std::memory_order_acquire) == epoch_;
      const std::int64_t base = readyAlready ? kNow + margin : kNow;
      bool allReady = true;
      for (auto& ep : entries_) {
        Entry& e = *ep;
        ClipStream& s = *e.stream;
        const bool needed = soundsWithin(e.request, kNow, kNow + ringFrames);
        if (!s.allocated()) {
          if (!needed) {
            continue;
          }
          s.allocate(ringFrames);
          s.restart(base);
          s.publish(epoch_);
        } else if (s.epoch() != epoch_) {
          s.invalidate();
          s.restart(base);
          s.publish(epoch_);
        } else if (!needed) {
          s.release();  // o clip passou: devolve a memória
          e.decoder.reset();
          e.memory.reset();
          e.sourceChecked = false;
          continue;
        }
        // O motor nunca lê antes de clock.k: o escritor pode usar o maior dos
        // dois como posição de leitura (um clip ainda calado não lê o ring).
        const std::int64_t readAt = std::max(s.readK(), kNow);
        // Atrasado (falha de disco): o que ficou para trás já tocou em silêncio.
        if (s.writeK() < readAt) {
          s.skipTo(readAt);
        }
        const std::int64_t want =
            std::min(readAt + s.capacity() - s.writeK(), kChunk);
        if (want > 0) {
          produce(e, want);
          worked = true;
        }
        if (!readyAlready && soundsWithin(e.request, 0, preload) &&
            s.writeK() < std::min(preload, ringFrames)) {
          allReady = false;
        }
      }
      if (!readyAlready && allReady) {
        clock_.readyEpoch.store(epoch_, std::memory_order_release);
      }
    }
    if (!worked) {
      // O motor adota uma época sem avisar (a thread de áudio não sinaliza
      // nada): com um reposicionamento pendente, olha de novo em 1 ms.
      std::unique_lock lock(mutex_);
      const auto wait = std::chrono::milliseconds(pendingLocate_ ? 1 : 4);
      wake_.wait_for(lock, wait, [this] {
        return quit_ || pendingClips_.has_value() ||
               (pendingLocate_ &&
                clock_.epoch.load(std::memory_order_acquire) == pendingLocate_->epoch);
      });
    }
  }
}

}  // namespace naar::audio
