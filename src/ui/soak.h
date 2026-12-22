#pragma once

// naar.exe --soak-project a.naar --soak-project b.naar --soak-hours 8
//          --soak-minutes 10 --out resultado.json  (critério 3 da etapa 10)
//
// Uso contínuo sem janela: toca cada projeto em laço, do começo ao fim do
// último clip, por --soak-minutes, e passa ao seguinte, até completar
// --soak-hours. Cada vez o projeto é aberto de novo numa sessão nova, como
// quem fecha um projeto e abre outro; o dispositivo de áudio (nulo, no ritmo
// do relógio) e o de vídeo (D3D11 sem tela) são os mesmos o tempo todo, como
// na janela. A cada --soak-sample-seconds grava a RAM do processo; o arquivo é
// regravado a cada amostra, para uma queda deixar o que foi medido.
//
// O crescimento da RAM compara, projeto a projeto, a mediana da memória
// privada na segunda volta (a primeira aquece caches e bibliotecas) com a da
// última volta, e informa o maior dos dois.

#include <filesystem>
#include <vector>

namespace naar::ui {

struct SoakOptions {
  std::vector<std::filesystem::path> projects;
  double hours = 8.0;
  double minutesEach = 10.0;
  double sampleSeconds = 30.0;
  std::filesystem::path out;
};

// Código de saída do processo: 0 completo e gravado; 2 projeto não abriu;
// 3 áudio; 4 gravação do resultado; 5 sem Direct3D 11 para o vídeo.
int runSoak(const SoakOptions& options, const std::filesystem::path& dataDir);

}  // namespace naar::ui
