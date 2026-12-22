// Plugins LV2 de teste (etapa 9). Uma DLL, quatro plugins (lv2/naar-lv2-test.ttl):
//   0 urn:naar:test:lv2-gain   ganho estéreo, inversão, latência 17
//   1 urn:naar:test:lv2-synth  instrumento: degrau de nível × velocidade na
//                               amostra da nota; conta as notas (estado próprio)
//                               e lê o andamento do time:Position
//   2 urn:naar:test:lv2-needy  exige um recurso que nenhum host tem
//   3 urn:naar:test:lv2-crash  cai no primeiro run()

#include <lv2/atom/atom.h>
#include <lv2/atom/util.h>
#include <lv2/core/lv2.h>
#include <lv2/midi/midi.h>
#include <lv2/state/state.h>
#include <lv2/time/time.h>
#include <lv2/urid/urid.h>

#include <cstdint>
#include <cstring>

namespace {

// --- Ganho ---------------------------------------------------------------------

struct Gain {
  const float* in[2] = {};
  float* out[2] = {};
  const float* invert = nullptr;
  float* latency = nullptr;
  const float* gain = nullptr;
};

LV2_Handle gainInstantiate(const LV2_Descriptor*, double, const char*, const LV2_Feature* const*) {
  return new Gain();
}

void gainConnect(LV2_Handle h, uint32_t port, void* data) {
  auto* g = static_cast<Gain*>(h);
  switch (port) {
    case 0:
    case 1:
      g->in[port] = static_cast<const float*>(data);
      break;
    case 2:
    case 3:
      g->out[port - 2] = static_cast<float*>(data);
      break;
    case 4:
      g->invert = static_cast<const float*>(data);
      break;
    case 5:
      g->latency = static_cast<float*>(data);
      break;
    case 6:
      g->gain = static_cast<const float*>(data);
      break;
    default:
      break;
  }
}

void gainRun(LV2_Handle h, uint32_t frames) {
  auto* g = static_cast<Gain*>(h);
  const float k = *g->gain * (*g->invert > 0.5f ? -1.0f : 1.0f);
  for (int c = 0; c < 2; ++c) {
    for (uint32_t i = 0; i < frames; ++i) {
      g->out[c][i] = g->in[c][i] * k;
    }
  }
  if (g->latency != nullptr) {
    *g->latency = 17.0f;
  }
}

void gainCleanup(LV2_Handle h) {
  delete static_cast<Gain*>(h);
}

// Exigente e queda: uma entrada e uma saída.
struct Mono {
  const float* in = nullptr;
  float* out = nullptr;
};

LV2_Handle monoInstantiate(const LV2_Descriptor*, double, const char*, const LV2_Feature* const*) {
  return new Mono();
}

void monoConnect(LV2_Handle h, uint32_t port, void* data) {
  auto* m = static_cast<Mono*>(h);
  if (port == 0) {
    m->in = static_cast<const float*>(data);
  } else if (port == 1) {
    m->out = static_cast<float*>(data);
  }
}

void monoRun(LV2_Handle h, uint32_t frames) {
  auto* m = static_cast<Mono*>(h);
  std::memcpy(m->out, m->in, frames * sizeof(float));
}

void crashRun(LV2_Handle, uint32_t) {
  volatile int* p = nullptr;
  *p = 1;  // acesso a endereço nulo, de propósito
}

void monoCleanup(LV2_Handle h) {
  delete static_cast<Mono*>(h);
}

// --- Instrumento -------------------------------------------------------------------

struct Synth {
  const LV2_Atom_Sequence* events = nullptr;
  float* out[2] = {};
  const float* level = nullptr;
  float* notes = nullptr;
  float* bpm = nullptr;
  LV2_URID midiEvent = 0;
  LV2_URID atomObject = 0;
  LV2_URID atomBlank = 0;
  LV2_URID atomFloat = 0;
  LV2_URID atomInt = 0;
  LV2_URID timePosition = 0;
  LV2_URID beatsPerMinute = 0;
  LV2_URID notesKey = 0;
  bool held = false;
  float velocity = 0.0f;
  int32_t count = 0;
  float tempo = 0.0f;
};

LV2_Handle synthInstantiate(const LV2_Descriptor*, double, const char*,
                            const LV2_Feature* const* features) {
  const LV2_URID_Map* map = nullptr;
  for (int i = 0; features != nullptr && features[i] != nullptr; ++i) {
    if (std::strcmp(features[i]->URI, LV2_URID__map) == 0) {
      map = static_cast<const LV2_URID_Map*>(features[i]->data);
    }
  }
  if (map == nullptr) {
    return nullptr;
  }
  auto* s = new Synth();
  s->midiEvent = map->map(map->handle, LV2_MIDI__MidiEvent);
  s->atomObject = map->map(map->handle, LV2_ATOM__Object);
  s->atomBlank = map->map(map->handle, LV2_ATOM__Blank);
  s->atomFloat = map->map(map->handle, LV2_ATOM__Float);
  s->atomInt = map->map(map->handle, LV2_ATOM__Int);
  s->timePosition = map->map(map->handle, LV2_TIME__Position);
  s->beatsPerMinute = map->map(map->handle, LV2_TIME__beatsPerMinute);
  s->notesKey = map->map(map->handle, "urn:naar:test#notes");
  return s;
}

void synthConnect(LV2_Handle h, uint32_t port, void* data) {
  auto* s = static_cast<Synth*>(h);
  switch (port) {
    case 0:
      s->events = static_cast<const LV2_Atom_Sequence*>(data);
      break;
    case 1:
    case 2:
      s->out[port - 1] = static_cast<float*>(data);
      break;
    case 3:
      s->level = static_cast<const float*>(data);
      break;
    case 4:
      s->notes = static_cast<float*>(data);
      break;
    case 5:
      s->bpm = static_cast<float*>(data);
      break;
    default:
      break;
  }
}

void synthFill(Synth* s, uint32_t from, uint32_t to) {
  const float v = s->held ? *s->level * s->velocity : 0.0f;
  for (int c = 0; c < 2; ++c) {
    for (uint32_t i = from; i < to; ++i) {
      s->out[c][i] = v;
    }
  }
}

void synthRun(LV2_Handle h, uint32_t frames) {
  auto* s = static_cast<Synth*>(h);
  uint32_t pos = 0;
  LV2_ATOM_SEQUENCE_FOREACH(s->events, ev) {
    uint32_t t = static_cast<uint32_t>(ev->time.frames);
    if (t > frames) {
      t = frames;
    }
    if (t > pos) {
      synthFill(s, pos, t);
      pos = t;
    }
    if (ev->body.type == s->midiEvent) {
      const auto* m = reinterpret_cast<const uint8_t*>(ev + 1);
      const uint8_t status = m[0] & 0xF0;
      if (status == 0x90 && m[2] > 0) {
        s->held = true;
        s->velocity = static_cast<float>(m[2]) / 127.0f;
        ++s->count;
      } else if (status == 0x80 || status == 0x90) {
        s->held = false;
      }
    } else if (ev->body.type == s->atomObject || ev->body.type == s->atomBlank) {
      const auto* obj = reinterpret_cast<const LV2_Atom_Object*>(&ev->body);
      if (obj->body.otype == s->timePosition) {
        const LV2_Atom* bpm = nullptr;
        lv2_atom_object_get(obj, s->beatsPerMinute, &bpm, 0);
        if (bpm != nullptr && bpm->type == s->atomFloat) {
          s->tempo = reinterpret_cast<const LV2_Atom_Float*>(bpm)->body;
        }
      }
    }
  }
  synthFill(s, pos, frames);
  *s->notes = static_cast<float>(s->count);
  *s->bpm = s->tempo;
}

void synthCleanup(LV2_Handle h) {
  delete static_cast<Synth*>(h);
}

LV2_State_Status synthSave(LV2_Handle h, LV2_State_Store_Function store, LV2_State_Handle handle,
                           uint32_t, const LV2_Feature* const*) {
  auto* s = static_cast<Synth*>(h);
  return store(handle, s->notesKey, &s->count, sizeof(int32_t), s->atomInt,
               LV2_STATE_IS_POD | LV2_STATE_IS_PORTABLE);
}

LV2_State_Status synthRestore(LV2_Handle h, LV2_State_Retrieve_Function retrieve,
                              LV2_State_Handle handle, uint32_t, const LV2_Feature* const*) {
  auto* s = static_cast<Synth*>(h);
  size_t size = 0;
  uint32_t type = 0;
  uint32_t flags = 0;
  const void* value = retrieve(handle, s->notesKey, &size, &type, &flags);
  if (value != nullptr && type == s->atomInt && size == sizeof(int32_t)) {
    std::memcpy(&s->count, value, sizeof(int32_t));
  }
  return LV2_STATE_SUCCESS;
}

const LV2_State_Interface kState = {synthSave, synthRestore};

const void* synthExtension(const char* uri) {
  return std::strcmp(uri, LV2_STATE__interface) == 0 ? &kState : nullptr;
}

const void* noExtension(const char*) {
  return nullptr;
}

const LV2_Descriptor kDescriptors[] = {
    {"urn:naar:test:lv2-gain", gainInstantiate, gainConnect, nullptr, gainRun, nullptr, gainCleanup,
     noExtension},
    {"urn:naar:test:lv2-synth", synthInstantiate, synthConnect, nullptr, synthRun, nullptr,
     synthCleanup, synthExtension},
    {"urn:naar:test:lv2-needy", monoInstantiate, monoConnect, nullptr, monoRun, nullptr,
     monoCleanup, noExtension},
    {"urn:naar:test:lv2-crash", monoInstantiate, monoConnect, nullptr, crashRun, nullptr,
     monoCleanup, noExtension},
};

}  // namespace

LV2_SYMBOL_EXPORT const LV2_Descriptor* lv2_descriptor(uint32_t index) {
  return index < sizeof(kDescriptors) / sizeof(kDescriptors[0]) ? &kDescriptors[index] : nullptr;
}
