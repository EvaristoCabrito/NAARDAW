#include "scanner/plugin_cache.h"

#include <yyjson.h>

#include <cstdlib>
#include <memory>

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

const char* formatKey(PluginFormat f) {
  switch (f) {
    case PluginFormat::Vst3:
      return "vst3";
    case PluginFormat::Clap:
      return "clap";
    case PluginFormat::Vst2:
      return "vst2";
    case PluginFormat::Lv2:
      return "lv2";
  }
  return "vst3";
}

bool parseFormat(std::string_view s, PluginFormat& out) {
  if (s == "vst3") {
    out = PluginFormat::Vst3;
  } else if (s == "clap") {
    out = PluginFormat::Clap;
  } else if (s == "vst2") {
    out = PluginFormat::Vst2;
  } else if (s == "lv2") {
    out = PluginFormat::Lv2;
  } else {
    return false;
  }
  return true;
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
