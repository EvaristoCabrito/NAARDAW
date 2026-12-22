// Plugins VST3 de teste do repositório (seção 15). Um só arquivo; o
// comportamento vem de NAAR_TP_KIND na compilação:
//
//   1 naar-params      1000 parâmetros; ecoa cada ponto de parâmetro na saída
//                      MIDI (CC) com o mesmo deslocamento; toca um seno nas notas;
//                      Note Expression de volume e afinação na nota que soa
//                      (INoteExpressionController, etapa 9)
//   2 naar-crash       acessa memória inválida depois de N blocos (parâmetro 1)
//   3 naar-hang        laço infinito depois de N blocos (parâmetro 1); o
//                      parâmetro 2 atrasa 30 ms o bloco N (0: nenhum)
//   4 naar-latency     atrasa o sinal em L amostras e informa L (parâmetro 1)
//   5 naar-nan         emite NaN quando o parâmetro 1 está ligado
//   6 naar-crash-scan  cai em IComponent::initialize (testa a varredura)
//   7 naar-hang-scan   trava em IComponent::initialize (testa a varredura)
//
// Todos têm o parâmetro 0 "Ganho" e um editor Win32 simples (menos 6 e 7):
// arrastar na barra de cima muda o ganho, na de baixo o parâmetro 1; clique
// direito pede ao host para aumentar a janela (IPlugFrame::resizeView).

#include <windows.h>

#include <base/source/fobject.h>
#include <base/source/fstreamer.h>
#include <pluginterfaces/base/ibstream.h>
#include <pluginterfaces/gui/iplugviewcontentscalesupport.h>
#include <pluginterfaces/vst/ivstevents.h>
#include <pluginterfaces/vst/ivstnoteexpression.h>
#include <pluginterfaces/vst/ivstparameterchanges.h>
#include <public.sdk/source/common/pluginview.h>
#include <public.sdk/source/main/pluginfactory.h>
#include <public.sdk/source/vst/vstaudioeffect.h>
#include <public.sdk/source/vst/vsteditcontroller.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <vector>

#ifndef NAAR_TP_KIND
#error NAAR_TP_KIND precisa ser definido
#endif

namespace naartest {

using namespace Steinberg;
using namespace Steinberg::Vst;

enum Kind : std::uint8_t { kParams = 1, kCrash, kHang, kLatency, kNan, kCrashScan, kHangScan };
constexpr int kKind = NAAR_TP_KIND;
constexpr int kParamCount = kKind == kParams ? 1000 : (kKind == kHang ? 3 : 2);
constexpr bool kHasEditor = kKind != kCrashScan && kKind != kHangScan;
constexpr int kMaxLatency = 10000;

const FUID kProcessorUID(0x4E414152, 0x54500000 | NAAR_TP_KIND, 0x50524F43, 0x00000001);
const FUID kControllerUID(0x4E414152, 0x54500000 | NAAR_TP_KIND, 0x4354524C, 0x00000001);

double defaultValue(int id) {
  if (id == 0) {
    return 1.0;  // ganho unitário
  }
  switch (kKind) {
    case kParams:
      return id == 1 ? 0.5 : 0.0;
    case kHang:
      return id == 1 ? 0.1 : 0.0;  // trava no 100º bloco; nenhum atrasado
    case kCrash:
    case kLatency:
      return 0.1;  // 100 blocos / 1000 amostras
    default:
      return 0.0;
  }
}

std::uint32_t latencyFromValue(double v) {
  return static_cast<std::uint32_t>(std::lround(std::clamp(v, 0.0, 1.0) * kMaxLatency));
}

// --- Processador -------------------------------------------------------------

class Processor final : public AudioEffect {
 public:
  Processor() {
    setControllerClass(kControllerUID);
    for (int i = 0; i < kParamCount; ++i) {
      values_[static_cast<std::size_t>(i)] = defaultValue(i);
    }
  }
  static FUnknown* create(void*) { return static_cast<IAudioProcessor*>(new Processor()); }

  tresult PLUGIN_API initialize(FUnknown* context) override {
    if constexpr (kKind == kCrashScan) {
      volatile int* invalid = nullptr;
      *invalid = 1;
    }
    if constexpr (kKind == kHangScan) {
      volatile bool forever = true;
      while (forever) {
      }
    }
    const tresult r = AudioEffect::initialize(context);
    if (r != kResultOk) {
      return r;
    }
    addAudioInput(STR16("Entrada"), SpeakerArr::kStereo);
    addAudioOutput(STR16("Saida"), SpeakerArr::kStereo);
    addEventInput(STR16("MIDI"), 16);
    if constexpr (kKind == kParams) {
      addEventOutput(STR16("Eco"), 16);
    }
    return kResultOk;
  }

  tresult PLUGIN_API setupProcessing(ProcessSetup& setup) override {
    sampleRate_ = setup.sampleRate;
    if constexpr (kKind == kLatency) {
      for (auto& line : delay_) {
        line.assign(static_cast<std::size_t>(kMaxLatency) +
                        static_cast<std::size_t>(setup.maxSamplesPerBlock) + 1,
                    0.0f);
      }
    }
    return AudioEffect::setupProcessing(setup);
  }

  tresult PLUGIN_API setActive(TBool state) override {
    blocks_ = 0;
    writePos_ = 0;
    for (auto& line : delay_) {
      std::fill(line.begin(), line.end(), 0.0f);
    }
    noteOn_ = false;
    return AudioEffect::setActive(state);
  }

  uint32 PLUGIN_API getLatencySamples() override {
    return kKind == kLatency ? latencyFromValue(values_[1]) : 0;
  }

  tresult PLUGIN_API process(ProcessData& data) override {
    readParams(data);
    readEvents(data);
    if (data.numSamples <= 0 || data.numOutputs == 0) {
      return kResultOk;  // só parâmetros (flush)
    }
    ++blocks_;
    const auto failAfter = static_cast<std::int64_t>(std::lround(values_[1] * 1000.0));
    if constexpr (kKind == kCrash) {
      if (failAfter > 0 && blocks_ >= failAfter) {
        volatile int* invalid = nullptr;
        *invalid = 1;
      }
    }
    if constexpr (kKind == kHang) {
      if (failAfter > 0 && blocks_ >= failAfter) {
        volatile bool forever = true;
        while (forever) {
        }
      }
      // O último parâmetro do naar-hang é o bloco que atrasa.
      const auto slowAt = static_cast<std::int64_t>(std::lround(values_.back() * 1000.0));
      if (slowAt > 0 && blocks_ == slowAt) {
        Sleep(30);
      }
    }

    const int frames = data.numSamples;
    AudioBusBuffers& out = data.outputs[0];
    const AudioBusBuffers* in = data.numInputs > 0 ? &data.inputs[0] : nullptr;
    const auto gain = static_cast<float>(values_[0]);
    const std::uint32_t latency = getLatencySamples();
    for (int32 c = 0; c < out.numChannels; ++c) {
      float* dst = out.channelBuffers32[c];
      const float* src = (in != nullptr && c < in->numChannels) ? in->channelBuffers32[c] : nullptr;
      for (int i = 0; i < frames; ++i) {
        dst[i] = src != nullptr ? src[i] * gain : 0.0f;
      }
      if constexpr (kKind == kLatency) {
        std::vector<float>& line = delay_[static_cast<std::size_t>(std::min(c, 1))];
        const std::size_t size = line.size();
        std::size_t w = writePos_;
        for (int i = 0; i < frames; ++i) {
          line[w] = dst[i];
          dst[i] = line[(w + size - latency) % size];
          w = (w + 1) % size;
        }
      }
      if constexpr (kKind == kNan) {
        if (values_[1] >= 0.5) {
          std::fill_n(dst, frames, std::numeric_limits<float>::quiet_NaN());
        }
      }
    }
    if constexpr (kKind == kLatency) {
      writePos_ = (writePos_ + static_cast<std::size_t>(frames)) % delay_[0].size();
    }
    if constexpr (kKind == kParams) {
      // Seno na última nota tocada, com o nível do parâmetro 1. As notas
      // começam e param na amostra exata do evento; a nota começa no pico
      // (cosseno), para a primeira amostra já ser diferente de zero.
      const auto level = static_cast<float>(values_[1] * 0.3 * values_[0]);
      std::size_t next = 0;
      for (int i = 0; i < frames; ++i) {
        while (next < pendingCount_ && pending_[next].offset <= i) {
          applyNote(pending_[next]);
          ++next;
        }
        if (!noteOn_) {
          continue;
        }
        const auto s = static_cast<float>(std::cos(phase_) * volume_) * level;
        phase_ += 2.0 * 3.14159265358979323846 * frequency_ / sampleRate_;
        for (int32 c = 0; c < out.numChannels; ++c) {
          out.channelBuffers32[c][i] += s;
        }
      }
      for (; next < pendingCount_; ++next) {
        applyNote(pending_[next]);
      }
      phase_ = std::fmod(phase_, 2.0 * 3.14159265358979323846);
    }
    out.silenceFlags = 0;
    return kResultOk;
  }

  tresult PLUGIN_API setState(IBStream* state) override {
    IBStreamer s(state, kLittleEndian);
    int32 count = 0;
    if (!s.readInt32(count)) {
      return kResultFalse;
    }
    for (int32 i = 0; i < count && i < kParamCount; ++i) {
      double v = 0.0;
      if (!s.readDouble(v)) {
        return kResultFalse;
      }
      values_[static_cast<std::size_t>(i)] = v;
    }
    return kResultOk;
  }

  tresult PLUGIN_API getState(IBStream* state) override {
    IBStreamer s(state, kLittleEndian);
    s.writeInt32(kParamCount);
    for (int i = 0; i < kParamCount; ++i) {
      s.writeDouble(values_[static_cast<std::size_t>(i)]);
    }
    return kResultOk;
  }

 private:
  void readParams(ProcessData& data) {
    IParameterChanges* changes = data.inputParameterChanges;
    if (changes == nullptr) {
      return;
    }
    const int32 count = changes->getParameterCount();
    for (int32 i = 0; i < count; ++i) {
      IParamValueQueue* q = changes->getParameterData(i);
      const ParamID id = q->getParameterId();
      const int32 points = q->getPointCount();
      for (int32 p = 0; p < points; ++p) {
        int32 offset = 0;
        ParamValue v = 0.0;
        if (q->getPoint(p, offset, v) != kResultTrue) {
          continue;
        }
        if (id < static_cast<ParamID>(kParamCount)) {
          values_[id] = v;
        }
        if constexpr (kKind == kParams) {
          if (data.outputEvents != nullptr) {
            Event e{};
            e.type = Event::kLegacyMIDICCOutEvent;
            e.sampleOffset = offset;
            e.midiCCOut.channel = static_cast<int8>(id / 128);
            e.midiCCOut.controlNumber = static_cast<uint8>(id % 128);
            e.midiCCOut.value = static_cast<int8>(std::lround(v * 127.0));
            data.outputEvents->addEvent(e);
          }
        }
      }
    }
  }

  // Nota ou expressão (expression >= 0: o typeId, value normalizado).
  struct PendingNote {
    int32 offset = 0;
    bool on = false;
    int16 pitch = 0;
    int32 noteId = -1;
    int32 expression = -1;
    double value = 0.0;
  };

  // Notas deste bloco, por deslocamento (aplicadas no laço de amostras).
  void readEvents(ProcessData& data) {
    pendingCount_ = 0;
    if (data.inputEvents == nullptr) {
      return;
    }
    const int32 count = data.inputEvents->getEventCount();
    for (int32 i = 0; i < count && pendingCount_ < pending_.size(); ++i) {
      Event e{};
      if (data.inputEvents->getEvent(i, e) != kResultOk) {
        continue;
      }
      PendingNote n;
      n.offset = e.sampleOffset;
      if (e.type == Event::kNoteOnEvent) {
        n.on = e.noteOn.velocity > 0.0f;
        n.pitch = e.noteOn.pitch;
        n.noteId = e.noteOn.noteId;
      } else if (e.type == Event::kNoteOffEvent) {
        n.pitch = e.noteOff.pitch;
      } else if (e.type == Event::kNoteExpressionValueEvent) {
        n.noteId = e.noteExpressionValue.noteId;
        n.expression = static_cast<int32>(e.noteExpressionValue.typeId);
        n.value = e.noteExpressionValue.value;
      } else {
        continue;
      }
      std::size_t j = pendingCount_++;
      while (j > 0 && pending_[j - 1].offset > n.offset) {
        pending_[j] = pending_[j - 1];
        --j;
      }
      pending_[j] = n;
    }
  }

  // Volume: 0,25 = 0 dB, ganho = 4 x valor. Afinação: 0,5 = nada, faixa de
  // ±120 semitons (as unidades da especificação VST3).
  void applyNote(const PendingNote& n) {
    if (n.expression >= 0) {
      if (!noteOn_ || n.noteId != noteId_) {
        return;
      }
      if (n.expression == kVolumeTypeID) {
        volume_ = 4.0 * n.value;
      } else if (n.expression == kTuningTypeID) {
        tuning_ = 240.0 * (n.value - 0.5);
        frequency_ = 440.0 * std::pow(2.0, (note_ - 69 + tuning_) / 12.0);
      }
    } else if (n.on) {
      noteOn_ = true;
      note_ = n.pitch;
      noteId_ = n.noteId;
      volume_ = 1.0;
      tuning_ = 0.0;
      frequency_ = 440.0 * std::pow(2.0, (n.pitch - 69) / 12.0);
      phase_ = 0.0;
    } else if (n.pitch == note_) {
      noteOn_ = false;
    }
  }

  std::array<PendingNote, 256> pending_{};
  std::size_t pendingCount_ = 0;

  std::array<double, kParamCount> values_{};
  double sampleRate_ = 48000.0;
  std::int64_t blocks_ = 0;
  std::array<std::vector<float>, 2> delay_;
  std::size_t writePos_ = 0;
  bool noteOn_ = false;
  int16 note_ = -1;
  int32 noteId_ = -1;
  double volume_ = 1.0;
  double tuning_ = 0.0;
  double frequency_ = 440.0;
  double phase_ = 0.0;
};

// --- Editor ------------------------------------------------------------------

class Controller;

class Editor final : public CPluginView, public IPlugViewContentScaleSupport {
 public:
  explicit Editor(Controller* controller);

  tresult PLUGIN_API isPlatformTypeSupported(FIDString type) override {
    return FIDStringsEqual(type, kPlatformTypeHWND) ? kResultTrue : kResultFalse;
  }
  tresult PLUGIN_API attached(void* parent, FIDString type) override;
  tresult PLUGIN_API removed() override;
  tresult PLUGIN_API onSize(ViewRect* newSize) override {
    CPluginView::onSize(newSize);
    if (hwnd_ != nullptr) {
      MoveWindow(hwnd_, 0, 0, rect.getWidth(), rect.getHeight(), TRUE);
    }
    return kResultTrue;
  }
  tresult PLUGIN_API canResize() override { return kResultTrue; }
  tresult PLUGIN_API checkSizeConstraint(ViewRect* r) override {
    const int minW = static_cast<int>(200 * scale_);
    const int minH = static_cast<int>(100 * scale_);
    if (r->getWidth() < minW) {
      r->right = r->left + minW;
    }
    if (r->getHeight() < minH) {
      r->bottom = r->top + minH;
    }
    return kResultTrue;
  }
  tresult PLUGIN_API setContentScaleFactor(ScaleFactor factor) override {
    if (factor > 0.0f && factor != scale_) {
      const float ratio = factor / scale_;
      scale_ = factor;
      ViewRect r(0, 0, static_cast<int32>(static_cast<float>(rect.getWidth()) * ratio),
                 static_cast<int32>(static_cast<float>(rect.getHeight()) * ratio));
      if (plugFrame && hwnd_ != nullptr) {
        plugFrame->resizeView(this, &r);
      } else {
        rect = r;
      }
    }
    return kResultTrue;
  }

  void refresh() {
    if (hwnd_ != nullptr) {
      InvalidateRect(hwnd_, nullptr, FALSE);
    }
  }

  OBJ_METHODS(Editor, CPluginView)
  DEFINE_INTERFACES
  DEF_INTERFACE(IPlugViewContentScaleSupport)
  END_DEFINE_INTERFACES(CPluginView)
  REFCOUNT_METHODS(CPluginView)

 private:
  static LRESULT CALLBACK wndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);
  void paint();
  void editAt(int x, int y, bool begin);

  Controller* controller_;
  HWND hwnd_ = nullptr;
  float scale_ = 1.0f;
  int dragging_ = -1;
};

// --- Controller --------------------------------------------------------------

// naar-params anuncia volume e afinação por nota; os outros, nada.
class Controller final : public EditController, public INoteExpressionController {
 public:
  OBJ_METHODS(Controller, EditController)
  DEFINE_INTERFACES
  DEF_INTERFACE(INoteExpressionController)
  END_DEFINE_INTERFACES(EditController)
  REFCOUNT_METHODS(EditController)

  int32 PLUGIN_API getNoteExpressionCount(int32 busIndex, int16 /*channel*/) override {
    return kKind == kParams && busIndex == 0 ? 2 : 0;
  }
  tresult PLUGIN_API getNoteExpressionInfo(int32 busIndex, int16 channel, int32 index,
                                           NoteExpressionTypeInfo& info) override {
    if (index < 0 || index >= getNoteExpressionCount(busIndex, channel)) {
      return kResultFalse;
    }
    info = NoteExpressionTypeInfo{};
    info.typeId = index == 0 ? kVolumeTypeID : kTuningTypeID;
    info.valueDesc.defaultValue = index == 0 ? 0.25 : 0.5;
    info.valueDesc.minimum = 0.0;
    info.valueDesc.maximum = 1.0;
    info.associatedParameterId = kNoParamId;
    info.flags = index == 1 ? NoteExpressionTypeInfo::kIsBipolar : 0;
    return kResultTrue;
  }
  tresult PLUGIN_API getNoteExpressionStringByValue(int32, int16, NoteExpressionTypeID,
                                                    NoteExpressionValue, String128) override {
    return kResultFalse;
  }
  tresult PLUGIN_API getNoteExpressionValueByString(int32, int16, NoteExpressionTypeID,
                                                    const TChar*, NoteExpressionValue&) override {
    return kResultFalse;
  }

  static FUnknown* create(void*) { return static_cast<IEditController*>(new Controller()); }

  tresult PLUGIN_API initialize(FUnknown* context) override {
    const tresult r = EditController::initialize(context);
    if (r != kResultOk) {
      return r;
    }
    parameters.addParameter(STR16("Ganho"), nullptr, 0, defaultValue(0),
                            ParameterInfo::kCanAutomate, 0);
    for (int id = 1; id < kParamCount; ++id) {
      wchar_t title[32];
      int steps = 0;
      if (kKind == kParams) {
        swprintf_s(title, id == 1 ? L"Tom" : L"P%d", id);
      } else if (kKind == kHang && id == 2) {
        swprintf_s(title, L"Bloco atrasado");
      } else if (kKind == kCrash || kKind == kHang) {
        swprintf_s(title, L"Blocos ate falhar");
      } else if (kKind == kLatency) {
        swprintf_s(title, L"Latencia");
      } else if (kKind == kNan) {
        swprintf_s(title, L"Emitir NaN");
        steps = 1;
      } else {
        swprintf_s(title, L"P%d", id);
      }
      parameters.addParameter(reinterpret_cast<const TChar*>(title), nullptr, steps,
                              defaultValue(id), ParameterInfo::kCanAutomate, id);
    }
    return kResultOk;
  }

  tresult PLUGIN_API setComponentState(IBStream* state) override {
    IBStreamer s(state, kLittleEndian);
    int32 count = 0;
    if (!s.readInt32(count)) {
      return kResultFalse;
    }
    for (int32 i = 0; i < count && i < kParamCount; ++i) {
      double v = 0.0;
      if (!s.readDouble(v)) {
        return kResultFalse;
      }
      EditController::setParamNormalized(static_cast<ParamID>(i), v);
    }
    if (editor_ != nullptr) {
      editor_->refresh();
    }
    return kResultOk;
  }

  // Estado próprio do controller: um marcador e a escala do editor.
  tresult PLUGIN_API getState(IBStream* state) override {
    IBStreamer s(state, kLittleEndian);
    s.writeInt32(0x4C52544E);  // "NTRL"
    s.writeInt32(uiCounter_);
    return kResultOk;
  }
  tresult PLUGIN_API setState(IBStream* state) override {
    IBStreamer s(state, kLittleEndian);
    int32 marker = 0;
    if (!s.readInt32(marker) || marker != 0x4C52544E || !s.readInt32(uiCounter_)) {
      return kResultFalse;
    }
    return kResultOk;
  }

  tresult PLUGIN_API setParamNormalized(ParamID tag, ParamValue value) override {
    const tresult r = EditController::setParamNormalized(tag, value);
    if (kKind == kLatency && tag == 1 && componentHandler) {
      componentHandler->restartComponent(kLatencyChanged);
    }
    if (editor_ != nullptr) {
      editor_->refresh();
    }
    return r;
  }

  IPlugView* PLUGIN_API createView(FIDString name) override {
    if (kHasEditor && FIDStringsEqual(name, ViewType::kEditor)) {
      return new Editor(this);
    }
    return nullptr;
  }

  void setEditor(Editor* e) { editor_ = e; }
  void editorEdited() { ++uiCounter_; }

 private:
  Editor* editor_ = nullptr;
  int32 uiCounter_ = 0;
};

// --- Editor (implementação) --------------------------------------------------

constexpr wchar_t kEditorClass[] = L"NaarTestPluginEditor";

Editor::Editor(Controller* controller) : controller_(controller) {
  rect = ViewRect(0, 0, 400, 160);
}

tresult PLUGIN_API Editor::attached(void* parent, FIDString type) {
  HINSTANCE instance = nullptr;
  GetModuleHandleExW(
      GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
      reinterpret_cast<LPCWSTR>(&Editor::wndProc), &instance);
  WNDCLASSEXW wc{};
  wc.cbSize = sizeof(wc);
  wc.style = CS_HREDRAW | CS_VREDRAW;
  wc.lpfnWndProc = &Editor::wndProc;
  wc.hInstance = instance;
  wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
  wc.lpszClassName = kEditorClass;
  RegisterClassExW(&wc);  // falha inofensiva se já registrada
  hwnd_ = CreateWindowExW(0, kEditorClass, L"", WS_CHILD | WS_VISIBLE, 0, 0, rect.getWidth(),
                          rect.getHeight(), static_cast<HWND>(parent), nullptr, instance, this);
  if (hwnd_ == nullptr) {
    return kResultFalse;
  }
  controller_->setEditor(this);
  return CPluginView::attached(parent, type);
}

tresult PLUGIN_API Editor::removed() {
  controller_->setEditor(nullptr);
  if (hwnd_ != nullptr) {
    DestroyWindow(hwnd_);
    hwnd_ = nullptr;
  }
  return CPluginView::removed();
}

LRESULT CALLBACK Editor::wndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
  if (msg == WM_NCCREATE) {
    auto* cs = reinterpret_cast<CREATESTRUCTW*>(lp);  // NOLINT(performance-no-int-to-ptr)
    SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(cs->lpCreateParams));
  }
  // NOLINTNEXTLINE(performance-no-int-to-ptr)
  auto* self = reinterpret_cast<Editor*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
  if (self == nullptr) {
    return DefWindowProcW(hwnd, msg, wp, lp);
  }
  switch (msg) {
    case WM_PAINT:
      self->paint();
      return 0;
    case WM_ERASEBKGND:
      return 1;
    case WM_LBUTTONDOWN:
      SetCapture(hwnd);
      self->editAt(static_cast<short>(LOWORD(lp)), static_cast<short>(HIWORD(lp)), true);
      return 0;
    case WM_MOUSEMOVE:
      if (self->dragging_ >= 0) {
        self->editAt(static_cast<short>(LOWORD(lp)), static_cast<short>(HIWORD(lp)), false);
      }
      return 0;
    case WM_LBUTTONUP:
      if (self->dragging_ >= 0) {
        self->controller_->endEdit(static_cast<ParamID>(self->dragging_));
        self->dragging_ = -1;
      }
      ReleaseCapture();
      return 0;
    case WM_RBUTTONUP:
      if (self->plugFrame) {
        ViewRect r(0, 0, self->rect.getWidth() + 50, self->rect.getHeight() + 20);
        self->plugFrame->resizeView(self, &r);
      }
      return 0;
    default:
      return DefWindowProcW(hwnd, msg, wp, lp);
  }
}

void Editor::editAt(int x, int y, bool begin) {
  RECT rc;
  GetClientRect(hwnd_, &rc);
  if (begin) {
    dragging_ = (kParamCount > 1 && y >= rc.bottom / 2) ? 1 : 0;
    controller_->beginEdit(static_cast<ParamID>(dragging_));
    controller_->editorEdited();
  }
  const double v = std::clamp(static_cast<double>(x) / std::max<LONG>(rc.right, 1), 0.0, 1.0);
  const auto id = static_cast<ParamID>(dragging_);
  controller_->setParamNormalized(id, v);
  controller_->performEdit(id, v);
}

void Editor::paint() {
  PAINTSTRUCT ps;
  HDC dc = BeginPaint(hwnd_, &ps);
  RECT rc;
  GetClientRect(hwnd_, &rc);
  HBRUSH bg = CreateSolidBrush(RGB(30, 30, 34));
  FillRect(dc, &rc, bg);
  DeleteObject(bg);
  const int rows = kParamCount > 1 ? 2 : 1;
  const int rowH = rc.bottom / rows;
  HBRUSH bar = CreateSolidBrush(RGB(214, 120, 40));
  SetBkMode(dc, TRANSPARENT);
  SetTextColor(dc, RGB(230, 230, 230));
  for (int r = 0; r < rows; ++r) {
    const double v = controller_->getParamNormalized(static_cast<ParamID>(r));
    RECT b{0, r * rowH + 4, static_cast<LONG>(rc.right * v), (r + 1) * rowH - 4};
    FillRect(dc, &b, bar);
    wchar_t text[64];
    swprintf_s(text, L"%s: %.3f", r == 0 ? L"Ganho" : L"Parametro 1", v);
    RECT t{8, r * rowH + 4, rc.right, (r + 1) * rowH - 4};
    DrawTextW(dc, text, -1, &t, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
  }
  DeleteObject(bar);
  EndPaint(hwnd_, &ps);
}

}  // namespace naartest

BEGIN_FACTORY("NAAR testes", "https://github.com/EvaristoCabrito/NAARDAW", "",
              PFactoryInfo::kUnicode)
DEF_CLASS2(INLINE_UID_FROM_FUID(naartest::kProcessorUID), PClassInfo::kManyInstances,
           kVstAudioEffectClass, NAAR_TP_NAME, Vst::kDistributable, NAAR_TP_SUBCATEGORIES, "1.0.0",
           kVstVersionString, naartest::Processor::create)
DEF_CLASS2(INLINE_UID_FROM_FUID(naartest::kControllerUID), PClassInfo::kManyInstances,
           kVstComponentControllerClass, NAAR_TP_NAME " Controller", 0, "", "1.0.0",
           kVstVersionString, naartest::Controller::create)
END_FACTORY
