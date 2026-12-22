#include "scanner/plugin_cache.h"

#include <yyjson.h>

#include <algorithm>
#include <cstdlib>
#include <memory>
#include <string>
#include <vector>

#include "platform/win/files.h"
#include "platform/win/paths.h"

namespace naar::scanner {

using plugins::PluginDescription;
using plugins::PluginFormat;

namespace {

constexpr yyjson_read_flag kReadFlags =
    YYJSON_READ_ALLOW_COMMENTS | YYJSON_READ_ALLOW_TRAILING_COMMAS;

struct DocDeleter {
  void operator()(yyjson_doc* d) const { yyjson_doc_free(d); }
  void operator()(yyjson_mut_doc* d) const { yyjson_mut_doc_free(d); }
};
using Doc = std::unique_ptr<yyjson_doc, DocDeleter>;
using MutDoc = std::unique_ptr<yyjson_mut_doc, DocDeleter>;

Doc readJson(std::string_view json) {
  return Doc(
      yyjson_read_opts(const_cast<char*>(json.data()), json.size(), kReadFlags, nullptr, nullptr));
}

std::string str(yyjson_val* obj, const char* key) {
  const char* s = yyjson_get_str(yyjson_obj_get(obj, key));
  return s != nullptr ? s : "";
}

std::int64_t integer(yyjson_val* obj, const char* key, std::int64_t fallback) {
  yyjson_val* v = yyjson_obj_get(obj, key);
  return yyjson_is_int(v) ? yyjson_get_sint(v) : fallback;
}

std::uint64_t uinteger(yyjson_val* obj, const char* key) {
  yyjson_val* v = yyjson_obj_get(obj, key);
  return yyjson_is_uint(v) ? yyjson_get_uint(v) : 0;
}

bool boolean(yyjson_val* obj, const char* key) {
  return yyjson_get_bool(yyjson_obj_get(obj, key));
}

using plugins::formatKey;

bool parseFormat(std::string_view s, PluginFormat& out) {
  return plugins::parseFormatKey(s, out);
}

yyjson_mut_val* writeDescription(yyjson_mut_doc* doc, yyjson_mut_val* arr,
                                 const PluginDescription& d) {
  yyjson_mut_val* o = yyjson_mut_arr_add_obj(doc, arr);
  yyjson_mut_obj_add_str(doc, o, "format", formatKey(d.format));
  yyjson_mut_obj_add_strcpy(doc, o, "id", d.id.c_str());
  yyjson_mut_obj_add_strcpy(doc, o, "name", d.name.c_str());
  yyjson_mut_obj_add_strcpy(doc, o, "vendor", d.vendor.c_str());
  yyjson_mut_obj_add_strcpy(doc, o, "version", d.version.c_str());
  yyjson_mut_obj_add_strcpy(doc, o, "category", d.category.c_str());
  yyjson_mut_obj_add_strcpy(doc, o, "path", d.path.c_str());
  yyjson_mut_obj_add_bool(doc, o, "instrument", d.isInstrument);
  yyjson_mut_obj_add_int(doc, o, "inputs", d.mainInputChannels);
  yyjson_mut_obj_add_int(doc, o, "outputs", d.mainOutputChannels);
  yyjson_mut_obj_add_int(doc, o, "editor", d.hasEditor);
  return o;
}

bool readDescription(yyjson_val* o, PluginDescription& d) {
  if (!yyjson_is_obj(o) || !parseFormat(str(o, "format"), d.format)) {
    return false;
  }
  d.id = str(o, "id");
  d.name = str(o, "name");
  d.vendor = str(o, "vendor");
  d.version = str(o, "version");
  d.category = str(o, "category");
  d.path = str(o, "path");
  d.isInstrument = boolean(o, "instrument");
  d.mainInputChannels = static_cast<int>(integer(o, "inputs", -1));
  d.mainOutputChannels = static_cast<int>(integer(o, "outputs", -1));
  d.hasEditor = static_cast<int>(integer(o, "editor", -1));
  return !d.id.empty() && !d.path.empty();
}

// --- Efeitos OFX -------------------------------------------------------------

const char* contextKey(video::EffectHost::Context c) {
  switch (c) {
    case video::EffectHost::Context::Filter:
      return "filter";
    case video::EffectHost::Context::Generator:
      return "generator";
    case video::EffectHost::Context::Transition:
      return "transition";
    case video::EffectHost::Context::General:
      return "general";
  }
  return "filter";
}

bool parseContextKey(const std::string& s, video::EffectHost::Context* out) {
  if (s == "filter") {
    *out = video::EffectHost::Context::Filter;
  } else if (s == "generator") {
    *out = video::EffectHost::Context::Generator;
  } else if (s == "transition") {
    *out = video::EffectHost::Context::Transition;
  } else if (s == "general") {
    *out = video::EffectHost::Context::General;
  } else {
    return false;
  }
  return true;
}

void addNumbers(yyjson_mut_doc* doc, yyjson_mut_val* o, const char* key,
                const std::vector<double>& v) {
  yyjson_mut_val* a = yyjson_mut_obj_add_arr(doc, o, key);
  for (const double x : v) {
    yyjson_mut_arr_add_real(doc, a, x);
  }
}

void addStrings(yyjson_mut_doc* doc, yyjson_mut_val* o, const char* key,
                const std::vector<std::string>& v) {
  yyjson_mut_val* a = yyjson_mut_obj_add_arr(doc, o, key);
  for (const std::string& s : v) {
    yyjson_mut_arr_add_strcpy(doc, a, s.c_str());
  }
}

std::vector<double> numbers(yyjson_val* obj, const char* key) {
  std::vector<double> out;
  std::size_t i = 0;
  std::size_t n = 0;
  yyjson_val* v = nullptr;
  yyjson_arr_foreach(yyjson_obj_get(obj, key), i, n, v) {
    out.push_back(yyjson_get_num(v));
  }
  return out;
}

std::vector<std::string> strings(yyjson_val* obj, const char* key) {
  std::vector<std::string> out;
  std::size_t i = 0;
  std::size_t n = 0;
  yyjson_val* v = nullptr;
  yyjson_arr_foreach(yyjson_obj_get(obj, key), i, n, v) {
    const char* s = yyjson_get_str(v);
    out.emplace_back(s != nullptr ? s : "");
  }
  return out;
}

void writeEffect(yyjson_mut_doc* doc, yyjson_mut_val* arr, const ofx::PluginInfo& e) {
  yyjson_mut_val* o = yyjson_mut_arr_add_obj(doc, arr);
  yyjson_mut_obj_add_strcpy(doc, o, "id", e.id.c_str());
  yyjson_mut_obj_add_int(doc, o, "versionMajor", e.versionMajor);
  yyjson_mut_obj_add_int(doc, o, "versionMinor", e.versionMinor);
  yyjson_mut_obj_add_strcpy(doc, o, "label", e.label.c_str());
  yyjson_mut_obj_add_strcpy(doc, o, "grouping", e.grouping.c_str());
  yyjson_mut_obj_add_strcpy(doc, o, "description", e.description.c_str());
  yyjson_mut_obj_add_strcpy(doc, o, "path", e.path.c_str());
  yyjson_mut_val* contexts = yyjson_mut_obj_add_arr(doc, o, "contexts");
  for (const ofx::PluginInfo::Context& c : e.contexts) {
    yyjson_mut_val* co = yyjson_mut_arr_add_obj(doc, contexts);
    yyjson_mut_obj_add_str(doc, co, "context", contextKey(c.context));
    yyjson_mut_val* inputs = yyjson_mut_obj_add_arr(doc, co, "inputs");
    for (const ofx::InputInfo& in : c.inputs) {
      yyjson_mut_val* io = yyjson_mut_arr_add_obj(doc, inputs);
      yyjson_mut_obj_add_strcpy(doc, io, "name", in.name.c_str());
      yyjson_mut_obj_add_strcpy(doc, io, "label", in.label.c_str());
      yyjson_mut_obj_add_bool(doc, io, "optional", in.optional);
      yyjson_mut_obj_add_bool(doc, io, "mask", in.mask);
    }
    yyjson_mut_val* params = yyjson_mut_obj_add_arr(doc, co, "params");
    for (const ofx::ParamInfo& p : c.params) {
      yyjson_mut_val* po = yyjson_mut_arr_add_obj(doc, params);
      yyjson_mut_obj_add_strcpy(doc, po, "name", p.name.c_str());
      yyjson_mut_obj_add_strcpy(doc, po, "label", p.label.c_str());
      yyjson_mut_obj_add_strcpy(doc, po, "hint", p.hint.c_str());
      yyjson_mut_obj_add_strcpy(doc, po, "parent", p.parent.c_str());
      yyjson_mut_obj_add_str(doc, po, "kind", ofx::paramKindName(p.kind));
      yyjson_mut_obj_add_int(doc, po, "dimension", p.dimension);
      yyjson_mut_obj_add_bool(doc, po, "secret", p.secret);
      yyjson_mut_obj_add_bool(doc, po, "enabled", p.enabled);
      yyjson_mut_obj_add_bool(doc, po, "animates", p.animates);
      addNumbers(doc, po, "defaults", p.defaults);
      yyjson_mut_obj_add_strcpy(doc, po, "defaultText", p.defaultText.c_str());
      addNumbers(doc, po, "low", p.low);
      addNumbers(doc, po, "high", p.high);
      yyjson_mut_obj_add_bool(doc, po, "integer", p.integer);
      addStrings(doc, po, "options", p.options);
      addStrings(doc, po, "optionValues", p.optionValues);
      addStrings(doc, po, "dimensionLabels", p.dimensionLabels);
      yyjson_mut_obj_add_int(doc, po, "digits", p.digits);
      yyjson_mut_obj_add_bool(doc, po, "multiline", p.multiline);
    }
  }
}

bool readEffect(yyjson_val* o, ofx::PluginInfo& e) {
  if (!yyjson_is_obj(o)) {
    return false;
  }
  e.id = str(o, "id");
  e.versionMajor = static_cast<int>(integer(o, "versionMajor", 1));
  e.versionMinor = static_cast<int>(integer(o, "versionMinor", 0));
  e.label = str(o, "label");
  e.grouping = str(o, "grouping");
  e.description = str(o, "description");
  e.path = str(o, "path");
  std::size_t i = 0;
  std::size_t n = 0;
  yyjson_val* c = nullptr;
  yyjson_arr_foreach(yyjson_obj_get(o, "contexts"), i, n, c) {
    ofx::PluginInfo::Context ctx;
    if (!parseContextKey(str(c, "context"), &ctx.context)) {
      continue;
    }
    std::size_t k = 0;
    std::size_t kn = 0;
    yyjson_val* io = nullptr;
    yyjson_arr_foreach(yyjson_obj_get(c, "inputs"), k, kn, io) {
      ofx::InputInfo in;
      in.name = str(io, "name");
      if (in.name.empty()) {
        continue;
      }
      in.label = str(io, "label");
      in.optional = boolean(io, "optional");
      in.mask = boolean(io, "mask");
      ctx.inputs.push_back(std::move(in));
    }
    if (ctx.context == video::EffectHost::Context::General && ctx.inputs.empty()) {
      continue;
    }
    std::size_t j = 0;
    std::size_t jn = 0;
    yyjson_val* po = nullptr;
    yyjson_arr_foreach(yyjson_obj_get(c, "params"), j, jn, po) {
      ofx::ParamInfo p;
      p.name = str(po, "name");
      if (p.name.empty() || !ofx::parseParamKind(str(po, "kind"), &p.kind)) {
        continue;
      }
      p.label = str(po, "label");
      p.hint = str(po, "hint");
      p.parent = str(po, "parent");
      p.dimension = static_cast<int>(std::clamp<std::int64_t>(integer(po, "dimension", 0), 0, 4));
      p.secret = boolean(po, "secret");
      p.enabled = boolean(po, "enabled");
      p.animates = boolean(po, "animates");
      p.defaults = numbers(po, "defaults");
      p.defaultText = str(po, "defaultText");
      p.low = numbers(po, "low");
      p.high = numbers(po, "high");
      p.integer = boolean(po, "integer");
      p.options = strings(po, "options");
      p.optionValues = strings(po, "optionValues");
      p.dimensionLabels = strings(po, "dimensionLabels");
      p.digits = static_cast<int>(integer(po, "digits", 2));
      p.multiline = boolean(po, "multiline");
      ctx.params.push_back(std::move(p));
    }
    e.contexts.push_back(std::move(ctx));
  }
  return !e.id.empty() && !e.path.empty() && !e.contexts.empty();
}

std::string writeDoc(yyjson_mut_doc* doc) {
  std::size_t len = 0;
  char* text = yyjson_mut_write(doc, YYJSON_WRITE_PRETTY_TWO_SPACES, &len);
  if (text == nullptr) {
    return {};
  }
  std::string out(text, len);
  std::free(text);
  out += '\n';
  return out;
}

}  // namespace

const char* statusName(ModuleStatus status) noexcept {
  switch (status) {
    case ModuleStatus::Ok:
      return "ok";
    case ModuleStatus::Failed:
      return "failed";
    case ModuleStatus::Blocked:
      return "blocked";
  }
  return "ok";
}

const ModuleEntry* PluginCache::find(std::string_view path) const {
  for (const ModuleEntry& m : modules) {
    if (m.path == path) {
      return &m;
    }
  }
  return nullptr;
}

ModuleEntry* PluginCache::find(std::string_view path) {
  for (ModuleEntry& m : modules) {
    if (m.path == path) {
      return &m;
    }
  }
  return nullptr;
}

void PluginCache::put(ModuleEntry entry) {
  if (ModuleEntry* existing = find(entry.path)) {
    *existing = std::move(entry);
  } else {
    modules.push_back(std::move(entry));
  }
}

void PluginCache::remove(std::string_view path) {
  std::erase_if(modules, [&](const ModuleEntry& m) { return m.path == path; });
}

std::string serializeCache(const PluginCache& cache) {
  MutDoc doc(yyjson_mut_doc_new(nullptr));
  yyjson_mut_val* root = yyjson_mut_obj(doc.get());
  yyjson_mut_doc_set_root(doc.get(), root);
  yyjson_mut_obj_add_int(doc.get(), root, "format", PluginCache::kFormatVersion);
  yyjson_mut_val* modules = yyjson_mut_obj_add_arr(doc.get(), root, "modules");
  for (const ModuleEntry& m : cache.modules) {
    yyjson_mut_val* o = yyjson_mut_arr_add_obj(doc.get(), modules);
    yyjson_mut_obj_add_str(doc.get(), o, "format", formatKey(m.format));
    yyjson_mut_obj_add_strcpy(doc.get(), o, "path", m.path.c_str());
    yyjson_mut_obj_add_uint(doc.get(), o, "size", m.size);
    yyjson_mut_obj_add_uint(doc.get(), o, "writeTime", m.writeTime);
    yyjson_mut_obj_add_str(doc.get(), o, "status", statusName(m.status));
    yyjson_mut_obj_add_strcpy(doc.get(), o, "reason", m.reason.c_str());
    yyjson_mut_obj_add_strcpy(doc.get(), o, "source", m.source.c_str());
    yyjson_mut_val* list = yyjson_mut_obj_add_arr(doc.get(), o, "plugins");
    for (const PluginDescription& d : m.plugins) {
      writeDescription(doc.get(), list, d);
    }
    if (m.format == PluginFormat::Ofx) {
      yyjson_mut_val* effects = yyjson_mut_obj_add_arr(doc.get(), o, "effects");
      for (const ofx::PluginInfo& e : m.effects) {
        writeEffect(doc.get(), effects, e);
      }
    }
  }
  return writeDoc(doc.get());
}

bool parseCache(std::string_view json, PluginCache& out) {
  Doc doc = readJson(json);
  if (!doc) {
    return false;
  }
  yyjson_val* root = yyjson_doc_get_root(doc.get());
  if (integer(root, "format", 0) != PluginCache::kFormatVersion) {
    return false;
  }
  yyjson_val* modules = yyjson_obj_get(root, "modules");
  if (!yyjson_is_arr(modules)) {
    return false;
  }
  out.modules.clear();
  std::size_t i = 0;
  std::size_t n = 0;
  yyjson_val* m = nullptr;
  yyjson_arr_foreach(modules, i, n, m) {
    ModuleEntry e;
    if (!parseFormat(str(m, "format"), e.format)) {
      continue;
    }
    e.path = str(m, "path");
    e.size = uinteger(m, "size");
    e.writeTime = uinteger(m, "writeTime");
    const std::string status = str(m, "status");
    e.status = status == "blocked"  ? ModuleStatus::Blocked
               : status == "failed" ? ModuleStatus::Failed
                                    : ModuleStatus::Ok;
    e.reason = str(m, "reason");
    e.source = str(m, "source");
    yyjson_val* list = yyjson_obj_get(m, "plugins");
    std::size_t j = 0;
    std::size_t jn = 0;
    yyjson_val* p = nullptr;
    yyjson_arr_foreach(list, j, jn, p) {
      PluginDescription d;
      if (readDescription(p, d)) {
        e.plugins.push_back(std::move(d));
      }
    }
    yyjson_val* effects = yyjson_obj_get(m, "effects");
    yyjson_arr_foreach(effects, j, jn, p) {
      ofx::PluginInfo info;
      if (readEffect(p, info)) {
        e.effects.push_back(std::move(info));
      }
    }
    if (!e.path.empty()) {
      out.modules.push_back(std::move(e));
    }
  }
  return true;
}

bool loadCache(const std::filesystem::path& file, PluginCache& out) {
  const auto text = platform::readFile(file);
  return text.has_value() && parseCache(*text, out);
}

bool saveCache(const std::filesystem::path& file, const PluginCache& cache) {
  return platform::writeFileAtomic(file, serializeCache(cache));
}

std::string serializeDescriptions(const std::vector<PluginDescription>& list,
                                  std::string_view error) {
  MutDoc doc(yyjson_mut_doc_new(nullptr));
  yyjson_mut_val* root = yyjson_mut_obj(doc.get());
  yyjson_mut_doc_set_root(doc.get(), root);
  const std::string err(error);
  yyjson_mut_obj_add_strcpy(doc.get(), root, "error", err.c_str());
  yyjson_mut_val* arr = yyjson_mut_obj_add_arr(doc.get(), root, "plugins");
  for (const PluginDescription& d : list) {
    writeDescription(doc.get(), arr, d);
  }
  return writeDoc(doc.get());
}

bool parseDescriptions(std::string_view json, std::vector<PluginDescription>& out,
                       std::string* error) {
  Doc doc = readJson(json);
  if (!doc) {
    return false;
  }
  yyjson_val* root = yyjson_doc_get_root(doc.get());
  if (error != nullptr) {
    *error = str(root, "error");
  }
  yyjson_val* arr = yyjson_obj_get(root, "plugins");
  if (!yyjson_is_arr(arr)) {
    return false;
  }
  out.clear();
  std::size_t i = 0;
  std::size_t n = 0;
  yyjson_val* p = nullptr;
  yyjson_arr_foreach(arr, i, n, p) {
    PluginDescription d;
    if (readDescription(p, d)) {
      out.push_back(std::move(d));
    }
  }
  return true;
}

std::string serializeEffects(const std::vector<ofx::PluginInfo>& list, std::string_view error) {
  MutDoc doc(yyjson_mut_doc_new(nullptr));
  yyjson_mut_val* root = yyjson_mut_obj(doc.get());
  yyjson_mut_doc_set_root(doc.get(), root);
  const std::string err(error);
  yyjson_mut_obj_add_strcpy(doc.get(), root, "error", err.c_str());
  yyjson_mut_val* arr = yyjson_mut_obj_add_arr(doc.get(), root, "effects");
  for (const ofx::PluginInfo& e : list) {
    writeEffect(doc.get(), arr, e);
  }
  return writeDoc(doc.get());
}

bool parseEffects(std::string_view json, std::vector<ofx::PluginInfo>& out, std::string* error) {
  Doc doc = readJson(json);
  if (!doc) {
    return false;
  }
  yyjson_val* root = yyjson_doc_get_root(doc.get());
  if (error != nullptr) {
    *error = str(root, "error");
  }
  yyjson_val* arr = yyjson_obj_get(root, "effects");
  if (!yyjson_is_arr(arr)) {
    return false;
  }
  out.clear();
  std::size_t i = 0;
  std::size_t n = 0;
  yyjson_val* p = nullptr;
  yyjson_arr_foreach(arr, i, n, p) {
    ofx::PluginInfo e;
    if (readEffect(p, e)) {
      out.push_back(std::move(e));
    }
  }
  return true;
}

bool parseModuleInfo(std::string_view json, const std::string& modulePath,
                     std::vector<PluginDescription>& out) {
  Doc doc = readJson(json);
  if (!doc) {
    return false;
  }
  yyjson_val* root = yyjson_doc_get_root(doc.get());
  const std::string factoryVendor = str(yyjson_obj_get(root, "Factory Info"), "Vendor");
  yyjson_val* classes = yyjson_obj_get(root, "Classes");
  if (!yyjson_is_arr(classes)) {
    return false;
  }
  std::vector<PluginDescription> found;
  std::size_t i = 0;
  std::size_t n = 0;
  yyjson_val* c = nullptr;
  yyjson_arr_foreach(classes, i, n, c) {
    if (str(c, "Category") != "Audio Module Class") {
      continue;
    }
    PluginDescription d;
    d.format = PluginFormat::Vst3;
    d.id = str(c, "CID");
    d.name = str(c, "Name");
    d.vendor = str(c, "Vendor");
    if (d.vendor.empty()) {
      d.vendor = factoryVendor;
    }
    d.version = str(c, "Version");
    std::size_t k = 0;
    std::size_t kn = 0;
    yyjson_val* sub = nullptr;
    yyjson_arr_foreach(yyjson_obj_get(c, "Sub Categories"), k, kn, sub) {
      if (const char* s = yyjson_get_str(sub)) {
        if (!d.category.empty()) {
          d.category += '|';
        }
        d.category += s;
      }
    }
    d.isInstrument = d.category.find("Instrument") != std::string::npos;
    d.path = modulePath;
    if (!d.id.empty()) {
      found.push_back(std::move(d));
    }
  }
  if (found.empty()) {
    return false;
  }
  out.insert(out.end(), found.begin(), found.end());
  return true;
}

bool readModuleInfo(const std::filesystem::path& bundle, std::vector<PluginDescription>& out) {
  const auto text = platform::readFile(bundle / L"Contents" / L"Resources" / L"moduleinfo.json");
  if (!text) {
    return false;
  }
  return parseModuleInfo(*text, platform::toUtf8(bundle.wstring()), out);
}

}  // namespace naar::scanner
