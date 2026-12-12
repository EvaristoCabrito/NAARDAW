#include "ui/project_io.h"

#include <windows.h>

#include <yyjson.h>

#include <cstdlib>
#include <format>
#include <set>

#include "core/log.h"
#include "platform/win/files.h"
#include "platform/win/paths.h"

namespace naar::ui {

namespace fs = std::filesystem;

namespace {

fs::path fromUtf8(std::string_view s) {
  return fs::path(std::u8string(reinterpret_cast<const char8_t*>(s.data()), s.size()));
}

bool readStateFile(void* context, const std::string& relativePath, std::vector<std::uint8_t>* out) {
  const auto* dir = static_cast<const fs::path*>(context);
  const auto data = platform::readFile(*dir / fromUtf8(relativePath));
  if (!data) {
    return false;
  }
  out->assign(data->begin(), data->end());
  return true;
}

bool processAlive(std::uint32_t pid) {
  HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
  if (h == nullptr) {
    return GetLastError() == ERROR_ACCESS_DENIED;  // existe, de outro usuário
  }
  DWORD code = 0;
  const bool alive = GetExitCodeProcess(h, &code) != 0 && code == STILL_ACTIVE;
  CloseHandle(h);
  return alive;
}

fs::path recordDir(const fs::path& dataDir) {
  return dataDir / L"autosave";
}

fs::path recordFile(const fs::path& dataDir, std::uint32_t pid) {
  return recordDir(dataDir) / std::format(L"sessao-{}.json", pid);
}

}  // namespace

bool writeProject(const model::SerializedProject& s, const fs::path& file, std::string* error) {
  const fs::path dataDir = model::projectDataDir(file);
  std::set<fs::path> written;
  for (const model::ExternalState& st : s.states) {
    const fs::path path = dataDir / fromUtf8(st.relativePath);
    const auto bytes = st.bytes.bytes();
    if (!platform::writeFileAtomic(
            path, std::string_view(reinterpret_cast<const char*>(bytes.data()), bytes.size()))) {
      *error = "não foi possível gravar " + platform::toUtf8(path.wstring());
      return false;
    }
    written.insert(path.lexically_normal());
  }
  if (!platform::writeFileAtomic(file, s.json)) {
    *error = "não foi possível gravar " + platform::toUtf8(file.wstring());
    return false;
  }
  // Estados que o arquivo não usa mais.
  std::error_code ec;
  const fs::path states = dataDir / L"states";
  if (fs::is_directory(states, ec)) {
    std::vector<fs::path> stale;
    for (const auto& entry : fs::directory_iterator(states, ec)) {
      if (entry.path().extension() == L".bin" &&
          !written.contains(entry.path().lexically_normal())) {
        stale.push_back(entry.path());
      }
    }
    for (const fs::path& p : stale) {
      fs::remove(p, ec);
    }
  }
  return true;
}

bool saveProject(const model::Project& project, const fs::path& file, std::string* error) {
  return writeProject(model::serializeProject(project, file.parent_path()), file, error);
}

bool loadProject(const fs::path& file, model::Project* out, std::string* error) {
  const auto text = platform::readFile(file);
  if (!text) {
    *error = "não foi possível ler " + platform::toUtf8(file.wstring());
    return false;
  }
  fs::path dataDir = model::projectDataDir(file);
  model::ParseOptions options;
  options.projectDir = file.parent_path();
  options.readState = &readStateFile;
  options.readStateContext = &dataDir;
  return model::parseProject(*text, options, out, error);
}

fs::path autosaveFileFor(const fs::path& projectFile) {
  fs::path p = projectFile;
  p += L".autosave";
  return p;
}

fs::path untitledAutosaveFile(const fs::path& dataDir) {
  return recordDir(dataDir) / std::format(L"sem-titulo-{}.naar.autosave", GetCurrentProcessId());
}

void removeAutosave(const fs::path& autosaveFile) {
  std::error_code ec;
  fs::remove(autosaveFile, ec);
  fs::remove_all(model::projectDataDir(autosaveFile), ec);
}

void writeSessionRecord(const fs::path& dataDir, const SessionRecord& r) {
  yyjson_mut_doc* doc = yyjson_mut_doc_new(nullptr);
  yyjson_mut_val* root = yyjson_mut_obj(doc);
  yyjson_mut_doc_set_root(doc, root);
  const std::string autosave = platform::toUtf8(r.autosave.wstring());
  const std::string project = platform::toUtf8(r.project.wstring());
  yyjson_mut_obj_add_uint(doc, root, "pid", GetCurrentProcessId());
  yyjson_mut_obj_add_strncpy(doc, root, "autosave", autosave.data(), autosave.size());
  yyjson_mut_obj_add_strncpy(doc, root, "project", project.data(), project.size());
  yyjson_mut_obj_add_uint(doc, root, "savedAt", r.savedAt);
  std::size_t len = 0;
  char* text = yyjson_mut_write(doc, YYJSON_WRITE_PRETTY_TWO_SPACES, &len);
  if (text != nullptr) {
    platform::writeFileAtomic(recordFile(dataDir, GetCurrentProcessId()),
                              std::string_view(text, len));
    std::free(text);
  }
  yyjson_mut_doc_free(doc);
}

void removeSessionRecord(const fs::path& dataDir) {
  std::error_code ec;
  fs::remove(recordFile(dataDir, GetCurrentProcessId()), ec);
}

std::vector<SessionRecord> findCrashedSessions(const fs::path& dataDir) {
  std::vector<SessionRecord> out;
  std::error_code ec;
  const fs::path dir = recordDir(dataDir);
  if (!fs::is_directory(dir, ec)) {
    return out;
  }
  for (const auto& entry : fs::directory_iterator(dir, ec)) {
    const std::wstring name = entry.path().filename().wstring();
    if (!name.starts_with(L"sessao-") || entry.path().extension() != L".json") {
      continue;
    }
    const auto text = platform::readFile(entry.path());
    if (!text) {
      continue;
    }
    yyjson_doc* doc = yyjson_read(text->data(), text->size(), 0);
    if (doc == nullptr) {
      continue;
    }
    yyjson_val* root = yyjson_doc_get_root(doc);
    SessionRecord r;
    r.recordFile = entry.path();
    r.pid = static_cast<std::uint32_t>(yyjson_get_uint(yyjson_obj_get(root, "pid")));
    const char* autosave = yyjson_get_str(yyjson_obj_get(root, "autosave"));
    const char* project = yyjson_get_str(yyjson_obj_get(root, "project"));
    r.autosave = fromUtf8(autosave != nullptr ? autosave : "");
    r.project = fromUtf8(project != nullptr ? project : "");
    r.savedAt = yyjson_get_uint(yyjson_obj_get(root, "savedAt"));
    yyjson_doc_free(doc);
    if (r.pid == GetCurrentProcessId() || processAlive(r.pid)) {
      continue;
    }
    if (!r.autosave.empty() && fs::exists(r.autosave, ec)) {
      out.push_back(std::move(r));
    } else {
      fs::remove(entry.path(), ec);  // caiu antes do primeiro salvamento automático
    }
  }
  return out;
}

void forgetSession(const SessionRecord& record) {
  removeAutosave(record.autosave);
  std::error_code ec;
  fs::remove(record.recordFile, ec);
}

AutosaveWriter::~AutosaveWriter() {
  wait();
}

void AutosaveWriter::wait() {
  if (thread_.joinable()) {
    thread_.join();
  }
}

void AutosaveWriter::write(model::SerializedProject serialized, fs::path file) {
  wait();
  thread_ = std::thread([this, s = std::move(serialized), f = std::move(file)] {
    log::setThreadName("autosave");
    std::string error;
    if (!writeProject(s, f, &error)) {
      log::error("Salvamento automático: {}", error);
    }
    error_ = error;
  });
}

}  // namespace naar::ui
