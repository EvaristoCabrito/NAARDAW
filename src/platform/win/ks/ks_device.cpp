// Kernel Streaming WaveRT (etapa 3, D-054): o NAAR fala direto com o pino de
// renderização do driver, sem o motor de áudio do Windows nem o WASAPI no
// meio. Código próprio, só com a API pública do Windows (ks.h, ksmedia.h,
// ksuser.dll); nada do SDK do ASIO (D-050).
//
// Caminho:
// 1. O endpoint (o mesmo id do WASAPI) leva ao filtro de onda do driver pela
//    topologia (IDeviceTopology): do conector do endpoint, subindo pelas
//    partes até um filtro com pino de streaming em laço (looped streaming).
// 2. KsCreatePin cria o pino com o formato (float32, int32, int24, int16).
// 3. KSPROPERTY_RTAUDIO_BUFFER_WITH_NOTIFICATION: buffer cíclico do driver,
//    mapeado na memória do processo, com dois avisos por volta (um em cada
//    metade). Escrever direto nele é a menor latência possível no Windows.
// 4. A cada aviso, a thread de áudio (MMCSS "Pro Audio") lê a posição de
//    reprodução e preenche a metade que não está tocando.
//
// Limites (D-054): só drivers WaveRT com avisos (Windows 7+; quase todos os
// atuais); o pino é exclusivo (outro programa tocando no mesmo dispositivo
// recusa); não segue o dispositivo padrão do sistema.
//
// Remoção (D-060): o handle aberto direto no driver impediria o Windows de
// desligar ou remover o dispositivo ("reinicie o computador"). O pedido de
// remoção chega por CM_Register_Notification: o dispositivo avisa a perda, o
// dono o fecha no próximo poll e só então o Windows segue.

#include <windows.h>

#include <audiopolicy.h>
#include <avrt.h>
#include <cfgmgr32.h>
#include <devicetopology.h>
#include <winioctl.h>  // antes do ks.h
#include <ks.h>
#include <ksmedia.h>
#include <mmdeviceapi.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstring>
#include <format>
#include <set>
#include <thread>
#include <vector>

#include "core/log.h"
#include "core/log_codes.h"
#include "core/rt_check.h"
#include "platform/audio_device.h"
#include "platform/win/endpoint.h"
#include "platform/win/paths.h"
#include "platform/win/wasapi/sample_convert.h"

namespace naar::platform {

namespace {

using wasapi::SampleFormat;

// --- E/S síncrona de propriedades KS ---------------------------------------------

// IOCTL num handle de filtro ou pino. Os handles do KS são assíncronos: espera
// o resultado. bytes: o que voltou (ou o tamanho pedido, com ERROR_MORE_DATA).
DWORD ksIoctl(HANDLE handle, DWORD code, void* in, DWORD inSize, void* out, DWORD outSize,
              DWORD* bytes = nullptr) {
  OVERLAPPED ov{};
  ov.hEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
  if (ov.hEvent == nullptr) {
    return GetLastError();
  }
  DWORD returned = 0;
  DWORD err = ERROR_SUCCESS;
  if (!DeviceIoControl(handle, code, in, inSize, out, outSize, &returned, &ov)) {
    err = GetLastError();
    if (err == ERROR_IO_PENDING) {
      err = GetOverlappedResult(handle, &ov, &returned, TRUE) ? ERROR_SUCCESS : GetLastError();
    }
  }
  CloseHandle(ov.hEvent);
  if (bytes != nullptr) {
    *bytes = returned;
  }
  return err;
}

KSPROPERTY property(const GUID& set, ULONG id, ULONG flags) {
  KSPROPERTY p{};
  p.Set = set;
  p.Id = id;
  p.Flags = flags;
  return p;
}

template <typename T>
DWORD pinProperty(HANDLE filter, ULONG pin, ULONG id, T& out) {
  KSP_PIN p{};
  p.Property = property(KSPROPSETID_Pin, id, KSPROPERTY_TYPE_GET);
  p.PinId = pin;
  return ksIoctl(filter, IOCTL_KS_PROPERTY, &p, sizeof(p), &out, sizeof(out));
}

DWORD setState(HANDLE pin, KSSTATE state) {
  KSPROPERTY p = property(KSPROPSETID_Connection, KSPROPERTY_CONNECTION_STATE, KSPROPERTY_TYPE_SET);
  return ksIoctl(pin, IOCTL_KS_PROPERTY, &p, sizeof(p), &state, sizeof(state));
}

std::string winText(DWORD err) {
  wchar_t* text = nullptr;
  FormatMessageW(
      FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS,
      nullptr, err, 0, reinterpret_cast<wchar_t*>(&text), 0, nullptr);
  std::string s = text != nullptr ? toUtf8(text) : std::string();
  LocalFree(text);
  while (!s.empty() &&
         (s.back() == '\n' || s.back() == '\r' || s.back() == ' ' || s.back() == '.')) {
    s.pop_back();
  }
  return std::format("{} (erro {})", s, err);
}

// --- Do endpoint ao filtro de onda ------------------------------------------------

// Pino de renderização com streaming em laço (WaveRT) no filtro: a entrada de
// dados por onde o áudio chega ao driver. -1 se não houver.
int findLoopedRenderPin(HANDLE filter) {
  KSPROPERTY p = property(KSPROPSETID_Pin, KSPROPERTY_PIN_CTYPES, KSPROPERTY_TYPE_GET);
  ULONG pins = 0;
  if (ksIoctl(filter, IOCTL_KS_PROPERTY, &p, sizeof(p), &pins, sizeof(pins)) != ERROR_SUCCESS) {
    return -1;
  }
  for (ULONG pin = 0; pin < pins; ++pin) {
    KSPIN_DATAFLOW flow{};
    KSPIN_COMMUNICATION comm{};
    if (pinProperty(filter, pin, KSPROPERTY_PIN_DATAFLOW, flow) != ERROR_SUCCESS ||
        flow != KSPIN_DATAFLOW_IN ||
        pinProperty(filter, pin, KSPROPERTY_PIN_COMMUNICATION, comm) != ERROR_SUCCESS ||
        (comm != KSPIN_COMMUNICATION_SINK && comm != KSPIN_COMMUNICATION_BOTH)) {
      continue;
    }
    // Interfaces do pino: KSMULTIPLE_ITEM seguido de KSIDENTIFIERs.
    KSP_PIN q{};
    q.Property = property(KSPROPSETID_Pin, KSPROPERTY_PIN_INTERFACES, KSPROPERTY_TYPE_GET);
    q.PinId = pin;
    DWORD size = 0;
    const DWORD err = ksIoctl(filter, IOCTL_KS_PROPERTY, &q, sizeof(q), nullptr, 0, &size);
    if ((err != ERROR_MORE_DATA && err != ERROR_INSUFFICIENT_BUFFER) ||
        size < sizeof(KSMULTIPLE_ITEM)) {
      continue;
    }
    std::vector<std::uint8_t> buf(size);
    if (ksIoctl(filter, IOCTL_KS_PROPERTY, &q, sizeof(q), buf.data(), size) != ERROR_SUCCESS) {
      continue;
    }
    const auto* items = reinterpret_cast<const KSMULTIPLE_ITEM*>(buf.data());
    const auto* ids = reinterpret_cast<const KSIDENTIFIER*>(items + 1);
    const ULONG count =
        std::min<ULONG>(items->Count, (size - sizeof(KSMULTIPLE_ITEM)) / sizeof(KSIDENTIFIER));
    for (ULONG i = 0; i < count; ++i) {
      if (IsEqualGUID(ids[i].Set, KSINTERFACESETID_Standard) &&
          ids[i].Id == KSINTERFACE_STANDARD_LOOPED_STREAMING) {
        return static_cast<int>(pin);
      }
    }
  }
  return -1;
}

// Filtros do driver ligados ao endpoint, do mais próximo ao mais distante:
// o filtro de topologia vem primeiro, o de onda logo depois (ligação física
// interna entre os dois).
std::vector<std::wstring> driverFilters(IMMDevice* endpoint, std::string* error) {
  std::vector<std::wstring> out;
  ComPtr<IDeviceTopology> topology;
  ComPtr<IConnector> connector;
  ComPtr<IConnector> adapter;
  HRESULT hr =
      endpoint->Activate(__uuidof(IDeviceTopology), CLSCTX_ALL, nullptr, topology.putVoid());
  if (SUCCEEDED(hr)) {
    hr = topology->GetConnector(0, connector.put());
  }
  if (SUCCEEDED(hr)) {
    hr = connector->GetConnectedTo(adapter.put());
  }
  if (FAILED(hr)) {
    *error = std::format("topologia do dispositivo indisponível (0x{:08X})",
                         static_cast<std::uint32_t>(hr));
    return out;
  }
  // Busca em largura pelas partes, contra o fluxo (do alto-falante ao DMA).
  std::vector<IPart*> queue;
  std::set<std::wstring> seen;
  IPart* first = nullptr;
  if (FAILED(adapter->QueryInterface(__uuidof(IPart), reinterpret_cast<void**>(&first)))) {
    return out;
  }
  queue.push_back(first);
  for (std::size_t i = 0; i < queue.size() && i < 256; ++i) {
    IPart* part = queue[i];
    LPWSTR global = nullptr;
    if (FAILED(part->GetGlobalId(&global))) {
      continue;
    }
    const bool fresh = seen.insert(global).second;
    CoTaskMemFree(global);
    if (!fresh) {
      continue;
    }
    ComPtr<IDeviceTopology> owner;
    LPWSTR filter = nullptr;
    if (SUCCEEDED(part->GetTopologyObject(owner.put())) && SUCCEEDED(owner->GetDeviceId(&filter))) {
      // O id vem como "{2}.\\?\hdaudio#...": o caminho do filtro começa em "\\?\".
      std::wstring path = filter;
      CoTaskMemFree(filter);
      if (const std::size_t at = path.find(L"\\\\?\\"); at != std::wstring::npos) {
        path.erase(0, at);
      }
      if (std::find(out.begin(), out.end(), path) == out.end()) {
        out.push_back(std::move(path));
      }
    }
    // Conector ligado a outro filtro do driver (a ponte entre o filtro de
    // topologia e o de onda aparece como Software_Fixed ou Physical_Internal):
    // atravessa para o vizinho.
    PartType type{};
    if (SUCCEEDED(part->GetPartType(&type)) && type == Connector) {
      ComPtr<IConnector> c;
      ConnectorType ct{};
      BOOL connected = FALSE;
      IConnector* next = nullptr;
      if (SUCCEEDED(part->QueryInterface(__uuidof(IConnector), c.putVoid())) &&
          SUCCEEDED(c->GetType(&ct)) && (ct == Physical_Internal || ct == Software_Fixed) &&
          SUCCEEDED(c->IsConnected(&connected)) && connected &&
          SUCCEEDED(c->GetConnectedTo(&next))) {
        IPart* np = nullptr;
        if (SUCCEEDED(next->QueryInterface(__uuidof(IPart), reinterpret_cast<void**>(&np)))) {
          queue.push_back(np);
        }
        next->Release();
      }
    }
    ComPtr<IPartsList> incoming;
    UINT n = 0;
    if (SUCCEEDED(part->EnumPartsIncoming(incoming.put())) && SUCCEEDED(incoming->GetCount(&n))) {
      for (UINT k = 0; k < n; ++k) {
        IPart* p = nullptr;
        if (SUCCEEDED(incoming->GetPart(k, &p))) {
          queue.push_back(p);
        }
      }
    }
  }
  for (IPart* p : queue) {
    p->Release();
  }
  return out;
}

// Programas com uma sessão aberta no endpoint (tocando ou parada; o motor de
// áudio do Windows segura o pino enquanto houver alguma), para dizer quem
// segura: "chrome.exe, discord.exe". Vazio se nenhum ou se não deu para saber.
std::string activeSessions(IMMDevice* endpoint) {
  ComPtr<IAudioSessionManager2> manager;
  ComPtr<IAudioSessionEnumerator> sessions;
  int count = 0;
  if (FAILED(endpoint->Activate(__uuidof(IAudioSessionManager2), CLSCTX_ALL, nullptr,
                                manager.putVoid())) ||
      FAILED(manager->GetSessionEnumerator(sessions.put())) || FAILED(sessions->GetCount(&count))) {
    return {};
  }
  std::vector<std::string> names;
  for (int i = 0; i < count; ++i) {
    ComPtr<IAudioSessionControl> control;
    ComPtr<IAudioSessionControl2> control2;
    AudioSessionState state{};
    DWORD pid = 0;
    if (FAILED(sessions->GetSession(i, control.put())) || FAILED(control->GetState(&state)) ||
        state == AudioSessionStateExpired ||
        FAILED(control->QueryInterface(__uuidof(IAudioSessionControl2), control2.putVoid())) ||
        FAILED(control2->GetProcessId(&pid)) || pid == 0) {
      continue;
    }
    std::string name = std::format("processo {}", pid);
    if (HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid)) {
      wchar_t path[MAX_PATH] = {};
      DWORD size = MAX_PATH;
      if (QueryFullProcessImageNameW(process, 0, path, &size)) {
        const std::wstring full(path, size);
        name = toUtf8(full.substr(full.find_last_of(L'\\') + 1));
      }
      CloseHandle(process);
    }
    if (std::find(names.begin(), names.end(), name) == names.end()) {
      names.push_back(std::move(name));
    }
  }
  std::string out;
  for (const std::string& n : names) {
    out += (out.empty() ? "" : ", ") + n;
  }
  return out;
}

// --- Remoção pelo Windows (D-060) -------------------------------------------------

// Depois de liberar o driver para uma remoção, reabrir na hora pegaria o
// handle de volta e vetaria a remoção. O dispositivo recusa abrir até este
// instante (relógio steady, ns); se a remoção for cancelada, a trava sai.
std::atomic<std::int64_t> gRemovalHoldUntil{0};
constexpr std::chrono::milliseconds kRemovalHold{2000};
// Quanto o pedido de remoção espera o dono fechar o dispositivo.
constexpr DWORD kReleaseWaitMs = 5000;

std::int64_t steadyNs() {
  return std::chrono::duration_cast<std::chrono::nanoseconds>(
             std::chrono::steady_clock::now().time_since_epoch())
      .count();
}

// --- O dispositivo ----------------------------------------------------------------

class KsDevice final : public IAudioDevice {
 public:
  KsDevice(DeviceEventNotify notify, void* context) : notify_(notify), context_(context) {}
  ~KsDevice() override { close(); }
  KsDevice(const KsDevice&) = delete;
  KsDevice& operator=(const KsDevice&) = delete;

  bool open(const AudioDeviceConfig& config, std::string* error) override;
  void close() override;
  bool isOpen() const override { return pin_ != nullptr; }
  bool start(IAudioCallback* callback, std::string* error) override;
  void stop() override;
  bool isRunning() const override { return thread_.joinable(); }
  AudioStreamFormat format() const override { return format_; }
  AudioLatency latency() const override { return latency_; }
  AudioDeviceStats& stats() override { return stats_; }
  DeviceEvent takeEvent() override {
    return static_cast<DeviceEvent>(event_.exchange(static_cast<std::uint8_t>(DeviceEvent::None)));
  }

 private:
  static DWORD CALLBACK onDeviceNotify(HCMNOTIFICATION notification, PVOID context,
                                       CM_NOTIFY_ACTION action, PCM_NOTIFY_EVENT_DATA data,
                                       DWORD size);
  void watchRemoval();
  void raise(DeviceEvent e) {
    std::uint8_t expected = static_cast<std::uint8_t>(DeviceEvent::None);
    if (event_.compare_exchange_strong(expected, static_cast<std::uint8_t>(e)) &&
        notify_ != nullptr) {
      notify_(context_);
    }
  }
  bool openPin(HANDLE filter, int pinId, const EndpointFormat& ep, std::string* error);
  std::string busyBy_;  // "chrome.exe, ..." (sessões abertas no endpoint ao abrir)
  std::string busyText() const {
    return busyBy_.empty()
               ? std::string(
                     "Kernel Streaming: o pino do driver está ocupado pelo motor de áudio do "
                     "Windows (algum programa com som aberto nesta saída). Feche-o ou use o "
                     "WASAPI exclusivo")
               : "Kernel Streaming: o dispositivo está em uso por " + busyBy_ +
                     ". Feche o som desses programas ou use o WASAPI exclusivo";
  }
  bool mapBuffer(std::string* error);
  void renderThread();
  bool dmaOffset(ULONGLONG& offset) noexcept;
  void fillHalf(std::uint32_t half) noexcept;
  void recordLoad(double seconds, double periodSeconds) noexcept;

  DeviceEventNotify notify_;
  void* context_;
  AudioDeviceConfig config_;
  AudioStreamFormat format_;
  AudioLatency latency_;
  AudioDeviceStats stats_;
  std::atomic<std::uint8_t> event_{0};

  HANDLE filter_ = nullptr;
  HANDLE pin_ = nullptr;
  HANDLE notifyEvent_ = nullptr;
  HANDLE notifyPositionEvent_ = nullptr;  // OVERLAPPED da leitura de posição (thread de áudio)
  HANDLE stopEvent_ = nullptr;
  HCMNOTIFICATION removal_ = nullptr;  // pedido de remoção do dispositivo (D-060)
  HANDLE released_ = nullptr;          // sinalizado quando os handles do driver fecharam
  bool eventRegistered_ = false;
  bool dmaReported_ = false;  // o driver informa a posição do DMA (WriteOffset)
  std::uint8_t* buffer_ = nullptr;
  std::uint32_t bufferBytes_ = 0;
  std::uint32_t halfBytes_ = 0;
  bool memoryBarrier_ = false;
  SampleFormat sampleFormat_ = SampleFormat::Float32;
  std::uint32_t bytesPerFrame_ = 0;

  std::vector<float> planarStorage_;
  std::vector<float*> planar_;
  IAudioCallback* callback_ = nullptr;
  std::thread thread_;
  double qpcToSeconds_ = 0.0;
};

bool KsDevice::open(const AudioDeviceConfig& config, std::string* error) {
  std::string scratch;
  if (error == nullptr) {
    error = &scratch;
  }
  close();
  config_ = config;
  stats_.reset();
  event_ = 0;
  format_ = {};
  if (steadyNs() < gRemovalHoldUntil.load()) {
    *error = "Kernel Streaming: o Windows está desligando ou removendo o dispositivo";
    return false;
  }

  ComPtr<IMMDeviceEnumerator> enumerator;
  ComPtr<IMMDevice> endpoint;
  if (!createEnumerator(enumerator)) {
    *error = "Não foi possível criar o enumerador de dispositivos (COM iniciado?)";
    return false;
  }
  if (FAILED(findEndpoint(enumerator.get(), config.deviceId, endpoint.put()))) {
    *error = "Kernel Streaming: dispositivo não encontrado";
    return false;
  }
  format_.deviceName = friendlyName(endpoint.get());
  format_.mode = ShareMode::Exclusive;
  busyBy_ = activeSessions(endpoint.get());
  EndpointFormat ep;
  if (!endpointFormat(endpoint.get(), ep)) {
    ep.sampleRate = 48000;
    ep.channels = 2;
    ep.channelMask = defaultChannelMask(2);
  }
  if (config.sampleRate != 0) {
    ep.sampleRate = config.sampleRate;
  }

  const std::vector<std::wstring> filters = driverFilters(endpoint.get(), error);
  if (filters.empty()) {
    if (error->empty()) {
      *error = "Kernel Streaming: o driver não expõe a topologia do dispositivo";
    }
    return false;
  }
  std::string pinError;
  for (const std::wstring& path : filters) {
    HANDLE filter =
        CreateFileW(path.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING,
                    FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OVERLAPPED, nullptr);
    if (filter == INVALID_HANDLE_VALUE) {
      log::info("Kernel Streaming: filtro {} não abriu: {}", toUtf8(path), winText(GetLastError()));
      continue;
    }
    const int pin = findLoopedRenderPin(filter);
    log::info("Kernel Streaming: filtro {}: {}", toUtf8(path),
              pin < 0 ? std::string("sem pino WaveRT de saída") : std::format("pino {}", pin));
    if (pin < 0) {
      CloseHandle(filter);
      continue;
    }
    if (!openPin(filter, pin, ep, &pinError)) {
      CloseHandle(filter);
      break;  // o filtro de onda é este; outro não vai aceitar
    }
    filter_ = filter;
    break;
  }
  watchRemoval();
  if (pin_ == nullptr) {
    *error = !pinError.empty() ? pinError
                               : std::string(
                                     "Kernel Streaming: o driver não tem pino WaveRT (use o WASAPI "
                                     "exclusivo neste dispositivo)");
    close();
    return false;
  }
  if (!mapBuffer(error)) {
    close();
    return false;
  }

  // Latência: a metade sendo escrita espera a outra tocar, mais o FIFO e os
  // atrasos do hardware que o driver informar.
  std::uint32_t extra = 0;
  KSPROPERTY p = property(KSPROPSETID_RtAudio, KSPROPERTY_RTAUDIO_HWLATENCY, KSPROPERTY_TYPE_GET);
  KSRTAUDIO_HWLATENCY hw{};
  if (ksIoctl(pin_, IOCTL_KS_PROPERTY, &p, sizeof(p), &hw, sizeof(hw)) == ERROR_SUCCESS) {
    extra =
        hw.FifoSize / std::max(bytesPerFrame_, 1u) +
        static_cast<std::uint32_t>((static_cast<std::uint64_t>(hw.ChipsetDelay) + hw.CodecDelay) *
                                   format_.sampleRate / 10'000'000);
  }
  latency_.outputSamples = format_.periodFrames + extra;
  latency_.outputMs = 1000.0 * latency_.outputSamples / format_.sampleRate;

  planarStorage_.assign(static_cast<std::size_t>(format_.outputChannels) * format_.maxBlock, 0.0f);
  planar_.resize(format_.outputChannels);
  for (std::uint32_t c = 0; c < format_.outputChannels; ++c) {
    planar_[c] = planarStorage_.data() + static_cast<std::size_t>(c) * format_.maxBlock;
  }
  stopEvent_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);
  LARGE_INTEGER freq;
  QueryPerformanceFrequency(&freq);
  qpcToSeconds_ = 1.0 / static_cast<double>(freq.QuadPart);
  if (config.input != InputSource::None) {
    // Captura pelo pino WaveRT de entrada: fora desta etapa (D-068).
    format_.inputError = "a entrada de áudio só funciona pelo WASAPI nesta versão";
  }
  log::info(
      "Kernel Streaming: \"{}\", {} Hz, {} canais, {}, período {} amostras, buffer {}, "
      "latência {:.2f} ms",
      format_.deviceName, format_.sampleRate, format_.outputChannels, format_.sampleFormat,
      format_.periodFrames, format_.bufferFrames, latency_.outputMs);
  return true;
}

bool KsDevice::openPin(HANDLE filter, int pinId, const EndpointFormat& ep, std::string* error) {
  KSPIN_CINSTANCES instances{};
  if (pinProperty(filter, static_cast<ULONG>(pinId), KSPROPERTY_PIN_CINSTANCES, instances) ==
          ERROR_SUCCESS &&
      instances.PossibleCount > 0 && instances.CurrentCount >= instances.PossibleCount) {
    *error = busyText();
    return false;
  }
  // KSPIN_CONNECT seguido do formato (o KSDATAFORMAT_WAVEFORMATEXTENSIBLE do
  // ksmedia.h, que só existe com o mmreg.h incluído antes do ksmedia.h).
  struct WaveFormat {
    KSDATAFORMAT DataFormat;
    WAVEFORMATEXTENSIBLE WaveFormatExt;
  };
  struct {
    KSPIN_CONNECT connect;
    WaveFormat format;
  } request{};
  request.connect.Interface.Set = KSINTERFACESETID_Standard;
  request.connect.Interface.Id = KSINTERFACE_STANDARD_LOOPED_STREAMING;
  request.connect.Medium.Set = KSMEDIUMSETID_Standard;
  request.connect.Medium.Id = KSMEDIUM_TYPE_ANYINSTANCE;
  request.connect.PinId = static_cast<ULONG>(pinId);
  request.connect.Priority.PriorityClass = KSPRIORITY_NORMAL;
  request.connect.Priority.PrioritySubClass = 1;

  DWORD last = ERROR_SUCCESS;
  for (const SampleFormat f : {SampleFormat::Float32, SampleFormat::Int32, SampleFormat::Int24In32,
                               SampleFormat::Int24, SampleFormat::Int16}) {
    const WAVEFORMATEXTENSIBLE wf = makeFormat(f, ep.sampleRate, ep.channels, ep.channelMask);
    KSDATAFORMAT& df = request.format.DataFormat;
    df.FormatSize = sizeof(WaveFormat);
    df.MajorFormat = KSDATAFORMAT_TYPE_AUDIO;
    df.SubFormat = wf.SubFormat;
    df.Specifier = KSDATAFORMAT_SPECIFIER_WAVEFORMATEX;
    df.SampleSize = wf.Format.nBlockAlign;
    request.format.WaveFormatExt = wf;
    HANDLE pin = nullptr;
    last = KsCreatePin(filter, &request.connect, GENERIC_WRITE | GENERIC_READ, &pin);
    if (last == ERROR_BAD_COMMAND) {
      // O formato passou; o pino de hardware está ocupado: o motor de áudio
      // do Windows o segura enquanto algum programa tem som aberto nesta saída.
      *error = busyText();
      return false;
    }
    if (last == ERROR_SUCCESS) {
      pin_ = pin;
      sampleFormat_ = f;
      bytesPerFrame_ = wf.Format.nBlockAlign;
      format_.sampleRate = ep.sampleRate;
      format_.outputChannels = ep.channels;
      format_.sampleFormat = wasapi::sampleFormatName(f);
      return true;
    }
  }
  *error = std::format("Kernel Streaming: o driver recusou {} Hz com {} canais: {}", ep.sampleRate,
                       ep.channels, winText(last));
  return false;
}

bool KsDevice::mapBuffer(std::string* error) {
  const std::uint32_t block = std::clamp(config_.blockSize, 16u, 8192u);
  KSRTAUDIO_BUFFER_PROPERTY_WITH_NOTIFICATION prop{};
  prop.Property = property(KSPROPSETID_RtAudio, KSPROPERTY_RTAUDIO_BUFFER_WITH_NOTIFICATION,
                           KSPROPERTY_TYPE_GET);
  prop.BaseAddress = nullptr;
  prop.RequestedBufferSize = 2 * block * bytesPerFrame_;
  prop.NotificationCount = 2;
  KSRTAUDIO_BUFFER buf{};
  DWORD err = ksIoctl(pin_, IOCTL_KS_PROPERTY, &prop, sizeof(prop), &buf, sizeof(buf));
  if (err != ERROR_SUCCESS) {
    *error = std::format(
        "Kernel Streaming: o driver não oferece buffer com avisos (WaveRT antigo): {}; use o "
        "WASAPI exclusivo",
        winText(err));
    return false;
  }
  buffer_ = static_cast<std::uint8_t*>(buf.BufferAddress);
  bufferBytes_ = buf.ActualBufferSize;
  memoryBarrier_ = buf.CallMemoryBarrier != FALSE;
  // As duas metades precisam ter quadros inteiros.
  halfBytes_ = bufferBytes_ / 2 / bytesPerFrame_ * bytesPerFrame_;
  if (buffer_ == nullptr || halfBytes_ == 0) {
    *error = "Kernel Streaming: o driver devolveu um buffer vazio";
    return false;
  }
  format_.periodFrames = halfBytes_ / bytesPerFrame_;
  format_.bufferFrames = 2 * format_.periodFrames;
  format_.maxBlock = format_.periodFrames;

  notifyEvent_ = CreateEventW(nullptr, FALSE, FALSE, nullptr);
  KSRTAUDIO_NOTIFICATION_EVENT_PROPERTY ev{};
  ev.Property = property(KSPROPSETID_RtAudio, KSPROPERTY_RTAUDIO_REGISTER_NOTIFICATION_EVENT,
                         KSPROPERTY_TYPE_GET);
  ev.NotificationEvent = notifyEvent_;
  err = ksIoctl(pin_, IOCTL_KS_PROPERTY, &ev, sizeof(ev), &ev, sizeof(ev));
  if (err != ERROR_SUCCESS) {
    *error = "Kernel Streaming: o driver recusou o evento de aviso: " + winText(err);
    return false;
  }
  eventRegistered_ = true;
  return true;
}

void KsDevice::watchRemoval() {
  if (filter_ == nullptr) {
    return;
  }
  released_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);
  CM_NOTIFY_FILTER filter{};
  filter.cbSize = sizeof(filter);
  filter.FilterType = CM_NOTIFY_FILTER_TYPE_DEVICEHANDLE;
  filter.u.DeviceHandle.hTarget = filter_;
  if (CM_Register_Notification(&filter, this, &KsDevice::onDeviceNotify, &removal_) != CR_SUCCESS) {
    removal_ = nullptr;
    log::warn("Kernel Streaming: sem aviso de remoção do dispositivo; desligá-lo pedirá reinício");
  }
}

// Thread do Windows (não a de áudio nem a da interface).
DWORD CALLBACK KsDevice::onDeviceNotify(HCMNOTIFICATION /*notification*/, PVOID context,
                                        CM_NOTIFY_ACTION action, PCM_NOTIFY_EVENT_DATA /*data*/,
                                        DWORD /*size*/) {
  auto* self = static_cast<KsDevice*>(context);
  switch (action) {
    case CM_NOTIFY_ACTION_DEVICEQUERYREMOVE:
      // Pedido de desligar ou remover: avisa a perda e espera o dono fechar
      // os handles. Voltar antes disso vetaria a remoção.
      gRemovalHoldUntil.store(steadyNs() + std::chrono::nanoseconds(kRemovalHold).count());
      self->raise(DeviceEvent::DeviceLost);
      if (WaitForSingleObject(self->released_, kReleaseWaitMs) != WAIT_OBJECT_0) {
        log::warn("Kernel Streaming: o dispositivo não foi fechado a tempo para a remoção");
      }
      break;
    case CM_NOTIFY_ACTION_DEVICEQUERYREMOVEFAILED:
      gRemovalHoldUntil.store(0);  // alguém vetou: o dispositivo fica
      break;
    case CM_NOTIFY_ACTION_DEVICEREMOVEPENDING:
    case CM_NOTIFY_ACTION_DEVICEREMOVECOMPLETE:
      self->raise(DeviceEvent::DeviceLost);
      break;
    default:
      break;
  }
  return ERROR_SUCCESS;
}

void KsDevice::close() {
  stop();
  if (pin_ != nullptr) {
    if (eventRegistered_) {
      KSRTAUDIO_NOTIFICATION_EVENT_PROPERTY ev{};
      ev.Property = property(KSPROPSETID_RtAudio, KSPROPERTY_RTAUDIO_UNREGISTER_NOTIFICATION_EVENT,
                             KSPROPERTY_TYPE_GET);
      ev.NotificationEvent = notifyEvent_;
      ksIoctl(pin_, IOCTL_KS_PROPERTY, &ev, sizeof(ev), &ev, sizeof(ev));
      eventRegistered_ = false;
    }
    CloseHandle(pin_);  // o buffer mapeado some com o pino
    pin_ = nullptr;
  }
  buffer_ = nullptr;
  if (filter_ != nullptr) {
    CloseHandle(filter_);
    filter_ = nullptr;
  }
  if (removal_ != nullptr) {
    // Os handles do driver fecharam: libera um pedido de remoção esperando.
    // Só depois cancela o registro, que espera o aviso em andamento terminar.
    SetEvent(released_);
    CM_Unregister_Notification(removal_);
    removal_ = nullptr;
  }
  for (HANDLE* h : {&notifyEvent_, &stopEvent_, &released_}) {
    if (*h != nullptr) {
      CloseHandle(*h);
      *h = nullptr;
    }
  }
}

bool KsDevice::start(IAudioCallback* callback, std::string* error) {
  if (pin_ == nullptr || callback == nullptr) {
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

void KsDevice::stop() {
  if (!thread_.joinable()) {
    return;
  }
  SetEvent(stopEvent_);
  thread_.join();
  callback_ = nullptr;
}

void KsDevice::recordLoad(double seconds, double periodSeconds) noexcept {
  const auto load = static_cast<float>(100.0 * seconds / periodSeconds);
  stats_.loadPercent.store(load, std::memory_order_relaxed);
  if (load > stats_.maxLoadPercent.load(std::memory_order_relaxed)) {
    stats_.maxLoadPercent.store(load, std::memory_order_relaxed);
  }
  if (seconds > periodSeconds) {
    stats_.overloads.fetch_add(1, std::memory_order_relaxed);
  }
}

// Até onde o hardware já leu o buffer, em bytes. Uma propriedade por período:
// alguns microssegundos, sem alocar. No WaveRT de saída, WriteOffset é a
// posição do DMA e PlayOffset a do DAC, que vem atrás (a FIFO do hardware: 33
// amostras no HD Audio desta máquina). O que não pode ser sobrescrito é o que
// o DMA ainda não leu, então a conta usa o DMA. Driver que deixa WriteOffset
// em zero: cai para PlayOffset.
bool KsDevice::dmaOffset(ULONGLONG& offset) noexcept {
  KSPROPERTY p = property(KSPROPSETID_Audio, KSPROPERTY_AUDIO_POSITION, KSPROPERTY_TYPE_GET);
  KSAUDIO_POSITION pos{};
  OVERLAPPED ov{};
  ov.hEvent = notifyPositionEvent_;
  DWORD returned = 0;
  BOOL ok =
      DeviceIoControl(pin_, IOCTL_KS_PROPERTY, &p, sizeof(p), &pos, sizeof(pos), &returned, &ov);
  if (!ok && GetLastError() == ERROR_IO_PENDING) {
    ok = GetOverlappedResult(pin_, &ov, &returned, TRUE);
  }
  if (!ok) {
    return false;
  }
  dmaReported_ = dmaReported_ || pos.WriteOffset != 0;
  offset = (dmaReported_ ? pos.WriteOffset : pos.PlayOffset) % bufferBytes_;
  return true;
}

void KsDevice::fillHalf(std::uint32_t half) noexcept {
  const std::uint32_t frames = format_.periodFrames;
  for (std::uint32_t c = 0; c < format_.outputChannels; ++c) {
    std::fill_n(planar_[c], frames, 0.0f);
  }
  callback_->process(AudioInputBlock{}, planar_.data(), format_.outputChannels, frames);
  wasapi::interleave(planar_.data(), format_.outputChannels, format_.outputChannels, frames,
                     sampleFormat_, buffer_ + static_cast<std::size_t>(half) * halfBytes_);
  if (memoryBarrier_) {
    MemoryBarrier();
  }
}

void KsDevice::renderThread() {
  log::setThreadName("audio");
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
  notifyPositionEvent_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);

  // Silêncio nas duas metades; depois ACQUIRE -> PAUSE -> RUN.
  std::memset(buffer_, 0, bufferBytes_);
  DWORD err = setState(pin_, KSSTATE_ACQUIRE);
  if (err == ERROR_SUCCESS) {
    err = setState(pin_, KSSTATE_PAUSE);
  }
  if (err == ERROR_SUCCESS) {
    err = setState(pin_, KSSTATE_RUN);
  }
  if (err != ERROR_SUCCESS) {
    log::error("Kernel Streaming: o pino não entrou em RUN: {}", winText(err));
    raise(DeviceEvent::DeviceLost);
  }

  // Sem aviso por bem mais que um período: o dispositivo sumiu ou travou.
  const double periodSeconds =
      static_cast<double>(format_.periodFrames) / static_cast<double>(format_.sampleRate);
  const auto timeoutMs = static_cast<DWORD>(std::max(200.0, 1000.0 * 8 * periodSeconds));
  const HANDLE waits[2] = {stopEvent_, notifyEvent_};
  int lastHalf = -1;
  bool running = err == ERROR_SUCCESS;
  // Para o log no fim: quanto o DMA já tinha andado na outra metade quando a
  // thread acordou (o atraso do sistema entre o aviso e a thread rodar) e o
  // tipo de cada falha. Separa a falha do sistema da do processamento.
  ULONGLONG maxWakeBytes = 0;
  std::uint64_t slowWakes = 0;  // acordou depois de meio período
  std::uint64_t lostNotices = 0;
  std::uint64_t lateWrites = 0;

  {
    const rt::ScopedRealtimeThread realtime;
    while (running) {
      const DWORD w = WaitForMultipleObjects(2, waits, FALSE, timeoutMs);
      if (w == WAIT_OBJECT_0) {
        break;
      }
      if (w != WAIT_OBJECT_0 + 1) {
        log::code(log::kCodeAudioTimeout, 1, timeoutMs);
        raise(DeviceEvent::DeviceLost);
        break;
      }
      LARGE_INTEGER t0;
      QueryPerformanceCounter(&t0);
      stats_.callbacks.fetch_add(1, std::memory_order_relaxed);
      ULONGLONG offset = 0;
      if (!dmaOffset(offset)) {
        raise(DeviceEvent::DeviceLost);
        break;
      }
      // O aviso vem quando o DMA passa para a outra metade: escreve-se a que
      // ele acabou de ler. As metades se alternam, começando pela 0. Se o DMA
      // já está de volta, no meio da metade que íamos escrever, perdemos um
      // aviso: ela tocou de novo com dados velhos. Conta a falha e escreve a
      // outra. No fim dela (último oitavo) é só um aviso adiantado.
      std::uint32_t half = lastHalf < 0 ? 0 : 1 - static_cast<std::uint32_t>(lastHalf);
      const std::uint32_t reading = offset < halfBytes_ ? 0 : 1;
      if (reading == half && offset % halfBytes_ < halfBytes_ - halfBytes_ / 8) {
        stats_.underruns.fetch_add(1, std::memory_order_relaxed);
        ++lostNotices;
        half = 1 - reading;
      } else if (reading != half) {
        const ULONGLONG wake = offset % halfBytes_;
        maxWakeBytes = std::max(maxWakeBytes, wake);
        slowWakes += wake > halfBytes_ / 2 ? 1 : 0;
      }
      fillHalf(half);
      lastHalf = static_cast<int>(half);
      // Terminou tarde: o DMA voltou à metade antes de ela ficar pronta e leu
      // dados velhos no começo. Falha audível, mesmo com a fase certa.
      ULONGLONG after = 0;
      if (dmaOffset(after) && (after < halfBytes_ ? 0U : 1U) == half &&
          after % halfBytes_ < halfBytes_ - halfBytes_ / 8) {
        stats_.underruns.fetch_add(1, std::memory_order_relaxed);
        ++lateWrites;
      }
      LARGE_INTEGER t1;
      QueryPerformanceCounter(&t1);
      recordLoad(static_cast<double>(t1.QuadPart - t0.QuadPart) * qpcToSeconds_, periodSeconds);
    }
  }

  const double bytesPerMs = static_cast<double>(halfBytes_) / (1000.0 * periodSeconds);
  log::info(
      "Kernel Streaming: maior atraso ao acordar {:.3f} ms (período {:.3f} ms), {} acordadas "
      "depois de meio período; falhas: {} avisos perdidos, {} escritas tarde",
      static_cast<double>(maxWakeBytes) / bytesPerMs, 1000.0 * periodSeconds, slowWakes,
      lostNotices, lateWrites);
  setState(pin_, KSSTATE_PAUSE);
  setState(pin_, KSSTATE_ACQUIRE);
  setState(pin_, KSSTATE_STOP);
  CloseHandle(notifyPositionEvent_);
  notifyPositionEvent_ = nullptr;
  callback_->audioStopped();
  if (mmcss != nullptr) {
    AvRevertMmThreadCharacteristics(mmcss);
  }
}

}  // namespace

std::unique_ptr<IAudioDevice> createKernelStreamingDevice(DeviceEventNotify notify, void* context) {
  return std::make_unique<KsDevice>(notify, context);
}

}  // namespace naar::platform
