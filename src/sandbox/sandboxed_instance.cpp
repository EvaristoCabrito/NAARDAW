#include "sandbox/sandboxed_instance.h"

#include <windows.h>

#include <algorithm>
#include <atomic>
#include <cstring>
#include <format>
#include <unordered_map>
#include <vector>

#include "core/log.h"
#include "platform/win/paths.h"
#include "sandbox/pipe_io.h"
#include "sandbox/protocol.h"

namespace naar::sandbox {

namespace {

using plugins::BusLayout;
using plugins::EditorSize;
using plugins::ParamInfo;
using plugins::PluginDescription;
using plugins::ProcessBlock;
using plugins::ProcessMode;

constexpr DWORD kConnectTimeoutMs = 10000;
constexpr DWORD kLoadTimeoutMs = 15000;  // o mesmo limite da varredura
constexpr DWORD kCallTimeoutMs = 5000;
constexpr DWORD kEditorTimeoutMs = 10000;
constexpr DWORD kQuitTimeoutMs = 2000;

// Job que mata os plughosts se o NAAR fechar ou cair.
HANDLE plughostJob() {
  static HANDLE job = [] {
    HANDLE j = CreateJobObjectW(nullptr, nullptr);
    if (j != nullptr) {
      JOBOBJECT_EXTENDED_LIMIT_INFORMATION info{};
      info.BasicLimitInformation.LimitFlags =
          JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE | JOB_OBJECT_LIMIT_DIE_ON_UNHANDLED_EXCEPTION;
      SetInformationJobObject(j, JobObjectExtendedLimitInformation, &info, sizeof(info));
    }
    return j;
  }();
  return job;
}

std::wstring quote(const std::wstring& s) {
  return L"\"" + s + L"\"";
}

std::int64_t qpcFrequency() {
  static const std::int64_t f = [] {
    LARGE_INTEGER v;
    QueryPerformanceFrequency(&v);
    return v.QuadPart;
  }();
  return f;
}

std::int64_t qpcNow() noexcept {
  LARGE_INTEGER v;
  QueryPerformanceCounter(&v);
  return v.QuadPart;
}

class SandboxedInstance final : public plugins::IPluginInstance {
 public:
  explicit SandboxedInstance(PluginDescription description) : desc_(std::move(description)) {}
  ~SandboxedInstance() override;

  bool start(const std::filesystem::path& exe, std::string* error);

  const PluginDescription& description() const override { return desc_; }
  void setListener(plugins::IPluginListener* listener) override { listener_ = listener; }

  bool prepare(double sampleRate, int maxBlock, ProcessMode mode) override;
  void release() override;
  void reset() override;
  bool isPrepared() const override { return prepared_; }

  void process(ProcessBlock& block) noexcept override;

  BusLayout busLayout() const override { return layout_; }
  bool setBusLayout(const BusLayout&) override { return false; }

  std::uint32_t paramCount() const override { return static_cast<std::uint32_t>(params_.size()); }
  ParamInfo paramInfo(std::uint32_t index) const override {
    return index < params_.size() ? params_[index] : ParamInfo{};
  }
  double paramValue(std::uint32_t id) const override {
    const auto it = values_.find(id);
    return it != values_.end() ? it->second : 0.0;
  }
  std::string paramText(std::uint32_t id, double value) const override;
  void setParam(std::uint32_t id, double value) override;
  std::uint64_t lastEdit() const override { return lastEdit_.load(std::memory_order_relaxed); }
  bool takeProcessRequest() noexcept override {
    return processRequested_.exchange(false, std::memory_order_relaxed);
  }
  bool idle() override;

  std::vector<std::uint8_t> saveState() override;
  bool loadState(std::span<const std::uint8_t> state) override;

  std::uint32_t latencySamples() const override { return latency_; }
  std::uint32_t tailSamples() const override { return tail_; }

  bool hasEditor() const override { return hasEditor_; }
  bool editorInOwnWindow() const override { return true; }
  bool openEditor(void* ownerWindow, float contentScale) override;
  void closeEditor() override;
  bool editorOpen() const override { return editorOpen_; }
  EditorSize editorSize() const override { return {}; }
  bool editorResizable() const override { return false; }
  EditorSize constrainEditorSize(EditorSize proposed) override { return proposed; }
  void setEditorSize(EditorSize) override {}
  void setEditorScale(float contentScale) override;

  bool crashed() const override { return crashed_.load(std::memory_order_relaxed); }
  std::uint32_t crashCode() const override { return crashCode_.load(std::memory_order_relaxed); }

 private:
  // Pedido e resposta pelo pipe. Falhou (tempo, pipe quebrado): o plughost é
  // dado como perdido. Status::Crashed: o plugin falhou lá dentro.
  bool call(Op op, const Writer& request, std::vector<std::uint8_t>* reply, DWORD timeoutMs) const;
  void markCrashed(std::uint32_t code) const noexcept {
    if (!crashed_.exchange(true)) {
      crashCode_.store(code, std::memory_order_relaxed);
    }
  }
  std::uint32_t lostCode() const noexcept;
  void noteEdit(std::uint32_t id) {
    const std::uint64_t count = (lastEdit_.load(std::memory_order_relaxed) >> 32) + 1;
    lastEdit_.store((count << 32) | id, std::memory_order_relaxed);
  }
  void readValues(Reader& r);
  void zeroOutputs(ProcessBlock& block, int frames) noexcept {
    for (int c = 0; c < block.numOutputChannels; ++c) {
      std::fill_n(block.outputs[c], frames, 0.0f);
    }
  }

  PluginDescription desc_;
  plugins::IPluginListener* listener_ = nullptr;

  HANDLE process_ = nullptr;
  HANDLE pipe_ = INVALID_HANDLE_VALUE;
  HANDLE mapping_ = nullptr;
  AudioShared* shared_ = nullptr;
  HANDLE go_ = nullptr;
  HANDLE done_ = nullptr;
  HANDLE timer_ = nullptr;
  DWORD pid_ = 0;

  std::vector<ParamInfo> params_;
  std::unordered_map<std::uint32_t, double> values_;
  BusLayout layout_;
  std::uint32_t latency_ = 0;
  std::uint32_t tail_ = 0;
  std::atomic<std::uint64_t> lastEdit_{0};  // qualquer thread lê
  std::atomic<bool> processRequested_{false};
  bool killed_ = false;
  std::uint64_t remoteEdit_ = 0;
  bool editorOpen_ = false;
  bool hasEditor_ = false;

  bool prepared_ = false;
  ProcessMode mode_ = ProcessMode::Realtime;
  double sampleRate_ = 48000.0;
  int maxBlock_ = 0;
  // Áudio: só a thread de áudio mexe.
  std::uint64_t request_ = 0;
  bool late_ = false;
  std::int64_t lateSince_ = 0;
  std::int64_t hangTicks_ = 0;
  std::atomic<std::uint64_t> lateCount_{0};
  std::uint64_t lateLogged_ = 0;

  mutable std::atomic<bool> crashed_{false};
  mutable std::atomic<std::uint32_t> crashCode_{0};
};

bool SandboxedInstance::start(const std::filesystem::path& exe, std::string* error) {
  static std::atomic<std::uint32_t> counter{0};
  const std::wstring base = std::format(L"NAAR-sbx-{}-{}", GetCurrentProcessId(), ++counter);

  mapping_ = CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0,
                                static_cast<DWORD>(sizeof(AudioShared)), sharedName(base).c_str());
  if (mapping_ != nullptr) {
    shared_ = static_cast<AudioShared*>(
        MapViewOfFile(mapping_, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(AudioShared)));
  }
  go_ = CreateEventW(nullptr, FALSE, FALSE, goName(base).c_str());
  done_ = CreateEventW(nullptr, FALSE, FALSE, doneName(base).c_str());
  timer_ = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION,
                                  TIMER_ALL_ACCESS);
  if (timer_ == nullptr) {
    timer_ = CreateWaitableTimerExW(nullptr, nullptr, 0, TIMER_ALL_ACCESS);
  }
  pipe_ =
      CreateNamedPipeW(pipeName(base).c_str(),
                       PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED | FILE_FLAG_FIRST_PIPE_INSTANCE,
                       PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS,
                       1, 1 << 16, 1 << 16, 0, nullptr);
  if (shared_ == nullptr || go_ == nullptr || done_ == nullptr || timer_ == nullptr ||
      pipe_ == INVALID_HANDLE_VALUE) {
    *error = std::format("não foi possível criar a comunicação com o processo isolado ({})",
                         GetLastError());
    return false;
  }
  std::memset(static_cast<void*>(shared_), 0, sizeof(AudioShared));

  OVERLAPPED ov{};
  ov.hEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
  const BOOL connected = ConnectNamedPipe(pipe_, &ov);
  const DWORD connectError = connected != FALSE ? ERROR_SUCCESS : GetLastError();

  std::wstring cmd = quote(exe.wstring()) + L" --name " + quote(base);
  STARTUPINFOW si{};
  si.cb = sizeof(si);
  PROCESS_INFORMATION pi{};
  if (!CreateProcessW(exe.c_str(), cmd.data(), nullptr, nullptr, FALSE,
                      CREATE_NO_WINDOW | CREATE_SUSPENDED, nullptr, nullptr, &si, &pi)) {
    *error = std::format("não foi possível abrir {} ({})",
                         platform::toUtf8(exe.filename().wstring()), GetLastError());
    CancelIoEx(pipe_, &ov);
    CloseHandle(ov.hEvent);
    return false;
  }
  if (HANDLE job = plughostJob()) {
    AssignProcessToJobObject(job, pi.hProcess);
  }
  ResumeThread(pi.hThread);
  CloseHandle(pi.hThread);
  process_ = pi.hProcess;
  pid_ = pi.dwProcessId;

  // Espera o plughost se conectar (ou cair antes disso).
  bool ok = connectError == ERROR_PIPE_CONNECTED || connectError == ERROR_SUCCESS;
  if (!ok && connectError == ERROR_IO_PENDING) {
    HANDLE waits[2] = {ov.hEvent, process_};
    const DWORD r = WaitForMultipleObjects(2, waits, FALSE, kConnectTimeoutMs);
    if (r == WAIT_OBJECT_0) {
      DWORD ignored = 0;
      ok = GetOverlappedResult(pipe_, &ov, &ignored, FALSE) != FALSE;
    } else {
      CancelIoEx(pipe_, &ov);
      DWORD ignored = 0;
      GetOverlappedResult(pipe_, &ov, &ignored, TRUE);
    }
  }
  CloseHandle(ov.hEvent);
  if (!ok) {
    *error = "o processo isolado não se conectou";
    return false;
  }

  std::vector<std::uint8_t> reply;
  if (!call(Op::Hello, Writer{}, &reply, kCallTimeoutMs)) {
    *error = "o processo isolado não respondeu";
    return false;
  }
  Reader hello(reply);
  if (hello.u32() != kProtocolVersion) {
    *error = "versão do naar-plughost.exe diferente da do NAAR";
    return false;
  }

  Writer load;
  write(load, desc_);
  const bool loaded = call(Op::Load, load, &reply, kLoadTimeoutMs);
  Reader r(reply);
  const bool created = r.u8() != 0;
  const std::string loadError = r.str();
  if (!loaded || !created) {
    *error = !loadError.empty() ? loadError
             : crashed()        ? std::format("o plugin caiu ao carregar (0x{:08X})", crashCode())
                                : "o plugin não carregou no processo isolado";
    return false;
  }
  desc_ = readDescription(r);
  layout_ = readLayout(r);
  params_ = readParams(r);
  readValues(r);
  latency_ = r.u32();
  tail_ = r.u32();
  hasEditor_ = r.u8() != 0;
  if (!r.ok()) {
    *error = "resposta inválida do processo isolado";
    return false;
  }
  log::info("Plugin \"{}\" isolado no processo {}", desc_.name, pid_);
  return true;
}

SandboxedInstance::~SandboxedInstance() {
  if (process_ != nullptr) {
    if (!crashed() && pipe_ != INVALID_HANDLE_VALUE) {
      call(Op::Quit, Writer{}, nullptr, kQuitTimeoutMs);
    }
    if (WaitForSingleObject(process_, crashed() ? 0 : kQuitTimeoutMs) != WAIT_OBJECT_0) {
      TerminateProcess(process_, 1);
      WaitForSingleObject(process_, kQuitTimeoutMs);
    }
    CloseHandle(process_);
  }
  if (pipe_ != INVALID_HANDLE_VALUE) {
    CloseHandle(pipe_);
  }
  if (shared_ != nullptr) {
    UnmapViewOfFile(shared_);
  }
  for (HANDLE h : {mapping_, go_, done_, timer_}) {
    if (h != nullptr) {
      CloseHandle(h);
    }
  }
}

std::uint32_t SandboxedInstance::lostCode() const noexcept {
  DWORD code = 0;
  if (process_ != nullptr && WaitForSingleObject(process_, 0) == WAIT_OBJECT_0 &&
      GetExitCodeProcess(process_, &code) && code >= 0xC0000000u) {
    return code;  // exceção não tratada no plughost
  }
  return plugins::kCrashProcessLost;
}

bool SandboxedInstance::call(Op op, const Writer& request, std::vector<std::uint8_t>* reply,
                             DWORD timeoutMs) const {
  if (crashed() && op != Op::Hello) {
    return false;
  }
  std::uint32_t status = 0;
  std::vector<std::uint8_t> body;
  if (!sendMessage(pipe_, static_cast<std::uint32_t>(op), request.data(), timeoutMs,
                   Pump::SentOnly) ||
      !receiveMessage(pipe_, status, body, timeoutMs, Pump::SentOnly)) {
    const bool alive = WaitForSingleObject(process_, 0) == WAIT_TIMEOUT;
    markCrashed(alive ? plugins::kCrashHung : lostCode());
    log::error("Plugin isolado \"{}\": o processo {} {}", desc_.name, pid_,
               alive ? "parou de responder" : "fechou");
    return false;
  }
  if (static_cast<Status>(status) == Status::Crashed) {
    Reader r(body);
    const std::uint32_t code = r.u32();
    markCrashed(r.ok() && code != 0 ? code : plugins::kCrashProcessLost);
    return false;
  }
  if (reply != nullptr) {
    *reply = std::move(body);
  }
  return static_cast<Status>(status) == Status::Ok;
}

void SandboxedInstance::readValues(Reader& r) {
  const std::uint32_t n = r.u32();
  for (std::uint32_t i = 0; i < n && r.ok(); ++i) {
    const std::uint32_t id = r.u32();
    values_[id] = r.f64();
  }
}

bool SandboxedInstance::prepare(double sampleRate, int maxBlock, ProcessMode mode) {
  if (prepared_) {
    release();
  }
  if (crashed() || maxBlock <= 0 || maxBlock > kMaxBlock) {
    return false;
  }
  Writer w;
  w.f64(sampleRate);
  w.u32(static_cast<std::uint32_t>(maxBlock));
  w.u8(static_cast<std::uint8_t>(mode));
  std::vector<std::uint8_t> reply;
  if (!call(Op::Prepare, w, &reply, kLoadTimeoutMs)) {
    return false;
  }
  Reader r(reply);
  const bool ok = r.u8() != 0;
  latency_ = r.u32();
  tail_ = r.u32();
  BusLayout layout = readLayout(r);
  if (!ok || !r.ok()) {
    return false;
  }
  layout_ = std::move(layout);
  sampleRate_ = sampleRate;
  maxBlock_ = maxBlock;
  mode_ = mode;
  hangTicks_ = qpcFrequency() * kHangLimit.count() / 1000;
  request_ = std::atomic_ref<std::uint64_t>(shared_->answered).load(std::memory_order_acquire);
  std::atomic_ref<std::uint64_t>(shared_->request).store(request_, std::memory_order_release);
  late_ = false;
  prepared_ = true;
  return true;
}

void SandboxedInstance::release() {
  if (!prepared_) {
    return;
  }
  prepared_ = false;
  call(Op::Release, Writer{}, nullptr, kCallTimeoutMs);
}

void SandboxedInstance::reset() {
  if (prepared_) {
    call(Op::Reset, Writer{}, nullptr, kCallTimeoutMs);
  }
}

void SandboxedInstance::process(ProcessBlock& block) noexcept {
  const int frames = std::min(block.numFrames, maxBlock_);
  if (!prepared_ || crashed() || frames <= 0) {
    zeroOutputs(block, std::max(block.numFrames, 0));
    return;
  }
  AudioShared* s = shared_;
  std::atomic_ref<std::uint64_t> answered(s->answered);
  if (late_) {
    // O bloco anterior ainda não voltou: silêncio, sem esperar de novo.
    if (answered.load(std::memory_order_acquire) != request_) {
      if (qpcNow() - lateSince_ > hangTicks_) {
        markCrashed(plugins::kCrashHung);
      }
      zeroOutputs(block, block.numFrames);
      return;
    }
    late_ = false;  // voltou atrasado: segue normalmente a partir deste bloco
  }

  const int numIn = std::min(block.numInputChannels, kMaxChannels);
  const int numOut = std::min(block.numOutputChannels, kMaxChannels);
  for (int c = 0; c < numIn; ++c) {
    std::copy_n(block.inputs[c], frames, s->input[c]);
  }
  s->frames = static_cast<std::uint32_t>(frames);
  s->numInputs = static_cast<std::uint32_t>(numIn);
  s->numOutputs = static_cast<std::uint32_t>(std::max(numOut, 1));
  s->hasTransport = block.transport != nullptr ? 1 : 0;
  if (block.transport != nullptr) {
    s->transport = *block.transport;
  }
  s->inEventCount = 0;
  if (block.inEvents != nullptr) {
    s->inEventCount = std::min(block.inEvents->count, kMaxEvents);
    std::copy_n(block.inEvents->data, s->inEventCount, s->inEvents);
  }
  s->inParamCount = 0;
  if (block.inParams != nullptr) {
    s->inParamCount = std::min(block.inParams->count, kMaxParamChanges);
    std::copy_n(block.inParams->data, s->inParamCount, s->inParams);
  }
  ++request_;
  std::atomic_ref<std::uint64_t>(s->request).store(request_, std::memory_order_release);

  // Em tempo real, espera no máximo 2 blocos (relógio de alta resolução).
  // Exportando, o bloco tem de sair inteiro: espera até kHangLimit.
  const bool offline = mode_ == ProcessMode::Offline;
  LARGE_INTEGER due;
  due.QuadPart = offline ? -static_cast<LONGLONG>(kHangLimit.count()) * 10000
                         : -static_cast<LONGLONG>(2.0 * frames * 1e7 / sampleRate_);
  SetWaitableTimer(timer_, &due, 0, nullptr, nullptr, FALSE);
  SetEvent(go_);
  HANDLE waits[3] = {done_, process_, timer_};
  for (;;) {
    const DWORD r = WaitForMultipleObjects(3, waits, FALSE, INFINITE);
    if (r == WAIT_OBJECT_0) {
      if (answered.load(std::memory_order_acquire) == request_) {
        break;
      }
      continue;  // resposta atrasada de um bloco antigo
    }
    if (r == WAIT_OBJECT_0 + 1) {
      markCrashed(lostCode());
    } else if (offline) {
      markCrashed(plugins::kCrashHung);
    } else {
      late_ = true;
      lateSince_ = qpcNow();
      lateCount_.fetch_add(1, std::memory_order_relaxed);
    }
    zeroOutputs(block, block.numFrames);
    return;
  }
  CancelWaitableTimer(timer_);
  if (s->crashCode != 0) {
    markCrashed(s->crashCode);
    zeroOutputs(block, block.numFrames);
    return;
  }

  const int produced = static_cast<int>(s->numOutputs);
  for (int c = 0; c < block.numOutputChannels; ++c) {
    std::copy_n(s->output[std::min(c, produced - 1)], frames, block.outputs[c]);
    if (frames < block.numFrames) {
      std::fill(block.outputs[c] + frames, block.outputs[c] + block.numFrames, 0.0f);
    }
  }
  if (block.outEvents != nullptr) {
    const std::uint32_t n = std::min(s->outEventCount, kMaxEvents);
    for (std::uint32_t i = 0; i < n; ++i) {
      block.outEvents->push(s->outEvents[i]);
    }
  }
  if (block.outParams != nullptr) {
    const std::uint32_t n = std::min(s->outParamCount, kMaxParamChanges);
    for (std::uint32_t i = 0; i < n; ++i) {
      block.outParams->push(s->outParams[i]);
    }
  }
}

std::string SandboxedInstance::paramText(std::uint32_t id, double value) const {
  Writer w;
  w.u32(id);
  w.f64(value);
  std::vector<std::uint8_t> reply;
  if (!call(Op::ParamText, w, &reply, kCallTimeoutMs)) {
    return {};
  }
  Reader r(reply);
  return r.str();
}

void SandboxedInstance::setParam(std::uint32_t id, double value) {
  value = std::clamp(value, 0.0, 1.0);
  values_[id] = value;
  noteEdit(id);
  Writer w;
  w.u32(id);
  w.f64(value);
  call(Op::SetParam, w, nullptr, kCallTimeoutMs);
}

bool SandboxedInstance::idle() {
  if (crashed()) {
    // Travou ou caiu: encerra o processo (sem esperar) e não chama mais nada.
    if (!killed_ && process_ != nullptr && WaitForSingleObject(process_, 0) == WAIT_TIMEOUT) {
      killed_ = true;
      TerminateProcess(process_, plugins::kCrashHung);
      log::error("Plugin isolado \"{}\" encerrado (0x{:08X})", desc_.name, crashCode());
    }
    editorOpen_ = false;
    return false;
  }
  const std::uint64_t late = lateCount_.load(std::memory_order_relaxed);
  if (late != lateLogged_) {
    log::warn("Plugin isolado \"{}\": {} blocos sem resposta a tempo", desc_.name,
              late - lateLogged_);
    lateLogged_ = late;
  }
  std::vector<std::uint8_t> reply;
  if (!call(Op::Idle, Writer{}, &reply, kCallTimeoutMs)) {
    return true;  // caiu agora: quem chamou vê crashed()
  }
  Reader r(reply);
  const std::uint32_t remoteCrash = r.u32();
  const std::uint64_t remoteEdit = r.u64();
  const bool editorOpen = r.u8() != 0;
  const std::uint32_t notify = r.u32();
  latency_ = r.u32();
  tail_ = r.u32();
  if (r.u8() != 0) {
    processRequested_.store(true, std::memory_order_relaxed);
  }
  const std::size_t before = values_.size();
  const std::uint32_t changedCount = [&] {
    Reader peek = r;
    return peek.u32();
  }();
  readValues(r);
  bool changed = changedCount > 0 || values_.size() != before || editorOpen != editorOpen_;
  editorOpen_ = editorOpen;
  if (remoteCrash != 0) {
    markCrashed(remoteCrash);
    return true;
  }
  if (remoteEdit != remoteEdit_) {
    remoteEdit_ = remoteEdit;
    noteEdit(static_cast<std::uint32_t>(remoteEdit & 0xFFFFFFFFu));
  }
  if (notify != 0) {
    changed = true;
    if ((notify & kNotifyParameters) != 0) {
      if (call(Op::ParamInfos, Writer{}, &reply, kCallTimeoutMs)) {
        Reader p(reply);
        params_ = readParams(p);
        readValues(p);
      }
    }
    if (listener_ != nullptr) {
      if ((notify & kNotifyParameters) != 0) {
        listener_->parametersChanged();
      }
      if ((notify & kNotifyLatency) != 0) {
        listener_->latencyChanged();
      }
      if ((notify & kNotifyBuses) != 0) {
        listener_->busesChanged();
      }
      if ((notify & kNotifyRestart) != 0) {
        listener_->restartRequested();
      }
    }
  }
  return changed;
}

std::vector<std::uint8_t> SandboxedInstance::saveState() {
  std::vector<std::uint8_t> reply;
  if (!call(Op::SaveState, Writer{}, &reply, kLoadTimeoutMs)) {
    return {};
  }
  Reader r(reply);
  std::vector<std::uint8_t> state = r.bytes();
  return r.ok() ? state : std::vector<std::uint8_t>{};
}

bool SandboxedInstance::loadState(std::span<const std::uint8_t> state) {
  Writer w;
  w.bytes(state);
  std::vector<std::uint8_t> reply;
  const bool ok = call(Op::LoadState, w, &reply, kLoadTimeoutMs);
  Reader r(reply);
  const bool accepted = r.u8() != 0;
  readValues(r);
  return ok && accepted;
}

bool SandboxedInstance::openEditor(void* ownerWindow, float contentScale) {
  if (!hasEditor()) {
    return false;
  }
  Writer w;
  w.u64(reinterpret_cast<std::uintptr_t>(ownerWindow));
  w.f32(contentScale);
  w.str(desc_.name + " — NAAR (isolado)");
  std::vector<std::uint8_t> reply;
  if (!call(Op::OpenEditor, w, &reply, kEditorTimeoutMs)) {
    return false;
  }
  Reader r(reply);
  editorOpen_ = r.u8() != 0;
  return editorOpen_;
}

void SandboxedInstance::closeEditor() {
  if (editorOpen_) {
    editorOpen_ = false;
    call(Op::CloseEditor, Writer{}, nullptr, kCallTimeoutMs);
  }
}

void SandboxedInstance::setEditorScale(float contentScale) {
  Writer w;
  w.f32(contentScale);
  call(Op::SetEditorScale, w, nullptr, kCallTimeoutMs);
}

}  // namespace

std::filesystem::path defaultPlughostExe() {
  return platform::executablePath().parent_path() / L"naar-plughost.exe";
}

std::unique_ptr<plugins::IPluginInstance> createSandboxedInstance(
    const plugins::PluginDescription& description, const std::filesystem::path& plughostExe,
    std::string* error) {
  std::string scratch;
  if (error == nullptr) {
    error = &scratch;
  }
  auto instance = std::make_unique<SandboxedInstance>(description);
  if (!instance->start(plughostExe, error)) {
    log::error("Plugin \"{}\" não abriu isolado: {}", description.name, *error);
    return nullptr;
  }
  return instance;
}

}  // namespace naar::sandbox
