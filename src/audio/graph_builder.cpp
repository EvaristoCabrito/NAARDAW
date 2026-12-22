#include "audio/graph_builder.h"

#include <algorithm>
#include <cstdint>
#include <map>
#include <vector>

#include "audio/disk_streamer.h"

namespace naar::audio {

namespace {

constexpr std::uint32_t kParamsPerInsert = 512;
constexpr std::uint32_t kLiveEvents = 512;   // por callback (e por bloco)
constexpr std::uint32_t kNodeEvents = 1024;  // por bloco: clips + ao vivo
constexpr std::size_t kLiveParams = 256;

struct Edge {
  int source = -1;
  int target = -1;
  bool isSend = false;
  bool preFader = false;
  std::uint64_t sendId = 0;
  float level = 1.0f;
};

}  // namespace

std::uint32_t graphLatency(const CompiledGraph& graph) {
  return graph.nodes.empty() ? 0 : graph.nodes.back()->outLatency();
}

std::unique_ptr<CompiledGraph> buildGraph(const GraphBuildInput& in) {
  const model::Project& p = *in.project;
  auto g = std::make_unique<CompiledGraph>();
  g->sampleRate = in.sampleRate;
  g->maxBlock = in.maxBlock;
  g->tempo = p.settings.tempo;
  const auto rate = static_cast<std::int64_t>(in.sampleRate);

  // 1. Trilhas que entram no áudio: áudio e barramentos, depois o master.
  std::vector<const model::Track*> tracks;
  for (const model::Track& t : p.tracks) {
    if (t.kind == model::TrackKind::Audio || t.kind == model::TrackKind::Bus) {
      tracks.push_back(&t);
    }
  }
  tracks.push_back(&p.master);
  const int masterIndex = static_cast<int>(tracks.size()) - 1;
  std::map<model::Id, int> indexOf;
  for (int i = 0; i < static_cast<int>(tracks.size()); ++i) {
    indexOf[tracks[static_cast<std::size_t>(i)]->id] = i;
  }
  const auto busIndex = [&](model::Id id) {
    const auto it = indexOf.find(id);
    if (it == indexOf.end() ||
        tracks[static_cast<std::size_t>(it->second)]->kind != model::TrackKind::Bus) {
      return -1;
    }
    return it->second;
  };

  // 2. Arestas: saída (barramento ou master) e envios.
  std::vector<Edge> edges;
  for (int i = 0; i < masterIndex; ++i) {
    const model::Track& t = *tracks[static_cast<std::size_t>(i)];
    const int out = t.output != model::kNoId ? busIndex(t.output) : -1;
    edges.push_back({i, out >= 0 ? out : masterIndex, false, false, 0, 1.0f});
    for (const model::Send& s : t.sends) {
      const int bus = busIndex(s.target);
      if (bus >= 0) {
        edges.push_back({i, bus, true, s.preFader, s.id, model::dbToGain(s.levelDb)});
      }
    }
  }

  // 3. Níveis: 0 para quem não recebe nada; 1 + o maior nível das entradas.
  std::vector<int> level(tracks.size(), 0);
  for (std::size_t pass = 0; pass < tracks.size(); ++pass) {
    bool changed = false;
    for (const Edge& e : edges) {
      if (e.target != masterIndex && level[static_cast<std::size_t>(e.target)] <
                                         level[static_cast<std::size_t>(e.source)] + 1) {
        level[static_cast<std::size_t>(e.target)] = level[static_cast<std::size_t>(e.source)] + 1;
        changed = true;
      }
    }
    if (!changed) {
      break;
    }
  }
  int maxLevel = 0;
  for (int i = 0; i < masterIndex; ++i) {
    maxLevel = std::max(maxLevel, level[static_cast<std::size_t>(i)]);
  }
  level[static_cast<std::size_t>(masterIndex)] = maxLevel + 1;

  std::vector<int> order(tracks.size());
  for (std::size_t i = 0; i < order.size(); ++i) {
    order[i] = static_cast<int>(i);
  }
  std::stable_sort(order.begin(), order.end(), [&](int a, int b) {
    return level[static_cast<std::size_t>(a)] < level[static_cast<std::size_t>(b)];
  });
  std::vector<int> position(tracks.size());
  for (std::size_t i = 0; i < order.size(); ++i) {
    position[static_cast<std::size_t>(order[i])] = static_cast<int>(i);
  }

  // 4. Mudo e solo.
  bool anySolo = false;
  for (const model::Track* t : tracks) {
    anySolo = anySolo || (t->solo && t->kind != model::TrackKind::Master);
  }
  std::vector<bool> soloReach(tracks.size(), false);
  if (anySolo) {
    // Quem é solo, quem alimenta um solo e quem um solo alimenta.
    for (int s = 0; s < masterIndex; ++s) {
      if (!tracks[static_cast<std::size_t>(s)]->solo) {
        continue;
      }
      soloReach[static_cast<std::size_t>(s)] = true;
      for (const bool downstream : {true, false}) {
        std::vector<int> stack{s};
        while (!stack.empty()) {
          const int cur = stack.back();
          stack.pop_back();
          for (const Edge& e : edges) {
            const int from = downstream ? e.source : e.target;
            const int to = downstream ? e.target : e.source;
            if (from == cur && !soloReach[static_cast<std::size_t>(to)]) {
              soloReach[static_cast<std::size_t>(to)] = true;
              stack.push_back(to);
            }
          }
        }
      }
    }
  }

  // 5. Nós.
  const std::size_t perNode = static_cast<std::size_t>(in.maxBlock) * 8;
  g->storage.assign(perNode * tracks.size(), 0.0f);
  std::size_t insertCount = 0;
  for (const model::Track* t : tracks) {
    insertCount += t->inserts.size();
  }
  g->paramStorage.assign(insertCount * kParamsPerInsert, plugins::ParamChange{});
  g->eventStorage.assign(std::size_t{2} * kLiveEvents, plugins::PluginEvent{});
  g->liveEvents.data = g->eventStorage.data();
  g->liveEvents.capacity = kLiveEvents;
  g->blockEvents.data = g->eventStorage.data() + kLiveEvents;
  g->blockEvents.capacity = kLiveEvents;
  g->liveParams.assign(kLiveParams, LiveParam{});

  std::vector<StreamRequest> requests;
  std::vector<std::pair<int, std::size_t>> requestOwner;  // (nó, clip)
  std::size_t paramOffset = 0;

  for (std::size_t pos = 0; pos < order.size(); ++pos) {
    const int ti = order[pos];
    const model::Track& t = *tracks[static_cast<std::size_t>(ti)];
    auto node = std::make_unique<Node>();
    node->kind = t.kind == model::TrackKind::Master ? NodeKind::Master
                 : t.kind == model::TrackKind::Bus  ? NodeKind::Bus
                                                    : NodeKind::Track;
    node->trackId = t.id;
    node->level = level[static_cast<std::size_t>(ti)];
    node->volume = model::dbToGain(t.volumeDb);
    node->pan = t.pan;
    node->audible = !t.mute && (!anySolo || t.kind == model::TrackKind::Master ||
                                soloReach[static_cast<std::size_t>(ti)]);
    float l = 1.0f;
    float r = 1.0f;
    model::panGains(t.pan, &l, &r);
    node->appliedL = node->audible ? node->volume * l : 0.0f;
    node->appliedR = node->audible ? node->volume * r : 0.0f;
    // O teclado vai para a trilha escolhida e para as armadas ou monitoradas
    // com entrada MIDI.
    node->receivesKeyboard = t.id == in.keyboardTrack ||
                             ((t.armed || t.monitor) && t.input.kind == model::InputKind::Midi);
    if (t.monitor && t.input.kind == model::InputKind::Audio) {
      node->inputChannel = t.input.channel;
      node->inputStereo = t.input.stereo;
    }

    float* base = g->storage.data() + perNode * pos;
    const std::size_t mb = in.maxBlock;
    node->buf[0] = base;
    node->buf[1] = base + mb;
    node->scratch[0] = base + 2 * mb;
    node->scratch[1] = base + 3 * mb;
    node->post[0] = base + 4 * mb;
    node->post[1] = base + 5 * mb;
    node->clipTmp[0] = base + 6 * mb;
    node->clipTmp[1] = base + 7 * mb;
    node->pre[0] = node->buf[0];
    node->pre[1] = node->buf[1];

    // Cadeia de inserts: só plugins vivos, preparados, sem bypass e sem falha.
    for (const model::PluginSlot& s : t.inserts) {
      plugins::IPluginInstance* inst = in.plugin ? in.plugin(s.id) : nullptr;
      if (s.bypass || inst == nullptr || !inst->isPrepared() || inst->crashed()) {
        continue;
      }
      InsertSlot ins;
      ins.plugin = inst;
      ins.slotId = s.id;
      ins.tail = inst->tailSamples();
      ins.instrument = inst->description().isInstrument;
      ins.params.data = g->paramStorage.data() + paramOffset;
      ins.params.capacity = kParamsPerInsert;
      paramOffset += kParamsPerInsert;
      node->chainLatency += inst->latencySamples();
      node->maxTail = std::max(node->maxTail, ins.tail);
      for (const model::MidiControl& m : s.midi) {
        g->midiControls.push_back({m.channel, m.controller, static_cast<int>(pos),
                                   static_cast<int>(node->inserts.size()), m.param});
      }
      if (ins.instrument) {
        for (const model::PolyModulation& m : s.polyMods) {
          ins.polyMods.push_back({m.source, m.param, m.depth});
        }
      }
      node->inserts.push_back(std::move(ins));
    }

    // Automação: fora da gravação, escrita, toque e trava tocam como leitura.
    for (const model::AutomationLane& lane : t.automation) {
      if (lane.mode == model::AutomationMode::Off || lane.points.empty()) {
        continue;
      }
      CompiledLane cl;
      cl.kind = lane.target.kind;
      if (cl.kind == model::AutomationTargetKind::PluginParam) {
        for (std::size_t i = 0; i < node->inserts.size(); ++i) {
          if (node->inserts[i].slotId == lane.target.slot) {
            cl.insert = static_cast<int>(i);
          }
        }
        if (cl.insert < 0) {
          continue;  // plugin em bypass ou ausente
        }
        cl.param = lane.target.param;
        cl.slot = lane.target.slot;
      }
      cl.held = in.laneHeld && in.laneHeld(t.id, lane.target);
      for (const model::AutomationPoint& pt : lane.points) {
        cl.points.push_back({flicksToSamples(pt.time, rate), pt.value, pt.curve});
      }
      if (cl.kind == model::AutomationTargetKind::Volume) {
        node->volumeLane = static_cast<int>(node->lanes.size());
      } else if (cl.kind == model::AutomationTargetKind::Pan) {
        node->panLane = static_cast<int>(node->lanes.size());
      }
      node->lanes.push_back(std::move(cl));
    }

    // Notas dos clips MIDI, para os instrumentos da cadeia.
    const bool hasInstrument = std::any_of(node->inserts.begin(), node->inserts.end(),
                                           [](const InsertSlot& s) { return s.instrument; });
    if (hasInstrument) {
      node->eventStorage.assign(kNodeEvents, plugins::PluginEvent{});
      node->events.data = node->eventStorage.data();
      node->events.capacity = kNodeEvents;
      if (std::any_of(node->inserts.begin(), node->inserts.end(),
                      [](const InsertSlot& s) { return !s.polyMods.empty(); })) {
        node->modEventStorage.assign(std::size_t{2} * kNodeEvents, plugins::PluginEvent{});
        node->modEvents.data = node->modEventStorage.data();
        node->modEvents.capacity = 2 * kNodeEvents;
      }
      // Cada nota de clip tem um id (o do Note Expression e da modulação).
      std::int32_t nextNoteId = 0;
      for (const model::Clip& c : t.clips) {
        if (c.kind != model::ClipKind::Midi) {
          continue;
        }
        // Toca a nota que começa dentro do clip; solta no fim dela ou do clip.
        for (const model::MidiNote& note : c.notes) {
          const Flicks at = c.origin() + note.start;
          if (at < c.start || at >= c.end()) {
            continue;
          }
          const std::int64_t on = flicksToSamples(at, rate);
          const std::int64_t off =
              std::max(flicksToSamples(std::min(at + note.length, c.end()), rate), on + 1);
          const auto ch = static_cast<std::uint8_t>(note.channel);
          const auto key = static_cast<std::uint8_t>(note.key);
          const std::int32_t id = nextNoteId++;
          using K = ClipNoteEvent::Kind;
          node->noteEvents.push_back({on, K::On, ch, key, NoteExpression::Tuning,
                                      static_cast<float>(note.velocity) / 127.0f, id});
          for (const model::NoteExpressionPoint& point : note.expression) {
            const std::int64_t when = std::max(flicksToSamples(at + point.time, rate), on);
            if (when < off) {
              node->noteEvents.push_back(
                  {when, K::Expression, ch, key, point.kind, static_cast<float>(point.value), id});
            }
          }
          node->noteEvents.push_back({off, K::Off, ch, key, NoteExpression::Tuning, 0.0f, id});
        }
      }
      std::stable_sort(node->noteEvents.begin(), node->noteEvents.end(),
                       [](const ClipNoteEvent& a, const ClipNoteEvent& b) {
                         return a.t != b.t ? a.t < b.t : a.kind < b.kind;
                       });
    }

    // Clips de áudio.
    if (t.kind == model::TrackKind::Audio && in.streamer != nullptr) {
      for (const model::Clip& c : t.clips) {
        if (c.kind != model::ClipKind::Audio) {
          continue;
        }
        const model::Media* m = p.findMedia(c.media);
        if (m == nullptr || (in.mediaOnline && !in.mediaOnline(c.media))) {
          continue;
        }
        ClipSource src;
        src.clipId = c.id;
        src.start = flicksToSamples(c.start, rate);
        src.end = flicksToSamples(c.end(), rate);
        if (src.end <= src.start) {
          continue;
        }
        src.gain = model::dbToGain(c.gainDb);
        src.fadeIn = flicksToSamples(c.fadeIn.length, rate);
        src.fadeOut = flicksToSamples(c.fadeOut.length, rate);
        src.fadeInCurve = c.fadeIn.curve;
        src.fadeOutCurve = c.fadeOut.curve;
        StreamRequest req;
        req.key = c.id;
        req.path = m->path;
        req.stream = c.stream;
        req.start = src.start;
        req.end = src.end;
        req.sourceOffset = flicksToSamples(c.sourceOffset, rate);
        requests.push_back(std::move(req));
        requestOwner.emplace_back(static_cast<int>(pos), node->clips.size());
        node->clips.push_back(src);
      }
    }
    g->nodes.push_back(std::move(node));
  }

  // 6. Conexões e latências, em ordem de nível.
  for (const Edge& e : edges) {
    Connection c;
    c.source = position[static_cast<std::size_t>(e.source)];
    c.isSend = e.isSend;
    c.preFader = e.preFader;
    c.sendId = e.sendId;
    c.level = e.level;
    // Sem rampa no primeiro bloco: começa no ganho que a origem já tem.
    c.current = g->nodes[static_cast<std::size_t>(c.source)]->audible ? e.level : 0.0f;
    Node& target =
        *g->nodes[static_cast<std::size_t>(position[static_cast<std::size_t>(e.target)])];
    target.inputs.push_back(std::move(c));
    if (e.preFader) {
      g->nodes[static_cast<std::size_t>(position[static_cast<std::size_t>(e.source)])]->needsPre =
          true;
    }
  }
  for (auto& node : g->nodes) {
    std::uint32_t inLat = 0;
    for (const Connection& c : node->inputs) {
      inLat = std::max(inLat, g->nodes[static_cast<std::size_t>(c.source)]->outLatency());
    }
    node->inLatency = inLat;
    for (Connection& c : node->inputs) {
      const std::uint32_t d = inLat - g->nodes[static_cast<std::size_t>(c.source)]->outLatency();
      if (d > 0) {
        c.delay.init(d);
      }
    }
  }
  g->totalLatency = graphLatency(*g);

  // 7. Níveis em faixas contíguas.
  int begin = 0;
  for (int i = 1; i <= static_cast<int>(g->nodes.size()); ++i) {
    if (i == static_cast<int>(g->nodes.size()) ||
        g->nodes[static_cast<std::size_t>(i)]->level !=
            g->nodes[static_cast<std::size_t>(begin)]->level) {
      g->levels.emplace_back(begin, i);
      begin = i;
    }
  }

  // 8. Rings dos clips.
  if (in.streamer != nullptr) {
    g->streams = in.streamer->setClips(std::move(requests));
    for (std::size_t i = 0; i < g->streams.size(); ++i) {
      const auto [node, clip] = requestOwner[i];
      g->nodes[static_cast<std::size_t>(node)]->clips[clip].stream = g->streams[i].get();
    }
  }
  return g;
}

}  // namespace naar::audio
