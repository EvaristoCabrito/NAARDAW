#include "render/exporter.h"

#include <windows.h>

#include <algorithm>
#include <array>
#include <condition_variable>
#include <deque>
#include <format>
#include <mutex>
#include <new>

#include "audio/disk_streamer.h"
#include "audio/engine.h"
#include "audio/graph_builder.h"
#include "core/log.h"
#include "platform/win/paths.h"
#include "render/encoders.h"
#include "render/media_writer.h"
#include "render/timeline.h"
#include "render/video_renderer.h"

namespace naar::render {
namespace fs = std::filesystem;
namespace {

// Bloco do motor na exportação (o mesmo para o qual a sessão prepara os plugins).
constexpr std::uint32_t kBlock = 1024;
// Trecho de áudio por volta nas exportações só de áudio.
constexpr std::int64_t kAudioChunk = 4096;

const char* audioEncoderFor(const ExportSettings& s) {
  switch (s.preset) {
    case Preset::WebH264:
    case Preset::WebHevc:
      return "aac";
    case Preset::AudioFlac:
      return "flac";
    case Preset::AudioMp3:
      return "libmp3lame";
    case Preset::AudioWav:
      return s.wav == WavFormat::Pcm16   ? "pcm_s16le"
             : s.wav == WavFormat::Pcm24 ? "pcm_s24le"
                                         : "pcm_f32le";
    case Preset::MasterProRes:
    case Preset::MasterDnxhr:
    case Preset::Stems:
      return "pcm_s24le";
  }
  return "pcm_s24le";
}

const char* containerFor(Preset p) {
  switch (p) {
    case Preset::WebH264:
    case Preset::WebHevc:
      return "mp4";
    case Preset::MasterProRes:
    case Preset::MasterDnxhr:
      return "mov";
    case Preset::AudioFlac:
      return "flac";
    case Preset::AudioMp3:
      return "mp3";
    case Preset::AudioWav:
    case Preset::Stems:
      return "wav";
  }
  return "wav";
}

fs::path partialPath(const fs::path& file) {
  return fs::path(file.native() + L".parcial");
}

// Nome de trilha que vira parte de um nome de arquivo.
std::wstring fileSafe(const std::string& name) {
  std::wstring w = platform::fromUtf8(name);
  for (wchar_t& c : w) {
    if (c < 32 || std::wstring_view(L"<>:\"/\\|?*").find(c) != std::wstring_view::npos) {
      c = L'_';
    }
  }
  while (!w.empty() && (w.back() == L' ' || w.back() == L'.')) {
    w.pop_back();
  }
  return w.empty() ? L"trilha" : w;
}

// Primeira amostra em ou depois do início do quadro `frame`.
std::int64_t frameSample(std::int64_t frame, Rational fps, std::int64_t rate) {
  return mulDiv(frame, rate * fps.den, fps.num, Rounding::Up);
}

// Saída pós-fader de cada trilha e barramento (stems), alinhada pela latência
// de cada uma: a amostra do motor em P sai do nó X como a timeline em
// P - latência de X.
class StemCollector final : public audio::OfflineTap {
 public:
  struct Stem {
    std::uint64_t track = 0;
    int node = -1;
    std::int64_t skip = 0;
    std::array<std::vector<float>, 2> buffer;
    std::unique_ptr<MediaWriter> writer;
    std::int64_t written = 0;
    fs::path partial;
    fs::path file;
  };
  std::vector<Stem> stems;
  bool outOfMemory = false;

  // Thread da exportação (não é a de áudio): pode alocar.
  void block(const audio::CompiledGraph& g, std::uint32_t frames) noexcept override {
    try {
      for (Stem& s : stems) {
        if (s.node < 0 || static_cast<std::size_t>(s.node) >= g.nodes.size()) {
          continue;
        }
        const audio::Node& n = *g.nodes[static_cast<std::size_t>(s.node)];
        s.buffer[0].insert(s.buffer[0].end(), n.post[0], n.post[0] + frames);
        s.buffer[1].insert(s.buffer[1].end(), n.post[1], n.post[1] + frames);
      }
    } catch (const std::bad_alloc&) {
      outOfMemory = true;
    }
  }

  // Grava o que chegou, até `count` amostras por stem.
  bool flush(std::int64_t count, std::string* error) {
    if (outOfMemory) {
      *error = "memória insuficiente para os stems";
      return false;
    }
    for (Stem& s : stems) {
      auto have = static_cast<std::int64_t>(s.buffer[0].size());
      std::int64_t from = std::min(s.skip, have);
      s.skip -= from;
      const std::int64_t n = std::min(have - from, count - s.written);
      if (n > 0) {
        const float* ch[2] = {s.buffer[0].data() + from, s.buffer[1].data() + from};
        if (!s.writer->writeAudio(ch, static_cast<int>(n), error)) {
          return false;
        }
        s.written += n;
      }
      s.buffer[0].clear();
      s.buffer[1].clear();
    }
    return true;
  }
};

// Fila limitada entre as threads da exportação de vídeo.
template <typename T>
class Channel {
 public:
  explicit Channel(std::size_t capacity) : capacity_(capacity) {}
  // false: fechada.
  bool push(T value) {
    std::unique_lock lock(mutex_);
    changed_.wait(lock, [&] { return closed_ || items_.size() < capacity_; });
    if (closed_) {
      return false;
    }
    items_.push_back(std::move(value));
    changed_.notify_all();
    return true;
  }
  // false: fechada (e vazia).
  bool pop(T& out) {
    std::unique_lock lock(mutex_);
    changed_.wait(lock, [&] { return closed_ || !items_.empty(); });
    if (items_.empty()) {
      return false;
    }
    out = std::move(items_.front());
    items_.pop_front();
    changed_.notify_all();
    return true;
  }
  void close() {
    const std::lock_guard lock(mutex_);
    closed_ = true;
    changed_.notify_all();
  }

 private:
  std::mutex mutex_;
  std::condition_variable changed_;
  std::deque<T> items_;
  std::size_t capacity_;
  bool closed_ = false;
};

bool replaceFile(const fs::path& from, const fs::path& to, std::string* error) {
  if (MoveFileExW(from.c_str(), to.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) ==
      0) {
    *error = std::format("não foi possível dar o nome final a {} (erro {})",
                         platform::toUtf8(to.wstring()), GetLastError());
    return false;
  }
  return true;
}

}  // namespace

int exportSampleRate(const ExportJob& job) {
  return supportedSampleRate(audioEncoderFor(job.settings), job.project.settings.sampleRate);
}

struct Exporter::State {
  ExportJob job;
  PresetInfo preset{};
  bool video = false;
  VideoStreamSpec videoSpec;
  AudioStreamSpec audioSpec;
  bool hardwareEncoder = false;
  int rate = 48000;
  // Vídeo: quadros [firstFrame, firstFrame + frames) da taxa de saída.
  std::int64_t firstFrame = 0;
  std::int64_t frames = 0;
  // Áudio: amostras [firstSample, firstSample + samples) da timeline.
  std::int64_t firstSample = 0;
  std::int64_t samples = 0;

  std::unique_ptr<audio::Engine> engine;
  std::unique_ptr<audio::DiskStreamer> disk;
  std::unique_ptr<MediaWriter> writer;
  StemCollector stems;
  VideoRenderer renderer;
  std::vector<fs::path> partials;  // apagados se não terminar
  Result result;
};

Exporter::Exporter() = default;

Exporter::~Exporter() {
  cancel();
  if (thread_.joinable()) {
    thread_.join();
  }
  if (state_ != nullptr) {
    for (const fs::path& p : state_->partials) {
      std::error_code ec;
      fs::remove(p, ec);
    }
    if (state_->disk != nullptr) {
      state_->disk->stop();
    }
  }
}

bool Exporter::start(ExportJob job, std::string* error) {
  auto st = std::make_unique<State>();
  State& s = *st;
  s.job = std::move(job);
  const ExportSettings& set = s.job.settings;
  s.preset = presetInfo(set.preset);
  s.video = s.preset.video;
  if (set.output.empty()) {
    *error = "falta o arquivo de saída";
    return false;
  }
  if (set.end <= set.start || set.start < 0 || set.tail < 0) {
    *error = "intervalo vazio";
    return false;
  }
  if (!s.job.mediaOnline) {
    s.job.mediaOnline = [](model::Id) { return true; };
  }
  if (!s.job.plugin) {
    s.job.plugin = [](model::Id) -> plugins::IPluginInstance* { return nullptr; };
  }
  s.rate = exportSampleRate(s.job);
  const Flicks end = set.end + set.tail;
  if (s.video) {
    const model::ProjectSettings& ps = s.job.project.settings;
    s.videoSpec.width = (set.width > 0 ? set.width : ps.width) & ~1;
    s.videoSpec.height = (set.height > 0 ? set.height : ps.height) & ~1;
    s.videoSpec.frameRate = set.frameRate.num > 0 ? set.frameRate : ps.frameRate;
    if (s.videoSpec.width < 16 || s.videoSpec.height < 16 || s.videoSpec.frameRate.num <= 0 ||
        s.videoSpec.frameRate.den <= 0) {
      *error = "tamanho ou taxa de quadros inválidos";
      return false;
    }
    if (s.job.device == nullptr) {
      *error = "sem dispositivo gráfico para o vídeo";
      return false;
    }
    if (set.preset == Preset::WebH264 || set.preset == Preset::WebHevc) {
      const bool hevc = set.preset == Preset::WebHevc;
      const EncoderChoice& e = hevc ? detectEncoders().hevc : detectEncoders().h264;
      if (e.name.empty()) {
        *error = hevc ? "nenhum codificador HEVC funciona nesta máquina"
                      : "nenhum codificador H.264 funciona nesta máquina";
        return false;
      }
      s.videoSpec.encoder = e.name;
      s.hardwareEncoder = e.hardware;
      s.videoSpec.bitrateKbps =
          webBitrateKbps(s.videoSpec.width, s.videoSpec.height, s.videoSpec.frameRate, hevc);
    } else {
      s.videoSpec.encoder = set.preset == Preset::MasterProRes ? "prores_ks" : "dnxhd";
    }
    const Rational fps = s.videoSpec.frameRate;
    s.firstFrame = flicksToFrames(set.start, fps, Rounding::Down);
    s.frames = flicksToFrames(end, fps, Rounding::Up) - s.firstFrame;
    s.firstSample = frameSample(s.firstFrame, fps, s.rate);
    s.samples = frameSample(s.firstFrame + s.frames, fps, s.rate) - s.firstSample;
  } else {
    s.firstSample = flicksToSamples(set.start, s.rate, Rounding::Down);
    s.samples = flicksToSamples(end, s.rate, Rounding::Up) - s.firstSample;
  }
  s.audioSpec.encoder = audioEncoderFor(set);
  s.audioSpec.sampleRate = s.rate;
  s.audioSpec.bitrateKbps =
      s.audioSpec.encoder == std::string("aac") || s.audioSpec.encoder == std::string("libmp3lame")
          ? 320
          : 0;
  s.audioSpec.dither = set.preset == Preset::AudioWav && set.wav == WavFormat::Pcm16;
  if (s.samples <= 0) {
    *error = "intervalo vazio";
    return false;
  }

  // Motor, disco e grafo próprios, preparados aqui (thread da interface).
  s.engine = std::make_unique<audio::Engine>();
  s.engine->prepare(static_cast<double>(s.rate), kBlock, s.job.workers);
  s.disk = std::make_unique<audio::DiskStreamer>(s.engine->clock());
  s.disk->start(s.rate);
  audio::GraphBuildInput in;
  in.project = &s.job.project;
  in.sampleRate = static_cast<double>(s.rate);
  in.maxBlock = kBlock;
  in.plugin = s.job.plugin;
  in.mediaOnline = s.job.mediaOnline;
  in.streamer = s.disk.get();
  s.engine->setGraph(audio::buildGraph(in));
  s.disk->locate(1, s.firstSample, {});
  s.engine->locate(1, s.firstSample, {});
  s.engine->play();

  state_ = std::move(st);
  totalUnits_ = std::max<std::int64_t>(state_->video ? state_->frames : state_->samples, 1);
  doneUnits_.store(0);
  done_.store(false);
  cancel_.store(false);
  startedAt_ = std::chrono::steady_clock::now();
  started_ = true;
  thread_ = std::thread([this] { run(); });
  return true;
}

Exporter::Progress Exporter::progress() const {
  Progress p;
  if (!started_) {
    return p;
  }
  const std::int64_t done = doneUnits_.load(std::memory_order_relaxed);
  p.fraction = std::clamp(static_cast<double>(done) / static_cast<double>(totalUnits_), 0.0, 1.0);
  p.elapsedSeconds =
      std::chrono::duration<double>(std::chrono::steady_clock::now() - startedAt_).count();
  if (p.fraction > 0.01 && p.elapsedSeconds > 0.5) {
    p.remainingSeconds = p.elapsedSeconds * (1.0 - p.fraction) / p.fraction;
  }
  return p;
}

void Exporter::run() {
  State& s = *state_;
  Result& r = s.result;
  std::string error;
  const ExportSettings& set = s.job.settings;
  const bool stemsMode = set.preset == Preset::Stems;
  const auto fail = [&](std::string message) {
    r.error = std::move(message);
    log::error("Exportação: {}", r.error);
  };

  // O grafo entra no motor; a latência total dele é o atraso da saída.
  std::array<std::vector<float>, 2> out;
  const std::int64_t chunk =
      s.video ? std::max<std::int64_t>(
                    kAudioChunk, s.rate * s.videoSpec.frameRate.den / s.videoSpec.frameRate.num + 2)
              : kAudioChunk;
  out[0].resize(static_cast<std::size_t>(chunk));
  out[1].resize(static_cast<std::size_t>(chunk));
  float* outPtr[2] = {out[0].data(), out[1].data()};
  s.engine->renderOffline(outPtr, 2, 0);
  audio::CompiledGraph* graph = s.engine->currentGraph();
  const std::int64_t latency = graph != nullptr ? graph->totalLatency : 0;

  bool ok = true;
  // Arquivos.
  if (stemsMode) {
    const fs::path dir = set.output.parent_path();
    const std::wstring base = set.output.stem().wstring();
    int number = 0;
    for (std::size_t i = 0; graph != nullptr && i + 1 < graph->nodes.size() && ok; ++i) {
      const audio::Node& n = *graph->nodes[i];
      const model::Track* t = s.job.project.findTrack(n.trackId);
      if (n.kind == audio::NodeKind::Master || !n.audible || t == nullptr) {
        continue;
      }
      StemCollector::Stem stem;
      stem.track = n.trackId;
      stem.node = static_cast<int>(i);
      stem.skip = n.outLatency();
      stem.file = dir / std::format(L"{} - {:02} {}.wav", base, ++number, fileSafe(t->name));
      stem.partial = partialPath(stem.file);
      stem.writer = std::make_unique<MediaWriter>();
      s.partials.push_back(stem.partial);
      if (!stem.writer->open(stem.partial, "wav", nullptr, &s.audioSpec, false, &error)) {
        fail(std::format("{}: {}", platform::toUtf8(stem.file.wstring()), error));
        ok = false;
      }
      s.stems.stems.push_back(std::move(stem));
    }
    if (ok && s.stems.stems.empty()) {
      fail("nenhuma trilha audível para os stems");
      ok = false;
    }
    s.engine->setOfflineTap(&s.stems);
  } else {
    s.writer = std::make_unique<MediaWriter>();
    const fs::path partial = partialPath(set.output);
    s.partials.push_back(partial);
    const bool web = set.preset == Preset::WebH264 || set.preset == Preset::WebHevc;
    if (!s.writer->open(partial, containerFor(set.preset), s.video ? &s.videoSpec : nullptr,
                        &s.audioSpec, web, &error)) {
      fail(error);
      ok = false;
    }
  }
  if (ok && s.video) {
    if (!s.renderer.open(s.job.device, s.job.lock, s.job.hardwareDecode,
                         videoTimeline(s.job.project, s.job.mediaOnline), s.videoSpec.width,
                         s.videoSpec.height, s.writer->pixelInput(), s.job.effects, &error)) {
      fail(error);
      ok = false;
    }
  }

  // n amostras do motor: as `skip` primeiras do master são o atraso do grafo.
  std::int64_t masterSkip = latency;
  const auto renderAudio = [&](std::int64_t n) {
    while (n > 0) {
      const std::int64_t c = std::min(n, chunk);
      s.engine->renderOffline(outPtr, 2, static_cast<std::uint32_t>(c));
      const std::int64_t from = std::min(masterSkip, c);
      masterSkip -= from;
      if (s.writer != nullptr && c > from) {
        const float* ch[2] = {out[0].data() + from, out[1].data() + from};
        if (!s.writer->writeAudio(ch, static_cast<int>(c - from), &error)) {
          return false;
        }
      }
      if (stemsMode && !s.stems.flush(s.samples, &error)) {
        return false;
      }
      n -= c;
    }
    return true;
  };

  if (s.video && ok) {
    // Três threads: o áudio (motor), as imagens (esta, com a GPU) e a gravação
    // (codificadores e contêiner). A gravação toma o trecho de áudio e a imagem
    // de cada quadro na ordem.
    using AudioChunk = std::array<std::vector<float>, 2>;
    using VideoFrame = std::array<std::vector<std::uint8_t>, 2>;
    const Rational fps = s.videoSpec.frameRate;
    const auto frameSamples = [&](std::int64_t k) {
      const std::int64_t f = s.firstFrame + k;
      return frameSample(f + 1, fps, s.rate) - frameSample(f, fps, s.rate);
    };
    Channel<AudioChunk> audioQueue(64);
    Channel<VideoFrame> videoQueue(3);
    Channel<VideoFrame> spare(4);
    for (int i = 0; i < 4; ++i) {
      spare.push(VideoFrame{});
    }
    std::atomic<bool> failed{false};
    std::mutex errorMutex;
    std::string pipelineError;
    const auto closeAll = [&] {
      audioQueue.close();
      videoQueue.close();
      spare.close();
    };
    const auto setError = [&](const std::string& message) {
      {
        const std::lock_guard lock(errorMutex);
        if (pipelineError.empty()) {
          pipelineError = message;
        }
      }
      failed.store(true);
      closeAll();
    };
    const auto stopping = [&] { return failed.load() || cancel_.load(std::memory_order_relaxed); };
    std::thread audioThread([&] {
      // O atraso do grafo primeiro (as amostras que saem antes da timeline).
      for (std::int64_t left = latency; left > 0 && !stopping();) {
        const std::int64_t c = std::min(left, chunk);
        s.engine->renderOffline(outPtr, 2, static_cast<std::uint32_t>(c));
        left -= c;
      }
      for (std::int64_t k = 0; k < s.frames && !stopping(); ++k) {
        const std::int64_t n = frameSamples(k);
        AudioChunk a;
        a[0].resize(static_cast<std::size_t>(n));
        a[1].resize(static_cast<std::size_t>(n));
        float* ptr[2] = {a[0].data(), a[1].data()};
        s.engine->renderOffline(ptr, 2, static_cast<std::uint32_t>(n));
        if (!audioQueue.push(std::move(a))) {
          break;
        }
      }
    });
    std::thread writerThread([&] {
      std::string e;
      const int* strides = s.renderer.strides();
      for (std::int64_t k = 0; k < s.frames; ++k) {
        AudioChunk a;
        VideoFrame v;
        if (!audioQueue.pop(a)) {
          break;
        }
        const float* ch[2] = {a[0].data(), a[1].data()};
        if (!s.writer->writeAudio(ch, static_cast<int>(a[0].size()), &e)) {
          setError(e);
          break;
        }
        if (!videoQueue.pop(v)) {
          break;
        }
        const std::uint8_t* planes[2] = {v[0].data(), v[1].empty() ? nullptr : v[1].data()};
        if (!s.writer->writeVideo(planes, strides, &e)) {
          setError(e);
          break;
        }
        spare.push(std::move(v));
        doneUnits_.store(k + 1, std::memory_order_relaxed);
      }
    });
    for (std::int64_t k = 0; k < s.frames && !stopping(); ++k) {
      if (!s.renderer.render(framesToFlicks(s.firstFrame + k, fps, Rounding::Up), &error)) {
        setError(error);
        break;
      }
      VideoFrame v;
      if (!spare.pop(v)) {
        break;
      }
      for (std::size_t p = 0; p < 2; ++p) {
        const std::size_t bytes = s.renderer.planeBytes(static_cast<int>(p));
        v[p].resize(bytes);
        if (bytes > 0) {
          std::copy_n(s.renderer.planes()[p], bytes, v[p].data());
        }
      }
      if (!videoQueue.push(std::move(v))) {
        break;
      }
    }
    if (stopping()) {
      closeAll();
    }
    audioThread.join();
    writerThread.join();
    if (failed.load()) {
      fail(pipelineError);
      ok = false;
    }
  } else if (ok && latency > 0 && !renderAudio(latency)) {
    fail(error);
    ok = false;
  } else if (ok) {
    for (std::int64_t done = 0; done < s.samples;) {
      if (cancel_.load(std::memory_order_relaxed)) {
        break;
      }
      const std::int64_t n = std::min(kAudioChunk, s.samples - done);
      if (!renderAudio(n)) {
        fail(error);
        ok = false;
        break;
      }
      done += n;
      doneUnits_.store(done, std::memory_order_relaxed);
    }
  }
  s.engine->setOfflineTap(nullptr);
  s.engine->stop();
  s.disk->stop();

  r.cancelled = ok && cancel_.load(std::memory_order_relaxed);
  if (ok && !r.cancelled) {
    if (s.writer != nullptr && !s.writer->finish(&error)) {
      fail(error);
      ok = false;
    }
    for (StemCollector::Stem& stem : s.stems.stems) {
      if (ok && !stem.writer->finish(&error)) {
        fail(error);
        ok = false;
      }
    }
  }
  s.writer.reset();
  for (StemCollector::Stem& stem : s.stems.stems) {
    stem.writer.reset();
  }
  if (ok && !r.cancelled) {
    if (stemsMode) {
      for (const StemCollector::Stem& stem : s.stems.stems) {
        ok = ok && replaceFile(stem.partial, stem.file, &error);
        r.files.push_back(stem.file);
      }
    } else {
      ok = replaceFile(partialPath(set.output), set.output, &error);
      r.files.push_back(set.output);
    }
    if (!ok) {
      fail(error);
      r.files.clear();
    } else {
      s.partials.clear();
    }
  }
  for (const fs::path& p : s.partials) {
    std::error_code ec;
    fs::remove(p, ec);
  }
  s.partials.clear();
  r.ok = ok && !r.cancelled;
  r.seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - startedAt_).count();
  r.mediaSeconds = static_cast<double>(s.samples) / s.rate;
  r.videoEncoder = s.videoSpec.encoder;
  r.hardwareEncoder = s.hardwareEncoder;
  r.videoFrames = s.video ? doneUnits_.load() : 0;
  r.hardwareDecoders = s.renderer.hardwareDecoders();
  r.sampleRate = s.rate;
  if (r.ok) {
    log::info("Exportação: {} em {:.1f} s ({:.2f}x o tempo real)",
              platform::toUtf8(set.output.wstring()), r.seconds,
              r.seconds > 0 ? r.mediaSeconds / r.seconds : 0.0);
  } else if (r.cancelled) {
    log::info("Exportação cancelada");
  }
  done_.store(true, std::memory_order_release);
}

Exporter::Result Exporter::take() {
  if (thread_.joinable()) {
    thread_.join();
  }
  Result r = state_ != nullptr ? std::move(state_->result) : Result{};
  state_.reset();
  started_ = false;
  return r;
}

}  // namespace naar::render
