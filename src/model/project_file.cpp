#include "model/project_file.h"

#include <yyjson.h>

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <format>
#include <set>
#include <utility>

#include "model/edits.h"

namespace naar::model {

namespace fs = std::filesystem;

// --- Base64 ---------------------------------------------------------------------

namespace {
constexpr char kB64[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

int b64Value(char c) noexcept {
  if (c >= 'A' && c <= 'Z') {
    return c - 'A';
  }
  if (c >= 'a' && c <= 'z') {
    return c - 'a' + 26;
  }
  if (c >= '0' && c <= '9') {
    return c - '0' + 52;
  }
  if (c == '+') {
    return 62;
  }
  if (c == '/') {
    return 63;
  }
  return -1;
}
}  // namespace

std::string base64Encode(std::span<const std::uint8_t> bytes) {
  std::string out;
  out.reserve((bytes.size() + 2) / 3 * 4);
  std::size_t i = 0;
  for (; i + 3 <= bytes.size(); i += 3) {
    const std::uint32_t v = (static_cast<std::uint32_t>(bytes[i]) << 16) |
                            (static_cast<std::uint32_t>(bytes[i + 1]) << 8) | bytes[i + 2];
    out.push_back(kB64[(v >> 18) & 63]);
    out.push_back(kB64[(v >> 12) & 63]);
    out.push_back(kB64[(v >> 6) & 63]);
    out.push_back(kB64[v & 63]);
  }
  const std::size_t rest = bytes.size() - i;
  if (rest > 0) {
    std::uint32_t v = static_cast<std::uint32_t>(bytes[i]) << 16;
    if (rest == 2) {
      v |= static_cast<std::uint32_t>(bytes[i + 1]) << 8;
    }
    out.push_back(kB64[(v >> 18) & 63]);
    out.push_back(kB64[(v >> 12) & 63]);
    out.push_back(rest == 2 ? kB64[(v >> 6) & 63] : '=');
    out.push_back('=');
  }
  return out;
}

bool base64Decode(std::string_view text, std::vector<std::uint8_t>* out) {
  out->clear();
  if (text.size() % 4 != 0) {
    return false;
  }
  out->reserve(text.size() / 4 * 3);
  for (std::size_t i = 0; i < text.size(); i += 4) {
    int v[4];
    int pad = 0;
    for (int k = 0; k < 4; ++k) {
      const char c = text[i + static_cast<std::size_t>(k)];
      if (c == '=' && i + 4 == text.size() && k >= 2) {
        v[k] = 0;
        ++pad;
      } else {
        v[k] = b64Value(c);
        if (pad > 0 || v[k] < 0) {
          return false;
        }
      }
    }
    const std::uint32_t n =
        (static_cast<std::uint32_t>(v[0]) << 18) | (static_cast<std::uint32_t>(v[1]) << 12) |
        (static_cast<std::uint32_t>(v[2]) << 6) | static_cast<std::uint32_t>(v[3]);
    out->push_back(static_cast<std::uint8_t>(n >> 16));
    if (pad < 2) {
      out->push_back(static_cast<std::uint8_t>(n >> 8));
    }
    if (pad < 1) {
      out->push_back(static_cast<std::uint8_t>(n));
    }
  }
  return true;
}

// --- Caminhos -----------------------------------------------------------------

namespace {

fs::path pathFromUtf8(std::string_view s) {
  return fs::path(std::u8string(reinterpret_cast<const char8_t*>(s.data()), s.size()));
}

std::string utf8(const std::u8string& s) {
  return std::string(reinterpret_cast<const char*>(s.data()), s.size());
}

// No arquivo, sempre com '/': o mesmo projeto gera o mesmo texto.
std::string mediaPathForFile(const std::string& absolute, const fs::path& projectDir) {
  const fs::path p = pathFromUtf8(absolute).lexically_normal();
  std::string generic = utf8(p.generic_u8string());
  if (projectDir.empty()) {
    return generic;
  }
  // Pasta relativa (linha de comando): vale a partir da pasta atual.
  std::error_code ec;
  const fs::path dir = projectDir.is_absolute() ? projectDir : fs::absolute(projectDir, ec);
  if (ec || p.root_name() != dir.root_name()) {
    return generic;
  }
  const fs::path rel = p.lexically_relative(dir.lexically_normal());
  if (rel.empty()) {
    return generic;
  }
  return utf8(rel.generic_u8string());
}

std::string mediaPathFromFile(const std::string& stored, const fs::path& projectDir) {
  fs::path p = pathFromUtf8(stored);
  if (p.is_relative() && !projectDir.empty()) {
    p = projectDir / p;
  }
  return utf8(p.lexically_normal().make_preferred().u8string());
}

}  // namespace

fs::path projectDataDir(const fs::path& projectFile) {
  fs::path dir = projectFile.parent_path();
  return dir / (projectFile.stem().wstring() + L"_dados");
}

// --- Gravação -------------------------------------------------------------------

namespace {

const char* targetKindName(AutomationTargetKind k) {
  switch (k) {
    case AutomationTargetKind::Volume:
      return "volume";
    case AutomationTargetKind::Pan:
      return "pan";
    case AutomationTargetKind::PluginParam:
      return "param";
    case AutomationTargetKind::Opacity:
      return "opacity";
    case AutomationTargetKind::OfxParam:
      return "ofxParam";
  }
  return "volume";
}

class Writer {
 public:
  Writer() : doc_(yyjson_mut_doc_new(nullptr)) {}
  ~Writer() { yyjson_mut_doc_free(doc_); }
  Writer(const Writer&) = delete;
  Writer& operator=(const Writer&) = delete;

  yyjson_mut_doc* doc() { return doc_; }

  yyjson_mut_val* fade(const Fade& f) {
    yyjson_mut_val* o = yyjson_mut_obj(doc_);
    yyjson_mut_obj_add_int(doc_, o, "length", f.length);
    yyjson_mut_obj_add_str(doc_, o, "curve", curveName(f.curve));
    return o;
  }

  yyjson_mut_val* lane(const AutomationLane& l) {
    yyjson_mut_doc* d = doc_;
    yyjson_mut_val* lo = yyjson_mut_obj(d);
    yyjson_mut_obj_add_uint(d, lo, "id", l.id);
    yyjson_mut_val* target = yyjson_mut_obj_add_obj(d, lo, "target");
    yyjson_mut_obj_add_str(d, target, "kind", targetKindName(l.target.kind));
    yyjson_mut_obj_add_uint(d, target, "slot", l.target.slot);
    yyjson_mut_obj_add_uint(d, target, "param", l.target.param);
    if (l.target.kind == AutomationTargetKind::OfxParam) {
      yyjson_mut_obj_add_strncpy(d, target, "name", l.target.name.data(), l.target.name.size());
    }
    yyjson_mut_obj_add_str(d, lo, "mode", automationModeName(l.mode));
    yyjson_mut_obj_add_bool(d, lo, "visible", l.visible);
    yyjson_mut_val* pts = yyjson_mut_obj_add_arr(d, lo, "points");
    for (const AutomationPoint& p : l.points) {
      yyjson_mut_val* po = yyjson_mut_arr_add_arr(d, pts);
      yyjson_mut_arr_add_int(d, po, p.time);
      yyjson_mut_arr_add_real(d, po, p.value);
      yyjson_mut_arr_add_str(d, po, curveName(p.curve));
    }
    return lo;
  }

  yyjson_mut_val* ofxSlot(const OfxSlot& s) {
    yyjson_mut_doc* d = doc_;
    yyjson_mut_val* so = yyjson_mut_obj(d);
    yyjson_mut_obj_add_uint(d, so, "id", s.id);
    yyjson_mut_obj_add_strncpy(d, so, "pluginId", s.pluginId.data(), s.pluginId.size());
    yyjson_mut_obj_add_int(d, so, "version", s.versionMajor);
    yyjson_mut_obj_add_strncpy(d, so, "name", s.name.data(), s.name.size());
    yyjson_mut_obj_add_strncpy(d, so, "path", s.path.data(), s.path.size());
    yyjson_mut_obj_add_bool(d, so, "bypass", s.bypass);
    yyjson_mut_val* params = yyjson_mut_obj_add_arr(d, so, "params");
    for (const OfxParamValue& v : s.params) {
      yyjson_mut_val* po = yyjson_mut_arr_add_obj(d, params);
      yyjson_mut_obj_add_strncpy(d, po, "name", v.name.data(), v.name.size());
      yyjson_mut_val* nums = yyjson_mut_obj_add_arr(d, po, "numbers");
      for (const double x : v.numbers) {
        yyjson_mut_arr_add_real(d, nums, x);
      }
      yyjson_mut_obj_add_strncpy(d, po, "text", v.text.data(), v.text.size());
    }
    yyjson_mut_obj_add_bool(d, so, "general", s.general);
    yyjson_mut_obj_add_bool(d, so, "isolated", s.isolated);
    yyjson_mut_val* inputs = yyjson_mut_obj_add_arr(d, so, "inputs");
    for (const OfxInput& in : s.inputs) {
      yyjson_mut_val* io = yyjson_mut_arr_add_obj(d, inputs);
      yyjson_mut_obj_add_strncpy(d, io, "clip", in.clip.data(), in.clip.size());
      yyjson_mut_obj_add_uint(d, io, "track", in.track);
    }
    return so;
  }

  yyjson_mut_val* video(const Clip& c) {
    yyjson_mut_doc* d = doc_;
    const VideoProps& v = c.video;
    yyjson_mut_val* o = yyjson_mut_obj(d);
    yyjson_mut_obj_add_real(d, o, "opacity", v.opacity);
    yyjson_mut_obj_add_real(d, o, "x", v.x);
    yyjson_mut_obj_add_real(d, o, "y", v.y);
    yyjson_mut_obj_add_real(d, o, "scale", v.scale);
    yyjson_mut_obj_add_real(d, o, "rotation", v.rotation);
    yyjson_mut_val* crop = yyjson_mut_obj_add_arr(d, o, "crop");
    for (const double x : {v.cropLeft, v.cropTop, v.cropRight, v.cropBottom}) {
      yyjson_mut_arr_add_real(d, crop, x);
    }
    yyjson_mut_obj_add_str(d, o, "blend", blendModeName(v.blend));
    yyjson_mut_val* effects = yyjson_mut_obj_add_arr(d, o, "effects");
    for (const OfxSlot& s : v.effects) {
      yyjson_mut_arr_append(effects, ofxSlot(s));
    }
    if (c.kind == ClipKind::Generator) {
      yyjson_mut_obj_add_val(d, o, "generator", ofxSlot(v.generator));
    }
    yyjson_mut_val* tr = yyjson_mut_obj_add_obj(d, o, "transition");
    yyjson_mut_obj_add_str(d, tr, "kind", transitionKindName(v.transition.kind));
    if (v.transition.kind == TransitionKind::Ofx) {
      yyjson_mut_obj_add_val(d, tr, "plugin", ofxSlot(v.transition.plugin));
    }
    yyjson_mut_val* lanes = yyjson_mut_obj_add_arr(d, o, "automation");
    for (const AutomationLane& l : v.automation) {
      yyjson_mut_arr_append(lanes, lane(l));
    }
    return o;
  }

  yyjson_mut_val* track(const Track& t, const fs::path& /*dir*/,
                        std::vector<ExternalState>& states) {
    yyjson_mut_doc* d = doc_;
    yyjson_mut_val* o = yyjson_mut_obj(d);
    yyjson_mut_obj_add_uint(d, o, "id", t.id);
    yyjson_mut_obj_add_str(d, o, "kind", trackKindName(t.kind));
    yyjson_mut_obj_add_strncpy(d, o, "name", t.name.data(), t.name.size());
    yyjson_mut_obj_add_real(d, o, "volumeDb", t.volumeDb);
    yyjson_mut_obj_add_real(d, o, "pan", t.pan);
    yyjson_mut_obj_add_bool(d, o, "mute", t.mute);
    yyjson_mut_obj_add_bool(d, o, "solo", t.solo);
    yyjson_mut_obj_add_uint(d, o, "output", t.output);
    yyjson_mut_val* input = yyjson_mut_obj_add_obj(d, o, "input");
    yyjson_mut_obj_add_str(d, input, "kind", inputKindName(t.input.kind));
    yyjson_mut_obj_add_int(d, input, "channel", t.input.channel);
    yyjson_mut_obj_add_bool(d, input, "stereo", t.input.stereo);
    yyjson_mut_obj_add_bool(d, o, "armed", t.armed);
    yyjson_mut_obj_add_bool(d, o, "monitor", t.monitor);

    yyjson_mut_val* clips = yyjson_mut_obj_add_arr(d, o, "clips");
    for (const Clip& c : t.clips) {
      yyjson_mut_val* co = yyjson_mut_arr_add_obj(d, clips);
      yyjson_mut_obj_add_uint(d, co, "id", c.id);
      yyjson_mut_obj_add_str(d, co, "kind", clipKindName(c.kind));
      yyjson_mut_obj_add_uint(d, co, "media", c.media);
      yyjson_mut_obj_add_int(d, co, "stream", c.stream);
      yyjson_mut_obj_add_int(d, co, "start", c.start);
      yyjson_mut_obj_add_int(d, co, "length", c.length);
      yyjson_mut_obj_add_int(d, co, "offset", c.sourceOffset);
      yyjson_mut_obj_add_real(d, co, "gainDb", c.gainDb);
      yyjson_mut_obj_add_val(d, co, "fadeIn", fade(c.fadeIn));
      yyjson_mut_obj_add_val(d, co, "fadeOut", fade(c.fadeOut));
      yyjson_mut_obj_add_uint(d, co, "link", c.linkGroup);
      if (c.kind == ClipKind::Midi) {
        // [id, início, duração, tecla, velocidade, canal] e, com expressão,
        // [[tempo, "tipo", valor], ...] no fim.
        yyjson_mut_val* notes = yyjson_mut_obj_add_arr(d, co, "notes");
        for (const MidiNote& n : c.notes) {
          yyjson_mut_val* no = yyjson_mut_arr_add_arr(d, notes);
          yyjson_mut_arr_add_uint(d, no, n.id);
          yyjson_mut_arr_add_int(d, no, n.start);
          yyjson_mut_arr_add_int(d, no, n.length);
          yyjson_mut_arr_add_int(d, no, n.key);
          yyjson_mut_arr_add_int(d, no, n.velocity);
          yyjson_mut_arr_add_int(d, no, n.channel);
          if (!n.expression.empty()) {
            yyjson_mut_val* ex = yyjson_mut_arr_add_arr(d, no);
            for (const NoteExpressionPoint& p : n.expression) {
              yyjson_mut_val* po = yyjson_mut_arr_add_arr(d, ex);
              yyjson_mut_arr_add_int(d, po, p.time);
              yyjson_mut_arr_add_str(d, po, noteExpressionKey(p.kind));
              yyjson_mut_arr_add_real(d, po, p.value);
            }
          }
        }
      }
      if (c.kind == ClipKind::Video || c.kind == ClipKind::Generator) {
        yyjson_mut_obj_add_val(d, co, "video", video(c));
      }
    }

    yyjson_mut_val* inserts = yyjson_mut_obj_add_arr(d, o, "inserts");
    for (const PluginSlot& s : t.inserts) {
      yyjson_mut_val* so = yyjson_mut_arr_add_obj(d, inserts);
      yyjson_mut_obj_add_uint(d, so, "id", s.id);
      yyjson_mut_obj_add_strncpy(d, so, "format", s.format.data(), s.format.size());
      yyjson_mut_obj_add_strncpy(d, so, "pluginId", s.pluginId.data(), s.pluginId.size());
      yyjson_mut_obj_add_strncpy(d, so, "name", s.name.data(), s.name.size());
      yyjson_mut_obj_add_strncpy(d, so, "vendor", s.vendor.data(), s.vendor.size());
      yyjson_mut_obj_add_strncpy(d, so, "path", s.path.data(), s.path.size());
      yyjson_mut_obj_add_bool(d, so, "bypass", s.bypass);
      yyjson_mut_obj_add_bool(d, so, "sandboxed", s.sandboxed);
      yyjson_mut_val* midi = yyjson_mut_obj_add_arr(d, so, "midi");
      for (const MidiControl& m : s.midi) {
        yyjson_mut_val* mo = yyjson_mut_arr_add_obj(d, midi);
        yyjson_mut_obj_add_int(d, mo, "channel", m.channel);
        yyjson_mut_obj_add_int(d, mo, "controller", m.controller);
        yyjson_mut_obj_add_uint(d, mo, "param", m.param);
      }
      yyjson_mut_val* polyMods = yyjson_mut_obj_add_arr(d, so, "polyMods");
      for (const PolyModulation& m : s.polyMods) {
        yyjson_mut_val* mo = yyjson_mut_arr_add_obj(d, polyMods);
        yyjson_mut_obj_add_str(d, mo, "source", noteExpressionKey(m.source));
        yyjson_mut_obj_add_uint(d, mo, "param", m.param);
        yyjson_mut_obj_add_real(d, mo, "depth", m.depth);
      }
      if (s.state.size() > kInlineStateLimit) {
        const std::string rel = std::format("states/{}.bin", s.id);
        yyjson_mut_obj_add_strncpy(d, so, "stateFile", rel.data(), rel.size());
        yyjson_mut_obj_add_uint(d, so, "stateSize", s.state.size());
        states.push_back(ExternalState{rel, s.state});
      } else {
        const std::string b64 = base64Encode(s.state.bytes());
        yyjson_mut_obj_add_strncpy(d, so, "state", b64.data(), b64.size());
      }
    }

    yyjson_mut_val* sends = yyjson_mut_obj_add_arr(d, o, "sends");
    for (const Send& s : t.sends) {
      yyjson_mut_val* so = yyjson_mut_arr_add_obj(d, sends);
      yyjson_mut_obj_add_uint(d, so, "id", s.id);
      yyjson_mut_obj_add_uint(d, so, "target", s.target);
      yyjson_mut_obj_add_real(d, so, "levelDb", s.levelDb);
      yyjson_mut_obj_add_bool(d, so, "preFader", s.preFader);
    }

    yyjson_mut_val* lanes = yyjson_mut_obj_add_arr(d, o, "automation");
    for (const AutomationLane& l : t.automation) {
      yyjson_mut_arr_append(lanes, lane(l));
    }
    return o;
  }

 private:
  yyjson_mut_doc* doc_;
};

}  // namespace

SerializedProject serializeProject(const Project& project, const fs::path& projectDir) {
  SerializedProject out;
  Writer w;
  yyjson_mut_doc* d = w.doc();
  yyjson_mut_val* root = yyjson_mut_obj(d);
  yyjson_mut_doc_set_root(d, root);
  yyjson_mut_obj_add_int(d, root, "format", Project::kFormat);

  const ProjectSettings& s = project.settings;
  yyjson_mut_val* so = yyjson_mut_obj_add_obj(d, root, "settings");
  yyjson_mut_obj_add_int(d, so, "sampleRate", s.sampleRate);
  yyjson_mut_val* fr = yyjson_mut_obj_add_arr(d, so, "frameRate");
  yyjson_mut_arr_add_int(d, fr, s.frameRate.num);
  yyjson_mut_arr_add_int(d, fr, s.frameRate.den);
  yyjson_mut_obj_add_int(d, so, "width", s.width);
  yyjson_mut_obj_add_int(d, so, "height", s.height);
  yyjson_mut_val* tempo = yyjson_mut_obj_add_arr(d, so, "tempo");
  for (const TempoPoint& p : s.tempo.points) {
    yyjson_mut_val* po = yyjson_mut_arr_add_obj(d, tempo);
    yyjson_mut_obj_add_int(d, po, "time", p.time);
    yyjson_mut_obj_add_real(d, po, "bpm", p.bpm);
    yyjson_mut_obj_add_int(d, po, "numerator", p.numerator);
    yyjson_mut_obj_add_int(d, po, "denominator", p.denominator);
  }

  yyjson_mut_obj_add_uint(d, root, "nextId", project.nextId);

  yyjson_mut_val* media = yyjson_mut_obj_add_arr(d, root, "media");
  for (const Media& m : project.media) {
    yyjson_mut_val* mo = yyjson_mut_arr_add_obj(d, media);
    yyjson_mut_obj_add_uint(d, mo, "id", m.id);
    const std::string path = mediaPathForFile(m.path, projectDir);
    yyjson_mut_obj_add_strncpy(d, mo, "path", path.data(), path.size());
    yyjson_mut_obj_add_uint(d, mo, "size", m.fileSize);
    yyjson_mut_obj_add_uint(d, mo, "time", m.fileTime);
    const std::string hash = std::format("{:016x}", m.quickHash);
    yyjson_mut_obj_add_strncpy(d, mo, "hash", hash.data(), hash.size());
    yyjson_mut_obj_add_int(d, mo, "duration", m.duration);
    // Etapa 8: relativo ao projeto, como o da mídia (os proxies ficam em
    // Projeto_dados/proxies/).
    const std::string proxy =
        m.proxyPath.empty() ? std::string() : mediaPathForFile(m.proxyPath, projectDir);
    yyjson_mut_obj_add_strncpy(d, mo, "proxy", proxy.data(), proxy.size());
    yyjson_mut_val* streams = yyjson_mut_obj_add_arr(d, mo, "streams");
    for (const MediaStream& st : m.streams) {
      yyjson_mut_val* sto = yyjson_mut_arr_add_obj(d, streams);
      yyjson_mut_obj_add_str(d, sto, "kind",
                             st.kind == MediaStream::Kind::Audio ? "audio" : "video");
      yyjson_mut_obj_add_int(d, sto, "index", st.index);
      yyjson_mut_obj_add_int(d, sto, "sampleRate", st.sampleRate);
      yyjson_mut_obj_add_int(d, sto, "channels", st.channels);
      yyjson_mut_obj_add_int(d, sto, "width", st.width);
      yyjson_mut_obj_add_int(d, sto, "height", st.height);
      yyjson_mut_val* rate = yyjson_mut_obj_add_arr(d, sto, "frameRate");
      yyjson_mut_arr_add_int(d, rate, st.frameRate.num);
      yyjson_mut_arr_add_int(d, rate, st.frameRate.den);
      yyjson_mut_obj_add_int(d, sto, "duration", st.duration);
    }
  }

  yyjson_mut_val* tracks = yyjson_mut_obj_add_arr(d, root, "tracks");
  for (const Track& t : project.tracks) {
    yyjson_mut_arr_append(tracks, w.track(t, projectDir, out.states));
  }
  yyjson_mut_obj_add_val(d, root, "master", w.track(project.master, projectDir, out.states));

  std::size_t len = 0;
  char* text =
      yyjson_mut_write(d, YYJSON_WRITE_PRETTY_TWO_SPACES | YYJSON_WRITE_NEWLINE_AT_END, &len);
  if (text != nullptr) {
    out.json.assign(text, len);
    std::free(text);  // NOLINT(cppcoreguidelines-no-malloc): memória do yyjson
  }
  return out;
}

// --- Leitura ------------------------------------------------------------------

namespace {

class Reader {
 public:
  explicit Reader(std::string* error) : error_(error) {}

  // Formato do arquivo sendo lido (as migrações consultam).
  std::int64_t format = Project::kFormat;

  bool fail(const std::string& message) {
    if (ok_ && error_ != nullptr) {
      *error_ = message;
    }
    ok_ = false;
    return false;
  }
  bool ok() const { return ok_; }

  yyjson_val* member(yyjson_val* obj, const char* key, const char* where) {
    yyjson_val* v = yyjson_obj_get(obj, key);
    if (v == nullptr) {
      fail(std::format("{}: falta \"{}\"", where, key));
    }
    return v;
  }

  std::int64_t integer(yyjson_val* obj, const char* key, const char* where) {
    yyjson_val* v = member(obj, key, where);
    if (v != nullptr && !yyjson_is_int(v)) {
      fail(std::format("{}: \"{}\" não é inteiro", where, key));
      return 0;
    }
    return v != nullptr ? yyjson_get_sint(v) : 0;
  }

  std::uint64_t id(yyjson_val* obj, const char* key, const char* where) {
    yyjson_val* v = member(obj, key, where);
    if (v != nullptr && !yyjson_is_uint(v)) {
      fail(std::format("{}: \"{}\" não é um id", where, key));
      return 0;
    }
    return v != nullptr ? yyjson_get_uint(v) : 0;
  }

  double number(yyjson_val* obj, const char* key, const char* where) {
    yyjson_val* v = member(obj, key, where);
    if (v != nullptr && !yyjson_is_num(v)) {
      fail(std::format("{}: \"{}\" não é número", where, key));
      return 0.0;
    }
    const double x = v != nullptr ? yyjson_get_num(v) : 0.0;
    if (!std::isfinite(x)) {
      fail(std::format("{}: \"{}\" não é finito", where, key));
      return 0.0;
    }
    return x;
  }

  float real32(yyjson_val* obj, const char* key, const char* where, float lo, float hi) {
    const double x = number(obj, key, where);
    if (x < lo || x > hi) {
      fail(std::format("{}: \"{}\" fora da faixa", where, key));
    }
    return static_cast<float>(x);
  }

  bool boolean(yyjson_val* obj, const char* key, const char* where) {
    yyjson_val* v = member(obj, key, where);
    if (v != nullptr && !yyjson_is_bool(v)) {
      fail(std::format("{}: \"{}\" não é booleano", where, key));
      return false;
    }
    return v != nullptr && yyjson_get_bool(v);
  }

  std::string string(yyjson_val* obj, const char* key, const char* where) {
    yyjson_val* v = member(obj, key, where);
    if (v != nullptr && !yyjson_is_str(v)) {
      fail(std::format("{}: \"{}\" não é texto", where, key));
      return {};
    }
    return v != nullptr ? std::string(yyjson_get_str(v), yyjson_get_len(v)) : std::string();
  }

  yyjson_val* array(yyjson_val* obj, const char* key, const char* where) {
    yyjson_val* v = member(obj, key, where);
    if (v != nullptr && !yyjson_is_arr(v)) {
      fail(std::format("{}: \"{}\" não é lista", where, key));
      return nullptr;
    }
    return v;
  }

  yyjson_val* object(yyjson_val* obj, const char* key, const char* where) {
    yyjson_val* v = member(obj, key, where);
    if (v != nullptr && !yyjson_is_obj(v)) {
      fail(std::format("{}: \"{}\" não é objeto", where, key));
      return nullptr;
    }
    return v;
  }

  CurveShape curve(const std::string& name, const char* where) {
    CurveShape c = CurveShape::Linear;
    if (!parseCurve(name.c_str(), &c)) {
      fail(std::format("{}: curva desconhecida \"{}\"", where, name));
    }
    return c;
  }

  Fade fade(yyjson_val* obj, const char* key, const char* where) {
    Fade f;
    yyjson_val* o = object(obj, key, where);
    if (o == nullptr) {
      return f;
    }
    f.length = integer(o, "length", where);
    f.curve = curve(string(o, "curve", where), where);
    return f;
  }

 private:
  std::string* error_;
  bool ok_ = true;
};

bool parseKind(const std::string& s, TrackKind* out) {
  for (const TrackKind k :
       {TrackKind::Audio, TrackKind::Video, TrackKind::Bus, TrackKind::Master}) {
    if (s == trackKindName(k)) {
      *out = k;
      return true;
    }
  }
  return false;
}

// [[tempo, "tipo", valor], ...] de uma nota (etapa 9).
bool parseExpression(Reader& r, yyjson_val* ex, MidiNote* note) {
  if (!yyjson_is_arr(ex)) {
    return r.fail("clip MIDI: expressão da nota não é lista");
  }
  std::size_t i = 0;
  std::size_t n = 0;
  yyjson_val* po = nullptr;
  yyjson_arr_foreach(ex, i, n, po) {
    NoteExpressionPoint p;
    if (!yyjson_is_arr(po) || yyjson_arr_size(po) != 3 || !yyjson_is_int(yyjson_arr_get(po, 0)) ||
        !yyjson_is_str(yyjson_arr_get(po, 1)) || !yyjson_is_num(yyjson_arr_get(po, 2)) ||
        !parseNoteExpressionKey(yyjson_get_str(yyjson_arr_get(po, 1)), &p.kind)) {
      return r.fail("clip MIDI: ponto de expressão inválido");
    }
    p.time = yyjson_get_sint(yyjson_arr_get(po, 0));
    p.value = yyjson_get_num(yyjson_arr_get(po, 2));
    const NoteExpressionRange range = noteExpressionRange(p.kind);
    if (p.time < 0 || p.time > note->length || !std::isfinite(p.value) || p.value < range.low ||
        p.value > range.high) {
      return r.fail("clip MIDI: ponto de expressão fora da faixa");
    }
    note->expression.push_back(p);
  }
  edits::sortExpression(*note);
  return true;
}

bool parseLane(Reader& r, yyjson_val* lo, AutomationLane* out) {
  const char* lw = "automação";
  if (!yyjson_is_obj(lo)) {
    return r.fail("automação: não é objeto");
  }
  AutomationLane l;
  l.id = r.id(lo, "id", lw);
  if (yyjson_val* target = r.object(lo, "target", lw)) {
    const std::string kind = r.string(target, "kind", lw);
    if (kind == "volume") {
      l.target.kind = AutomationTargetKind::Volume;
    } else if (kind == "pan") {
      l.target.kind = AutomationTargetKind::Pan;
    } else if (kind == "param") {
      l.target.kind = AutomationTargetKind::PluginParam;
    } else if (kind == "opacity" && r.format >= 5) {
      l.target.kind = AutomationTargetKind::Opacity;
    } else if (kind == "ofxParam" && r.format >= 5) {
      l.target.kind = AutomationTargetKind::OfxParam;
      l.target.name = r.string(target, "name", lw);
    } else {
      return r.fail("automação: alvo desconhecido");
    }
    l.target.slot = r.id(target, "slot", lw);
    const std::uint64_t param = r.id(target, "param", lw);
    if (param > 0xFFFFFFFFull) {
      return r.fail("automação: parâmetro inválido");
    }
    l.target.param = static_cast<std::uint32_t>(param);
  }
  const std::string mode = r.string(lo, "mode", lw);
  if (!parseAutomationMode(mode.c_str(), &l.mode) ||
      (r.format < 3 && l.mode != AutomationMode::Read && l.mode != AutomationMode::Off)) {
    return r.fail("automação: modo desconhecido");
  }
  l.visible = r.boolean(lo, "visible", lw);
  if (yyjson_val* pts = r.array(lo, "points", lw)) {
    std::size_t k = 0;
    std::size_t m = 0;
    yyjson_val* po = nullptr;
    yyjson_arr_foreach(pts, k, m, po) {
      if (!yyjson_is_arr(po) || yyjson_arr_size(po) != 3 || !yyjson_is_int(yyjson_arr_get(po, 0)) ||
          !yyjson_is_num(yyjson_arr_get(po, 1)) || !yyjson_is_str(yyjson_arr_get(po, 2))) {
        return r.fail("automação: ponto inválido");
      }
      AutomationPoint p;
      p.time = yyjson_get_sint(yyjson_arr_get(po, 0));
      p.value = yyjson_get_num(yyjson_arr_get(po, 1));
      p.curve = r.curve(yyjson_get_str(yyjson_arr_get(po, 2)), lw);
      if (p.time < 0 || !(p.value >= 0.0 && p.value <= 1.0) ||
          (!l.points.empty() && p.time < l.points.back().time)) {
        return r.fail("automação: ponto fora de ordem ou da faixa");
      }
      l.points.push_back(p);
    }
  }
  *out = std::move(l);
  return r.ok();
}

bool parseOfxSlot(Reader& r, yyjson_val* so, OfxSlot* out) {
  const char* sw = "plugin OFX";
  if (!yyjson_is_obj(so)) {
    return r.fail("plugin OFX: não é objeto");
  }
  OfxSlot s;
  s.id = r.id(so, "id", sw);
  s.pluginId = r.string(so, "pluginId", sw);
  s.versionMajor = static_cast<int>(r.integer(so, "version", sw));
  s.name = r.string(so, "name", sw);
  s.path = r.string(so, "path", sw);
  s.bypass = r.boolean(so, "bypass", sw);
  if (yyjson_val* params = r.array(so, "params", sw)) {
    std::size_t i = 0;
    std::size_t n = 0;
    yyjson_val* po = nullptr;
    yyjson_arr_foreach(params, i, n, po) {
      if (!yyjson_is_obj(po)) {
        return r.fail("parâmetro OFX: não é objeto");
      }
      OfxParamValue v;
      v.name = r.string(po, "name", sw);
      if (yyjson_val* nums = r.array(po, "numbers", sw)) {
        std::size_t k = 0;
        std::size_t m = 0;
        yyjson_val* x = nullptr;
        yyjson_arr_foreach(nums, k, m, x) {
          if (!yyjson_is_num(x) || !std::isfinite(yyjson_get_num(x))) {
            return r.fail("parâmetro OFX: número inválido");
          }
          v.numbers.push_back(yyjson_get_num(x));
        }
      }
      v.text = r.string(po, "text", sw);
      s.params.push_back(std::move(v));
    }
  }
  if (r.format >= 6) {
    s.general = r.boolean(so, "general", sw);
    s.isolated = r.boolean(so, "isolated", sw);
    if (yyjson_val* inputs = r.array(so, "inputs", sw)) {
      std::size_t i = 0;
      std::size_t n = 0;
      yyjson_val* io = nullptr;
      yyjson_arr_foreach(inputs, i, n, io) {
        if (!yyjson_is_obj(io)) {
          return r.fail("entrada OFX: não é objeto");
        }
        OfxInput in;
        in.clip = r.string(io, "clip", sw);
        in.track = r.id(io, "track", sw);
        s.inputs.push_back(std::move(in));
      }
    }
  }
  *out = std::move(s);
  return r.ok();
}

bool parseVideoProps(Reader& r, yyjson_val* o, Clip* c) {
  const char* vw = "vídeo do clip";
  VideoProps& v = c->video;
  v.opacity = r.number(o, "opacity", vw);
  v.x = r.number(o, "x", vw);
  v.y = r.number(o, "y", vw);
  v.scale = r.number(o, "scale", vw);
  v.rotation = r.number(o, "rotation", vw);
  if (yyjson_val* crop = r.array(o, "crop", vw)) {
    double* sides[4] = {&v.cropLeft, &v.cropTop, &v.cropRight, &v.cropBottom};
    if (yyjson_arr_size(crop) != 4) {
      return r.fail("vídeo do clip: recorte inválido");
    }
    for (std::size_t i = 0; i < 4; ++i) {
      yyjson_val* x = yyjson_arr_get(crop, i);
      if (!yyjson_is_num(x) || !(yyjson_get_num(x) >= 0.0 && yyjson_get_num(x) <= 1.0)) {
        return r.fail("vídeo do clip: recorte inválido");
      }
      *sides[i] = yyjson_get_num(x);
    }
  }
  if (r.ok() && (!(v.opacity >= 0.0 && v.opacity <= 1.0) || !(v.scale > 0.0) ||
                 v.cropLeft + v.cropRight >= 1.0 || v.cropTop + v.cropBottom >= 1.0)) {
    return r.fail("vídeo do clip: valores fora da faixa");
  }
  if (!parseBlendMode(r.string(o, "blend", vw).c_str(), &v.blend)) {
    return r.fail("vídeo do clip: mistura desconhecida");
  }
  if (yyjson_val* effects = r.array(o, "effects", vw)) {
    std::size_t i = 0;
    std::size_t n = 0;
    yyjson_val* so = nullptr;
    yyjson_arr_foreach(effects, i, n, so) {
      OfxSlot s;
      if (!parseOfxSlot(r, so, &s)) {
        return false;
      }
      v.effects.push_back(std::move(s));
    }
  }
  if (c->kind == ClipKind::Generator) {
    if (yyjson_val* g = r.object(o, "generator", vw);
        g == nullptr || !parseOfxSlot(r, g, &v.generator)) {
      return r.fail("clip gerador: sem plugin");
    }
  }
  if (yyjson_val* tr = r.object(o, "transition", vw)) {
    if (!parseTransitionKind(r.string(tr, "kind", vw).c_str(), &v.transition.kind)) {
      return r.fail("vídeo do clip: transição desconhecida");
    }
    if (v.transition.kind == TransitionKind::Ofx) {
      yyjson_val* plugin = r.object(tr, "plugin", vw);
      if (plugin == nullptr || !parseOfxSlot(r, plugin, &v.transition.plugin)) {
        return r.fail("transição OFX: sem plugin");
      }
    }
  }
  if (yyjson_val* lanes = r.array(o, "automation", vw)) {
    std::size_t i = 0;
    std::size_t n = 0;
    yyjson_val* lo = nullptr;
    yyjson_arr_foreach(lanes, i, n, lo) {
      AutomationLane l;
      if (!parseLane(r, lo, &l)) {
        return false;
      }
      v.automation.push_back(std::move(l));
    }
  }
  return r.ok();
}

bool parseTrack(Reader& r, yyjson_val* o, const ParseOptions& options, Track* t) {
  if (!yyjson_is_obj(o)) {
    return r.fail("trilha: não é objeto");
  }
  const char* where = "trilha";
  t->id = r.id(o, "id", where);
  if (!parseKind(r.string(o, "kind", where), &t->kind)) {
    return r.fail("trilha: tipo desconhecido");
  }
  t->name = r.string(o, "name", where);
  t->volumeDb = r.real32(o, "volumeDb", where, kMinVolumeDb, kMaxVolumeDb);
  t->pan = r.real32(o, "pan", where, -1.0f, 1.0f);
  t->mute = r.boolean(o, "mute", where);
  t->solo = r.boolean(o, "solo", where);
  t->output = r.id(o, "output", where);
  // 2 -> 3: sem entrada, desarmada, sem monitoração.
  if (r.format >= 3) {
    if (yyjson_val* input = r.object(o, "input", where)) {
      const std::string kind = r.string(input, "kind", where);
      if (kind == "audio") {
        t->input.kind = InputKind::Audio;
      } else if (kind == "midi") {
        t->input.kind = InputKind::Midi;
      } else if (kind != "none") {
        return r.fail("trilha: entrada desconhecida");
      }
      t->input.channel = static_cast<int>(r.integer(input, "channel", where));
      t->input.stereo = r.boolean(input, "stereo", where);
      if (r.ok() && (t->input.channel < 0 || t->input.channel > 1023)) {
        return r.fail("trilha: canal de entrada inválido");
      }
    }
    t->armed = r.boolean(o, "armed", where);
    t->monitor = r.boolean(o, "monitor", where);
  }

  if (yyjson_val* clips = r.array(o, "clips", where)) {
    std::size_t i = 0;
    std::size_t n = 0;
    yyjson_val* co = nullptr;
    yyjson_arr_foreach(clips, i, n, co) {
      const char* cw = "clip";
      if (!yyjson_is_obj(co)) {
        return r.fail("clip: não é objeto");
      }
      Clip c;
      c.id = r.id(co, "id", cw);
      c.media = r.id(co, "media", cw);
      c.stream = static_cast<int>(r.integer(co, "stream", cw));
      c.start = r.integer(co, "start", cw);
      c.length = r.integer(co, "length", cw);
      c.sourceOffset = r.integer(co, "offset", cw);
      c.gainDb = r.real32(co, "gainDb", cw, kMinVolumeDb, 24.0f);
      c.fadeIn = r.fade(co, "fadeIn", cw);
      c.fadeOut = r.fade(co, "fadeOut", cw);
      c.linkGroup = r.id(co, "link", cw);
      // 2 -> 3: todo clip é de áudio.
      if (r.format >= 3) {
        const std::string kind = r.string(co, "kind", cw);
        if (kind == "midi") {
          c.kind = ClipKind::Midi;
        } else if (kind == "video" && r.format >= 4) {
          c.kind = ClipKind::Video;
        } else if (kind == "generator" && r.format >= 5) {
          c.kind = ClipKind::Generator;
        } else if (kind != "audio") {
          return r.fail("clip: tipo desconhecido");
        }
      }
      if (r.ok() && (c.start < 0 || c.length <= 0 || c.sourceOffset < 0 || c.stream < 0 ||
                     c.fadeIn.length < 0 || c.fadeOut.length < 0 ||
                     c.fadeIn.length + c.fadeOut.length > c.length)) {
        return r.fail("clip: tempos inválidos");
      }
      if (c.kind == ClipKind::Midi) {
        if (c.media != kNoId) {
          return r.fail("clip MIDI: com mídia");
        }
        if (yyjson_val* notes = r.array(co, "notes", cw)) {
          std::size_t k = 0;
          std::size_t m = 0;
          yyjson_val* no = nullptr;
          yyjson_arr_foreach(notes, k, m, no) {
            // 5 -> 6: a expressão da nota (sétimo item) é nova.
            const std::size_t size = yyjson_is_arr(no) ? yyjson_arr_size(no) : 0;
            bool ok = (size == 6 || (size == 7 && r.format >= 6)) &&
                      yyjson_is_uint(yyjson_arr_get(no, 0));
            for (std::size_t f = 1; ok && f < 6; ++f) {
              ok = yyjson_is_int(yyjson_arr_get(no, f));
            }
            if (!ok) {
              return r.fail("clip MIDI: nota inválida");
            }
            MidiNote note;
            note.id = yyjson_get_uint(yyjson_arr_get(no, 0));
            note.start = yyjson_get_sint(yyjson_arr_get(no, 1));
            note.length = yyjson_get_sint(yyjson_arr_get(no, 2));
            note.key = static_cast<int>(yyjson_get_sint(yyjson_arr_get(no, 3)));
            note.velocity = static_cast<int>(yyjson_get_sint(yyjson_arr_get(no, 4)));
            note.channel = static_cast<int>(yyjson_get_sint(yyjson_arr_get(no, 5)));
            if (note.start < 0 || note.length <= 0 || note.key < 0 || note.key > 127 ||
                note.velocity < 1 || note.velocity > 127 || note.channel < 0 || note.channel > 15) {
              return r.fail("clip MIDI: nota fora da faixa");
            }
            if (size == 7 && !parseExpression(r, yyjson_arr_get(no, 6), &note)) {
              return false;
            }
            c.notes.push_back(std::move(note));
          }
        }
        edits::sortNotes(c);
      }
      // 4 -> 5: clips de vídeo com as propriedades padrão.
      if ((c.kind == ClipKind::Video && r.format >= 5) || c.kind == ClipKind::Generator) {
        yyjson_val* vo = r.object(co, "video", cw);
        if (vo == nullptr || !parseVideoProps(r, vo, &c)) {
          return false;
        }
      }
      t->clips.push_back(std::move(c));
    }
  }

  if (yyjson_val* inserts = r.array(o, "inserts", where)) {
    std::size_t i = 0;
    std::size_t n = 0;
    yyjson_val* so = nullptr;
    yyjson_arr_foreach(inserts, i, n, so) {
      const char* sw = "plugin";
      if (!yyjson_is_obj(so)) {
        return r.fail("plugin: não é objeto");
      }
      PluginSlot s;
      s.id = r.id(so, "id", sw);
      s.format = r.string(so, "format", sw);
      s.pluginId = r.string(so, "pluginId", sw);
      s.name = r.string(so, "name", sw);
      s.vendor = r.string(so, "vendor", sw);
      s.path = r.string(so, "path", sw);
      s.bypass = r.boolean(so, "bypass", sw);
      s.sandboxed = r.boolean(so, "sandboxed", sw);
      // Formato 1 -> 2: slots sem controladores MIDI.
      if (r.format >= 2) {
        if (yyjson_val* midi = r.array(so, "midi", sw)) {
          std::size_t mi = 0;
          std::size_t mn = 0;
          yyjson_val* mo = nullptr;
          yyjson_arr_foreach(midi, mi, mn, mo) {
            if (!yyjson_is_obj(mo)) {
              return r.fail("controlador MIDI: não é objeto");
            }
            MidiControl m;
            m.channel = static_cast<int>(r.integer(mo, "channel", "controlador MIDI"));
            m.controller = static_cast<int>(r.integer(mo, "controller", "controlador MIDI"));
            const std::uint64_t param = r.id(mo, "param", "controlador MIDI");
            if (r.ok() && (m.channel < -1 || m.channel > 15 || m.controller < 0 ||
                           m.controller > 127 || param > UINT32_MAX)) {
              return r.fail("controlador MIDI: valores fora da faixa");
            }
            m.param = static_cast<std::uint32_t>(param);
            s.midi.push_back(m);
          }
        }
      }
      if (r.format >= 6) {
        if (yyjson_val* polyMods = r.array(so, "polyMods", sw)) {
          std::size_t mi = 0;
          std::size_t mn = 0;
          yyjson_val* mo = nullptr;
          yyjson_arr_foreach(polyMods, mi, mn, mo) {
            if (!yyjson_is_obj(mo)) {
              return r.fail("modulação polifônica: não é objeto");
            }
            PolyModulation m;
            const std::string source = r.string(mo, "source", "modulação polifônica");
            const std::uint64_t param = r.id(mo, "param", "modulação polifônica");
            m.depth = r.number(mo, "depth", "modulação polifônica");
            if (r.ok() &&
                (!parseNoteExpressionKey(source.c_str(), &m.source) || param > UINT32_MAX ||
                 !std::isfinite(m.depth) || m.depth < -1.0 || m.depth > 1.0)) {
              return r.fail("modulação polifônica: valores fora da faixa");
            }
            m.param = static_cast<std::uint32_t>(param);
            s.polyMods.push_back(m);
          }
        }
      }
      std::vector<std::uint8_t> bytes;
      if (yyjson_obj_get(so, "stateFile") != nullptr) {
        const std::string rel = r.string(so, "stateFile", sw);
        const std::uint64_t size = r.id(so, "stateSize", sw);
        if (rel.find("..") != std::string::npos || rel.find(':') != std::string::npos) {
          return r.fail("plugin: caminho de estado inválido");
        }
        if (r.ok() && (options.readState == nullptr ||
                       !options.readState(options.readStateContext, rel, &bytes))) {
          return r.fail(std::format("plugin \"{}\": estado {} não encontrado", s.name, rel));
        }
        if (bytes.size() != size) {
          return r.fail(std::format("plugin \"{}\": estado {} com tamanho errado", s.name, rel));
        }
      } else if (!base64Decode(r.string(so, "state", sw), &bytes)) {
        return r.fail("plugin: estado em base64 inválido");
      }
      s.state = Blob(std::move(bytes));
      t->inserts.push_back(std::move(s));
    }
  }

  if (yyjson_val* sends = r.array(o, "sends", where)) {
    std::size_t i = 0;
    std::size_t n = 0;
    yyjson_val* so = nullptr;
    yyjson_arr_foreach(sends, i, n, so) {
      if (!yyjson_is_obj(so)) {
        return r.fail("envio: não é objeto");
      }
      Send s;
      s.id = r.id(so, "id", "envio");
      s.target = r.id(so, "target", "envio");
      s.levelDb = r.real32(so, "levelDb", "envio", kMinVolumeDb, kMaxVolumeDb);
      s.preFader = r.boolean(so, "preFader", "envio");
      t->sends.push_back(s);
    }
  }

  if (yyjson_val* lanes = r.array(o, "automation", where)) {
    std::size_t i = 0;
    std::size_t n = 0;
    yyjson_val* lo = nullptr;
    yyjson_arr_foreach(lanes, i, n, lo) {
      AutomationLane l;
      if (!parseLane(r, lo, &l)) {
        return false;
      }
      t->automation.push_back(std::move(l));
    }
  }
  edits::sortClips(*t);
  return r.ok();
}

// Ids dos slots OFX e das faixas de um clip de vídeo, e os alvos das faixas.
template <typename Claim>
bool validateVideo(Reader& r, const Clip& c, const Claim& claim) {
  const VideoProps& v = c.video;
  std::vector<const OfxSlot*> slots;
  slots.reserve(v.effects.size() + 1);
  for (const OfxSlot& s : v.effects) {
    slots.push_back(&s);
  }
  if (c.kind == ClipKind::Generator) {
    slots.push_back(&v.generator);
  }
  if (v.transition.kind == TransitionKind::Ofx) {
    slots.push_back(&v.transition.plugin);
  }
  for (const OfxSlot* s : slots) {
    if (!claim(s->id, "plugin OFX")) {
      return false;
    }
  }
  for (const AutomationLane& l : v.automation) {
    if (!claim(l.id, "automação")) {
      return false;
    }
    if (l.target.kind == AutomationTargetKind::Opacity) {
      continue;
    }
    if (l.target.kind != AutomationTargetKind::OfxParam ||
        std::none_of(slots.begin(), slots.end(),
                     [&](const OfxSlot* s) { return s->id == l.target.slot; })) {
      return r.fail(std::format("automação {}: alvo inválido no clip {}", l.id, c.id));
    }
  }
  return true;
}

// Ids únicos, referências válidas, roteamento sem ciclo.
bool validate(Reader& r, const Project& p) {
  std::set<Id> ids;
  Id maxId = 0;
  const auto claim = [&](Id id, const char* what) {
    if (id == kNoId || !ids.insert(id).second) {
      return r.fail(std::format("{}: id {} repetido ou zero", what, id));
    }
    maxId = std::max(maxId, id);
    return true;
  };
  for (const Media& m : p.media) {
    if (!claim(m.id, "mídia")) {
      return false;
    }
  }
  std::vector<const Track*> all;
  all.reserve(p.tracks.size() + 1);
  for (const Track& t : p.tracks) {
    all.push_back(&t);
  }
  all.push_back(&p.master);
  for (const Track* t : all) {
    if (!claim(t->id, "trilha")) {
      return false;
    }
    if ((t == &p.master) != (t->kind == TrackKind::Master)) {
      return r.fail("trilha: master fora do lugar");
    }
    for (const Clip& c : t->clips) {
      if (!claim(c.id, "clip")) {
        return false;
      }
      maxId = std::max(maxId, c.linkGroup);
      for (const MidiNote& n : c.notes) {
        if (!claim(n.id, "nota")) {
          return false;
        }
      }
      const Media* m = p.findMedia(c.media);
      const bool noMedia = c.kind == ClipKind::Midi || c.kind == ClipKind::Generator;
      if (m == nullptr && !noMedia) {
        return r.fail(std::format("clip {}: mídia {} não existe", c.id, c.media));
      }
      if (noMedia && c.media != kNoId) {
        return r.fail(std::format("clip {}: com mídia", c.id));
      }
      if (!validateVideo(r, c, claim)) {
        return false;
      }
      const TrackKind home = c.kind == ClipKind::Video || c.kind == ClipKind::Generator
                                 ? TrackKind::Video
                                 : TrackKind::Audio;
      if (t->kind != home) {
        return r.fail(std::format("clip {}: em trilha de outro tipo", c.id));
      }
    }
    for (const PluginSlot& s : t->inserts) {
      if (!claim(s.id, "plugin")) {
        return false;
      }
    }
    for (const Send& s : t->sends) {
      if (!claim(s.id, "envio")) {
        return false;
      }
    }
    for (const AutomationLane& l : t->automation) {
      if (!claim(l.id, "automação")) {
        return false;
      }
      if (l.target.kind == AutomationTargetKind::Opacity ||
          l.target.kind == AutomationTargetKind::OfxParam) {
        return r.fail(std::format("automação {}: alvo de clip de vídeo numa trilha", l.id));
      }
      if (l.target.kind == AutomationTargetKind::PluginParam &&
          std::none_of(t->inserts.begin(), t->inserts.end(),
                       [&](const PluginSlot& s) { return s.id == l.target.slot; })) {
        return r.fail(std::format("automação {}: plugin {} não existe", l.id, l.target.slot));
      }
    }
  }
  for (const Track* t : all) {
    std::vector<Id> targets;
    if (t->output != kNoId) {
      targets.push_back(t->output);
    }
    for (const Send& s : t->sends) {
      targets.push_back(s.target);
    }
    for (const Id target : targets) {
      const Track* bus = p.findTrack(target);
      if (bus == nullptr || bus->kind != TrackKind::Bus || t == &p.master) {
        return r.fail(std::format("trilha {}: saída ou envio para {} inválido", t->id, target));
      }
    }
  }
  for (const Track* t : all) {
    // Cada trilha alcança o master sem voltar a si mesma.
    std::vector<Id> stack;
    if (t->output != kNoId) {
      stack.push_back(t->output);
    }
    for (const Send& s : t->sends) {
      stack.push_back(s.target);
    }
    std::set<Id> seen;
    while (!stack.empty()) {
      const Id id = stack.back();
      stack.pop_back();
      if (id == t->id) {
        return r.fail(std::format("trilha {}: roteamento em ciclo", t->id));
      }
      if (!seen.insert(id).second) {
        continue;
      }
      const Track* next = p.findTrack(id);
      if (next->output != kNoId) {
        stack.push_back(next->output);
      }
      for (const Send& s : next->sends) {
        stack.push_back(s.target);
      }
    }
  }
  if (p.nextId <= maxId) {
    return r.fail("nextId menor que um id em uso");
  }
  return true;
}

}  // namespace

bool parseProject(std::string_view json, const ParseOptions& options, Project* out,
                  std::string* error) {
  yyjson_read_err err{};
  yyjson_doc* doc = yyjson_read_opts(const_cast<char*>(json.data()),  // NOLINT: só leitura
                                     json.size(), YYJSON_READ_NOFLAG, nullptr, &err);
  if (doc == nullptr) {
    if (error != nullptr) {
      *error = std::format("JSON inválido na posição {}: {}", err.pos, err.msg);
    }
    return false;
  }
  struct DocGuard {
    yyjson_doc* doc;
    ~DocGuard() { yyjson_doc_free(doc); }
  } guard{doc};

  Reader r(error);
  yyjson_val* root = yyjson_doc_get_root(doc);
  if (!yyjson_is_obj(root)) {
    return r.fail("o arquivo não é um objeto JSON");
  }
  const std::int64_t format = r.integer(root, "format", "projeto");
  if (!r.ok()) {
    return false;
  }
  if (format > Project::kFormat) {
    return r.fail(
        std::format("formato {} é mais novo que este programa ({})", format, Project::kFormat));
  }
  if (format < 1) {
    return r.fail("formato inválido");
  }
  // Migrações (seção 4): cada leitura que mudou consulta r.format.
  // 1 -> 2: slots de plugin ganham "midi" (vazio nos arquivos do formato 1).
  // 2 -> 3: clips ganham "kind" (todos de áudio) e as notas dos clips MIDI;
  //         trilhas ganham "input", "armed" e "monitor"; a automação, os
  //         modos de gravação.
  // 3 -> 4: clips de vídeo; fluxos ganham "width", "height" e "frameRate".
  // 5 -> 6: slots OFX ganham "general" e "inputs" (contexto geral) e
  //         "isolated" (processo à parte); notas, a expressão (sétimo
  //         item); slots de plugin, "polyMods" (modulação polifônica).
  r.format = format;

  Project p;
  if (yyjson_val* so = r.object(root, "settings", "projeto")) {
    ProjectSettings& s = p.settings;
    s.sampleRate = static_cast<int>(r.integer(so, "sampleRate", "settings"));
    yyjson_val* fr = r.array(so, "frameRate", "settings");
    if (fr != nullptr && (yyjson_arr_size(fr) != 2 || !yyjson_is_int(yyjson_arr_get(fr, 0)) ||
                          !yyjson_is_int(yyjson_arr_get(fr, 1)))) {
      return r.fail("settings: frameRate inválido");
    }
    if (fr != nullptr) {
      s.frameRate =
          Rational{yyjson_get_sint(yyjson_arr_get(fr, 0)), yyjson_get_sint(yyjson_arr_get(fr, 1))};
    }
    s.width = static_cast<int>(r.integer(so, "width", "settings"));
    s.height = static_cast<int>(r.integer(so, "height", "settings"));
    if (r.ok() && (s.sampleRate < 8000 || s.sampleRate > 768000 || s.frameRate.num <= 0 ||
                   s.frameRate.den <= 0 || s.width <= 0 || s.height <= 0 || s.width > 16384 ||
                   s.height > 16384)) {
      return r.fail("settings: valores fora da faixa");
    }
    s.tempo.points.clear();
    if (yyjson_val* tempo = r.array(so, "tempo", "settings")) {
      std::size_t i = 0;
      std::size_t n = 0;
      yyjson_val* po = nullptr;
      yyjson_arr_foreach(tempo, i, n, po) {
        if (!yyjson_is_obj(po)) {
          return r.fail("tempo: ponto inválido");
        }
        TempoPoint tp;
        tp.time = r.integer(po, "time", "tempo");
        tp.bpm = r.number(po, "bpm", "tempo");
        tp.numerator = static_cast<int>(r.integer(po, "numerator", "tempo"));
        tp.denominator = static_cast<int>(r.integer(po, "denominator", "tempo"));
        const bool pow2 = tp.denominator > 0 && (tp.denominator & (tp.denominator - 1)) == 0;
        if (r.ok() &&
            (tp.bpm < 1.0 || tp.bpm > 999.0 || tp.numerator < 1 || tp.numerator > 64 || !pow2 ||
             tp.denominator > 64 ||
             (s.tempo.points.empty() ? tp.time != 0 : tp.time <= s.tempo.points.back().time))) {
          return r.fail("tempo: ponto fora da faixa ou da ordem");
        }
        s.tempo.points.push_back(tp);
      }
    }
    if (r.ok() && s.tempo.points.empty()) {
      return r.fail("tempo: mapa vazio");
    }
  }
  p.nextId = r.id(root, "nextId", "projeto");

  if (yyjson_val* media = r.array(root, "media", "projeto")) {
    std::size_t i = 0;
    std::size_t n = 0;
    yyjson_val* mo = nullptr;
    yyjson_arr_foreach(media, i, n, mo) {
      const char* mw = "mídia";
      if (!yyjson_is_obj(mo)) {
        return r.fail("mídia: não é objeto");
      }
      Media m;
      m.id = r.id(mo, "id", mw);
      m.path = mediaPathFromFile(r.string(mo, "path", mw), options.projectDir);
      m.fileSize = r.id(mo, "size", mw);
      m.fileTime = r.id(mo, "time", mw);
      const std::string hash = r.string(mo, "hash", mw);
      char* end = nullptr;
      m.quickHash = std::strtoull(hash.c_str(), &end, 16);
      if (r.ok() && (hash.size() != 16 || end != hash.c_str() + 16)) {
        return r.fail("mídia: hash inválido");
      }
      m.duration = r.integer(mo, "duration", mw);
      m.proxyPath = r.string(mo, "proxy", mw);
      if (!m.proxyPath.empty()) {
        m.proxyPath = mediaPathFromFile(m.proxyPath, options.projectDir);
      }
      if (yyjson_val* streams = r.array(mo, "streams", mw)) {
        std::size_t k = 0;
        std::size_t c = 0;
        yyjson_val* sto = nullptr;
        yyjson_arr_foreach(streams, k, c, sto) {
          if (!yyjson_is_obj(sto)) {
            return r.fail("mídia: fluxo inválido");
          }
          MediaStream st;
          const std::string kind = r.string(sto, "kind", mw);
          if (kind != "audio" && kind != "video") {
            return r.fail("mídia: tipo de fluxo desconhecido");
          }
          st.kind = kind == "audio" ? MediaStream::Kind::Audio : MediaStream::Kind::Video;
          st.index = static_cast<int>(r.integer(sto, "index", mw));
          st.sampleRate = static_cast<int>(r.integer(sto, "sampleRate", mw));
          st.channels = static_cast<int>(r.integer(sto, "channels", mw));
          st.duration = r.integer(sto, "duration", mw);
          // 3 -> 4: fluxos de vídeo sem tamanho nem taxa (ficam 0).
          if (r.format >= 4) {
            st.width = static_cast<int>(r.integer(sto, "width", mw));
            st.height = static_cast<int>(r.integer(sto, "height", mw));
            yyjson_val* rate = r.array(sto, "frameRate", mw);
            if (rate != nullptr) {
              if (yyjson_arr_size(rate) != 2 || !yyjson_is_int(yyjson_arr_get(rate, 0)) ||
                  !yyjson_is_int(yyjson_arr_get(rate, 1))) {
                return r.fail("mídia: taxa de quadros inválida");
              }
              st.frameRate = {yyjson_get_sint(yyjson_arr_get(rate, 0)),
                              yyjson_get_sint(yyjson_arr_get(rate, 1))};
            }
          }
          if (r.ok() && (st.index < 0 || st.sampleRate < 0 || st.channels < 0 || st.channels > 64 ||
                         st.duration < 0 || st.width < 0 || st.height < 0 || st.width > 16384 ||
                         st.height > 16384 || st.frameRate.num < 0 || st.frameRate.den <= 0)) {
            return r.fail("mídia: fluxo fora da faixa");
          }
          m.streams.push_back(st);
        }
      }
      if (r.ok() && m.duration < 0) {
        return r.fail("mídia: duração inválida");
      }
      p.media.push_back(std::move(m));
    }
  }

  if (yyjson_val* tracks = r.array(root, "tracks", "projeto")) {
    std::size_t i = 0;
    std::size_t n = 0;
    yyjson_val* to = nullptr;
    yyjson_arr_foreach(tracks, i, n, to) {
      Track t;
      if (!parseTrack(r, to, options, &t)) {
        return false;
      }
      p.tracks.push_back(std::move(t));
    }
  }
  if (yyjson_val* master = r.object(root, "master", "projeto")) {
    if (!parseTrack(r, master, options, &p.master)) {
      return false;
    }
  }
  if (!r.ok() || !validate(r, p)) {
    return false;
  }
  *out = std::move(p);
  return true;
}

}  // namespace naar::model
