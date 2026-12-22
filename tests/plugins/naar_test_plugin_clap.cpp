// Plugins CLAP de teste do repositório (seção 15): os mesmos da versão VST3
// (naar_test_plugin.cpp), com a API C do CLAP. NAAR_TP_KIND escolhe o tipo:
//
//   1 naar-params      1000 parâmetros; ecoa cada evento de parâmetro na saída
//                      MIDI (CC) com o mesmo deslocamento; toca um seno nas notas;
//                      expressão de volume e afinação e modulação por nota do
//                      parâmetro 1 (o nível) na nota que soa (etapa 9)
//   2 naar-crash       acessa memória inválida depois de N blocos (parâmetro 1)
//   3 naar-hang        laço infinito depois de N blocos (parâmetro 1)
//   4 naar-latency     atrasa o sinal em L amostras e informa L (parâmetro 1);
//                      mudar L com o plugin ativo pede reinício ao host
//   5 naar-nan         emite NaN quando o parâmetro 1 está ligado
//   6 naar-crash-scan  cai em clap_plugin.init (testa a varredura)
//   7 naar-hang-scan   trava em clap_plugin.init (testa a varredura)
//
// O parâmetro 1 usa valores reais (blocos, amostras), para exercitar a
// conversão do host entre 0..1 e a faixa do CLAP. Todos (menos 6 e 7) têm um
// editor Win32 embutido: arrastar na barra de cima muda o ganho, na de baixo o
// parâmetro 1; clique direito pede ao host para aumentar a janela; um timer do
// host redesenha o editor.

#include <windows.h>

#include <clap/clap.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <memory>
#include <vector>

#ifndef NAAR_TP_KIND
#error NAAR_TP_KIND precisa ser definido
#endif

namespace naartest {

enum Kind : std::uint8_t { kParams = 1, kCrash, kHang, kLatency, kNan, kCrashScan, kHangScan };
constexpr int kKind = NAAR_TP_KIND;
constexpr std::uint32_t kParamCount = kKind == kParams ? 1000 : 2;
constexpr bool kHasEditor = kKind != kCrashScan && kKind != kHangScan;
constexpr int kMaxLatency = 10000;
constexpr wchar_t kEditorClass[] = L"NaarTestClapEditor";

struct Range {
  double min;
  double max;
  double def;
  bool stepped;
};

Range paramRange(std::uint32_t id) {
  if (id == 0) {
    return {0.0, 1.0, 1.0, false};  // ganho; 1 = unitário
  }
  switch (kKind) {
    case kParams:
      return {0.0, 1.0, id == 1 ? 0.5 : 0.0, false};
    case kCrash:
    case kHang:
      return {0.0, 1000.0, 100.0, true};  // blocos até falhar
    case kLatency:
      return {0.0, kMaxLatency, 1000.0, true};  // amostras
    case kNan:
      return {0.0, 1.0, 0.0, true};
    default:
      return {0.0, 1.0, 0.0, false};
  }
}

const char* const kInstrumentFeatures[] = {CLAP_PLUGIN_FEATURE_INSTRUMENT,
                                           CLAP_PLUGIN_FEATURE_SYNTHESIZER, nullptr};
const char* const kEffectFeatures[] = {CLAP_PLUGIN_FEATURE_AUDIO_EFFECT, nullptr};

const clap_plugin_descriptor_t kDescriptor{
    CLAP_VERSION,
    "org.naar.test." NAAR_TP_NAME,
    NAAR_TP_NAME,
    "NAAR testes",
    "https://github.com/EvaristoCabrito/NAARDAW",
    "",
    "",
    "1.0.0",
    "Plugin de teste do NAAR",
    kKind == kParams ? kInstrumentFeatures : kEffectFeatures};

class Plugin;

// --- Editor ----------------------------------------------------------------------

class Editor {
 public:
  explicit Editor(Plugin& p) : plugin_(p) {}
  ~Editor() { destroy(); }
  Editor(const Editor&) = delete;
  Editor& operator=(const Editor&) = delete;

  bool attach(HWND parent);
  void destroy() {
    if (hwnd_ != nullptr) {
      DestroyWindow(hwnd_);
      hwnd_ = nullptr;
    }
  }
  void show(bool visible) {
    if (hwnd_ != nullptr) {
      ShowWindow(hwnd_, visible ? SW_SHOW : SW_HIDE);
    }
  }
  void resize(std::uint32_t w, std::uint32_t h) {
    width_ = w;
    height_ = h;
    if (hwnd_ != nullptr) {
      MoveWindow(hwnd_, 0, 0, static_cast<int>(w), static_cast<int>(h), TRUE);
    }
  }
  void refresh() {
    if (hwnd_ != nullptr) {
      InvalidateRect(hwnd_, nullptr, FALSE);
    }
  }
  std::uint32_t width() const { return width_; }
  std::uint32_t height() const { return height_; }
  double scale = 1.0;

 private:
  static LRESULT CALLBACK wndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);
  void paint();
  void editAt(int x, int y, bool begin);

  Plugin& plugin_;
  HWND hwnd_ = nullptr;
  std::uint32_t width_ = 400;
  std::uint32_t height_ = 160;
  int dragging_ = -1;
};

// --- Plugin ----------------------------------------------------------------------

class Plugin {
 public:
  explicit Plugin(const clap_host_t* host) : host_(host) {
    plugin_.desc = &kDescriptor;
    plugin_.plugin_data = this;
    plugin_.init = [](const clap_plugin_t* p) { return self(p)->init(); };
    plugin_.destroy = [](const clap_plugin_t* p) { delete self(p); };
    plugin_.activate = [](const clap_plugin_t* p, double rate, uint32_t, uint32_t maxFrames) {
      return self(p)->activate(rate, maxFrames);
    };
    plugin_.deactivate = [](const clap_plugin_t* p) { self(p)->active_ = false; };
    plugin_.start_processing = [](const clap_plugin_t*) { return true; };
    plugin_.stop_processing = [](const clap_plugin_t*) {};
    plugin_.reset = [](const clap_plugin_t* p) { self(p)->clear(); };
    plugin_.process = [](const clap_plugin_t* p, const clap_process_t* process) {
      return self(p)->process(process);
    };
    plugin_.get_extension = [](const clap_plugin_t* p, const char* id) {
      return self(p)->extension(id);
    };
    plugin_.on_main_thread = [](const clap_plugin_t*) {};
    for (std::uint32_t i = 0; i < kParamCount; ++i) {
      values_[i].store(paramRange(i).def);
    }
  }

  const clap_plugin_t* api() const { return &plugin_; }
  double value(std::uint32_t id) const { return values_[id].load(std::memory_order_relaxed); }

  // Do editor (thread da interface): muda o valor e avisa o host.
  void editFromUi(std::uint32_t id, double plain) {
    values_[id].store(plain, std::memory_order_relaxed);
    uiDirty_[id].store(true, std::memory_order_release);
    if (hostParams_ != nullptr) {
      hostParams_->request_flush(host_);
    }
    if (kKind == kLatency && id == 1 && active_) {
      host_->request_restart(host_);
    }
  }
  bool requestResize(std::uint32_t w, std::uint32_t h) {
    return hostGui_ != nullptr && hostGui_->request_resize(host_, w, h);
  }

  Editor* editor() { return editor_.get(); }

 private:
  static Plugin* self(const clap_plugin_t* p) { return static_cast<Plugin*>(p->plugin_data); }

  bool init() {
    if constexpr (kKind == kCrashScan) {
      volatile int* invalid = nullptr;
      *invalid = 1;
    }
    if constexpr (kKind == kHangScan) {
      volatile bool forever = true;
      while (forever) {
      }
    }
    hostParams_ =
        static_cast<const clap_host_params_t*>(host_->get_extension(host_, CLAP_EXT_PARAMS));
    hostLatency_ =
        static_cast<const clap_host_latency_t*>(host_->get_extension(host_, CLAP_EXT_LATENCY));
    hostLog_ = static_cast<const clap_host_log_t*>(host_->get_extension(host_, CLAP_EXT_LOG));
    hostGui_ = static_cast<const clap_host_gui_t*>(host_->get_extension(host_, CLAP_EXT_GUI));
    hostTimer_ = static_cast<const clap_host_timer_support_t*>(
        host_->get_extension(host_, CLAP_EXT_TIMER_SUPPORT));
    hostThreads_ = static_cast<const clap_host_thread_check_t*>(
        host_->get_extension(host_, CLAP_EXT_THREAD_CHECK));
    return true;
  }

  bool activate(double rate, std::uint32_t maxFrames) {
    sampleRate_ = rate;
    const std::uint32_t latency = latencyFromValue();
    if (kKind == kLatency) {
      for (auto& line : delay_) {
        line.assign(static_cast<std::size_t>(kMaxLatency) + maxFrames + 1, 0.0f);
      }
      if (latency != activeLatency_ && hostLatency_ != nullptr) {
        activeLatency_ = latency;
        hostLatency_->changed(host_);
      }
    }
    activeLatency_ = latency;
    clear();
    active_ = true;
    if (hostLog_ != nullptr) {
      char msg[96];
      std::snprintf(msg, sizeof(msg), "ativado a %.0f Hz, latência %u", rate, activeLatency_);
      hostLog_->log(host_, CLAP_LOG_INFO, msg);
    }
    return true;
  }

  void clear() {
    blocks_ = 0;
    writePos_ = 0;
    for (auto& line : delay_) {
      std::fill(line.begin(), line.end(), 0.0f);
    }
    noteOn_ = false;
  }

  std::uint32_t latencyFromValue() const {
    return kKind == kLatency ? static_cast<std::uint32_t>(
                                   std::lround(std::clamp(value(1), 0.0, 1.0 * kMaxLatency)))
                             : 0;
  }

  void setValue(std::uint32_t id, double v) {
    if (id >= kParamCount) {
      return;
    }
    values_[id].store(v, std::memory_order_relaxed);
    if (kKind == kLatency && id == 1 && latencyFromValue() != activeLatency_ && active_) {
      host_->request_restart(host_);
    }
    if (editor_ != nullptr) {
      // Redesenho pelo timer do host: nada de chamar a janela daqui.
      editorDirty_.store(true, std::memory_order_relaxed);
    }
  }

  // Eventos de entrada: parâmetros (com eco em MIDI) e notas.
  void handleEvent(const clap_event_header_t* e, const clap_output_events_t* out) {
    if (e->space_id != CLAP_CORE_EVENT_SPACE_ID) {
      return;
    }
    if (e->type == CLAP_EVENT_PARAM_VALUE) {
      const auto* pv = reinterpret_cast<const clap_event_param_value_t*>(e);  // NOLINT
      setValue(pv->param_id, pv->value);
      if (kKind == kParams && out != nullptr && pv->param_id < kParamCount) {
        clap_event_midi_t m{};
        m.header.size = sizeof(m);
        m.header.time = e->time;
        m.header.space_id = CLAP_CORE_EVENT_SPACE_ID;
        m.header.type = CLAP_EVENT_MIDI;
        m.port_index = 0;
        m.data[0] = static_cast<std::uint8_t>(0xB0 | ((pv->param_id / 128) & 0x0F));
        m.data[1] = static_cast<std::uint8_t>(pv->param_id % 128);
        m.data[2] = static_cast<std::uint8_t>(std::lround(std::clamp(pv->value, 0.0, 1.0) * 127.0));
        out->try_push(out, &m.header);
      }
    } else if (e->type == CLAP_EVENT_NOTE_ON || e->type == CLAP_EVENT_NOTE_OFF) {
      const auto* n = reinterpret_cast<const clap_event_note_t*>(e);  // NOLINT
      applyNote(e->type == CLAP_EVENT_NOTE_ON && n->velocity > 0.0, n->key);
      if (e->type == CLAP_EVENT_NOTE_ON) {
        noteId_ = n->note_id;
      }
    } else if (e->type == CLAP_EVENT_NOTE_EXPRESSION) {
      const auto* x = reinterpret_cast<const clap_event_note_expression_t*>(e);  // NOLINT
      if (noteOn_ && x->note_id == noteId_) {
        if (x->expression_id == CLAP_NOTE_EXPRESSION_VOLUME) {
          volume_ = x->value;
        } else if (x->expression_id == CLAP_NOTE_EXPRESSION_TUNING) {
          frequency_ = 440.0 * std::pow(2.0, (note_ - 69 + x->value) / 12.0);
        }
      }
    } else if (e->type == CLAP_EVENT_PARAM_MOD) {
      const auto* m = reinterpret_cast<const clap_event_param_mod_t*>(e);  // NOLINT
      if (m->param_id == 1 && noteOn_ && m->note_id == noteId_) {
        levelMod_ = m->amount;
      }
    } else if (e->type == CLAP_EVENT_MIDI) {
      const auto* m = reinterpret_cast<const clap_event_midi_t*>(e);  // NOLINT
      const int status = m->data[0] & 0xF0;
      if (status == 0x90 || status == 0x80) {
        applyNote(status == 0x90 && m->data[2] > 0, m->data[1]);
      }
    }
  }

  void applyNote(bool on, int key) {
    if (on) {
      noteOn_ = true;
      note_ = key;
      volume_ = 1.0;
      levelMod_ = 0.0;
      frequency_ = 440.0 * std::pow(2.0, (key - 69) / 12.0);
      phase_ = 0.0;
    } else if (key == note_) {
      noteOn_ = false;
    }
  }

  // Edições do editor ainda não enviadas ao host.
  void sendUiEdits(const clap_output_events_t* out) {
    for (std::uint32_t id = 0; id < std::min<std::uint32_t>(kParamCount, 2); ++id) {
      if (!uiDirty_[id].exchange(false, std::memory_order_acquire)) {
        continue;
      }
      clap_event_param_value_t pv{};
      pv.header.size = sizeof(pv);
      pv.header.space_id = CLAP_CORE_EVENT_SPACE_ID;
      pv.header.type = CLAP_EVENT_PARAM_VALUE;
      pv.param_id = id;
      pv.note_id = -1;
      pv.port_index = -1;
      pv.channel = -1;
      pv.key = -1;
      pv.value = value(id);
      out->try_push(out, &pv.header);
    }
  }

  clap_process_status process(const clap_process_t* p) {
    if (hostThreads_ != nullptr && !hostThreads_->is_audio_thread(host_)) {
      threadViolations_.fetch_add(1, std::memory_order_relaxed);
    }
    sendUiEdits(p->out_events);
    ++blocks_;
    const auto failAfter = static_cast<std::int64_t>(std::lround(value(1)));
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
    }
    const std::uint32_t frames = p->frames_count;
    const std::uint32_t eventCount = p->in_events->size(p->in_events);
    std::uint32_t nextEvent = 0;
    const clap_audio_buffer_t& out = p->audio_outputs[0];
    const clap_audio_buffer_t* in = p->audio_inputs_count > 0 ? &p->audio_inputs[0] : nullptr;
    for (std::uint32_t i = 0; i < frames; ++i) {
      while (nextEvent < eventCount) {
        const clap_event_header_t* e = p->in_events->get(p->in_events, nextEvent);
        if (e->time > i) {
          break;
        }
        handleEvent(e, p->out_events);
        ++nextEvent;
      }
      const auto gain = static_cast<float>(value(0));
      float sine = 0.0f;
      if (kKind == kParams && noteOn_) {
        sine = static_cast<float>(std::cos(phase_) * volume_ * (value(1) + levelMod_) * 0.3 *
                                  value(0));
        phase_ += 2.0 * 3.14159265358979323846 * frequency_ / sampleRate_;
      }
      for (std::uint32_t c = 0; c < out.channel_count; ++c) {
        const float x = (in != nullptr && c < in->channel_count) ? in->data32[c][i] : 0.0f;
        float y = x * gain + sine;
        if constexpr (kKind == kLatency) {
          std::vector<float>& line = delay_[std::min<std::uint32_t>(c, 1)];
          const std::size_t size = line.size();
          line[(writePos_ + i) % size] = y;
          y = line[(writePos_ + i + size - activeLatency_) % size];
        }
        if constexpr (kKind == kNan) {
          if (value(1) >= 0.5) {
            y = std::numeric_limits<float>::quiet_NaN();
          }
        }
        out.data32[c][i] = y;
      }
    }
    for (; nextEvent < eventCount; ++nextEvent) {
      handleEvent(p->in_events->get(p->in_events, nextEvent), p->out_events);
    }
    if constexpr (kKind == kLatency) {
      writePos_ = (writePos_ + frames) % delay_[0].size();
    }
    phase_ = std::fmod(phase_, 2.0 * 3.14159265358979323846);
    return CLAP_PROCESS_CONTINUE;
  }

  const void* extension(const char* id);

  // --- Extensões ---
  static const clap_plugin_params_t kParamsExt;
  static const clap_plugin_state_t kStateExt;
  static const clap_plugin_latency_t kLatencyExt;
  static const clap_plugin_tail_t kTailExt;
  static const clap_plugin_audio_ports_t kAudioPortsExt;
  static const clap_plugin_note_ports_t kNotePortsExt;
  static const clap_plugin_gui_t kGuiExt;
  static const clap_plugin_timer_support_t kTimerExt;

  clap_plugin_t plugin_{};
  const clap_host_t* host_;
  const clap_host_params_t* hostParams_ = nullptr;
  const clap_host_latency_t* hostLatency_ = nullptr;
  const clap_host_log_t* hostLog_ = nullptr;
  const clap_host_gui_t* hostGui_ = nullptr;
  const clap_host_timer_support_t* hostTimer_ = nullptr;
  const clap_host_thread_check_t* hostThreads_ = nullptr;

  std::array<std::atomic<double>, kParamCount> values_{};
  std::array<std::atomic<bool>, 2> uiDirty_{};
  std::atomic<bool> editorDirty_{false};
  std::atomic<std::uint32_t> threadViolations_{0};
  double sampleRate_ = 48000.0;
  bool active_ = false;
  std::uint32_t activeLatency_ = 0;
  std::int64_t blocks_ = 0;
  std::array<std::vector<float>, 2> delay_;
  std::size_t writePos_ = 0;
  bool noteOn_ = false;
  int note_ = -1;
  std::int32_t noteId_ = -1;
  double volume_ = 1.0;    // CLAP_NOTE_EXPRESSION_VOLUME da nota
  double levelMod_ = 0.0;  // CLAP_EVENT_PARAM_MOD do parâmetro 1 na nota
  double frequency_ = 440.0;
  double phase_ = 0.0;
  std::unique_ptr<Editor> editor_;
  clap_id timer_ = CLAP_INVALID_ID;
};

const clap_plugin_params_t Plugin::kParamsExt{
    [](const clap_plugin_t*) { return kParamCount; },
    [](const clap_plugin_t*, uint32_t index, clap_param_info_t* info) {
      if (index >= kParamCount) {
        return false;
      }
      const Range r = paramRange(index);
      *info = clap_param_info_t{};
      info->id = index;
      info->flags = CLAP_PARAM_IS_AUTOMATABLE | (r.stepped ? CLAP_PARAM_IS_STEPPED : 0u);
      if (kKind == kParams && index == 1) {
        info->flags |= CLAP_PARAM_IS_MODULATABLE | CLAP_PARAM_IS_MODULATABLE_PER_NOTE_ID;
      }
      info->min_value = r.min;
      info->max_value = r.max;
      info->default_value = r.def;
      if (index == 0) {
        std::snprintf(info->name, sizeof(info->name), "Ganho");
      } else if (kKind == kParams) {
        std::snprintf(info->name, sizeof(info->name), index == 1 ? "Tom" : "P%u", index);
      } else if (kKind == kCrash || kKind == kHang) {
        std::snprintf(info->name, sizeof(info->name), "Blocos ate falhar");
      } else if (kKind == kLatency) {
        std::snprintf(info->name, sizeof(info->name), "Latencia");
      } else if (kKind == kNan) {
        std::snprintf(info->name, sizeof(info->name), "Emitir NaN");
      } else {
        std::snprintf(info->name, sizeof(info->name), "P%u", index);
      }
      return true;
    },
    [](const clap_plugin_t* p, clap_id id, double* value) {
      if (id >= kParamCount) {
        return false;
      }
      *value = self(p)->value(id);
      return true;
    },
    [](const clap_plugin_t*, clap_id id, double value, char* out, uint32_t size) {
      if (id >= kParamCount) {
        return false;
      }
      std::snprintf(out, size, paramRange(id).stepped ? "%.0f" : "%.3f", value);
      return true;
    },
    [](const clap_plugin_t*, clap_id, const char* text, double* value) {
      *value = std::atof(text);
      return true;
    },
    [](const clap_plugin_t* p, const clap_input_events_t* in, const clap_output_events_t* out) {
      Plugin* me = self(p);
      const std::uint32_t n = in->size(in);
      for (std::uint32_t i = 0; i < n; ++i) {
        me->handleEvent(in->get(in, i), out);
      }
      me->sendUiEdits(out);
    }};

const clap_plugin_state_t Plugin::kStateExt{
    [](const clap_plugin_t* p, const clap_ostream_t* stream) {
      const std::uint32_t count = kParamCount;
      if (stream->write(stream, &count, sizeof(count)) != sizeof(count)) {
        return false;
      }
      for (std::uint32_t i = 0; i < kParamCount; ++i) {
        const double v = self(p)->value(i);
        if (stream->write(stream, &v, sizeof(v)) != sizeof(v)) {
          return false;
        }
      }
      return true;
    },
    [](const clap_plugin_t* p, const clap_istream_t* stream) {
      std::uint32_t count = 0;
      if (stream->read(stream, &count, sizeof(count)) != sizeof(count)) {
        return false;
      }
      for (std::uint32_t i = 0; i < count && i < kParamCount; ++i) {
        double v = 0.0;
        if (stream->read(stream, &v, sizeof(v)) != sizeof(v)) {
          return false;
        }
        self(p)->setValue(i, v);
      }
      if (self(p)->editor_ != nullptr) {
        self(p)->editor_->refresh();
      }
      return true;
    }};

const clap_plugin_latency_t Plugin::kLatencyExt{
    [](const clap_plugin_t* p) { return self(p)->activeLatency_; }};

const clap_plugin_tail_t Plugin::kTailExt{
    [](const clap_plugin_t* p) { return self(p)->activeLatency_; }};

const clap_plugin_audio_ports_t Plugin::kAudioPortsExt{
    [](const clap_plugin_t*, bool) -> uint32_t { return 1; },
    [](const clap_plugin_t*, uint32_t index, bool isInput, clap_audio_port_info_t* info) {
      if (index != 0) {
        return false;
      }
      *info = clap_audio_port_info_t{};
      info->id = isInput ? 0 : 1;
      std::snprintf(info->name, sizeof(info->name), isInput ? "Entrada" : "Saida");
      info->flags = CLAP_AUDIO_PORT_IS_MAIN;
      info->channel_count = 2;
      info->port_type = CLAP_PORT_STEREO;
      info->in_place_pair = CLAP_INVALID_ID;
      return true;
    }};

const clap_plugin_note_ports_t Plugin::kNotePortsExt{
    [](const clap_plugin_t*, bool isInput) -> uint32_t {
      return isInput ? 1u : (kKind == kParams ? 1u : 0u);
    },
    [](const clap_plugin_t*, uint32_t index, bool isInput, clap_note_port_info_t* info) {
      if (index != 0 || (!isInput && kKind != kParams)) {
        return false;
      }
      *info = clap_note_port_info_t{};
      info->id = isInput ? 0 : 1;
      info->supported_dialects =
          isInput ? (CLAP_NOTE_DIALECT_CLAP | CLAP_NOTE_DIALECT_MIDI) : CLAP_NOTE_DIALECT_MIDI;
      info->preferred_dialect = isInput ? CLAP_NOTE_DIALECT_CLAP : CLAP_NOTE_DIALECT_MIDI;
      std::snprintf(info->name, sizeof(info->name), isInput ? "MIDI" : "Eco");
      return true;
    }};

const clap_plugin_gui_t Plugin::kGuiExt{
    [](const clap_plugin_t*, const char* api, bool floating) {
      return kHasEditor && !floating && std::strcmp(api, CLAP_WINDOW_API_WIN32) == 0;
    },
    [](const clap_plugin_t*, const char** api, bool* floating) {
      *api = CLAP_WINDOW_API_WIN32;
      *floating = false;
      return true;
    },
    [](const clap_plugin_t* p, const char* api, bool floating) {
      if (!kHasEditor || floating || std::strcmp(api, CLAP_WINDOW_API_WIN32) != 0) {
        return false;
      }
      Plugin* me = self(p);
      me->editor_ = std::make_unique<Editor>(*me);
      if (me->hostTimer_ != nullptr) {
        me->hostTimer_->register_timer(me->host_, 50, &me->timer_);
      }
      return true;
    },
    [](const clap_plugin_t* p) {
      Plugin* me = self(p);
      if (me->hostTimer_ != nullptr && me->timer_ != CLAP_INVALID_ID) {
        me->hostTimer_->unregister_timer(me->host_, me->timer_);
        me->timer_ = CLAP_INVALID_ID;
      }
      me->editor_.reset();
    },
    [](const clap_plugin_t* p, double scale) {
      Editor* e = self(p)->editor_.get();
      if (e == nullptr || scale <= 0.0) {
        return false;
      }
      const double ratio = scale / e->scale;
      e->scale = scale;
      e->resize(static_cast<std::uint32_t>(e->width() * ratio),
                static_cast<std::uint32_t>(e->height() * ratio));
      return true;
    },
    [](const clap_plugin_t* p, uint32_t* w, uint32_t* h) {
      Editor* e = self(p)->editor_.get();
      if (e == nullptr) {
        return false;
      }
      *w = e->width();
      *h = e->height();
      return true;
    },
    [](const clap_plugin_t*) { return true; },
    [](const clap_plugin_t*, clap_gui_resize_hints_t* hints) {
      *hints = clap_gui_resize_hints_t{};
      hints->can_resize_horizontally = true;
      hints->can_resize_vertically = true;
      return true;
    },
    [](const clap_plugin_t* p, uint32_t* w, uint32_t* h) {
      const double scale = self(p)->editor_ != nullptr ? self(p)->editor_->scale : 1.0;
      *w = std::max(*w, static_cast<uint32_t>(200 * scale));
      *h = std::max(*h, static_cast<uint32_t>(100 * scale));
      return true;
    },
    [](const clap_plugin_t* p, uint32_t w, uint32_t h) {
      Editor* e = self(p)->editor_.get();
      if (e == nullptr) {
        return false;
      }
      e->resize(w, h);
      return true;
    },
    [](const clap_plugin_t* p, const clap_window_t* window) {
      Editor* e = self(p)->editor_.get();
      return e != nullptr && window != nullptr && e->attach(static_cast<HWND>(window->win32));
    },
    [](const clap_plugin_t*, const clap_window_t*) { return false; },
    [](const clap_plugin_t*, const char*) {},
    [](const clap_plugin_t* p) {
      if (self(p)->editor_ != nullptr) {
        self(p)->editor_->show(true);
      }
      return true;
    },
    [](const clap_plugin_t* p) {
      if (self(p)->editor_ != nullptr) {
        self(p)->editor_->show(false);
      }
      return true;
    }};

const clap_plugin_timer_support_t Plugin::kTimerExt{[](const clap_plugin_t* p, clap_id) {
  Plugin* me = self(p);
  if (me->editor_ != nullptr && me->editorDirty_.exchange(false)) {
    me->editor_->refresh();
  }
}};

const void* Plugin::extension(const char* id) {
  if (std::strcmp(id, CLAP_EXT_PARAMS) == 0) {
    return &kParamsExt;
  }
  if (std::strcmp(id, CLAP_EXT_STATE) == 0) {
    return &kStateExt;
  }
  if (std::strcmp(id, CLAP_EXT_LATENCY) == 0) {
    return &kLatencyExt;
  }
  if (std::strcmp(id, CLAP_EXT_TAIL) == 0) {
    return &kTailExt;
  }
  if (std::strcmp(id, CLAP_EXT_AUDIO_PORTS) == 0) {
    return &kAudioPortsExt;
  }
  if (std::strcmp(id, CLAP_EXT_NOTE_PORTS) == 0) {
    return &kNotePortsExt;
  }
  if (kHasEditor && std::strcmp(id, CLAP_EXT_GUI) == 0) {
    return &kGuiExt;
  }
  if (kHasEditor && std::strcmp(id, CLAP_EXT_TIMER_SUPPORT) == 0) {
    return &kTimerExt;
  }
  return nullptr;
}

// --- Editor (implementação) ------------------------------------------------------

bool Editor::attach(HWND parent) {
  HINSTANCE instance = nullptr;
  GetModuleHandleExW(
      GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
      reinterpret_cast<LPCWSTR>(&Editor::wndProc), &instance);  // NOLINT
  WNDCLASSEXW wc{};
  wc.cbSize = sizeof(wc);
  wc.style = CS_HREDRAW | CS_VREDRAW;
  wc.lpfnWndProc = &Editor::wndProc;
  wc.hInstance = instance;
  wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
  wc.lpszClassName = kEditorClass;
  RegisterClassExW(&wc);  // falha inofensiva se já registrada
  hwnd_ = CreateWindowExW(0, kEditorClass, L"", WS_CHILD, 0, 0, static_cast<int>(width_),
                          static_cast<int>(height_), parent, nullptr, instance, this);
  return hwnd_ != nullptr;
}

LRESULT CALLBACK Editor::wndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
  if (msg == WM_NCCREATE) {
    auto* cs = reinterpret_cast<CREATESTRUCTW*>(lp);  // NOLINT
    SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(cs->lpCreateParams));
  }
  auto* self = reinterpret_cast<Editor*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));  // NOLINT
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
      self->dragging_ = -1;
      ReleaseCapture();
      return 0;
    case WM_RBUTTONUP: {
      const std::uint32_t w = self->width_ + 50;
      const std::uint32_t h = self->height_ + 20;
      if (self->plugin_.requestResize(w, h)) {
        self->resize(w, h);
      }
      return 0;
    }
    default:
      return DefWindowProcW(hwnd, msg, wp, lp);
  }
}

void Editor::editAt(int x, int y, bool begin) {
  RECT rc;
  GetClientRect(hwnd_, &rc);
  if (begin) {
    dragging_ = (kParamCount > 1 && y >= rc.bottom / 2) ? 1 : 0;
  }
  const double v = std::clamp(static_cast<double>(x) / std::max<LONG>(rc.right, 1), 0.0, 1.0);
  const auto id = static_cast<std::uint32_t>(dragging_);
  const Range r = paramRange(id);
  double plain = r.min + v * (r.max - r.min);
  if (r.stepped) {
    plain = std::round(plain);
  }
  plugin_.editFromUi(id, plain);
  refresh();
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
  HBRUSH bar = CreateSolidBrush(RGB(40, 140, 214));
  SetBkMode(dc, TRANSPARENT);
  SetTextColor(dc, RGB(230, 230, 230));
  for (int r = 0; r < rows; ++r) {
    const Range range = paramRange(static_cast<std::uint32_t>(r));
    const double plain = plugin_.value(static_cast<std::uint32_t>(r));
    const double v = range.max > range.min ? (plain - range.min) / (range.max - range.min) : 0.0;
    RECT b{0, r * rowH + 4, static_cast<LONG>(rc.right * v), (r + 1) * rowH - 4};
    FillRect(dc, &b, bar);
    wchar_t label[64];
    swprintf_s(label, L"%s: %.3f", r == 0 ? L"Ganho" : L"Parametro 1", plain);
    RECT t{8, r * rowH + 4, rc.right, (r + 1) * rowH - 4};
    DrawTextW(dc, label, -1, &t, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
  }
  DeleteObject(bar);
  EndPaint(hwnd_, &ps);
}

// --- Fábrica e entrada ---------------------------------------------------------------

const clap_plugin_factory_t kFactory{
    [](const clap_plugin_factory_t*) -> uint32_t { return 1; },
    [](const clap_plugin_factory_t*, uint32_t index) -> const clap_plugin_descriptor_t* {
      return index == 0 ? &kDescriptor : nullptr;
    },
    [](const clap_plugin_factory_t*, const clap_host_t* host,
       const char* id) -> const clap_plugin_t* {
      if (host == nullptr || id == nullptr || std::strcmp(id, kDescriptor.id) != 0) {
        return nullptr;
      }
      return (new Plugin(host))->api();
    }};

}  // namespace naartest

extern "C" {

CLAP_EXPORT const clap_plugin_entry_t clap_entry{
    CLAP_VERSION, [](const char*) { return true; }, []() {},
    [](const char* id) -> const void* {
      return std::strcmp(id, CLAP_PLUGIN_FACTORY_ID) == 0 ? &naartest::kFactory : nullptr;
    }};

}  // extern "C"
