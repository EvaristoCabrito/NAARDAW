#include "ui/settings.h"

#include <windows.h>
#include <yyjson.h>

#include <cstdlib>
#include <format>
#include <memory>

#include "platform/win/files.h"
#include "platform/win/paths.h"

namespace naar::ui {

namespace {

std::wstring widen(const std::string& s) {
  std::wstring w;
  if (s.empty()) {
    return w;
  }
  const int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
  w.resize(static_cast<std::size_t>(n));
  MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), w.data(), n);
  return w;
}

}  // namespace

std::string serializeSettings(const Settings& s) {
  yyjson_mut_doc* doc = yyjson_mut_doc_new(nullptr);
  yyjson_mut_val* root = yyjson_mut_obj(doc);
  yyjson_mut_doc_set_root(doc, root);
  yyjson_mut_obj_add_int(doc, root, "format", Settings::kFormatVersion);
  yyjson_mut_val* audio = yyjson_mut_obj_add_obj(doc, root, "audio");
  yyjson_mut_obj_add_str(doc, audio, "api",
                         s.audio.api == platform::AudioApi::KernelStreaming ? "ks" : "wasapi");
  const std::string device = platform::toUtf8(s.audio.deviceId);
  yyjson_mut_obj_add_strcpy(doc, audio, "device", device.c_str());
  yyjson_mut_obj_add_str(doc, audio, "mode",
                         s.audio.mode == platform::ShareMode::Exclusive ? "exclusive" : "shared");
  yyjson_mut_obj_add_uint(doc, audio, "sampleRate", s.audio.sampleRate);
  yyjson_mut_obj_add_uint(doc, audio, "blockSize", s.audio.blockSize);
  yyjson_mut_obj_add_str(doc, audio, "input", platform::inputSourceName(s.audio.input));
  const std::string inputDevice = platform::toUtf8(s.audio.inputDeviceId);
  yyjson_mut_obj_add_strcpy(doc, audio, "inputDevice", inputDevice.c_str());
  yyjson_mut_val* calibrations = yyjson_mut_obj_add_arr(doc, audio, "inputCalibrations");
  for (const Settings::InputCalibration& c : s.inputCalibrations) {
    yyjson_mut_val* item = yyjson_mut_arr_add_obj(doc, calibrations);
    yyjson_mut_obj_add_strcpy(doc, item, "key", c.key.c_str());
    yyjson_mut_obj_add_int(doc, item, "samples", c.samples);
  }
  yyjson_mut_val* folders = yyjson_mut_obj_add_arr(doc, root, "vst3Folders");
  for (const std::string& f : s.extraVst3Folders) {
    yyjson_mut_arr_add_strcpy(doc, folders, f.c_str());
  }
  yyjson_mut_val* clapFolders = yyjson_mut_obj_add_arr(doc, root, "clapFolders");
  for (const std::string& f : s.extraClapFolders) {
    yyjson_mut_arr_add_strcpy(doc, clapFolders, f.c_str());
  }
  yyjson_mut_val* lv2Folders = yyjson_mut_obj_add_arr(doc, root, "lv2Folders");
  for (const std::string& f : s.extraLv2Folders) {
    yyjson_mut_arr_add_strcpy(doc, lv2Folders, f.c_str());
  }
  yyjson_mut_val* midi = yyjson_mut_obj_add_obj(doc, root, "midi");
  yyjson_mut_val* disabled = yyjson_mut_obj_add_arr(doc, midi, "disabledInputs");
  for (const std::string& id : s.disabledMidiInputs) {
    yyjson_mut_arr_add_strcpy(doc, disabled, id.c_str());
  }
  yyjson_mut_obj_add_bool(doc, root, "audioScrub", s.audioScrub);
  std::size_t len = 0;
  char* text = yyjson_mut_write(doc, YYJSON_WRITE_PRETTY_TWO_SPACES, &len);
  std::string out = text != nullptr ? std::string(text, len) + "\n" : std::string();
  std::free(text);
  yyjson_mut_doc_free(doc);
  return out;
}

bool parseSettings(std::string_view json, Settings& out) {
  // Arquivo editado à mão pode vir com BOM do UTF-8.
  if (json.starts_with("\xEF\xBB\xBF")) {
    json.remove_prefix(3);
  }
  yyjson_doc* doc = yyjson_read(json.data(), json.size(), 0);
  if (doc == nullptr) {
    return false;
  }
  yyjson_val* root = yyjson_doc_get_root(doc);
  if (yyjson_get_int(yyjson_obj_get(root, "format")) != Settings::kFormatVersion) {
    yyjson_doc_free(doc);
    return false;
  }
  if (yyjson_val* audio = yyjson_obj_get(root, "audio"); yyjson_is_obj(audio)) {
    if (const char* api = yyjson_get_str(yyjson_obj_get(audio, "api"))) {
      out.audio.api = std::string_view(api) == "ks" ? platform::AudioApi::KernelStreaming
                                                    : platform::AudioApi::Wasapi;
    }
    if (const char* device = yyjson_get_str(yyjson_obj_get(audio, "device"))) {
      out.audio.deviceId = widen(device);
    }
    if (const char* mode = yyjson_get_str(yyjson_obj_get(audio, "mode"))) {
      out.audio.mode = std::string_view(mode) == "exclusive" ? platform::ShareMode::Exclusive
                                                             : platform::ShareMode::Shared;
    }
    if (yyjson_val* v = yyjson_obj_get(audio, "sampleRate"); yyjson_is_uint(v)) {
      out.audio.sampleRate = static_cast<std::uint32_t>(yyjson_get_uint(v));
    }
    if (yyjson_val* v = yyjson_obj_get(audio, "blockSize"); yyjson_is_uint(v)) {
      const auto block = yyjson_get_uint(v);
      if (block >= 16 && block <= 8192) {
        out.audio.blockSize = static_cast<std::uint32_t>(block);
      }
    }
    if (const char* input = yyjson_get_str(yyjson_obj_get(audio, "input"))) {
      for (const platform::InputSource src :
           {platform::InputSource::None, platform::InputSource::Device,
            platform::InputSource::Loopback}) {
        if (std::string_view(input) == platform::inputSourceName(src)) {
          out.audio.input = src;
        }
      }
    }
    if (const char* device = yyjson_get_str(yyjson_obj_get(audio, "inputDevice"))) {
      out.audio.inputDeviceId = widen(device);
    }
    out.inputCalibrations.clear();
    std::size_t ci = 0;
    std::size_t cn = 0;
    yyjson_val* c = nullptr;
    yyjson_arr_foreach(yyjson_obj_get(audio, "inputCalibrations"), ci, cn, c) {
      const char* key = yyjson_get_str(yyjson_obj_get(c, "key"));
      yyjson_val* samples = yyjson_obj_get(c, "samples");
      if (key != nullptr && yyjson_is_int(samples)) {
        out.inputCalibrations.push_back({key, yyjson_get_sint(samples)});
      }
    }
  }
  out.extraVst3Folders.clear();
  std::size_t i = 0;
  std::size_t n = 0;
  yyjson_val* f = nullptr;
  yyjson_arr_foreach(yyjson_obj_get(root, "vst3Folders"), i, n, f) {
    if (const char* s = yyjson_get_str(f)) {
      out.extraVst3Folders.emplace_back(s);
    }
  }
  out.extraClapFolders.clear();
  yyjson_arr_foreach(yyjson_obj_get(root, "clapFolders"), i, n, f) {
    if (const char* s = yyjson_get_str(f)) {
      out.extraClapFolders.emplace_back(s);
    }
  }
  out.extraLv2Folders.clear();
  yyjson_arr_foreach(yyjson_obj_get(root, "lv2Folders"), i, n, f) {
    if (const char* s = yyjson_get_str(f)) {
      out.extraLv2Folders.emplace_back(s);
    }
  }
  yyjson_val* scrub = yyjson_obj_get(root, "audioScrub");
  out.audioScrub = yyjson_is_bool(scrub) && yyjson_get_bool(scrub);
  out.disabledMidiInputs.clear();
  if (yyjson_val* midi = yyjson_obj_get(root, "midi"); yyjson_is_obj(midi)) {
    yyjson_arr_foreach(yyjson_obj_get(midi, "disabledInputs"), i, n, f) {
      if (const char* s = yyjson_get_str(f)) {
        out.disabledMidiInputs.emplace_back(s);
      }
    }
  }
  yyjson_doc_free(doc);
  return true;
}

bool loadSettings(const std::filesystem::path& file, Settings& out) {
  const auto text = platform::readFile(file);
  return text.has_value() && parseSettings(*text, out);
}

bool saveSettings(const std::filesystem::path& file, const Settings& settings) {
  return platform::writeFileAtomic(file, serializeSettings(settings));
}

}  // namespace naar::ui
namespace naar::ui {

const Settings::InputCalibration* Settings::findCalibration(const std::string& key) const {
  for (const InputCalibration& c : inputCalibrations) {
    if (c.key == key) {
      return &c;
    }
  }
  return nullptr;
}

void Settings::setCalibration(const std::string& key, std::int64_t samples) {
  for (InputCalibration& c : inputCalibrations) {
    if (c.key == key) {
      c.samples = samples;
      return;
    }
  }
  inputCalibrations.push_back({key, samples});
}

std::string calibrationKey(const platform::AudioDeviceConfig& config, std::uint32_t sampleRate) {
  return std::format(
      "{}|{}|{}|{}|{}|{}", config.api == platform::AudioApi::KernelStreaming ? "ks" : "wasapi",
      platform::shareModeName(config.mode), platform::toUtf8(config.deviceId),
      platform::inputSourceName(config.input), platform::toUtf8(config.inputDeviceId), sampleRate);
}

}  // namespace naar::ui
