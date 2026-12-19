#pragma once

// naar.exe --export projeto.naar --preset web-h264 --out arquivo.mp4 (seção 11)
// Sem janela: abre o projeto, exporta como a janela exportaria (mesma sessão,
// mesmos plugins em modo offline) e grava um relatório JSON opcional com a
// velocidade, o codificador e os arquivos gerados.

#include <filesystem>
#include <string>

namespace naar::ui {

struct ExportCliOptions {
  std::filesystem::path project;
  std::string preset = "web-h264";  // render::PresetInfo::key
  std::filesystem::path out;
  std::filesystem::path report;  // vazio: sem relatório
  double startSeconds = 0.0;
  double endSeconds = -1.0;   // < 0: fim do projeto
  double tailSeconds = -1.0;  // < 0: o padrão (2 s)
  int width = 0;              // 0: o do projeto
  int height = 0;
  std::string fps;         // vazio: o do projeto; 23.976 24 25 29.97 30 50 59.94 60
  std::string wav = "24";  // 16, 24 ou 32f (só áudio WAV)
  bool softwareDecode = false;
  int workers = -1;
};

// Códigos de saída: 0 exportou; 2 o projeto não abriu; 3 opção inválida;
// 5 sem Direct3D 11; 6 a máquina não tem o codificador da predefinição;
// 7 a exportação falhou.
int runExport(const ExportCliOptions& options, const std::filesystem::path& dataDir);

}  // namespace naar::ui
