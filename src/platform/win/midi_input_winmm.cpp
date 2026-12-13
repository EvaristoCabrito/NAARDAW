// Entradas MIDI pelo WinMM (D-053).

#include <windows.h>
#include <mmsystem.h>

#include <atomic>
#include <chrono>
#include <format>
#include <map>

#include "core/log.h"
#include "platform/midi_input.h"
#include "platform/win/paths.h"

namespace naar::platform {

struct MidiInputs::Port {
  std::string id;
  HMIDIIN handle = nullptr;
  MidiCallback callback = nullptr;
  void* context = nullptr;
  std::atomic<std::uint64_t> messages{0};
};

namespace {

struct Device {
  UINT index = 0;
  MidiInputInfo info;
};

std::vector<Device> enumerate() {
  std::vector<Device> out;
  std::map<std::string, int> seen;
  const UINT count = midiInGetNumDevs();
  for (UINT i = 0; i < count; ++i) {
    MIDIINCAPSW caps{};
    if (midiInGetDevCapsW(i, &caps, sizeof(caps)) != MMSYSERR_NOERROR) {
      continue;
    }
    Device d;
    d.index = i;
    d.info.name = toUtf8(caps.szPname);
    const int n = ++seen[d.info.name];
    d.info.id = n == 1 ? d.info.name : std::format("{} ({})", d.info.name, n);
    out.push_back(std::move(d));
  }
  return out;
}

std::string mmText(MMRESULT r) {
  wchar_t text[MAXERRORLENGTH] = {};
  if (midiInGetErrorTextW(r, text, MAXERRORLENGTH) == MMSYSERR_NOERROR) {
    return toUtf8(text);
  }
  return std::format("erro {} do WinMM", r);
}

// Thread do driver. Só mensagens curtas de canal (0x80..0xEF).
void CALLBACK onMidi(HMIDIIN, UINT msg, DWORD_PTR instance, DWORD_PTR param1, DWORD_PTR) {
  if (msg != MIM_DATA) {
    return;
  }
  const auto message = static_cast<std::uint32_t>(param1);
  const std::uint32_t status = message & 0xFF;
  if (status < 0x80 || status >= 0xF0) {
    return;
  }
  auto* port = reinterpret_cast<MidiInputs::Port*>(instance);  // NOLINT(performance-no-int-to-ptr)
  const std::int64_t now = std::chrono::duration_cast<std::chrono::nanoseconds>(
                               std::chrono::steady_clock::now().time_since_epoch())
                               .count();
  port->messages.fetch_add(1, std::memory_order_relaxed);
  port->callback(port->context, now, message);
}

}  // namespace

std::vector<MidiInputInfo> listMidiInputs() {
  std::vector<MidiInputInfo> out;
  for (Device& d : enumerate()) {
    out.push_back(std::move(d.info));
  }
  return out;
}

MidiInputs::MidiInputs() = default;

MidiInputs::~MidiInputs() {
  close();
}

std::vector<std::string> MidiInputs::open(const std::vector<std::string>& ids,
                                          MidiCallback callback, void* context) {
  close();
  std::vector<std::string> errors;
  const std::vector<Device> devices = enumerate();
  for (const std::string& id : ids) {
    const Device* found = nullptr;
    for (const Device& d : devices) {
      if (d.info.id == id) {
        found = &d;
      }
    }
    if (found == nullptr) {
      continue;  // desligado agora; volta quando aparecer
    }
    auto port = std::make_unique<Port>();
    port->id = id;
    port->callback = callback;
    port->context = context;
    MMRESULT r = midiInOpen(&port->handle, found->index, reinterpret_cast<DWORD_PTR>(&onMidi),
                            reinterpret_cast<DWORD_PTR>(port.get()), CALLBACK_FUNCTION);
    if (r == MMSYSERR_NOERROR) {
      r = midiInStart(port->handle);
      if (r != MMSYSERR_NOERROR) {
        midiInClose(port->handle);
      }
    }
    if (r != MMSYSERR_NOERROR) {
      errors.push_back(std::format("{}: {}", id, mmText(r)));
      log::warn("MIDI: \"{}\" não abriu: {}", id, mmText(r));
      continue;
    }
    log::info("MIDI: entrada \"{}\" aberta", id);
    ports_.push_back(std::move(port));
  }
  return errors;
}

void MidiInputs::close() {
  for (const auto& p : ports_) {
    // midiInReset devolve os buffers e para; midiInClose espera os callbacks.
    midiInStop(p->handle);
    midiInReset(p->handle);
    midiInClose(p->handle);
  }
  ports_.clear();
}

std::vector<MidiInputs::PortState> MidiInputs::ports() const {
  std::vector<PortState> out;
  out.reserve(ports_.size());
  for (const auto& p : ports_) {
    out.push_back({p->id, p->messages.load(std::memory_order_relaxed)});
  }
  return out;
}

}  // namespace naar::platform
