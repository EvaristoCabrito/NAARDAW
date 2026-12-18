#pragma once

// Interface abstrata de dispositivo de áudio (seção 5): open(config),
// start(callback), stop(), latency(). Implementações: WASAPI compartilhado e
// exclusivo (etapa 1) e Kernel Streaming WaveRT (etapa 3, no lugar do ASIO:
// D-050, D-054).

#include <atomic>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace naar::platform {

enum class ShareMode : std::uint8_t { Shared, Exclusive };

const char* shareModeName(ShareMode mode) noexcept;

// Caminho até o driver. WASAPI: pelo motor de áudio do Windows (compartilhado)
// ou direto no buffer do driver (exclusivo). KernelStreaming: o pino WaveRT do
// driver, sem o WASAPI no meio (sempre exclusivo).
enum class AudioApi : std::uint8_t { Wasapi, KernelStreaming };

const char* audioApiName(AudioApi api) noexcept;

struct AudioDeviceInfo {
  std::wstring id;   // identificador do endpoint (estável entre sessões)
  std::string name;  // nome amigável, UTF-8
  bool isDefault = false;
};

// De onde vem a entrada de áudio (etapa 5).
enum class InputSource : std::uint8_t {
  None,      // sem entrada
  Device,    // um endpoint de captura (inputDeviceId; vazio = o padrão)
  Loopback,  // o que a própria saída toca (WASAPI compartilhado; um "cabo" digital)
};

const char* inputSourceName(InputSource source) noexcept;

struct AudioDeviceConfig {
  AudioApi api = AudioApi::Wasapi;
  // Id do endpoint do Windows (o mesmo nos dois caminhos). Vazio = o padrão
  // do sistema.
  std::wstring deviceId;
  ShareMode mode = ShareMode::Shared;  // só WASAPI
  // 0 = taxa do mixer do Windows (compartilhado) ou a mesma (exclusivo).
  std::uint32_t sampleRate = 0;
  // Tamanho do bloco em amostras. Exclusivo: o período do dispositivo.
  // Compartilhado: o maior bloco entregue ao callback (o período é o do mixer).
  std::uint32_t blockSize = 256;
  // Entrada: no mesmo modo (compartilhado ou exclusivo) e na mesma taxa da
  // saída. Só WASAPI nesta etapa (D-068).
  InputSource input = InputSource::None;
  std::wstring inputDeviceId;
};

// Formato efetivo depois de open().
struct AudioStreamFormat {
  std::uint32_t sampleRate = 0;
  std::uint32_t outputChannels = 0;
  std::uint32_t maxBlock = 0;      // maior número de amostras por chamada do callback
  std::uint32_t periodFrames = 0;  // período do dispositivo em amostras
  std::uint32_t bufferFrames = 0;  // buffer total do dispositivo
  ShareMode mode = ShareMode::Shared;
  std::string sampleFormat;  // ex.: "float32", "int24", "int16"
  std::string deviceName;
  std::uint32_t inputChannels = 0;  // 0: sem entrada
  std::string inputName;
  // Pediu entrada e ela não abriu: o motivo (a saída funciona assim mesmo).
  std::string inputError;
};

struct AudioLatency {
  std::uint32_t outputSamples = 0;
  double outputMs = 0.0;
  // Entrada: do conversor até o callback (informado pelo driver; a
  // compensação usa a ida e volta medida pelo relógio, AudioInputBlock).
  std::uint32_t inputSamples = 0;
  double inputMs = 0.0;
};

// Contadores escritos pela thread de áudio, lidos pela interface.
struct AudioDeviceStats {
  std::atomic<std::uint64_t> callbacks{0};
  // O dispositivo ficou sem dados (subfluxo detectado pelo relógio do
  // dispositivo ou por buffer vazio no modo compartilhado).
  std::atomic<std::uint64_t> underruns{0};
  // O callback levou mais que um período.
  std::atomic<std::uint64_t> overloads{0};
  // A entrada faltou (o callback recebeu silêncio no lugar) ou transbordou
  // (amostras capturadas jogadas fora). A ida e volta é medida de novo.
  std::atomic<std::uint64_t> inputDropouts{0};
  // Carga do callback: tempo de processamento / duração do período, em %.
  std::atomic<float> loadPercent{0.0f};
  std::atomic<float> maxLoadPercent{0.0f};

  void reset() noexcept {
    callbacks = 0;
    underruns = 0;
    overloads = 0;
    inputDropouts = 0;
    loadPercent = 0.0f;
    maxLoadPercent = 0.0f;
  }
};

// A entrada de um callback, com tantas amostras quanto a saída.
struct AudioInputBlock {
  const float* const* channels = nullptr;  // planares; nullptr: sem entrada
  std::uint32_t count = 0;
  // Ida e volta, em amostras: da captura da primeira amostra de entrada deste
  // callback até a primeira amostra de saída dele sair do dispositivo, pelo
  // relógio do dispositivo. < 0: ainda não se sabe (entrada começando ou
  // depois de uma falha); a entrada não deve ser gravada.
  std::int64_t roundTrip = -1;
};

// Chamado pela thread de áudio. Sem alocar, travar, ler disco nem logar.
class IAudioCallback {
 public:
  virtual ~IAudioCallback() = default;
  // Thread de áudio, antes do primeiro process().
  virtual void audioStarting(const AudioStreamFormat& format) = 0;
  // outputs: canais planares de 32 bits, já zerados.
  virtual void process(const AudioInputBlock& input, float* const* outputs, std::uint32_t channels,
                       std::uint32_t frames) noexcept = 0;
  // Thread de áudio, depois do último process().
  virtual void audioStopped() = 0;
};

// Motivo pelo qual o dispositivo parou sozinho.
enum class DeviceEvent : std::uint8_t {
  None,
  DeviceLost,            // desconectado ou invalidado
  DefaultDeviceChanged,  // o padrão do sistema mudou (só quando deviceId está vazio)
  FormatChanged,         // a taxa ou o formato mudou no painel do Windows
};

class IAudioDevice {
 public:
  virtual ~IAudioDevice() = default;

  virtual bool open(const AudioDeviceConfig& config, std::string* error) = 0;
  virtual void close() = 0;
  virtual bool isOpen() const = 0;
  virtual bool start(IAudioCallback* callback, std::string* error) = 0;
  virtual void stop() = 0;
  virtual bool isRunning() const = 0;

  virtual AudioStreamFormat format() const = 0;
  virtual AudioLatency latency() const = 0;
  virtual AudioDeviceStats& stats() = 0;

  // Lido pela interface: um evento que exige reabrir o dispositivo.
  // Devolve e limpa o evento pendente.
  virtual DeviceEvent takeEvent() = 0;
};

// Callback (qualquer thread) quando takeEvent() passa a ter algo.
using DeviceEventNotify = void (*)(void* context);

std::vector<AudioDeviceInfo> listOutputDevices();
std::vector<AudioDeviceInfo> listInputDevices();
std::unique_ptr<IAudioDevice> createWasapiDevice(DeviceEventNotify notify, void* context);
std::unique_ptr<IAudioDevice> createKernelStreamingDevice(DeviceEventNotify notify, void* context);

// Avisa (qualquer thread) quando um dispositivo de saída entra, sai, muda de
// estado ou o padrão do sistema muda. Vale enquanto o objeto existir.
class DeviceWatcher {
 public:
  virtual ~DeviceWatcher() = default;
};
std::unique_ptr<DeviceWatcher> createDeviceWatcher(DeviceEventNotify notify, void* context);

}  // namespace naar::platform
