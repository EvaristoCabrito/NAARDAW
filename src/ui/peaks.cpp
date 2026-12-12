#include "ui/peaks.h"

#include <windows.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <format>

#include "audio/media_reader.h"
#include "core/log.h"
#include "platform/win/files.h"

namespace naar::ui {

namespace fs = std::filesystem;

namespace {

constexpr char kMagic[8] = {'N', 'A', 'A', 'R', 'P', 'K', '0', '1'};

std::int16_t toInt16(float v) {
  return static_cast<std::int16_t>(std::lround(std::clamp(v, -1.0f, 1.0f) * 32767.0f));
}

}  // namespace

void Peaks::range(int channel, std::int64_t from, std::int64_t to, float* lo, float* hi) const {
  *lo = 0.0f;
  *hi = 0.0f;
  if (channels == 0 || to <= from) {
    return;
  }
  channel = std::min(channel, channels - 1);
  // O nível mais grosso que ainda tem pelo menos um ponto no intervalo.
  int level = 0;
  for (int l = 2; l >= 0; --l) {
    if (to - from >= kLevels[static_cast<std::size_t>(l)]) {
      level = l;
      break;
    }
  }
  const int size = kLevels[static_cast<std::size_t>(level)];
  const std::vector<std::int16_t>& d = data[static_cast<std::size_t>(level)];
  const std::int64_t n = points(level);
  const std::int64_t a = std::clamp<std::int64_t>(from / size, 0, n);
  const std::int64_t b = std::clamp<std::int64_t>((to + size - 1) / size, a, n);
  int mn = 32767;
  int mx = -32768;
  for (std::int64_t p = a; p < b; ++p) {
    const auto base = static_cast<std::size_t>((p * channels + channel) * 2);
    mn = std::min<int>(mn, d[base]);
    mx = std::max<int>(mx, d[base + 1]);
  }
  if (a < b) {
    *lo = static_cast<float>(mn) / 32767.0f;
    *hi = static_cast<float>(mx) / 32767.0f;
  }
}

PeakCache::PeakCache(fs::path cacheDir, std::function<void()> ready)
    : cacheDir_(std::move(cacheDir)), ready_(std::move(ready)) {
  thread_ = std::thread([this] { run(); });
}

PeakCache::~PeakCache() {
  {
    const std::lock_guard lock(mutex_);
    quit_ = true;
  }
  wake_.notify_all();
  thread_.join();
}

std::shared_ptr<const Peaks> PeakCache::get(const std::string& path, int stream,
                                            std::uint64_t quickHash) {
  const std::string key = std::format("{:016x}-{}-{}", quickHash, stream, path);
  const std::lock_guard lock(mutex_);
  if (const auto it = done_.find(key); it != done_.end()) {
    return it->second;
  }
  if (!requested_[key]) {
    requested_[key] = true;
    queue_.push_back(
        {key, path, stream, cacheDir_ / std::format(L"{:016x}-{}.pk", quickHash, stream)});
    wake_.notify_one();
  }
  return nullptr;
}

std::shared_ptr<Peaks> PeakCache::compute(const std::string& path, int stream, std::string* error) {
  audio::AudioDecoder dec;
  // Na taxa do próprio arquivo: sem conversão.
  if (!dec.open(path, stream, 0, error)) {
    return nullptr;
  }
  auto peaks = std::make_shared<Peaks>();
  peaks->sampleRate = dec.sourceRate();
  peaks->channels = dec.sourceChannels() == 1 ? 1 : 2;
  const int ch = peaks->channels;
  constexpr int kChunk = 16384;  // múltiplo de todos os níveis
  std::vector<float> l(kChunk);
  std::vector<float> r(kChunk);
  std::array<std::array<float, 4>, 3> acc{};  // min/max por canal do ponto em curso
  std::array<int, 3> filled{};
  const auto reset = [&](int level) {
    acc[static_cast<std::size_t>(level)] = {1.0f, -1.0f, 1.0f, -1.0f};
    filled[static_cast<std::size_t>(level)] = 0;
  };
  for (int i = 0; i < 3; ++i) {
    reset(i);
  }
  const auto flush = [&](int level) {
    auto& a = acc[static_cast<std::size_t>(level)];
    auto& out = peaks->data[static_cast<std::size_t>(level)];
    for (int c = 0; c < ch; ++c) {
      out.push_back(toInt16(a[2 * static_cast<std::size_t>(c)]));
      out.push_back(toInt16(a[2 * static_cast<std::size_t>(c) + 1]));
    }
    reset(level);
  };
  for (;;) {
    const int n = dec.read(l.data(), r.data(), kChunk);
    for (int i = 0; i < n; ++i) {
      const float s[2] = {l[static_cast<std::size_t>(i)], r[static_cast<std::size_t>(i)]};
      for (int level = 0; level < 3; ++level) {
        auto& a = acc[static_cast<std::size_t>(level)];
        for (int c = 0; c < ch; ++c) {
          a[2 * static_cast<std::size_t>(c)] = std::min(a[2 * static_cast<std::size_t>(c)], s[c]);
          a[2 * static_cast<std::size_t>(c) + 1] =
              std::max(a[2 * static_cast<std::size_t>(c) + 1], s[c]);
        }
        if (++filled[static_cast<std::size_t>(level)] ==
            Peaks::kLevels[static_cast<std::size_t>(level)]) {
          flush(level);
        }
      }
    }
    peaks->frames += n;
    if (n < kChunk) {
      break;
    }
  }
  for (int level = 0; level < 3; ++level) {
    if (filled[static_cast<std::size_t>(level)] > 0) {
      flush(level);
    }
  }
  return peaks;
}

bool PeakCache::save(const Peaks& p, const fs::path& file) {
  std::string out(kMagic, sizeof(kMagic));
  const auto put = [&](const void* data, std::size_t n) {
    out.append(static_cast<const char*>(data), n);
  };
  const std::int32_t header[2] = {p.sampleRate, p.channels};
  put(header, sizeof(header));
  put(&p.frames, sizeof(p.frames));
  for (const auto& level : p.data) {
    const auto n = static_cast<std::uint64_t>(level.size());
    put(&n, sizeof(n));
    put(level.data(), level.size() * sizeof(std::int16_t));
  }
  return platform::writeFileAtomic(file, out);
}

std::shared_ptr<Peaks> PeakCache::load(const fs::path& file) {
  const auto data = platform::readFile(file);
  if (!data || data->size() < sizeof(kMagic) + 16 ||
      std::memcmp(data->data(), kMagic, sizeof(kMagic)) != 0) {
    return nullptr;
  }
  auto p = std::make_shared<Peaks>();
  std::size_t at = sizeof(kMagic);
  const auto get = [&](void* dst, std::size_t n) {
    if (at + n > data->size()) {
      return false;
    }
    std::memcpy(dst, data->data() + at, n);
    at += n;
    return true;
  };
  std::int32_t header[2] = {};
  if (!get(header, sizeof(header)) || !get(&p->frames, sizeof(p->frames))) {
    return nullptr;
  }
  p->sampleRate = header[0];
  p->channels = header[1];
  if (p->channels < 1 || p->channels > 2 || p->sampleRate <= 0) {
    return nullptr;
  }
  for (auto& level : p->data) {
    std::uint64_t n = 0;
    if (!get(&n, sizeof(n)) || n > data->size()) {
      return nullptr;
    }
    level.resize(static_cast<std::size_t>(n));
    if (!get(level.data(), level.size() * sizeof(std::int16_t))) {
      return nullptr;
    }
  }
  return p;
}

void PeakCache::run() {
  log::setThreadName("picos");
  SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
  SetThreadDescription(GetCurrentThread(), L"NAAR picos");
  for (;;) {
    Job job;
    {
      std::unique_lock lock(mutex_);
      wake_.wait(lock, [this] { return quit_ || !queue_.empty(); });
      if (quit_) {
        return;
      }
      job = std::move(queue_.front());
      queue_.pop_front();
    }
    std::shared_ptr<Peaks> peaks = load(job.cacheFile);
    if (peaks == nullptr) {
      std::string error;
      peaks = compute(job.path, job.stream, &error);
      if (peaks != nullptr) {
        save(*peaks, job.cacheFile);
      } else {
        log::warn("Picos de \"{}\": {}", job.path, error);
        peaks = std::make_shared<Peaks>();  // vazio: não tenta de novo
      }
    }
    {
      const std::lock_guard lock(mutex_);
      done_[job.key] = std::move(peaks);
    }
    if (ready_) {
      ready_();
    }
  }
}

}  // namespace naar::ui
