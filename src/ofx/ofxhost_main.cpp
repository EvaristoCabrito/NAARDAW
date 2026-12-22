// naar-ofxhost.exe: hospeda um efeito OFX isolado do NAAR (etapa 9, seção 6).
//
//   naar-ofxhost.exe --name <base>
//
// <base> nomeia o pipe de controle, que o NAAR cria antes de abrir este
// processo (ofx/isolated_protocol.h). Um efeito por processo: a cadeia de
// uma camada (Chain, Render, Purge) ou o editor do inspetor (Edit e os
// pedidos dele). As imagens de cada renderização vêm e voltam numa memória
// compartilhada que o NAAR cria; o nome dela vem no pedido.
//
// Exceção não tratada: o processo termina na hora com o código da exceção,
// que o NAAR lê como motivo da queda.

#include <windows.h>
#include <ole2.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

#include "ofx/host.h"
#include "ofx/isolated_protocol.h"
#include "platform/win/paths.h"
#include "sandbox/child_process.h"
#include "sandbox/pipe_io.h"

namespace {

using namespace naar;
using ofx::isolation::ImageSlot;
using ofx::isolation::Op;
using ofx::isolation::Status;
using sandbox::Reader;
using sandbox::Writer;

constexpr int kExitOk = 0;
constexpr int kExitSetup = 2;
constexpr int kExitUsage = 64;

LONG WINAPI onUnhandled(EXCEPTION_POINTERS* info) {
  TerminateProcess(GetCurrentProcess(), info->ExceptionRecord->ExceptionCode);
  return EXCEPTION_EXECUTE_HANDLER;
}

class OfxHostProcess {
 public:
  explicit OfxHostProcess(HANDLE pipe) : pipe_(pipe) {}
  ~OfxHostProcess() {
    chain_.reset();  // as instâncias antes da memória e do host
    editor_.reset();
    unmap();
    CloseHandle(pipe_);
  }
  OfxHostProcess(const OfxHostProcess&) = delete;
  OfxHostProcess& operator=(const OfxHostProcess&) = delete;

  void run() {
    std::uint32_t code = 0;
    std::vector<std::uint8_t> body;
    bool quit = false;
    while (!quit && sandbox::receiveMessage(pipe_, code, body, INFINITE, sandbox::Pump::All)) {
      const auto op = static_cast<Op>(code);
      Reader in(body);
      Writer out;
      std::string error;
      const bool ok = handle(op, in, out, &error) && in.ok();
      if (!ok) {
        out = Writer{};
        out.str(error.empty() ? "pedido inválido" : error);
      }
      const Status status = ok ? Status::Ok : Status::Failed;
      if (!sandbox::sendMessage(pipe_, static_cast<std::uint32_t>(status), out.data(), INFINITE,
                                sandbox::Pump::All)) {
        return;
      }
      quit = op == Op::Quit;
    }
  }

 private:
  bool handle(Op op, Reader& in, Writer& out, std::string* error) {
    switch (op) {
      case Op::Hello:
        out.u32(ofx::isolation::kProtocolVersion);
        return true;
      case Op::Chain:
        return createChain(in, error);
      case Op::Render:
        return render(in, error);
      case Op::Purge:
        if (chain_ != nullptr) {
          chain_->purge();
        }
        return true;
      case Op::Edit:
        return createEditor(in, out, error);
      case Op::Quit:
        return true;
      default:
        break;
    }
    if (editor_ == nullptr) {
      *error = "processo isolado sem editor";
      return false;
    }
    return editorRequest(op, in, out, error);
  }

  bool createChain(Reader& in, std::string* error) {
    video::EffectHost::Setup setup = ofx::isolation::readSetup(in);
    video::EffectRef effect = ofx::isolation::readEffect(in);
    effect.isolated = false;  // aqui ele roda no próprio processo
    effects_ = {std::move(effect)};
    setup.effects = effects_;
    chain_ = host_.create(setup, error);
    return chain_ != nullptr;
  }

  bool createEditor(Reader& in, Writer& out, std::string* error) {
    video::EffectRef effect = ofx::isolation::readEffect(in);
    effect.isolated = false;
    const auto context = static_cast<video::EffectHost::Context>(in.u8());
    const int width = in.i32();
    const int height = in.i32();
    Rational rate;
    rate.num = in.i64();
    rate.den = in.i64();
    const std::int64_t frames = in.i64();
    if (!in.ok()) {
      return false;
    }
    editor_ = host_.edit(effect, context, width, height, rate, frames, error);
    if (editor_ == nullptr) {
      return false;
    }
    out.i32(editor_->width());
    out.i32(editor_->height());
    writeState(out);
    return true;
  }

  void writeState(Writer& out) {
    ofx::isolation::write(out, editor_->values());
    ofx::isolation::write(out, editor_->params());
  }

  bool editorRequest(Op op, Reader& in, Writer& out, std::string* error) {
    switch (op) {
      case Op::Set: {
        const std::vector<video::ParamSetting> v = ofx::isolation::readSettings(in);
        const double time = in.f64();
        if (v.size() != 1 || !in.ok()) {
          return false;
        }
        editor_->set(v.front(), time);
        writeState(out);
        return true;
      }
      case Op::Press: {
        const std::string button = in.str();
        const double time = in.f64();
        if (!in.ok()) {
          return false;
        }
        editor_->press(button, time);
        writeState(out);
        return true;
      }
      case Op::Values:
        writeState(out);
        return true;
      case Op::Overlay: {
        const bool has = editor_->hasOverlay();
        out.u8(has ? 1 : 0);
        out.str(editor_->overlayError());
        return true;
      }
      case Op::DrawOverlay: {
        const double time = in.f64();
        const int w = in.i32();
        const int h = in.i32();
        std::vector<std::uint8_t> rgba;
        if (!in.ok() || !editor_->drawOverlay(time, w, h, &rgba, error)) {
          return false;
        }
        out.bytes(rgba);
        return true;
      }
      case Op::Pen: {
        const auto kind = static_cast<ofx::PenEvent>(in.u8());
        const double time = in.f64();
        const int w = in.i32();
        const int h = in.i32();
        const double x = in.f64();
        const double y = in.f64();
        out.u8(in.ok() && editor_->pen(kind, time, w, h, x, y) ? 1 : 0);
        return true;
      }
      case Op::Focus: {
        const bool gain = in.u8() != 0;
        const double time = in.f64();
        const int w = in.i32();
        const int h = in.i32();
        editor_->focus(gain, time, w, h);
        return true;
      }
      case Op::OverlayChanged:
        out.u8(editor_->overlayChanged() ? 1 : 0);
        return true;
      default:
        *error = "pedido desconhecido";
        return false;
    }
  }

  void unmap() {
    if (view_ != nullptr) {
      UnmapViewOfFile(view_);
      view_ = nullptr;
    }
    if (mapping_ != nullptr) {
      CloseHandle(mapping_);
      mapping_ = nullptr;
    }
    mappingName_.clear();
    capacity_ = 0;
  }

  bool map(const std::string& name, std::uint64_t capacity, std::string* error) {
    if (name == mappingName_ && capacity == capacity_) {
      return true;
    }
    unmap();
    mapping_ = OpenFileMappingW(FILE_MAP_ALL_ACCESS, FALSE, platform::fromUtf8(name).c_str());
    if (mapping_ != nullptr) {
      view_ = static_cast<std::uint8_t*>(
          MapViewOfFile(mapping_, FILE_MAP_ALL_ACCESS, 0, 0, static_cast<SIZE_T>(capacity)));
    }
    if (view_ == nullptr) {
      *error = "o processo isolado não abriu a memória das imagens";
      unmap();
      return false;
    }
    mappingName_ = name;
    capacity_ = capacity;
    return true;
  }

  bool fits(const ImageSlot& s) const {
    return s.width >= 0 && s.height >= 0 && s.offset <= capacity_ &&
           s.bytes() <= capacity_ - s.offset;
  }

  // A imagem da memória, ou nullptr se o pedido não trouxe.
  const video::CpuImage* load(const ImageSlot& s, video::CpuImage* image) const {
    if (s.width == 0 || s.height == 0) {
      return nullptr;
    }
    image->reshape(s.width, s.height);
    std::memcpy(image->pixels.data(), view_ + s.offset, s.bytes());
    return image;
  }

  bool render(Reader& in, std::string* error) {
    if (chain_ == nullptr) {
      *error = "processo isolado sem efeito";
      return false;
    }
    const std::string name = in.str();
    const std::uint64_t capacity = in.u64();
    video::EffectChain::Frame frame;
    frame.time = in.f64();
    frame.curveTime = in.i64();
    frame.renderScale = in.f64();
    frame.progress = in.f64();
    const ImageSlot a = ofx::isolation::readImageSlot(in);
    const ImageSlot b = ofx::isolation::readImageSlot(in);
    const ImageSlot o = ofx::isolation::readImageSlot(in);
    const std::uint32_t count = in.u32();
    if (!in.ok() || !map(name, capacity, error)) {
      return false;
    }
    extras_.resize(count);
    inputs_.clear();
    for (std::uint32_t i = 0; i < count && in.ok(); ++i) {
      video::EffectInputImage x;
      x.slot = in.u64();
      x.clip = in.str();
      const ImageSlot s = ofx::isolation::readImageSlot(in);
      if (!fits(s)) {
        return false;
      }
      x.image = load(s, &extras_[i]);
      inputs_.push_back(std::move(x));
    }
    if (!in.ok() || !fits(a) || !fits(b) || !fits(o) || o.width <= 0 || o.height <= 0) {
      *error = "imagens inválidas no pedido";
      return false;
    }
    frame.inputs = inputs_;
    out_.resize(o.width, o.height);
    if (!chain_->render(frame, load(a, &a_), load(b, &b_), &out_, error)) {
      return false;
    }
    std::memcpy(view_ + o.offset, out_.pixels.data(), o.bytes());
    return true;
  }

  HANDLE pipe_;
  ofx::Host host_;
  std::vector<video::EffectRef> effects_;
  std::unique_ptr<video::EffectChain> chain_;
  std::unique_ptr<ofx::Editor> editor_;

  HANDLE mapping_ = nullptr;
  std::uint8_t* view_ = nullptr;
  std::string mappingName_;
  std::uint64_t capacity_ = 0;
  video::CpuImage a_;
  video::CpuImage b_;
  video::CpuImage out_;
  std::vector<video::CpuImage> extras_;
  std::vector<video::EffectInputImage> inputs_;
};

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
    std::fputs("uso: naar-ofxhost.exe --name <base>\n", stderr);
    return kExitUsage;
  }
  const HANDLE pipe = sandbox::connectToParent(base);
  if (pipe == INVALID_HANDLE_VALUE) {
    return kExitSetup;
  }
  // Plugins esperam OLE iniciado na thread principal, como no NAAR.
  OleInitialize(nullptr);
  {
    OfxHostProcess host(pipe);
    host.run();
  }
  OleUninitialize();
  return kExitOk;
}
