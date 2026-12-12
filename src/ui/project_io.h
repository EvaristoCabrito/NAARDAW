#pragma once

// Gravar e abrir o .naar no disco (seção 4) e o salvamento automático.
//
// Gravar: os estados grandes de plugin vão para <Projeto>_dados/states/ e o
// JSON por último, os dois atômicos (arquivo temporário + MoveFileEx). Um
// arquivo .naar sempre aponta para estados já gravados.
//
// Salvamento automático: Projeto.naar.autosave ao lado do projeto (dados em
// Projeto.naar_dados), ou %LOCALAPPDATA%\NAAR\autosave\ para projetos sem
// nome. Cada sessão aberta deixa um registro em autosave\sessao-<pid>.json;
// fechar normalmente apaga o registro e o .autosave. Na abertura, registro
// de processo que não existe mais = o programa caiu: oferece recuperar.

#include <cstdint>
#include <filesystem>
#include <string>
#include <thread>
#include <vector>

#include "model/project.h"
#include "model/project_file.h"

namespace naar::ui {

bool writeProject(const model::SerializedProject& serialized, const std::filesystem::path& file,
                  std::string* error);
bool saveProject(const model::Project& project, const std::filesystem::path& file,
                 std::string* error);
bool loadProject(const std::filesystem::path& file, model::Project* out, std::string* error);

// "Projeto.naar" -> "Projeto.naar.autosave".
std::filesystem::path autosaveFileFor(const std::filesystem::path& projectFile);
// Para projeto sem nome desta sessão.
std::filesystem::path untitledAutosaveFile(const std::filesystem::path& dataDir);
// Apaga o .autosave e a pasta de dados dele.
void removeAutosave(const std::filesystem::path& autosaveFile);

// Registro da sessão (ver acima).
struct SessionRecord {
  std::filesystem::path recordFile;
  std::uint32_t pid = 0;
  std::filesystem::path autosave;
  std::filesystem::path project;  // vazio: sem nome
  std::uint64_t savedAt = 0;      // FILETIME do último salvamento automático
};
void writeSessionRecord(const std::filesystem::path& dataDir, const SessionRecord& record);
void removeSessionRecord(const std::filesystem::path& dataDir);
// Registros de sessões que terminaram sem fechar (processo morto) e cujo
// .autosave existe.
std::vector<SessionRecord> findCrashedSessions(const std::filesystem::path& dataDir);
void forgetSession(const SessionRecord& record);

// Grava o salvamento automático numa thread própria: a interface só
// serializa (os estados dos plugins são lidos na thread da interface).
class AutosaveWriter {
 public:
  AutosaveWriter() = default;
  ~AutosaveWriter();
  AutosaveWriter(const AutosaveWriter&) = delete;
  AutosaveWriter& operator=(const AutosaveWriter&) = delete;

  // Começa a gravar; se a anterior ainda grava, espera por ela antes.
  void write(model::SerializedProject serialized, std::filesystem::path file);
  void wait();
  // Resultado da última gravação terminada (vazio = ok).
  const std::string& lastError() const { return error_; }

 private:
  std::thread thread_;
  std::string error_;
};

}  // namespace naar::ui
