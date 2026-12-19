// Critério 5 da etapa 2: matar o processo durante a edição e reabrir recupera
// o salvamento automático.
//
//   naar_recovery_test <naar.exe> <pasta de trabalho> [--video]
//
// Com --video (etapa 6) a mídia é um vídeo com áudio: a importação cria os
// clips vinculados e a janela desenha o preview e as miniaturas enquanto edita.
//
// 1. Abre o naar.exe com --test-edits: ele aplica edições (importar, cortar,
//    mover, volume, barramento com envio, automação, fade, ganho), força o
//    salvamento automático e grava o projeto esperado em pronto.json.
// 2. Mata o processo (TerminateProcess: nada de fechar normalmente).
// 3. Abre de novo com --recover-report: ele acha a sessão que caiu, recupera
//    e grava o projeto recuperado.
// 4. Os dois JSON precisam ser iguais byte a byte.

#include <windows.h>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <thread>

#include "gen_media/video_media.h"
#include "render_support.h"

namespace fs = std::filesystem;

namespace {

std::string readAll(const fs::path& p) {
  std::ifstream in(p, std::ios::binary);
  std::stringstream ss;
  ss << in.rdbuf();
  return ss.str();
}

bool launch(const std::wstring& commandLine, PROCESS_INFORMATION* pi) {
  STARTUPINFOW si{};
  si.cb = sizeof(si);
  std::wstring cmd = commandLine;
  return CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si,
                        pi) != 0;
}

std::wstring quote(const fs::path& p) {
  return L"\"" + p.wstring() + L"\"";
}

}  // namespace

int wmain(int argc, wchar_t** argv) {
  if (argc < 3) {
    std::fprintf(stderr, "uso: naar_recovery_test <naar.exe> <pasta> [--video]\n");
    return 2;
  }
  const bool video = argc >= 4 && std::wstring(argv[3]) == L"--video";
  const fs::path exe = argv[1];
  const fs::path work = argv[2];
  std::error_code ec;
  fs::remove_all(work, ec);
  fs::create_directories(work);
  const fs::path data = work / "dados";
  const fs::path wav = work / (video ? "video.mp4" : "tom.wav");
  const fs::path ready = work / "pronto.json";
  const fs::path report = work / "recuperado.json";
  if (video) {
    naar::testmedia::VideoSpec spec;
    spec.width = 1280;
    spec.height = 720;
    spec.fpsNum = 30;
    spec.seconds = 3.0;
    std::string error;
    if (!naar::testmedia::writeVideo(wav, spec, &error)) {
      std::fprintf(stderr, "o vídeo de teste não foi gravado: %s\n", error.c_str());
      return 1;
    }
  } else {
    naartest::writeWavPcm(wav, naartest::sine(std::size_t{48000} * 3, 330.0, 48000.0, 0.5f), 48000,
                          24);
  }

  // 1 e 2: editar, esperar o salvamento automático, matar.
  PROCESS_INFORMATION pi{};
  if (!launch(quote(exe) + L" --data-dir " + quote(data) + L" --test-edits " + quote(wav) +
                  L" --test-ready " + quote(ready) + L" --autosave-seconds 600",
              &pi)) {
    std::fprintf(stderr, "naar.exe não abriu (%lu)\n", GetLastError());
    return 1;
  }
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(60);
  bool alive = true;
  while (!fs::exists(ready) && std::chrono::steady_clock::now() < deadline) {
    if (WaitForSingleObject(pi.hProcess, 50) == WAIT_OBJECT_0) {
      alive = false;
      break;
    }
  }
  if (!alive || !fs::exists(ready)) {
    std::fprintf(stderr, "o naar.exe %s antes de gravar pronto.json\n",
                 alive ? "não terminou as edições" : "fechou");
    TerminateProcess(pi.hProcess, 1);
    return 1;
  }
  // Mais um pouco de vida: a interface continua desenhando e editando o
  // temporizador; a queda acontece com o programa em uso.
  std::this_thread::sleep_for(std::chrono::milliseconds(300));
  TerminateProcess(pi.hProcess, 99);
  WaitForSingleObject(pi.hProcess, INFINITE);
  CloseHandle(pi.hThread);
  CloseHandle(pi.hProcess);

  int autosaves = 0;
  for (const auto& e : fs::directory_iterator(data / "autosave", ec)) {
    autosaves += e.path().extension() == L".autosave" ? 1 : 0;
  }
  std::printf("salvamentos automáticos depois da queda: %d\n", autosaves);
  if (autosaves != 1) {
    std::fprintf(stderr, "esperava 1 arquivo .autosave\n");
    return 1;
  }

  // 3: reabrir e recuperar.
  if (!launch(quote(exe) + L" --data-dir " + quote(data) + L" --recover-report " + quote(report),
              &pi)) {
    return 1;
  }
  if (WaitForSingleObject(pi.hProcess, 60000) != WAIT_OBJECT_0) {
    TerminateProcess(pi.hProcess, 1);
    std::fprintf(stderr, "--recover-report não terminou\n");
    return 1;
  }
  DWORD code = 1;
  GetExitCodeProcess(pi.hProcess, &code);
  CloseHandle(pi.hThread);
  CloseHandle(pi.hProcess);
  if (code != 0) {
    std::fprintf(stderr, "--recover-report terminou com %lu\n", code);
    return 1;
  }

  // 4: comparar.
  const std::string expected = readAll(ready);
  const std::string recovered = readAll(report);
  if (expected.empty() || expected != recovered) {
    std::size_t i = 0;
    while (i < expected.size() && i < recovered.size() && expected[i] == recovered[i]) {
      ++i;
    }
    std::fprintf(stderr,
                 "projeto recuperado difere no byte %zu\nesperado: %.200s\nrecuperado: %.200s\n", i,
                 expected.c_str() + std::min(i, expected.size()),
                 recovered.c_str() + std::min(i, recovered.size()));
    return 1;
  }
  std::printf("projeto recuperado igual ao editado (%zu bytes)\n", expected.size());
  return 0;
}
