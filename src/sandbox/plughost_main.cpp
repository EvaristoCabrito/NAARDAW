// naar-plughost.exe: hospeda um plugin isolado do NAAR (seção 6, "Isolamento").
//
//   naar-plughost.exe --name <base>
//
// <base> nomeia o pipe de controle, a memória compartilhada do áudio e os
// eventos "go" e "done" (sandbox/protocol.h), todos criados pelo NAAR antes de
// abrir este processo. Um plugin por processo: uma falha derruba só o slot dele.
//
// - Thread principal: pedidos do pipe, janelas (editor, timers do CLAP).
// - Thread de áudio (MMCSS "Pro Audio", prioridade crítica): espera "go",
//   processa o bloco da memória compartilhada e sinaliza "done".
// - Exceção não tratada: o processo termina na hora com o código da exceção,
//   que o NAAR lê como motivo da queda.

#include <windows.h>
#include <avrt.h>
#include <ole2.h>

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include "core/log.h"
#include "plugins/plugin_instance.h"
#include "sandbox/pipe_io.h"
#include "sandbox/protocol.h"
#include "ui/plugin_editor_window.h"

namespace {

using namespace naar;
using namespace naar::sandbox;

constexpr DWORD kReplyTimeoutMs = 30000;
constexpr int kExitOk = 0;
constexpr int kExitSetup = 2;
constexpr int kExitUsage = 64;

LONG WINAPI onUnhandled(EXCEPTION_POINTERS* info) {
  TerminateProcess(GetCurrentProcess(), info->ExceptionRecord->ExceptionCode);
  return EXCEPTION_EXECUTE_HANDLER;
}

class Listener final : public plugins::IPluginListener {
 public:
  void latencyChanged() override { flags_ |= kNotifyLatency; }
  void parametersChanged() override { flags_ |= kNotifyParameters; }
  void busesChanged() override { flags_ |= kNotifyBuses; }
  void restartRequested() override { flags_ |= kNotifyRestart; }
  void editorResizeRequested(plugins::EditorSize size) override {
    if (editor != nullptr) {
      editor->resizeToEditor(size);
    }
  }
  std::uint32_t take() { return flags_.exchange(0); }
  ui::PluginEditorWindow* editor = nullptr;

 private:
  std::atomic<std::uint32_t> flags_{0};
};

class PlugHost {
 public:
  bool open(const std::wstring& base);
  void run();
  void shutdown();
  bool crashed() const { return instance_ != nullptr && instance_->crashed(); }

 private:
  bool handle(Op op, Reader& in, Writer& out);
  void writeValues(Writer& out, bool all);
  std::vector<plugins::ParamInfo> paramInfos() const;
  void startAudio();
  void audioLoop();

  HANDLE pipe_ = INVALID_HANDLE_VALUE;
  HANDLE mapping_ = nullptr;
  AudioShared* shared_ = nullptr;
  HANDLE go_ = nullptr;
  HANDLE done_ = nullptr;
  HANDLE stopAudio_ = nullptr;
  std::thread audio_;

  std::unique_ptr<plugins::IPluginInstance> instance_;
  Listener listener_;
  std::unique_ptr<ui::PluginEditorWindow> editor_;
  std::vector<double> sent_;  // último valor enviado de cada parâmetro (por índice)
};

bool PlugHost::open(const std::wstring& base) {
  const std::wstring pipe = pipeName(base);
  for (int attempt = 0; attempt < 50; ++attempt) {
    pipe_ = CreateFileW(pipe.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING,
                        FILE_FLAG_OVERLAPPED, nullptr);
    if (pipe_ != INVALID_HANDLE_VALUE || GetLastError() != ERROR_PIPE_BUSY) {
      break;
    }
    WaitNamedPipeW(pipe.c_str(), 100);
  }
  if (pipe_ == INVALID_HANDLE_VALUE) {
    return false;
  }
  mapping_ = OpenFileMappingW(FILE_MAP_ALL_ACCESS, FALSE, sharedName(base).c_str());
  if (mapping_ == nullptr) {
    return false;
  }
  shared_ = static_cast<AudioShared*>(
      MapViewOfFile(mapping_, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(AudioShared)));
  go_ = OpenEventW(SYNCHRONIZE | EVENT_MODIFY_STATE, FALSE, goName(base).c_str());
  done_ = OpenEventW(SYNCHRONIZE | EVENT_MODIFY_STATE, FALSE, doneName(base).c_str());
  stopAudio_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);
  return shared_ != nullptr && go_ != nullptr && done_ != nullptr && stopAudio_ != nullptr;
}

void PlugHost::run() {
  std::uint32_t code = 0;
  std::vector<std::uint8_t> body;
  while (receiveMessage(pipe_, code, body, INFINITE, Pump::All)) {
    const auto op = static_cast<Op>(code);
    Reader in(body);
    Writer out;
    const bool ok = handle(op, in, out);
    const Status status = crashed() ? Status::Crashed : ok ? Status::Ok : Status::Failed;
    if (status == Status::Crashed) {
      out = Writer{};
      out.u32(instance_->crashCode());  // a resposta de um plugin caído é só o código
    }
    if (!sendMessage(pipe_, static_cast<std::uint32_t>(status), out.data(), kReplyTimeoutMs,
                     Pump::All) ||
        op == Op::Quit) {
      break;
    }
  }
}

std::vector<plugins::ParamInfo> PlugHost::paramInfos() const {
  std::vector<plugins::ParamInfo> params;
  params.reserve(instance_->paramCount());
  for (std::uint32_t i = 0; i < instance_->paramCount(); ++i) {
    params.push_back(instance_->paramInfo(i));
  }
  return params;
}

void PlugHost::writeValues(Writer& out, bool all) {
  const std::uint32_t count = instance_->paramCount();
  sent_.resize(count, -1.0);
  std::vector<std::pair<std::uint32_t, double>> changed;
  for (std::uint32_t i = 0; i < count; ++i) {
    const std::uint32_t id = instance_->paramInfo(i).id;
    const double v = instance_->paramValue(id);
    if (all || v != sent_[i]) {
      sent_[i] = v;
      changed.emplace_back(id, v);
    }
  }
  out.u32(static_cast<std::uint32_t>(changed.size()));
  for (const auto& [id, v] : changed) {
    out.u32(id);
    out.f64(v);
  }
}

bool PlugHost::handle(Op op, Reader& in, Writer& out) {
  if (op == Op::Hello) {
    out.u32(kProtocolVersion);
    out.u32(GetCurrentProcessId());
    return true;
  }
  if (op == Op::Quit) {
    return true;
  }
  if (op == Op::Load) {
    const plugins::PluginDescription d = readDescription(in);
    std::string error;
    if (instance_ == nullptr && in.ok()) {
      instance_ = plugins::createPluginInstance(d, &error);
    } else if (instance_ != nullptr) {
      error = "já há um plugin neste processo";
    }
    out.u8(instance_ != nullptr ? 1 : 0);
    out.str(error);
    if (instance_ == nullptr) {
      return false;
    }
    instance_->setListener(&listener_);
    write(out, instance_->description());
    write(out, instance_->busLayout());
    write(out, paramInfos());
    sent_.clear();
    writeValues(out, true);
    out.u32(instance_->latencySamples());
    out.u32(instance_->tailSamples());
    out.u8(instance_->hasEditor() ? 1 : 0);
    return true;
  }
  if (instance_ == nullptr) {
    return false;
  }
  switch (op) {
    case Op::Prepare: {
      const double rate = in.f64();
      const auto maxBlock = static_cast<int>(in.u32());
      const auto mode = static_cast<plugins::ProcessMode>(in.u8());
      const bool ok = in.ok() && maxBlock <= kMaxBlock && instance_->prepare(rate, maxBlock, mode);
      if (ok) {
        startAudio();
      }
      out.u8(ok ? 1 : 0);
      out.u32(instance_->latencySamples());
      out.u32(instance_->tailSamples());
      write(out, instance_->busLayout());
      return ok;
    }
    case Op::Release:
      instance_->release();
      return true;
    case Op::Reset:
      instance_->reset();
      return true;
    case Op::SetParam: {
      const std::uint32_t id = in.u32();
      const double v = in.f64();
      instance_->setParam(id, v);
      return in.ok();
    }
    case Op::ParamText: {
      const std::uint32_t id = in.u32();
      const double v = in.f64();
      out.str(instance_->paramText(id, v));
      return in.ok();
    }
    case Op::ParamInfos: {
      write(out, paramInfos());
      sent_.clear();
      writeValues(out, true);
      return true;
    }
    case Op::Idle: {
      instance_->idle();
      if (editor_ != nullptr && !editor_->isOpen()) {
        listener_.editor = nullptr;
        editor_.reset();  // o usuário fechou a janela
      }
      out.u32(instance_->crashed() ? instance_->crashCode() : 0);
      out.u64(instance_->lastEdit());
      out.u8(editor_ != nullptr ? 1 : 0);
      out.u32(listener_.take());
      out.u32(instance_->latencySamples());
      out.u32(instance_->tailSamples());
      // Thread da interface do plughost: o motor dele só processa quando o
      // pai manda um bloco, então o pedido vai ao pai.
      out.u8(instance_->takeProcessRequest() ? 1 : 0);
      writeValues(out, false);
      return true;
    }
    case Op::SaveState:
      out.bytes(instance_->saveState());
      return true;
    case Op::LoadState: {
      const std::vector<std::uint8_t> state = in.bytes();
      const bool ok = in.ok() && instance_->loadState(state);
      out.u8(ok ? 1 : 0);
      writeValues(out, false);
      return ok;
    }
    case Op::OpenEditor: {
      const auto owner = static_cast<std::uintptr_t>(in.u64());
      in.f32();  // a janela calcula a escala pelo monitor
      const std::string title = in.str();
      if (editor_ != nullptr) {
        SetForegroundWindow(editor_->hwnd());
        out.u8(1);
        return true;
      }
      editor_ = std::make_unique<ui::PluginEditorWindow>();
      listener_.editor = editor_.get();
      const bool ok = editor_->open(reinterpret_cast<HWND>(owner), instance_.get(),  // NOLINT
                                    title, {});
      if (!ok) {
        listener_.editor = nullptr;
        editor_.reset();
      }
      out.u8(ok ? 1 : 0);
      return ok;
    }
    case Op::CloseEditor:
      listener_.editor = nullptr;
      editor_.reset();
      return true;
    case Op::SetEditorScale:
      instance_->setEditorScale(in.f32());
      return true;
    default:
      return false;
  }
}

void PlugHost::startAudio() {
  if (!audio_.joinable()) {
    audio_ = std::thread([this] { audioLoop(); });
  }
}

void PlugHost::audioLoop() {
  log::setThreadName("plughost-audio");
  DWORD task = 0;
  HANDLE mmcss = AvSetMmThreadCharacteristicsW(L"Pro Audio", &task);
  if (mmcss != nullptr) {
    AvSetMmThreadPriority(mmcss, AVRT_PRIORITY_CRITICAL);
  }
  const float* inputs[kMaxChannels] = {};
  float* outputs[kMaxChannels] = {};
  HANDLE waits[2] = {go_, stopAudio_};
  for (;;) {
    if (WaitForMultipleObjects(2, waits, FALSE, INFINITE) != WAIT_OBJECT_0) {
      break;
    }
    AudioShared* s = shared_;
    const std::uint64_t request =
        std::atomic_ref<std::uint64_t>(s->request).load(std::memory_order_acquire);
    const int frames = static_cast<int>(std::min<std::uint32_t>(s->frames, kMaxBlock));
    const int numIn = static_cast<int>(std::min<std::uint32_t>(s->numInputs, kMaxChannels));
    const int numOut = static_cast<int>(std::min<std::uint32_t>(s->numOutputs, kMaxChannels));
    for (int c = 0; c < kMaxChannels; ++c) {
      inputs[c] = s->input[c];
      outputs[c] = s->output[c];
    }
    plugins::EventBuffer inEvents{s->inEvents, std::min(s->inEventCount, kMaxEvents), kMaxEvents};
    plugins::ParamChangeBuffer inParams{s->inParams, std::min(s->inParamCount, kMaxParamChanges),
                                        kMaxParamChanges};
    plugins::EventBuffer outEvents{s->outEvents, 0, kMaxEvents};
    plugins::ParamChangeBuffer outParams{s->outParams, 0, kMaxParamChanges};
    plugins::ProcessBlock block;
    block.inputs = inputs;
    block.numInputChannels = numIn;
    block.outputs = outputs;
    block.numOutputChannels = numOut;
    block.numFrames = frames;
    block.inEvents = &inEvents;
    block.outEvents = &outEvents;
    block.inParams = &inParams;
    block.outParams = &outParams;
    block.transport = s->hasTransport != 0 ? &s->transport : nullptr;
    instance_->process(block);
    s->outEventCount = outEvents.count;
    s->outParamCount = outParams.count;
    s->crashCode = instance_->crashed() ? instance_->crashCode() : 0;
    std::atomic_ref<std::uint64_t>(s->answered).store(request, std::memory_order_release);
    SetEvent(done_);
  }
  if (mmcss != nullptr) {
    AvRevertMmThreadCharacteristics(mmcss);
  }
}

void PlugHost::shutdown() {
  if (audio_.joinable()) {
    SetEvent(stopAudio_);
    audio_.join();
  }
  listener_.editor = nullptr;
  editor_.reset();
  if (instance_ != nullptr) {
    instance_->setListener(nullptr);
  }
  instance_.reset();
}

}  // namespace

int wmain(int argc, wchar_t** argv) {
  // Sem caixas de diálogo de erro: uma queda só encerra o processo.
  SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX | SEM_NOOPENFILEERRORBOX);
  _set_abort_behavior(0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);
  SetUnhandledExceptionFilter(&onUnhandled);

  std::wstring base;
  for (int i = 1; i + 1 < argc; ++i) {
    if (std::wstring(argv[i]) == L"--name") {
      base = argv[++i];
    }
  }
  if (base.empty()) {
    std::fputs("uso: naar-plughost.exe --name <base>\n", stderr);
    return kExitUsage;
  }
  // Plugins esperam OLE iniciado na thread principal, como no NAAR.
  OleInitialize(nullptr);
  auto* host = new PlugHost();  // vive até o fim do processo
  if (!host->open(base)) {
    return kExitSetup;
  }
  host->run();
  if (host->crashed()) {
    // O plugin está num estado inválido: sai sem destrutores nem DllMain.
    TerminateProcess(GetCurrentProcess(), kExitOk);
  }
  host->shutdown();
  OleUninitialize();
  return kExitOk;
}
