// Dispositivo WASAPI (seção 5): compartilhado (padrão) e exclusivo, sempre
// por evento (AUDCLNT_STREAMFLAGS_EVENTCALLBACK). A thread de renderização
// entra no MMCSS "Pro Audio".

#include <windows.h>

#include <audioclient.h>
#include <audiopolicy.h>
#include <avrt.h>
#include <ksmedia.h>
#include <mmdeviceapi.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <format>
#include <thread>
#include <vector>

#include "core/log.h"
#include "core/log_codes.h"
#include "core/rt_check.h"
#include "platform/audio_device.h"
#include "platform/win/endpoint.h"
#include "platform/win/paths.h"
#include "platform/win/wasapi/sample_convert.h"
#include "platform/win/wasapi/wasapi_capture.h"

namespace naar::platform {

const char* shareModeName(ShareMode mode) noexcept {
  return mode == ShareMode::Exclusive ? "exclusivo" : "compartilhado";
}

const char* audioApiName(AudioApi api) noexcept {
  return api == AudioApi::KernelStreaming ? "Kernel Streaming" : "WASAPI";
}

const char* inputSourceName(InputSource source) noexcept {
  switch (source) {
    case InputSource::Device:
      return "dispositivo";
    case InputSource::Loopback:
      return "loopback";
    case InputSource::None:
      break;
  }
  return "nenhuma";
}

namespace {

using wasapi::SampleFormat;

std::string hrText(HRESULT hr) {
  switch (hr) {
    case AUDCLNT_E_DEVICE_IN_USE:
      return "o dispositivo está em uso por outro programa no modo exclusivo";
    case AUDCLNT_E_UNSUPPORTED_FORMAT:
      return "formato não suportado pelo dispositivo";
    case AUDCLNT_E_EXCLUSIVE_MODE_NOT_ALLOWED:
      return "o modo exclusivo está desativado nas propriedades do dispositivo";
    case AUDCLNT_E_DEVICE_INVALIDATED:
      return "o dispositivo foi desconectado";
    case AUDCLNT_E_INVALID_DEVICE_PERIOD:
      return "período inválido para o dispositivo";
    case E_NOTFOUND:
      return "dispositivo não encontrado";
    default:
      return std::format("HRESULT 0x{:08X}", static_cast<std::uint32_t>(hr));
  }
}

class WasapiDevice;

// Avisos do sistema: troca do dispositivo padrão, dispositivo removido.
class NotificationClient final : public IMMNotificationClient {
 public:
  explicit NotificationClient(WasapiDevice* owner) : owner_(owner) {}

  ULONG STDMETHODCALLTYPE AddRef() override { return ++refs_; }
  ULONG STDMETHODCALLTYPE Release() override {
    const ULONG r = --refs_;
    if (r == 0) {
      delete this;
    }
    return r;
  }
  HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** out) override {
    if (riid == __uuidof(IUnknown) || riid == __uuidof(IMMNotificationClient)) {
      *out = static_cast<IMMNotificationClient*>(this);
      AddRef();
      return S_OK;
    }
    *out = nullptr;
    return E_NOINTERFACE;
  }

  HRESULT STDMETHODCALLTYPE OnDefaultDeviceChanged(EDataFlow flow, ERole role, LPCWSTR id) override;
  HRESULT STDMETHODCALLTYPE OnDeviceStateChanged(LPCWSTR id, DWORD state) override;
  HRESULT STDMETHODCALLTYPE OnDeviceRemoved(LPCWSTR id) override;
  HRESULT STDMETHODCALLTYPE OnDeviceAdded(LPCWSTR) override { return S_OK; }
  HRESULT STDMETHODCALLTYPE OnPropertyValueChanged(LPCWSTR, const PROPERTYKEY) override {
    return S_OK;
  }

  void detach() { owner_.store(nullptr); }

 private:
  ~NotificationClient() = default;
  std::atomic<ULONG> refs_{1};
  std::atomic<WasapiDevice*> owner_;
};

// Avisos da sessão (modo compartilhado): formato mudou, sessão desconectada.
class SessionEvents final : public IAudioSessionEvents {
 public:
  explicit SessionEvents(WasapiDevice* owner) : owner_(owner) {}

  ULONG STDMETHODCALLTYPE AddRef() override { return ++refs_; }
  ULONG STDMETHODCALLTYPE Release() override {
    const ULONG r = --refs_;
    if (r == 0) {
      delete this;
    }
    return r;
  }
  HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** out) override {
    if (riid == __uuidof(IUnknown) || riid == __uuidof(IAudioSessionEvents)) {
      *out = static_cast<IAudioSessionEvents*>(this);
      AddRef();
      return S_OK;
    }
    *out = nullptr;
    return E_NOINTERFACE;
  }

  HRESULT STDMETHODCALLTYPE OnDisplayNameChanged(LPCWSTR, LPCGUID) override { return S_OK; }
  HRESULT STDMETHODCALLTYPE OnIconPathChanged(LPCWSTR, LPCGUID) override { return S_OK; }
  HRESULT STDMETHODCALLTYPE OnSimpleVolumeChanged(float, BOOL, LPCGUID) override { return S_OK; }
  HRESULT STDMETHODCALLTYPE OnChannelVolumeChanged(DWORD, float*, DWORD, LPCGUID) override {
    return S_OK;
  }
  HRESULT STDMETHODCALLTYPE OnGroupingParamChanged(LPCGUID, LPCGUID) override { return S_OK; }
  HRESULT STDMETHODCALLTYPE OnStateChanged(AudioSessionState) override { return S_OK; }
  HRESULT STDMETHODCALLTYPE OnSessionDisconnected(AudioSessionDisconnectReason reason) override;

  void detach() { owner_.store(nullptr); }

 private:
  ~SessionEvents() = default;
  std::atomic<ULONG> refs_{1};
  std::atomic<WasapiDevice*> owner_;
};

class WasapiDevice final : public IAudioDevice {
 public:
  WasapiDevice(DeviceEventNotify notify, void* context) : notify_(notify), context_(context) {}
  ~WasapiDevice() override { close(); }

  bool open(const AudioDeviceConfig& config, std::string* error) override;
  void close() override;
  bool isOpen() const override { return static_cast<bool>(client_); }
  bool start(IAudioCallback* callback, std::string* error) override;
  void stop() override;
  bool isRunning() const override { return thread_.joinable(); }
  AudioStreamFormat format() const override { return format_; }
  AudioLatency latency() const override { return latency_; }
  AudioDeviceStats& stats() override { return stats_; }
  DeviceEvent takeEvent() override {
    return static_cast<DeviceEvent>(event_.exchange(static_cast<std::uint8_t>(DeviceEvent::None)));
  }

  // Avisos vindos de outras threads.
  void raise(DeviceEvent e) {
    std::uint8_t expected = static_cast<std::uint8_t>(DeviceEvent::None);
    if (event_.compare_exchange_strong(expected, static_cast<std::uint8_t>(e)) &&
        notify_ != nullptr) {
      notify_(context_);
    }
  }
  bool followsDefault() const { return config_.deviceId.empty(); }
  const std::wstring& currentId() const { return currentId_; }

 private:
  bool activate(ComPtr<IAudioClient>& client, std::string* error);
  bool initShared(std::string* error);
  bool initExclusive(std::string* error);
  void openInput();
  void anchorOutput() noexcept;
  void renderThread();
  bool renderOnce(std::uint32_t frames, std::uint64_t& written);
  bool checkUnderrun(std::uint64_t written);
  void recordLoad(double seconds, double periodSeconds) noexcept;

  DeviceEventNotify notify_;
  void* context_;
  AudioDeviceConfig config_;
  AudioStreamFormat format_;
  AudioLatency latency_;
  AudioDeviceStats stats_;
  std::atomic<std::uint8_t> event_{0};

  ComPtr<IMMDeviceEnumerator> enumerator_;
  ComPtr<IMMDevice> device_;
  ComPtr<IAudioClient> client_;
  ComPtr<IAudioRenderClient> render_;
  ComPtr<IAudioClock> clock_;
  ComPtr<IAudioSessionControl> session_;
  NotificationClient* notifications_ = nullptr;
  SessionEvents* sessionEvents_ = nullptr;
  std::wstring currentId_;

  SampleFormat sampleFormat_ = SampleFormat::Float32;
  std::uint32_t deviceChannels_ = 0;
  std::uint32_t bufferFrames_ = 0;
  std::uint64_t clockFrequency_ = 0;
  std::int64_t clockOffset_ = 0;  // ressincronização depois de um subfluxo
  HANDLE audioEvent_ = nullptr;
  HANDLE stopEvent_ = nullptr;

  std::vector<float> planarStorage_;
  std::vector<float*> planar_;

  // Entrada (etapa 5) e a âncora do relógio da saída: a amostra `written`
  // de número outFrame_ toca em outTime_ (s, QPC).
  wasapi::Capture input_;
  std::vector<float> inputStorage_;
  std::vector<float*> inputPlanar_;
  bool outAnchored_ = false;
  double outFrame_ = 0.0;
  double outTime_ = 0.0;

  IAudioCallback* callback_ = nullptr;
  std::thread thread_;
  double qpcToSeconds_ = 0.0;
};

HRESULT NotificationClient::OnDefaultDeviceChanged(EDataFlow flow, ERole role, LPCWSTR) {
  WasapiDevice* owner = owner_.load();
  if (owner != nullptr && flow == eRender && role == eConsole && owner->followsDefault()) {
    owner->raise(DeviceEvent::DefaultDeviceChanged);
  }
  return S_OK;
}

HRESULT NotificationClient::OnDeviceStateChanged(LPCWSTR id, DWORD state) {
  WasapiDevice* owner = owner_.load();
  if (owner != nullptr && state != DEVICE_STATE_ACTIVE && id != nullptr &&
      owner->currentId() == id) {
    owner->raise(DeviceEvent::DeviceLost);
  }
  return S_OK;
}

HRESULT NotificationClient::OnDeviceRemoved(LPCWSTR id) {
  WasapiDevice* owner = owner_.load();
  if (owner != nullptr && id != nullptr && owner->currentId() == id) {
    owner->raise(DeviceEvent::DeviceLost);
  }
  return S_OK;
}

HRESULT SessionEvents::OnSessionDisconnected(AudioSessionDisconnectReason reason) {
  WasapiDevice* owner = owner_.load();
  if (owner != nullptr) {
    owner->raise(reason == DisconnectReasonFormatChanged ? DeviceEvent::FormatChanged
                                                         : DeviceEvent::DeviceLost);
  }
  return S_OK;
}

bool WasapiDevice::activate(ComPtr<IAudioClient>& client, std::string* error) {
  const HRESULT hr =
      device_->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, client.putVoid());
  if (FAILED(hr)) {
    *error = "Activate: " + hrText(hr);
    return false;
  }
  return true;
}

bool WasapiDevice::open(const AudioDeviceConfig& config, std::string* error) {
  std::string scratch;
  if (error == nullptr) {
    error = &scratch;
  }
  close();
  config_ = config;
  stats_.reset();
  event_ = 0;

  if (!createEnumerator(enumerator_)) {
    *error = "Não foi possível criar o enumerador de dispositivos (COM iniciado?)";
    return false;
  }
  HRESULT hr = findEndpoint(enumerator_.get(), config.deviceId, device_.put());
  if (FAILED(hr)) {
    *error = "Dispositivo: " + hrText(hr);
    close();
    return false;
  }
  currentId_ = endpointId(device_.get());
  format_ = {};
  format_.deviceName = friendlyName(device_.get());
  format_.mode = config.mode;

  notifications_ = new NotificationClient(this);
  enumerator_->RegisterEndpointNotificationCallback(notifications_);

  if (!activate(client_, error)) {
    close();
    return false;
  }
  const bool ok = config.mode == ShareMode::Exclusive ? initExclusive(error) : initShared(error);
  if (!ok) {
    close();
    return false;
  }

  hr = client_->GetService(__uuidof(IAudioRenderClient), render_.putVoid());
  if (SUCCEEDED(hr)) {
    hr = client_->GetService(__uuidof(IAudioClock), clock_.putVoid());
  }
  if (SUCCEEDED(hr)) {
    hr = clock_->GetFrequency(&clockFrequency_);
  }
  if (FAILED(hr)) {
    *error = "GetService: " + hrText(hr);
    close();
    return false;
  }
  if (config.mode == ShareMode::Shared &&
      SUCCEEDED(client_->GetService(__uuidof(IAudioSessionControl), session_.putVoid()))) {
    sessionEvents_ = new SessionEvents(this);
    session_->RegisterAudioSessionNotification(sessionEvents_);
  }

  audioEvent_ = CreateEventW(nullptr, FALSE, FALSE, nullptr);
  stopEvent_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);
  client_->SetEventHandle(audioEvent_);

  REFERENCE_TIME streamLatency = 0;
  client_->GetStreamLatency(&streamLatency);
  latency_.outputSamples =
      format_.bufferFrames +
      static_cast<std::uint32_t>(streamLatency * format_.sampleRate / 10'000'000);
  latency_.outputMs = 1000.0 * latency_.outputSamples / format_.sampleRate;

  planarStorage_.assign(static_cast<std::size_t>(format_.outputChannels) * format_.maxBlock, 0.0f);
  planar_.resize(format_.outputChannels);
  for (std::uint32_t c = 0; c < format_.outputChannels; ++c) {
    planar_[c] = planarStorage_.data() + static_cast<std::size_t>(c) * format_.maxBlock;
  }
  LARGE_INTEGER freq;
  QueryPerformanceFrequency(&freq);
  qpcToSeconds_ = 1.0 / static_cast<double>(freq.QuadPart);
  openInput();

  log::info(
      "WASAPI {}: \"{}\", {} Hz, {} canais, {}, período {} amostras, buffer {}, latência {:.2f} ms",
      shareModeName(config.mode), format_.deviceName, format_.sampleRate, format_.outputChannels,
      format_.sampleFormat, format_.periodFrames, format_.bufferFrames, latency_.outputMs);
  return true;
}

bool WasapiDevice::initShared(std::string* error) {
  WAVEFORMATEX* mix = nullptr;
  HRESULT hr = client_->GetMixFormat(&mix);
  if (FAILED(hr)) {
    *error = "GetMixFormat: " + hrText(hr);
    return false;
  }
  const std::uint32_t mixRate = mix->nSamplesPerSec;
  const std::uint32_t channels = mix->nChannels;
  DWORD mask = defaultChannelMask(channels);
  if (mix->wFormatTag == WAVE_FORMAT_EXTENSIBLE) {
    mask = reinterpret_cast<WAVEFORMATEXTENSIBLE*>(mix)->dwChannelMask;
  }
  CoTaskMemFree(mix);

  const std::uint32_t rate = config_.sampleRate != 0 ? config_.sampleRate : mixRate;
  WAVEFORMATEXTENSIBLE wf = makeFormat(SampleFormat::Float32, rate, channels, mask);
  bool lowLatency = false;

  // Período curto pelo IAudioClient3 quando a taxa é a do mixer.
  if (rate == mixRate) {
    ComPtr<IAudioClient3> client3;
    if (SUCCEEDED(client_->QueryInterface(__uuidof(IAudioClient3), client3.putVoid()))) {
      UINT32 defPeriod = 0, fundamental = 0, minPeriod = 0, maxPeriod = 0;
      if (SUCCEEDED(client3->GetSharedModeEnginePeriod(&wf.Format, &defPeriod, &fundamental,
                                                       &minPeriod, &maxPeriod)) &&
          fundamental > 0) {
        std::uint32_t want = std::max(config_.blockSize, minPeriod);
        want = (want + fundamental - 1) / fundamental * fundamental;
        want = std::min(want, maxPeriod);
        hr = client3->InitializeSharedAudioStream(AUDCLNT_STREAMFLAGS_EVENTCALLBACK, want,
                                                  &wf.Format, nullptr);
        if (SUCCEEDED(hr)) {
          lowLatency = true;
          format_.periodFrames = want;
        } else {
          log::warn("InitializeSharedAudioStream falhou ({}); usando o período padrão", hrText(hr));
          client_.reset();
          if (!activate(client_, error)) {
            return false;
          }
        }
      }
    }
  }
  if (!lowLatency) {
    hr =
        client_->Initialize(AUDCLNT_SHAREMODE_SHARED,
                            AUDCLNT_STREAMFLAGS_EVENTCALLBACK | AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM |
                                AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY,
                            0, 0, &wf.Format, nullptr);
    if (FAILED(hr)) {
      *error = "Initialize (compartilhado): " + hrText(hr);
      return false;
    }
    REFERENCE_TIME defaultPeriod = 0;
    client_->GetDevicePeriod(&defaultPeriod, nullptr);
    format_.periodFrames = static_cast<std::uint32_t>(defaultPeriod * rate / 10'000'000);
  }
  UINT32 bufferFrames = 0;
  client_->GetBufferSize(&bufferFrames);
  bufferFrames_ = bufferFrames;
  sampleFormat_ = SampleFormat::Float32;
  deviceChannels_ = channels;
  format_.sampleRate = rate;
  format_.outputChannels = channels;
  format_.bufferFrames = bufferFrames;
  format_.maxBlock = std::clamp(config_.blockSize, 16u, bufferFrames);
  format_.sampleFormat = wasapi::sampleFormatName(sampleFormat_);
  return true;
}

bool WasapiDevice::initExclusive(std::string* error) {
  WAVEFORMATEX* mix = nullptr;
  HRESULT hr = client_->GetMixFormat(&mix);
  if (FAILED(hr)) {
    *error = "GetMixFormat: " + hrText(hr);
    return false;
  }
  const std::uint32_t channels = mix->nChannels;
  DWORD mask = defaultChannelMask(channels);
  if (mix->wFormatTag == WAVE_FORMAT_EXTENSIBLE) {
    mask = reinterpret_cast<WAVEFORMATEXTENSIBLE*>(mix)->dwChannelMask;
  }
  const std::uint32_t rate = config_.sampleRate != 0 ? config_.sampleRate : mix->nSamplesPerSec;
  CoTaskMemFree(mix);

  // O primeiro formato que o driver aceitar, do mais fiel ao mais simples.
  WAVEFORMATEXTENSIBLE wf{};
  bool found = false;
  for (const SampleFormat f : {SampleFormat::Float32, SampleFormat::Int32, SampleFormat::Int24In32,
                               SampleFormat::Int24, SampleFormat::Int16}) {
    wf = makeFormat(f, rate, channels, mask);
    if (client_->IsFormatSupported(AUDCLNT_SHAREMODE_EXCLUSIVE, &wf.Format, nullptr) == S_OK) {
      sampleFormat_ = f;
      found = true;
      break;
    }
  }
  if (!found) {
    *error = std::format("Nenhum formato PCM aceito em {} Hz com {} canais no modo exclusivo", rate,
                         channels);
    return false;
  }

  REFERENCE_TIME minPeriod = 0;
  client_->GetDevicePeriod(nullptr, &minPeriod);
  // Período pedido, arredondado para cima em unidades de 100 ns.
  REFERENCE_TIME period = static_cast<REFERENCE_TIME>(
      (static_cast<std::uint64_t>(config_.blockSize) * 10'000'000 + rate - 1) / rate);
  if (period < minPeriod) {
    log::warn("Bloco de {} amostras abaixo do período mínimo do dispositivo ({:.3f} ms)",
              config_.blockSize, static_cast<double>(minPeriod) / 10'000.0);
    period = minPeriod;
  }
  hr = client_->Initialize(AUDCLNT_SHAREMODE_EXCLUSIVE, AUDCLNT_STREAMFLAGS_EVENTCALLBACK, period,
                           period, &wf.Format, nullptr);
  if (hr == AUDCLNT_E_BUFFER_SIZE_NOT_ALIGNED) {
    // O driver quer outro tamanho: refaz com o alinhamento que ele devolveu.
    UINT32 aligned = 0;
    client_->GetBufferSize(&aligned);
    period = static_cast<REFERENCE_TIME>(
        std::llround(10'000'000.0 * static_cast<double>(aligned) / static_cast<double>(rate)));
    client_.reset();
    if (!activate(client_, error)) {
      return false;
    }
    hr = client_->Initialize(AUDCLNT_SHAREMODE_EXCLUSIVE, AUDCLNT_STREAMFLAGS_EVENTCALLBACK, period,
                             period, &wf.Format, nullptr);
  }
  if (FAILED(hr)) {
    *error = "Initialize (exclusivo): " + hrText(hr);
    return false;
  }
  UINT32 bufferFrames = 0;
  client_->GetBufferSize(&bufferFrames);
  bufferFrames_ = bufferFrames;
  deviceChannels_ = channels;
  format_.sampleRate = rate;
  format_.outputChannels = channels;
  format_.periodFrames = bufferFrames;
  format_.bufferFrames = bufferFrames;
  format_.maxBlock = bufferFrames;
  format_.sampleFormat = wasapi::sampleFormatName(sampleFormat_);
  return true;
}

void WasapiDevice::openInput() {
  if (config_.input == InputSource::None) {
    return;
  }
  std::string error;
  bool ok = false;
  if (config_.input == InputSource::Loopback) {
    ok = input_.open(device_.get(), true, config_.mode, format_.sampleRate, format_.maxBlock,
                     &error);
  } else {
    ComPtr<IMMDevice> device;
    const HRESULT hr = findCaptureEndpoint(enumerator_.get(), config_.inputDeviceId, device.put());
    if (FAILED(hr)) {
      error = "Entrada: " + hrText(hr);
    } else {
      ok = input_.open(device.get(), false, config_.mode, format_.sampleRate, format_.maxBlock,
                       &error);
    }
  }
  if (!ok) {
    log::warn("Entrada de áudio não abriu: {}", error);
    format_.inputError = error;
    return;
  }
  format_.inputChannels = input_.channels();
  format_.inputName = input_.name();
  latency_.inputSamples = input_.latencySamples();
  latency_.inputMs = 1000.0 * latency_.inputSamples / format_.sampleRate;
  inputStorage_.assign(static_cast<std::size_t>(input_.channels()) * format_.maxBlock, 0.0f);
  inputPlanar_.resize(input_.channels());
  for (std::uint32_t c = 0; c < input_.channels(); ++c) {
    inputPlanar_[c] = inputStorage_.data() + static_cast<std::size_t>(c) * format_.maxBlock;
  }
}

// A âncora do relógio da saída: a amostra que o dispositivo toca agora e o
// instante QPC. Só quando o relógio já andou.
void WasapiDevice::anchorOutput() noexcept {
  UINT64 position = 0;
  UINT64 qpc = 0;
  if (FAILED(clock_->GetPosition(&position, &qpc)) || position == 0) {
    return;
  }
  const double played =
      static_cast<double>(position) * format_.sampleRate / static_cast<double>(clockFrequency_);
  outFrame_ = played - static_cast<double>(clockOffset_);
  outTime_ = static_cast<double>(qpc) * 1e-7;
  outAnchored_ = true;
}

void WasapiDevice::close() {
  stop();
  input_.close();
  inputStorage_.clear();
  inputPlanar_.clear();
  if (session_ && sessionEvents_ != nullptr) {
    session_->UnregisterAudioSessionNotification(sessionEvents_);
  }
  if (sessionEvents_ != nullptr) {
    sessionEvents_->detach();
    sessionEvents_->Release();
    sessionEvents_ = nullptr;
  }
  if (enumerator_ && notifications_ != nullptr) {
    enumerator_->UnregisterEndpointNotificationCallback(notifications_);
  }
  if (notifications_ != nullptr) {
    notifications_->detach();
    notifications_->Release();
    notifications_ = nullptr;
  }
  session_.reset();
  clock_.reset();
  render_.reset();
  client_.reset();
  device_.reset();
  enumerator_.reset();
  if (audioEvent_ != nullptr) {
    CloseHandle(audioEvent_);
    audioEvent_ = nullptr;
  }
  if (stopEvent_ != nullptr) {
    CloseHandle(stopEvent_);
    stopEvent_ = nullptr;
  }
}

bool WasapiDevice::start(IAudioCallback* callback, std::string* error) {
  if (!client_ || callback == nullptr) {
    if (error != nullptr) {
      *error = "O dispositivo não está aberto";
    }
    return false;
  }
  if (thread_.joinable()) {
    return true;
  }
  callback_ = callback;
  ResetEvent(stopEvent_);
  thread_ = std::thread([this] { renderThread(); });
  return true;
}

void WasapiDevice::stop() {
  if (!thread_.joinable()) {
    return;
  }
  SetEvent(stopEvent_);
  thread_.join();
  callback_ = nullptr;
}

void WasapiDevice::recordLoad(double seconds, double periodSeconds) noexcept {
  const auto load = static_cast<float>(100.0 * seconds / periodSeconds);
  stats_.loadPercent.store(load, std::memory_order_relaxed);
  if (load > stats_.maxLoadPercent.load(std::memory_order_relaxed)) {
    stats_.maxLoadPercent.store(load, std::memory_order_relaxed);
  }
  if (seconds > periodSeconds) {
    stats_.overloads.fetch_add(1, std::memory_order_relaxed);
  }
}

// Subfluxo pelo relógio do dispositivo: se a posição tocada passou do que já
// foi escrito, o dispositivo ficou sem dados. Depois de contar, ressincroniza.
bool WasapiDevice::checkUnderrun(std::uint64_t written) {
  UINT64 position = 0;
  if (FAILED(clock_->GetPosition(&position, nullptr))) {
    return false;
  }
  const auto played = static_cast<std::int64_t>(position * format_.sampleRate / clockFrequency_);
  const std::int64_t queued = static_cast<std::int64_t>(written) + clockOffset_ - played;
  if (queued < 0) {
    clockOffset_ -= queued;
    return true;
  }
  return false;
}

bool WasapiDevice::renderOnce(std::uint32_t frames, std::uint64_t& written) {
  BYTE* data = nullptr;
  HRESULT hr = render_->GetBuffer(frames, &data);
  if (FAILED(hr)) {
    raise(DeviceEvent::DeviceLost);
    return false;
  }
  const std::uint32_t bytesPerFrame = deviceChannels_ * wasapi::bytesPerSample(sampleFormat_);
  std::uint32_t done = 0;
  while (done < frames) {
    const std::uint32_t n = std::min(frames - done, format_.maxBlock);
    for (std::uint32_t c = 0; c < format_.outputChannels; ++c) {
      std::fill_n(planar_[c], n, 0.0f);
    }
    platform::AudioInputBlock in;
    if (input_.isOpen()) {
      in.channels = inputPlanar_.data();
      in.count = input_.channels();
      if (outAnchored_) {
        const double playTime =
            outTime_ + (static_cast<double>(written + done) - outFrame_) / format_.sampleRate;
        in.roundTrip = input_.read(inputPlanar_.data(), n, playTime);
      } else {
        for (std::uint32_t c = 0; c < in.count; ++c) {
          std::fill_n(inputPlanar_[c], n, 0.0f);
        }
      }
    }
    callback_->process(in, planar_.data(), format_.outputChannels, n);
    wasapi::interleave(planar_.data(), format_.outputChannels, deviceChannels_, n, sampleFormat_,
                       data + static_cast<std::size_t>(done) * bytesPerFrame);
    done += n;
  }
  hr = render_->ReleaseBuffer(frames, 0);
  if (FAILED(hr)) {
    raise(DeviceEvent::DeviceLost);
    return false;
  }
  written += frames;
  return true;
}

void WasapiDevice::renderThread() {
  log::setThreadName("audio");
  CoInitializeEx(nullptr, COINIT_MULTITHREADED);
  DWORD taskIndex = 0;
  HANDLE mmcss = AvSetMmThreadCharacteristicsW(L"Pro Audio", &taskIndex);
  if (mmcss == nullptr) {
    log::warn("MMCSS \"Pro Audio\" indisponível ({})", GetLastError());
  } else {
    // A thread do dispositivo é a que acorda com o aviso do driver: a mais
    // alta da tarefa, acima dos workers (D-059).
    AvSetMmThreadPriority(mmcss, AVRT_PRIORITY_CRITICAL);
  }
  callback_->audioStarting(format_);

  const bool exclusive = config_.mode == ShareMode::Exclusive;
  std::uint64_t written = 0;
  clockOffset_ = 0;

  // Pré-preenche com silêncio para o primeiro período não falhar.
  {
    BYTE* data = nullptr;
    if (SUCCEEDED(render_->GetBuffer(bufferFrames_, &data))) {
      render_->ReleaseBuffer(bufferFrames_, AUDCLNT_BUFFERFLAGS_SILENT);
      written += bufferFrames_;
    }
  }
  HRESULT hr = client_->Start();
  if (FAILED(hr)) {
    log::error("IAudioClient::Start falhou: {}", hrText(hr));
    raise(DeviceEvent::DeviceLost);
  }

  bool running = SUCCEEDED(hr);
  bool primed = false;
  outAnchored_ = false;
  if (running && input_.isOpen() && !input_.start()) {
    log::warn("A entrada de áudio não começou");
  }
  const HANDLE waits[2] = {stopEvent_, audioEvent_};
  {
    // Daqui até o fim do laço o verificador de Debug vigia alocação e lock.
    const rt::ScopedRealtimeThread realtime;
    while (running) {
      const DWORD w = WaitForMultipleObjects(2, waits, FALSE, 2000);
      if (w == WAIT_OBJECT_0) {
        break;
      }
      if (w != WAIT_OBJECT_0 + 1) {
        // Dois segundos sem evento: o driver parou de pedir dados.
        log::code(log::kCodeAudioTimeout, 0, 0);
        raise(DeviceEvent::DeviceLost);
        break;
      }
      LARGE_INTEGER t0;
      QueryPerformanceCounter(&t0);
      stats_.callbacks.fetch_add(1, std::memory_order_relaxed);

      std::uint32_t frames = 0;
      bool underrun = false;
      if (exclusive) {
        frames = bufferFrames_;
        underrun = primed && checkUnderrun(written);
      } else {
        UINT32 padding = 0;
        if (FAILED(client_->GetCurrentPadding(&padding))) {
          raise(DeviceEvent::DeviceLost);
          break;
        }
        underrun = primed && padding == 0;
        frames = bufferFrames_ - padding;
      }
      if (underrun) {
        stats_.underruns.fetch_add(1, std::memory_order_relaxed);
        // O tempo da saída pulou: âncora e ida e volta de novo.
        outAnchored_ = false;
        input_.resync();
      }
      if (input_.isOpen()) {
        if (!input_.poll()) {
          raise(DeviceEvent::DeviceLost);
          break;
        }
        if (!outAnchored_) {
          anchorOutput();
        }
        stats_.inputDropouts.store(input_.dropouts(), std::memory_order_relaxed);
      }
      const double periodSeconds =
          static_cast<double>(std::max(frames, 1u)) / static_cast<double>(format_.sampleRate);
      if (frames > 0 && !renderOnce(frames, written)) {
        break;
      }
      primed = true;
      LARGE_INTEGER t1;
      QueryPerformanceCounter(&t1);
      recordLoad(static_cast<double>(t1.QuadPart - t0.QuadPart) * qpcToSeconds_, periodSeconds);
    }
  }
  client_->Stop();
  client_->Reset();
  input_.stop();
  callback_->audioStopped();
  if (mmcss != nullptr) {
    AvRevertMmThreadCharacteristics(mmcss);
  }
  CoUninitialize();
}

}  // namespace

std::vector<AudioDeviceInfo> listOutputDevices() {
  std::vector<AudioDeviceInfo> result;
  ComPtr<IMMDeviceEnumerator> enumerator;
  if (!createEnumerator(enumerator)) {
    return result;
  }
  std::wstring defaultId;
  {
    ComPtr<IMMDevice> def;
    if (SUCCEEDED(enumerator->GetDefaultAudioEndpoint(eRender, eConsole, def.put()))) {
      defaultId = endpointId(def.get());
    }
  }
  ComPtr<IMMDeviceCollection> devices;
  if (FAILED(enumerator->EnumAudioEndpoints(eRender, DEVICE_STATE_ACTIVE, devices.put()))) {
    return result;
  }
  UINT count = 0;
  devices->GetCount(&count);
  for (UINT i = 0; i < count; ++i) {
    ComPtr<IMMDevice> device;
    if (FAILED(devices->Item(i, device.put()))) {
      continue;
    }
    AudioDeviceInfo info;
    info.id = endpointId(device.get());
    info.name = friendlyName(device.get());
    info.isDefault = info.id == defaultId;
    result.push_back(std::move(info));
  }
  return result;
}

std::vector<AudioDeviceInfo> listInputDevices() {
  std::vector<AudioDeviceInfo> result;
  ComPtr<IMMDeviceEnumerator> enumerator;
  if (!createEnumerator(enumerator)) {
    return result;
  }
  std::wstring defaultId;
  {
    ComPtr<IMMDevice> def;
    if (SUCCEEDED(enumerator->GetDefaultAudioEndpoint(eCapture, eConsole, def.put()))) {
      defaultId = endpointId(def.get());
    }
  }
  ComPtr<IMMDeviceCollection> devices;
  if (FAILED(enumerator->EnumAudioEndpoints(eCapture, DEVICE_STATE_ACTIVE, devices.put()))) {
    return result;
  }
  UINT count = 0;
  devices->GetCount(&count);
  for (UINT i = 0; i < count; ++i) {
    ComPtr<IMMDevice> device;
    if (FAILED(devices->Item(i, device.put()))) {
      continue;
    }
    AudioDeviceInfo info;
    info.id = endpointId(device.get());
    info.name = friendlyName(device.get());
    info.isDefault = info.id == defaultId;
    result.push_back(std::move(info));
  }
  return result;
}

std::unique_ptr<IAudioDevice> createWasapiDevice(DeviceEventNotify notify, void* context) {
  return std::make_unique<WasapiDevice>(notify, context);
}

namespace {

// Qualquer mudança nos endpoints de saída vira um aviso.
class WatcherClient final : public IMMNotificationClient {
 public:
  WatcherClient(DeviceEventNotify notify, void* context) : notify_(notify), context_(context) {}

  ULONG STDMETHODCALLTYPE AddRef() override { return ++refs_; }
  ULONG STDMETHODCALLTYPE Release() override {
    const ULONG r = --refs_;
    if (r == 0) {
      delete this;
    }
    return r;
  }
  HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** out) override {
    if (riid == __uuidof(IUnknown) || riid == __uuidof(IMMNotificationClient)) {
      *out = static_cast<IMMNotificationClient*>(this);
      AddRef();
      return S_OK;
    }
    *out = nullptr;
    return E_NOINTERFACE;
  }
  HRESULT STDMETHODCALLTYPE OnDefaultDeviceChanged(EDataFlow flow, ERole, LPCWSTR) override {
    if (flow == eRender) {
      fire();
    }
    return S_OK;
  }
  HRESULT STDMETHODCALLTYPE OnDeviceStateChanged(LPCWSTR, DWORD) override {
    fire();
    return S_OK;
  }
  HRESULT STDMETHODCALLTYPE OnDeviceAdded(LPCWSTR) override {
    fire();
    return S_OK;
  }
  HRESULT STDMETHODCALLTYPE OnDeviceRemoved(LPCWSTR) override {
    fire();
    return S_OK;
  }
  HRESULT STDMETHODCALLTYPE OnPropertyValueChanged(LPCWSTR, const PROPERTYKEY) override {
    return S_OK;
  }
  void detach() { active_.store(false); }

 private:
  ~WatcherClient() = default;
  void fire() {
    if (active_.load() && notify_ != nullptr) {
      notify_(context_);
    }
  }
  std::atomic<ULONG> refs_{1};
  std::atomic<bool> active_{true};
  DeviceEventNotify notify_;
  void* context_;
};

class WasapiWatcher final : public DeviceWatcher {
 public:
  WasapiWatcher(DeviceEventNotify notify, void* context)
      : client_(new WatcherClient(notify, context)) {
    if (createEnumerator(enumerator_)) {
      enumerator_->RegisterEndpointNotificationCallback(client_);
    }
  }
  ~WasapiWatcher() override {
    if (enumerator_) {
      enumerator_->UnregisterEndpointNotificationCallback(client_);
    }
    client_->detach();
    client_->Release();
  }
  WasapiWatcher(const WasapiWatcher&) = delete;
  WasapiWatcher& operator=(const WasapiWatcher&) = delete;

 private:
  ComPtr<IMMDeviceEnumerator> enumerator_;
  WatcherClient* client_;
};

}  // namespace

std::unique_ptr<DeviceWatcher> createDeviceWatcher(DeviceEventNotify notify, void* context) {
  return std::make_unique<WasapiWatcher>(notify, context);
}

}  // namespace naar::platform
