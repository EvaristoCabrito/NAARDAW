#include "platform/win/wasapi/wasapi_capture.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <format>

#include "core/log.h"

namespace naar::platform::wasapi {

namespace {

constexpr REFERENCE_TIME kSharedBuffer = 2'000'000;  // 200 ms de folga no modo compartilhado
constexpr double kHundredNs = 1e-7;

std::string hrText(HRESULT hr) {
  switch (hr) {
    case AUDCLNT_E_DEVICE_IN_USE:
      return "a entrada está em uso por outro programa no modo exclusivo";
    case AUDCLNT_E_UNSUPPORTED_FORMAT:
      return "formato não suportado pela entrada";
    case AUDCLNT_E_EXCLUSIVE_MODE_NOT_ALLOWED:
      return "o modo exclusivo está desativado nas propriedades da entrada";
    case AUDCLNT_E_DEVICE_INVALIDATED:
      return "a entrada foi desconectada";
    case E_NOTFOUND:
      return "entrada não encontrada";
    default:
      return std::format("HRESULT 0x{:08X}", static_cast<std::uint32_t>(hr));
  }
}

}  // namespace

bool Capture::open(IMMDevice* device, bool loopback, ShareMode mode, std::uint32_t rate,
                   std::uint32_t maxBlock, std::string* error) {
  close();
  if (loopback && mode == ShareMode::Exclusive) {
    *error = "o loopback só existe no modo compartilhado (o exclusivo não passa pelo mixer)";
    return false;
  }
  HRESULT hr = device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, client_.putVoid());
  if (FAILED(hr)) {
    *error = "Activate (entrada): " + hrText(hr);
    return false;
  }
  WAVEFORMATEX* mix = nullptr;
  hr = client_->GetMixFormat(&mix);
  if (FAILED(hr)) {
    *error = "GetMixFormat (entrada): " + hrText(hr);
    close();
    return false;
  }
  const std::uint32_t channels = mix->nChannels;
  DWORD mask = defaultChannelMask(channels);
  if (mix->wFormatTag == WAVE_FORMAT_EXTENSIBLE) {
    mask = reinterpret_cast<WAVEFORMATEXTENSIBLE*>(mix)->dwChannelMask;
  }
  CoTaskMemFree(mix);

  std::uint32_t periodFrames = 0;
  if (mode == ShareMode::Shared) {
    const WAVEFORMATEXTENSIBLE wf = makeFormat(SampleFormat::Float32, rate, channels, mask);
    DWORD flags = AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM | AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY;
    if (loopback) {
      flags |= AUDCLNT_STREAMFLAGS_LOOPBACK;
    }
    hr =
        client_->Initialize(AUDCLNT_SHAREMODE_SHARED, flags, kSharedBuffer, 0, &wf.Format, nullptr);
    if (FAILED(hr)) {
      *error = "Initialize (entrada, compartilhado): " + hrText(hr);
      close();
      return false;
    }
    format_ = SampleFormat::Float32;
    REFERENCE_TIME period = 0;
    client_->GetDevicePeriod(&period, nullptr);
    periodFrames = static_cast<std::uint32_t>(period * rate / 10'000'000);
  } else {
    WAVEFORMATEXTENSIBLE wf{};
    bool found = false;
    for (const SampleFormat f :
         {SampleFormat::Float32, SampleFormat::Int32, SampleFormat::Int24In32, SampleFormat::Int24,
          SampleFormat::Int16}) {
      wf = makeFormat(f, rate, channels, mask);
      if (client_->IsFormatSupported(AUDCLNT_SHAREMODE_EXCLUSIVE, &wf.Format, nullptr) == S_OK) {
        format_ = f;
        found = true;
        break;
      }
    }
    if (!found) {
      *error =
          std::format("a entrada não aceita {} Hz com {} canais no modo exclusivo", rate, channels);
      close();
      return false;
    }
    REFERENCE_TIME minPeriod = 0;
    client_->GetDevicePeriod(nullptr, &minPeriod);
    REFERENCE_TIME period = std::max<REFERENCE_TIME>(
        minPeriod, static_cast<REFERENCE_TIME>(
                       (static_cast<std::uint64_t>(maxBlock) * 10'000'000 + rate - 1) / rate));
    // Sem evento (a saída é quem acorda): o buffer guarda quatro períodos.
    hr = client_->Initialize(AUDCLNT_SHAREMODE_EXCLUSIVE, 0, period * 4, period, &wf.Format,
                             nullptr);
    if (hr == AUDCLNT_E_BUFFER_SIZE_NOT_ALIGNED) {
      UINT32 aligned = 0;
      client_->GetBufferSize(&aligned);
      period = static_cast<REFERENCE_TIME>(std::llround(
          10'000'000.0 * static_cast<double>(aligned) / 4.0 / static_cast<double>(rate)));
      client_.reset();
      hr = device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, client_.putVoid());
      if (SUCCEEDED(hr)) {
        hr = client_->Initialize(AUDCLNT_SHAREMODE_EXCLUSIVE, 0, period * 4, period, &wf.Format,
                                 nullptr);
      }
    }
    if (FAILED(hr)) {
      *error = "Initialize (entrada, exclusivo): " + hrText(hr);
      close();
      return false;
    }
    periodFrames = static_cast<std::uint32_t>(period * rate / 10'000'000);
  }
  hr = client_->GetService(__uuidof(IAudioCaptureClient), capture_.putVoid());
  if (FAILED(hr)) {
    *error = "GetService (entrada): " + hrText(hr);
    close();
    return false;
  }
  deviceChannels_ = channels;
  channels_ = channels;
  rate_ = rate;
  periodFrames = std::max(periodFrames, 16u);
  // Folga da fila: um período e meio da captura (um pacote atrasado não
  // esvazia a fila).
  margin_ = periodFrames + periodFrames / 2;
  latency_ = periodFrames + margin_;
  const auto capacity = static_cast<std::size_t>(std::bit_ceil(std::max<std::uint64_t>(
      rate / 2, 8ull * (static_cast<std::uint64_t>(periodFrames) + maxBlock))));
  mask_ = capacity - 1;
  storage_.assign(capacity * channels_, 0.0f);
  ring_.resize(channels_);
  for (std::uint32_t c = 0; c < channels_; ++c) {
    ring_[c] = storage_.data() + static_cast<std::size_t>(c) * capacity;
  }
  name_ = friendlyName(device);
  if (loopback) {
    name_ = "Loopback: " + name_;
  }
  log::info("Entrada WASAPI {}: \"{}\", {} canais, {}, período {} amostras, folga {}",
            shareModeName(mode), name_, channels_, sampleFormatName(format_), periodFrames,
            margin_);
  return true;
}

void Capture::close() {
  capture_.reset();
  client_.reset();
  storage_.clear();
  ring_.clear();
  channels_ = 0;
  deviceChannels_ = 0;
}

void Capture::reset() noexcept {
  readIndex_ = writeIndex_;
  anchored_ = false;
  primed_ = false;
  roundTrip_ = -1;
}

bool Capture::start() noexcept {
  reset();
  return client_ && SUCCEEDED(client_->Start());
}

void Capture::stop() noexcept {
  if (client_) {
    client_->Stop();
    client_->Reset();
  }
  reset();
}

void Capture::push(const BYTE* data, std::uint32_t frames, bool silent) noexcept {
  const std::uint64_t capacity = mask_ + 1;
  if (writeIndex_ + frames - readIndex_ > capacity) {
    if (primed_) {
      // O callback parou de ler: a fila transbordou.
      ++dropouts_;
      reset();
      return;
    }
    // Ainda formando: descarta o mais velho (a âncora vale pelo índice).
    readIndex_ = writeIndex_ + frames - capacity;
  }
  const std::uint32_t bytesPerFrame = deviceChannels_ * bytesPerSample(format_);
  std::uint32_t done = 0;
  while (done < frames) {
    const auto at = static_cast<std::size_t>((writeIndex_ + done) & mask_);
    const auto n = static_cast<std::uint32_t>(
        std::min<std::uint64_t>(frames - done, capacity - static_cast<std::uint64_t>(at)));
    deinterleave(data + static_cast<std::size_t>(done) * bytesPerFrame, deviceChannels_, n, format_,
                 silent, ring_.data(), channels_, at);
    done += n;
  }
  writeIndex_ += frames;
}

bool Capture::poll() noexcept {
  if (!capture_) {
    return true;
  }
  for (;;) {
    UINT32 packet = 0;
    HRESULT hr = capture_->GetNextPacketSize(&packet);
    if (FAILED(hr)) {
      return false;
    }
    if (packet == 0) {
      return true;
    }
    BYTE* data = nullptr;
    UINT32 frames = 0;
    DWORD flags = 0;
    UINT64 devicePosition = 0;
    UINT64 qpc = 0;
    hr = capture_->GetBuffer(&data, &frames, &flags, &devicePosition, &qpc);
    if (hr == AUDCLNT_S_BUFFER_EMPTY) {
      return true;
    }
    if (FAILED(hr)) {
      return false;
    }
    const bool gap = (flags & AUDCLNT_BUFFERFLAGS_DATA_DISCONTINUITY) != 0 ||
                     devicePosition != nextDevicePosition_;
    if (anchored_ && gap) {
      ++dropouts_;
      reset();
    }
    if (!anchored_ && (flags & AUDCLNT_BUFFERFLAGS_TIMESTAMP_ERROR) == 0) {
      anchored_ = true;
      anchorIndex_ = writeIndex_;
      anchorTime_ = static_cast<double>(qpc) * kHundredNs;
    }
    if (anchored_) {
      push(data, frames, (flags & AUDCLNT_BUFFERFLAGS_SILENT) != 0);
    }
    nextDevicePosition_ = devicePosition + frames;
    capture_->ReleaseBuffer(frames);
  }
}

std::int64_t Capture::read(float* const* out, std::uint32_t frames, double outputTime) noexcept {
  const std::uint64_t level = writeIndex_ - readIndex_;
  if (!primed_) {
    if (!anchored_ || level < static_cast<std::uint64_t>(frames) + margin_) {
      for (std::uint32_t c = 0; c < channels_; ++c) {
        std::fill_n(out[c], frames, 0.0f);
      }
      return -1;
    }
    readIndex_ = writeIndex_ - frames - margin_;
    primed_ = true;
    const double captured =
        anchorTime_ + static_cast<double>(readIndex_ - anchorIndex_) / static_cast<double>(rate_);
    roundTrip_ = std::llround((outputTime - captured) * static_cast<double>(rate_));
  } else if (level < frames) {
    ++dropouts_;
    reset();
    for (std::uint32_t c = 0; c < channels_; ++c) {
      std::fill_n(out[c], frames, 0.0f);
    }
    return -1;
  }
  const std::uint64_t capacity = mask_ + 1;
  for (std::uint32_t c = 0; c < channels_; ++c) {
    std::uint32_t done = 0;
    while (done < frames) {
      const auto at = static_cast<std::size_t>((readIndex_ + done) & mask_);
      const auto n = static_cast<std::uint32_t>(
          std::min<std::uint64_t>(frames - done, capacity - static_cast<std::uint64_t>(at)));
      std::copy_n(ring_[c] + at, n, out[c] + done);
      done += n;
    }
  }
  readIndex_ += frames;
  return roundTrip_;
}

}  // namespace naar::platform::wasapi
