#include "ofx/isolated.h"

#include <windows.h>

#include <algorithm>
#include <atomic>
#include <cstring>
#include <format>
#include <utility>

#include "core/log.h"
#include "ofx/isolated_protocol.h"
#include "platform/win/paths.h"
#include "sandbox/child_process.h"
#include "sandbox/pipe_io.h"

namespace naar::ofx {

namespace {

using isolation::ImageSlot;
using isolation::Op;
using isolation::Status;
using sandbox::Reader;
using sandbox::Writer;

constexpr DWORD kConnectTimeoutMs = 10000;
constexpr DWORD kLoadTimeoutMs = 15000;  // o mesmo limite da varredura
constexpr DWORD kCallTimeoutMs = 5000;
constexpr DWORD kQuitTimeoutMs = 2000;
constexpr std::uint64_t kAlign = 64;

std::uint64_t aligned(std::uint64_t n) {
  return (n + kAlign - 1) / kAlign * kAlign;
}

}  // namespace

std::filesystem::path defaultOfxHostExe() {
  return platform::executablePath().parent_path() / L"naar-ofxhost.exe";
}

// O naar-ofxhost.exe de um efeito: pedidos e respostas pelo pipe. Uma falha
// do pipe (tempo esgotado, processo fechado) perde o processo de vez.
class IsolatedProcess {
 public:
  explicit IsolatedProcess(std::string label) : label_(std::move(label)) {}
  ~IsolatedProcess() {
    if (child_.process != nullptr) {
      if (lost_.empty()) {
        // Sem memória para o pedido, o processo é encerrado logo abaixo.
        try {
          std::string ignored;
          call(Op::Quit, Writer{}, nullptr, kQuitTimeoutMs, &ignored);
        } catch (...) {  // NOLINT(bugprone-empty-catch)
        }
      }
      if (WaitForSingleObject(child_.process, lost_.empty() ? kQuitTimeoutMs : 0) !=
          WAIT_OBJECT_0) {
        TerminateProcess(child_.process, 1);
        WaitForSingleObject(child_.process, kQuitTimeoutMs);
      }
      CloseHandle(child_.process);
    }
    if (child_.pipe != INVALID_HANDLE_VALUE) {
      CloseHandle(child_.pipe);
    }
  }
  IsolatedProcess(const IsolatedProcess&) = delete;
  IsolatedProcess& operator=(const IsolatedProcess&) = delete;

  bool start(const std::filesystem::path& exe, std::string* error) {
    static std::atomic<std::uint32_t> counter{0};
    base_ = std::format(L"NAAR-ofx-{}-{}", GetCurrentProcessId(), ++counter);
    if (!sandbox::launchChild(exe, base_, kConnectTimeoutMs, &child_, error)) {
      lost_ = *error;
      return false;
    }
    std::vector<std::uint8_t> reply;
    if (!call(Op::Hello, Writer{}, &reply, kCallTimeoutMs, error)) {
      return false;
    }
    Reader r(reply);
    if (r.u32() != isolation::kProtocolVersion) {
      *error = "versão do naar-ofxhost.exe diferente da do NAAR";
      return false;
    }
    return true;
  }

  // false e *error: o plugin recusou (o processo segue) ou o processo se
  // perdeu (lost() diz por quê).
  bool call(Op op, const Writer& request, std::vector<std::uint8_t>* reply, DWORD timeoutMs,
            std::string* error) {
    if (!lost_.empty()) {
      *error = lost_;
      return false;
    }
    std::uint32_t status = 0;
    std::vector<std::uint8_t> body;
    const ULONGLONG start = GetTickCount64();
    if (!sandbox::sendMessage(child_.pipe, static_cast<std::uint32_t>(op), request.data(),
                              timeoutMs, sandbox::Pump::SentOnly) ||
        !sandbox::receiveMessage(child_.pipe, status, body, timeoutMs, sandbox::Pump::SentOnly)) {
      // O pipe quebrou antes do tempo: o processo está acabando (o pipe fecha
      // antes de o processo terminar de vez).
      if (GetTickCount64() - start < timeoutMs) {
        WaitForSingleObject(child_.process, kQuitTimeoutMs);
      }
      if (WaitForSingleObject(child_.process, 0) == WAIT_TIMEOUT) {
        // Vivo e sem resposta: travou. Encerra para não segurar memória e GPU.
        TerminateProcess(child_.process, 1);
        lost_ = std::format(
            "{}: o efeito parou de responder ({} ms); o processo isolado foi "
            "encerrado",
            label_, timeoutMs);
      } else if (const std::uint32_t code = sandbox::crashExitCode(child_.process); code != 0) {
        lost_ = std::format("{}: o efeito caiu no processo isolado (0x{:08X})", label_, code);
      } else {
        lost_ = std::format("{}: o processo isolado fechou", label_);
      }
      log::error("OFX isolado: {} (processo {})", lost_, child_.pid);
      *error = lost_;
      return false;
    }
    if (static_cast<Status>(status) != Status::Ok) {
      Reader r(body);
      *error = r.str();
      if (error->empty()) {
        *error = std::format("{}: o processo isolado recusou o pedido", label_);
      }
      return false;
    }
    if (reply != nullptr) {
      *reply = std::move(body);
    }
    return true;
  }

  const std::string& lost() const { return lost_; }
  const std::wstring& base() const { return base_; }

 private:
  std::string label_;
  std::wstring base_;
  sandbox::Child child_;
  std::string lost_;
};

// --- IsolatedStage ----------------------------------------------------------

std::unique_ptr<IsolatedStage> IsolatedStage::create(const IsolationOptions& options,
                                                     const video::EffectHost::Setup& setup,
                                                     std::string* error) {
  if (setup.effects.size() != 1) {
    *error = "o processo isolado recebe um efeito por vez";
    return nullptr;
  }
  std::unique_ptr<IsolatedStage> s(new IsolatedStage);  // NOLINT: construtor privado
  s->process_ = std::make_unique<IsolatedProcess>(setup.effects.front().pluginId);
  s->timeoutMs_ = options.renderTimeoutMs;
  if (!s->process_->start(options.exe, error)) {
    return nullptr;
  }
  Writer w;
  isolation::write(w, setup);
  isolation::write(w, setup.effects.front());
  if (!s->process_->call(Op::Chain, w, nullptr, kLoadTimeoutMs, error)) {
    return nullptr;
  }
  return s;
}

IsolatedStage::~IsolatedStage() {
  process_.reset();  // o processo solta a memória antes
  if (view_ != nullptr) {
    UnmapViewOfFile(view_);
  }
  if (mapping_ != nullptr) {
    CloseHandle(mapping_);
  }
}

bool IsolatedStage::reserve(std::uint64_t bytes, std::string* error) {
  if (bytes <= capacity_) {
    return true;
  }
  if (view_ != nullptr) {
    UnmapViewOfFile(view_);
    view_ = nullptr;
  }
  if (mapping_ != nullptr) {
    CloseHandle(mapping_);
    mapping_ = nullptr;
  }
  capacity_ = 0;
  // Com folga: a próxima imagem um pouco maior não troca a memória.
  const std::uint64_t size = aligned(bytes + bytes / 4);
  const std::wstring name = std::format(L"Local\\{}-img-{}", process_->base(), ++generation_);
  mapping_ =
      CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE,
                         static_cast<DWORD>(size >> 32), static_cast<DWORD>(size), name.c_str());
  if (mapping_ != nullptr) {
    view_ = static_cast<std::uint8_t*>(MapViewOfFile(mapping_, FILE_MAP_ALL_ACCESS, 0, 0, 0));
  }
  if (view_ == nullptr) {
    *error = std::format("memória compartilhada de {} MB para o efeito isolado ({})", size >> 20,
                         GetLastError());
    return false;
  }
  capacity_ = size;
  mappingName_ = platform::toUtf8(name);
  return true;
}

bool IsolatedStage::render(const video::EffectChain::Frame& frame, const video::CpuImage* from,
                           const video::CpuImage* to, video::CpuImage* out, std::string* error) {
  if (!process_->lost().empty()) {
    *error = process_->lost();
    return false;
  }
  // As imagens em sequência na memória: entrada, segunda entrada, extras, saída.
  std::uint64_t total = 0;
  const auto place = [&](const video::CpuImage* image) {
    ImageSlot s;
    if (image != nullptr && image->width > 0 && image->height > 0) {
      s.width = image->width;
      s.height = image->height;
      s.offset = total;
      total += aligned(s.bytes());
    }
    return s;
  };
  const ImageSlot a = place(from);
  const ImageSlot b = place(to);
  std::vector<ImageSlot> extras;
  extras.reserve(frame.inputs.size());
  for (const video::EffectInputImage& x : frame.inputs) {
    extras.push_back(place(x.image));
  }
  const ImageSlot o = place(out);
  if (o.width == 0) {
    *error = "efeito isolado sem imagem de saída";
    return false;
  }
  if (!reserve(total, error)) {
    return false;
  }
  const auto copyIn = [&](const ImageSlot& s, const video::CpuImage* image) {
    if (s.width > 0) {
      std::memcpy(view_ + s.offset, image->pixels.data(), static_cast<std::size_t>(s.bytes()));
    }
  };
  copyIn(a, from);
  copyIn(b, to);
  for (std::size_t i = 0; i < extras.size(); ++i) {
    copyIn(extras[i], frame.inputs[i].image);
  }

  Writer w;
  w.str(mappingName_);
  w.u64(capacity_);
  w.f64(frame.time);
  w.i64(frame.curveTime);
  w.f64(frame.renderScale);
  w.f64(frame.progress);
  isolation::write(w, a);
  isolation::write(w, b);
  isolation::write(w, o);
  w.u32(static_cast<std::uint32_t>(extras.size()));
  for (std::size_t i = 0; i < extras.size(); ++i) {
    w.u64(frame.inputs[i].slot);
    w.str(frame.inputs[i].clip);
    isolation::write(w, extras[i]);
  }
  if (!process_->call(Op::Render, w, nullptr, timeoutMs_, error)) {
    return false;
  }
  std::memcpy(out->pixels.data(), view_ + o.offset, static_cast<std::size_t>(o.bytes()));
  return true;
}

void IsolatedStage::purge() {
  std::string ignored;
  process_->call(Op::Purge, Writer{}, nullptr, kCallTimeoutMs, &ignored);
}

// --- IsolatedEditor ---------------------------------------------------------

std::unique_ptr<IsolatedEditor> IsolatedEditor::create(const IsolationOptions& options,
                                                       const video::EffectRef& effect,
                                                       video::EffectHost::Context context,
                                                       int width, int height, Rational rate,
                                                       std::int64_t frames, std::string* error) {
  std::unique_ptr<IsolatedEditor> ed(new IsolatedEditor);  // NOLINT: construtor privado
  ed->process_ = std::make_unique<IsolatedProcess>(effect.pluginId);
  if (!ed->process_->start(options.exe, error)) {
    return nullptr;
  }
  Writer w;
  isolation::write(w, effect);
  w.u8(static_cast<std::uint8_t>(context));
  w.i32(width);
  w.i32(height);
  w.i64(rate.num);
  w.i64(rate.den);
  w.i64(frames);
  std::vector<std::uint8_t> reply;
  if (!ed->process_->call(Op::Edit, w, &reply, kLoadTimeoutMs, error)) {
    return nullptr;
  }
  Reader r(reply);
  ed->width_ = r.i32();
  ed->height_ = r.i32();
  ed->values_ = isolation::readSettings(r);
  ed->params_ = isolation::readParams(r);
  if (!r.ok()) {
    *error = "resposta inválida do processo isolado";
    return nullptr;
  }
  return ed;
}

IsolatedEditor::~IsolatedEditor() = default;

const std::string& IsolatedEditor::lost() const {
  return process_->lost();
}

std::vector<video::ParamSetting> IsolatedEditor::settingsCall(Op op, const Writer& request) {
  std::vector<std::uint8_t> reply;
  std::string error;
  if (process_->call(op, request, &reply, kCallTimeoutMs, &error)) {
    Reader r(reply);
    std::vector<video::ParamSetting> values = isolation::readSettings(r);
    std::vector<ParamInfo> params = isolation::readParams(r);
    if (r.ok()) {
      values_ = std::move(values);
      params_ = std::move(params);
    }
  } else if (process_->lost().empty()) {
    log::warn("OFX isolado: {}", error);
  }
  return values_;
}

std::vector<video::ParamSetting> IsolatedEditor::set(const video::ParamSetting& value,
                                                     double time) {
  Writer w;
  isolation::write(w, std::vector<video::ParamSetting>{value});
  w.f64(time);
  return settingsCall(Op::Set, w);
}

std::vector<video::ParamSetting> IsolatedEditor::press(const std::string& button, double time) {
  Writer w;
  w.str(button);
  w.f64(time);
  return settingsCall(Op::Press, w);
}

std::vector<video::ParamSetting> IsolatedEditor::values() {
  return settingsCall(Op::Values, Writer{});
}

bool IsolatedEditor::hasOverlay(std::string* error) {
  if (!overlayAsked_ && process_->lost().empty()) {
    overlayAsked_ = true;
    std::vector<std::uint8_t> reply;
    if (process_->call(Op::Overlay, Writer{}, &reply, kLoadTimeoutMs, &overlayError_)) {
      Reader r(reply);
      overlay_ = r.u8() != 0;
      overlayError_ = r.str();
    }
  }
  *error = !process_->lost().empty() ? process_->lost() : overlayError_;
  return overlay_ && process_->lost().empty();
}

bool IsolatedEditor::drawOverlay(double time, int w, int h, std::vector<std::uint8_t>* rgba,
                                 std::string* error) {
  Writer req;
  req.f64(time);
  req.i32(w);
  req.i32(h);
  std::vector<std::uint8_t> reply;
  if (!process_->call(Op::DrawOverlay, req, &reply, kCallTimeoutMs, error)) {
    return false;
  }
  Reader r(reply);
  *rgba = r.bytes();
  if (!r.ok() || rgba->size() != static_cast<std::size_t>(w) * static_cast<std::size_t>(h) * 4) {
    *error = "resposta inválida do processo isolado";
    return false;
  }
  return true;
}

bool IsolatedEditor::pen(PenEvent kind, double time, int w, int h, double x, double y) {
  Writer req;
  req.u8(static_cast<std::uint8_t>(kind));
  req.f64(time);
  req.i32(w);
  req.i32(h);
  req.f64(x);
  req.f64(y);
  std::vector<std::uint8_t> reply;
  std::string error;
  if (!process_->call(Op::Pen, req, &reply, kCallTimeoutMs, &error)) {
    return false;
  }
  Reader r(reply);
  return r.u8() != 0;
}

void IsolatedEditor::focus(bool gain, double time, int w, int h) {
  Writer req;
  req.u8(gain ? 1 : 0);
  req.f64(time);
  req.i32(w);
  req.i32(h);
  std::string error;
  process_->call(Op::Focus, req, nullptr, kCallTimeoutMs, &error);
}

bool IsolatedEditor::overlayChanged() {
  std::vector<std::uint8_t> reply;
  std::string error;
  if (!process_->call(Op::OverlayChanged, Writer{}, &reply, kCallTimeoutMs, &error)) {
    return false;
  }
  Reader r(reply);
  return r.u8() != 0;
}

}  // namespace naar::ofx
