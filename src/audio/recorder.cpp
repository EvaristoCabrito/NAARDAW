#include "audio/recorder.h"

#include <windows.h>

#include <algorithm>
#include <bit>
#include <cstring>

#include "core/log.h"
#include "platform/win/paths.h"

namespace naar::audio {

namespace fs = std::filesystem;

namespace {

constexpr std::size_t kHeaderBytes = 94;
constexpr std::size_t kFileBuffer = std::size_t{1} << 20;
constexpr std::size_t kChunkSamples = std::size_t{1} << 16;

void put16(char* p, std::uint32_t v) {
  p[0] = static_cast<char>(v & 0xFF);
  p[1] = static_cast<char>((v >> 8) & 0xFF);
}
void put32(char* p, std::uint32_t v) {
  put16(p, v & 0xFFFF);
  put16(p + 2, v >> 16);
}
void put64(char* p, std::uint64_t v) {
  put32(p, static_cast<std::uint32_t>(v & 0xFFFFFFFFull));
  put32(p + 4, static_cast<std::uint32_t>(v >> 32));
}

// Quatro letras de um bloco do RIFF (sem o terminador).
void putTag(char* p, const char* tag) {
  std::copy_n(tag, 4, p);
}

// RIFF/RF64 + JUNK (o lugar do ds64) + fmt (float) + fact + data.
void makeHeader(char* h, int channels, int rate, std::uint64_t frames, bool rf64) {
  std::memset(h, 0, kHeaderBytes);
  const std::uint64_t dataBytes = frames * static_cast<std::uint64_t>(channels) * 4;
  const std::uint64_t riffBytes = kHeaderBytes - 8 + dataBytes;
  putTag(h, rf64 ? "RF64" : "RIFF");
  put32(h + 4, rf64 ? 0xFFFFFFFFu : static_cast<std::uint32_t>(riffBytes));
  putTag(h + 8, "WAVE");
  putTag(h + 12, rf64 ? "ds64" : "JUNK");
  put32(h + 16, 28);
  if (rf64) {
    put64(h + 20, riffBytes);
    put64(h + 28, dataBytes);
    put64(h + 36, frames);
    put32(h + 44, 0);
  }
  putTag(h + 48, "fmt ");
  put32(h + 52, 18);
  put16(h + 56, 3);  // WAVE_FORMAT_IEEE_FLOAT
  put16(h + 58, static_cast<std::uint32_t>(channels));
  put32(h + 60, static_cast<std::uint32_t>(rate));
  put32(h + 64, static_cast<std::uint32_t>(rate * channels * 4));
  put16(h + 68, static_cast<std::uint32_t>(channels * 4));
  put16(h + 70, 32);
  put16(h + 72, 0);
  putTag(h + 74, "fact");
  put32(h + 78, 4);
  put32(h + 82, rf64 ? 0xFFFFFFFFu : static_cast<std::uint32_t>(frames));
  putTag(h + 86, "data");
  put32(h + 90, rf64 ? 0xFFFFFFFFu : static_cast<std::uint32_t>(dataBytes));
}

}  // namespace

// --- WavWriter ---------------------------------------------------------------------

WavWriter::~WavWriter() {
  finishFile();
}

bool WavWriter::open(const fs::path& file, int channels, int sampleRate, std::string* error) {
  std::string ignored;
  close(&ignored);
  channels_ = std::max(channels, 1);
  rate_ = sampleRate;
  samples_ = 0;
  if (_wfopen_s(&file_, file.c_str(), L"wb") != 0 || file_ == nullptr) {
    file_ = nullptr;
    *error = "não foi possível criar " + platform::toUtf8(file.wstring());
    return false;
  }
  buffer_.resize(kFileBuffer);
  std::setvbuf(file_, buffer_.data(), _IOFBF, buffer_.size());
  char header[kHeaderBytes];
  makeHeader(header, channels_, rate_, 0, false);
  if (std::fwrite(header, 1, kHeaderBytes, file_) != kHeaderBytes) {
    *error = "não foi possível escrever em " + platform::toUtf8(file.wstring());
    return false;
  }
  return true;
}

bool WavWriter::write(const float* samples, std::size_t count) {
  if (file_ == nullptr) {
    return false;
  }
  const std::size_t n = std::fwrite(samples, sizeof(float), count, file_);
  samples_ += n;
  return n == count;
}

bool WavWriter::close(std::string* error) {
  if (!finishFile()) {
    *error = "falha ao fechar o arquivo gravado";
    return false;
  }
  return true;
}

bool WavWriter::finishFile() noexcept {
  if (file_ == nullptr) {
    return true;
  }
  std::FILE* f = file_;
  file_ = nullptr;
  // Só quadros inteiros entram no cabeçalho.
  const std::uint64_t frames = samples_ / static_cast<std::uint64_t>(channels_);
  char header[kHeaderBytes];
  makeHeader(header, channels_, rate_, frames, frames * channels_ * 4 > rf64Threshold_);
  bool ok = std::fflush(f) == 0;
  ok = ok && _fseeki64(f, 0, SEEK_SET) == 0;
  ok = ok && std::fwrite(header, 1, kHeaderBytes, f) == kHeaderBytes;
  ok = (std::fclose(f) == 0) && ok;
  return ok;
}

// --- Recorder ---------------------------------------------------------------------

Recorder::~Recorder() {
  if (thread_.joinable()) {
    stop_.store(true);
    thread_.join();
  }
}

bool Recorder::begin(std::vector<Take> takes, int sampleRate, double ringSeconds, bool midi,
                     std::string* error) {
  if (active() || (takes.empty() && !midi)) {
    *error = active() ? "já está gravando" : "nenhuma trilha armada";
    return false;
  }
  auto session = std::make_unique<RecordSession>();
  session->recordMidi = midi;
  std::vector<std::unique_ptr<WavWriter>> writers;
  for (const Take& t : takes) {
    std::error_code ec;
    fs::create_directories(t.file.parent_path(), ec);
    auto w = std::make_unique<WavWriter>();
    const int channels = t.stereo ? 2 : 1;
    if (!w->open(t.file, channels, sampleRate, error)) {
      return false;
    }
    writers.push_back(std::move(w));
    RecordTake take;
    take.inputChannel = t.inputChannel;
    take.stereo = t.stereo;
    const auto want = static_cast<std::size_t>(ringSeconds * sampleRate * channels);
    take.ring = std::make_unique<SampleRing>(std::bit_ceil(std::max<std::size_t>(want, 4096)));
    session->takes.push_back(std::move(take));
  }
  takes_ = std::move(takes);
  writers_ = std::move(writers);
  chunk_.resize(kChunkSamples);
  session_ = std::move(session);
  stop_.store(false);
  writeErrors_.store(0);
  thread_ = std::thread([this] { run(); });
  return true;
}

void Recorder::drainMidi(std::vector<RecordedMidi>& out) {
  if (session_ == nullptr) {
    return;
  }
  RecordedMidi m;
  while (session_->midi.tryPop(m)) {
    out.push_back(m);
  }
}

bool Recorder::drain() {
  bool any = false;
  for (std::size_t i = 0; i < takes_.size(); ++i) {
    SampleRing& ring = *session_->takes[i].ring;
    for (;;) {
      const std::size_t n = ring.read(chunk_.data(), chunk_.size());
      if (n == 0) {
        break;
      }
      any = true;
      if (!writers_[i]->write(chunk_.data(), n)) {
        writeErrors_.fetch_add(1, std::memory_order_relaxed);
      }
      if (n < chunk_.size()) {
        break;
      }
    }
  }
  return any;
}

void Recorder::run() {
  log::setThreadName("gravacao");
  while (!stop_.load(std::memory_order_acquire)) {
    if (!drain()) {
      Sleep(5);
    }
  }
}

std::vector<Recorder::Result> Recorder::finish(std::string* error) {
  std::vector<Result> results;
  if (!active()) {
    return results;
  }
  stop_.store(true, std::memory_order_release);
  if (thread_.joinable()) {
    thread_.join();
  }
  while (drain()) {
  }
  const bool started = session_->started.load(std::memory_order_acquire);
  const std::uint64_t frames = session_->frames.load(std::memory_order_acquire);
  const std::int64_t start = session_->start.load(std::memory_order_relaxed);
  for (std::size_t i = 0; i < takes_.size(); ++i) {
    if (!writers_[i]->close(error)) {
      writeErrors_.fetch_add(1, std::memory_order_relaxed);
    }
    if (!started || frames == 0) {
      std::error_code ec;
      fs::remove(takes_[i].file, ec);
      continue;
    }
    results.push_back({takes_[i].track, takes_[i].file, start, writers_[i]->frames()});
  }
  last_ = stats();
  if (last_.diskFailures() > 0) {
    log::warn("Gravação: {} filas cheias, {} erros de escrita", last_.overflows, last_.writeErrors);
  }
  writers_.clear();
  takes_.clear();
  session_.reset();
  return results;
}

Recorder::Stats Recorder::stats() const {
  if (session_ == nullptr) {
    return last_;
  }
  Stats s;
  s.frames = session_->frames.load(std::memory_order_relaxed);
  s.overflows = session_->overflows.load(std::memory_order_relaxed);
  s.writeErrors = writeErrors_.load(std::memory_order_relaxed);
  s.inputGaps = session_->inputGaps.load(std::memory_order_relaxed);
  s.midiOverflows = session_->midiOverflows.load(std::memory_order_relaxed);
  for (const RecordTake& t : session_->takes) {
    s.peakFill = std::max(
        s.peakFill, static_cast<double>(t.ring->peak()) / static_cast<double>(t.ring->capacity()));
  }
  return s;
}

}  // namespace naar::audio
