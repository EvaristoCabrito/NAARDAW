#include "audio/test_track_engine.h"

#include <windows.h>

#include <algorithm>
#include <cmath>

#include "core/log.h"
#include "core/log_codes.h"

namespace naar::audio {

TestTrackEngine::TestTrackEngine() {
  prepare(48000.0, 1024);
}

void TestTrackEngine::prepare(double sampleRate, std::uint32_t maxBlock) {
  maxBlock_ = std::max<std::uint32_t>(maxBlock, 16);
  storage_.assign(static_cast<std::size_t>(maxBlock_) * 4, 0.0f);
  in_[0] = storage_.data();
  in_[1] = in_[0] + maxBlock_;
  out_[0] = in_[1] + maxBlock_;
  out_[1] = out_[0] + maxBlock_;
  eventStorage_.assign(kMaxEvents, plugins::PluginEvent{});
  events_.data = eventStorage_.data();
  events_.capacity = kMaxEvents;
  events_.count = 0;
  synth_.setSampleRate(sampleRate);
  transport_ = plugins::TransportInfo{};
  transport_.sampleRate = sampleRate;
}

void TestTrackEngine::setStreaming(bool streaming) {
  if (streaming) {
    audioFinished_.store(false);
    streaming_ = true;
  } else {
    streaming_ = false;
    applyCommands();  // a thread de áudio já terminou (stop() fez join)
  }
}

bool TestTrackEngine::uiOwnsCommands() const {
  return !streaming_ || audioFinished_.load(std::memory_order_acquire);
}

void TestTrackEngine::setPlugin(plugins::IPluginInstance* plugin) {
  ++requestedGeneration_;
  // Com 16 posições e a interface esperando a confirmação, a fila não enche.
  commands_.tryPush({plugin, requestedGeneration_});
  if (uiOwnsCommands()) {
    applyCommands();
  }
}

bool TestTrackEngine::detachPlugin() {
  setPlugin(nullptr);
  for (int i = 0; i < 2000; ++i) {
    if (appliedGeneration_.load(std::memory_order_acquire) == requestedGeneration_) {
      return true;
    }
    if (uiOwnsCommands()) {
      applyCommands();  // o dispositivo parou sozinho no meio da espera
      return true;
    }
    Sleep(1);
  }
  log::error("A thread de áudio não confirmou a retirada do plugin em 2 s");
  return false;
}

plugins::IPluginInstance* TestTrackEngine::takeRetired() {
  plugins::IPluginInstance* p = nullptr;
  return retired_.tryPop(p) ? p : nullptr;
}

void TestTrackEngine::noteOn(int note, float velocity) {
  notes_.tryPush({true, false, static_cast<std::uint8_t>(note), velocity});
}

void TestTrackEngine::noteOff(int note) {
  notes_.tryPush({false, false, static_cast<std::uint8_t>(note), 0.0f});
}

void TestTrackEngine::allNotesOff() {
  notes_.tryPush({false, true, 0, 0.0f});
}

TestTrackEngine::Meter TestTrackEngine::takePeaks() {
  return {peakLeft_.exchange(0.0f), peakRight_.exchange(0.0f)};
}

void TestTrackEngine::audioStarting(const platform::AudioStreamFormat&) {
  running_.store(true);
  applyCommands();
}

void TestTrackEngine::audioStopped() {
  applyCommands();
  running_.store(false);
  // Último acesso da thread de áudio ao motor: daqui em diante a interface
  // pode consumir os comandos.
  audioFinished_.store(true, std::memory_order_release);
}

void TestTrackEngine::applyCommands() noexcept {
  Command cmd;
  while (commands_.tryPop(cmd)) {
    if (plugin_ != cmd.plugin && plugin_ != nullptr) {
      retired_.tryPush(plugin_);
    }
    plugin_ = cmd.plugin;
    appliedGeneration_.store(cmd.generation, std::memory_order_release);
  }
}

void TestTrackEngine::process(float* const* outputs, std::uint32_t channels,
                              std::uint32_t frames) noexcept {
  applyCommands();
  std::uint32_t done = 0;
  while (done < frames) {
    const std::uint32_t n = std::min(frames - done, maxBlock_);
    float* sub[8] = {};
    const std::uint32_t ch = std::min<std::uint32_t>(channels, 8);
    for (std::uint32_t c = 0; c < ch; ++c) {
      sub[c] = outputs[c] + done;
    }
    processBlock(sub, ch, n);
    done += n;
  }
}

void TestTrackEngine::processBlock(float* const* outputs, std::uint32_t channels,
                                   std::uint32_t frames) noexcept {
  const bool instrument = plugin_ != nullptr && plugin_->description().isInstrument;
  events_.clear();
  NoteMsg msg;
  while (notes_.tryPop(msg)) {
    if (msg.allOff) {
      synth_.allNotesOff();
      for (int note = 0; note < 128; ++note) {
        events_.push(
            {plugins::PluginEvent::Type::NoteOff, 0, static_cast<std::uint8_t>(note), 0, 0.0f, -1});
      }
      continue;
    }
    if (msg.on) {
      synth_.noteOn(msg.note, msg.velocity);
    } else {
      synth_.noteOff(msg.note);
    }
    if (!events_.push(
            {msg.on ? plugins::PluginEvent::Type::NoteOn : plugins::PluginEvent::Type::NoteOff, 0,
             msg.note, 0, msg.velocity, -1})) {
      log::code(log::kCodeQueueFull, msg.note, 3);
    }
  }

  // Fonte: o sintetizador interno alimenta efeitos; instrumentos recebem silêncio.
  std::fill_n(in_[0], frames, 0.0f);
  synth_.render(in_[0], static_cast<int>(frames));
  if (instrument) {
    std::fill_n(in_[0], frames, 0.0f);
  }
  std::copy_n(in_[0], frames, in_[1]);

  if (plugin_ != nullptr) {
    plugins::ProcessBlock block;
    block.inputs = in_;
    block.numInputChannels = 2;
    block.outputs = out_;
    block.numOutputChannels = 2;
    block.numFrames = static_cast<int>(frames);
    block.inEvents = &events_;
    block.transport = &transport_;
    plugin_->process(block);
  } else {
    std::copy_n(in_[0], frames, out_[0]);
    std::copy_n(in_[1], frames, out_[1]);
  }
  transport_.samplePosition += frames;

  // NaN ou infinito: o bloco do canal é zerado (seção 5).
  for (int c = 0; c < 2; ++c) {
    for (std::uint32_t i = 0; i < frames; ++i) {
      if (!std::isfinite(out_[c][i])) {
        std::fill_n(out_[c], frames, 0.0f);
        nonFinite_.fetch_add(1, std::memory_order_relaxed);
        log::code(log::kCodePluginNonFinite, c, 0);
        break;
      }
    }
  }

  const float gain = gain_.load(std::memory_order_relaxed);
  float peaks[2] = {0.0f, 0.0f};
  for (std::uint32_t c = 0; c < channels; ++c) {
    const float* src = out_[std::min<std::uint32_t>(c, 1)];
    if (c >= 2) {
      continue;  // canais extras do dispositivo ficam em silêncio
    }
    float* dst = outputs[c];
    for (std::uint32_t i = 0; i < frames; ++i) {
      const float s = src[i] * gain;
      dst[i] = s;
      peaks[c] = std::max(peaks[c], std::fabs(s));
    }
  }
  if (peaks[0] > peakLeft_.load(std::memory_order_relaxed)) {
    peakLeft_.store(peaks[0], std::memory_order_relaxed);
  }
  if (peaks[1] > peakRight_.load(std::memory_order_relaxed)) {
    peakRight_.store(peaks[1], std::memory_order_relaxed);
  }
}

}  // namespace naar::audio
