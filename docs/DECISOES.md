# Decisões

Registro das decisões e desvios da especificação (docs/ESPEC.md). Cada entrada diz o motivo e a alternativa.

## Etapa 0

### D-001 · A raiz do repositório é a pasta do projeto

A pasta `naar/` da seção 13 é a própria raiz do repositório (`F:\NAAR DAW`). A estrutura interna segue a seção 13.

### D-002 · Dependências da etapa 0

| Biblioteca | Versão | Licença | Uso | Peso no binário |
|---|---|---|---|---|
| Dear ImGui (docking) | 1.93.1 | MIT | interface | quase todo o `naar.exe` (≈ 800 KB no total, Release) |
| doctest | baseline do vcpkg | MIT | só nos testes | 0 no `naar.exe` |
| Tracy | 0.15.0 | BSD-3 | só com `NAAR_PROFILE=ON` | 0 no build normal |

- As versões ficam fixas pelo `builtin-baseline` do `vcpkg.json` (commit `cdf9806d2285c3a1894247ee2f53172f75f315e8` do microsoft/vcpkg).
- O yyjson ainda não entra. Não existe arquivo de projeto nem configuração em JSON antes da etapa 2. As medições são gravadas como JSON plano por um escritor de poucas linhas.

### D-003 · Triplet `x64-windows-static-md`

As bibliotecas do vcpkg são estáticas e a CRT é a DLL da Microsoft. O `naar.exe` não leva DLLs de terceiros, o que significa menos arquivos e menos carga de DLL na abertura.

Consequência: o programa precisa do Visual C++ Redistributable (MSVCP140 e VCRUNTIME140). O instalador da etapa 10 DEVE incluir essas DLLs junto do programa ou o redistributable.

### D-004 · Overlay do port do ImGui

`cmake/vcpkg-ports/imgui` é uma cópia do port oficial 1.93.1 com duas mudanças no `imconfig.h`:

- `IMGUI_DISABLE_DEFAULT_FONT`: nenhuma fonte embutida no binário (seção 10). Conferido: a string `ProggyClean` não aparece no `naar.exe`. A interface carrega a Segoe UI de `C:\Windows\Fonts`. Se ela faltar, usa Arial ou Tahoma, e sem nenhuma das três mostra um erro.
- `IMGUI_IMPL_WIN32_DISABLE_GAMEPAD`: o backend Win32 não carrega a XInput na abertura.

Ao trocar o `builtin-baseline`, o overlay DEVE ser atualizado para a mesma versão do ImGui.

### D-005 · Abertura: o D3D11 é criado numa thread em paralelo

**Medição:** neste computador (RTX 3060), `D3D11CreateDevice` leva de 400 a 450 ms em qualquer processo, inclusive num programa de teste mínimo, com ou sem `BGRA_SUPPORT` ou `SINGLETHREADED`. O custo é da inicialização do driver, não do NAAR.

**Decisão:** a janela é criada e mostrada já pintada na cor do tema, enquanto uma thread (`gpu-init`) cria o dispositivo. Quando ele fica pronto, a thread da interface cria a swap chain e o ImGui. A swap chain fica na thread da interface para não travar a fila de mensagens.

**Como o critério foi lido:**

- Etapa 0, "Janela abre em menos de 0,3 s" = janela visível (`window_shown_ms`). Medido: cerca de 0,1 s.
- Seção 1, "Abertura até a janela utilizável < 1 s" = primeiro quadro do ImGui desenhado (`startup_ms`). Medido: cerca de 0,55 s.

**Dúvida para o dono do projeto:** se "abre" na etapa 0 quiser dizer "utilizável", a meta de 0,3 s não é atingível nesta máquina enquanto o driver levar mais de 0,4 s só para criar o dispositivo. As alternativas seriam aceitar a leitura acima ou mudar a meta da etapa 0 para "utilizável < 1 s", que é a meta da seção 1.

### D-006 · Verificador da thread de áudio

- `NAAR_AUDIO_THREAD` marca as funções que só rodam na thread de áudio. A thread de áudio entra em `naar::rt::ScopedRealtimeThread`.
- Em Debug, dentro desse escopo, disparam:
  - `operator new`/`delete` substituídos (`src/core/rt_check_new.cpp`, biblioteca OBJECT ligada direto em cada executável);
  - o gancho `_CrtSetAllocHook` da CRT de depuração, que pega malloc e free de código C;
  - `naar::Mutex`.
- **Limite:** `std::mutex`, `SRWLOCK` e `CRITICAL_SECTION` usados diretamente não são detectados, porque interceptar o sistema exigiria Detours ou algo parecido. **Regra:** código próprio usa `naar::Mutex` e nunca `std::mutex`. Código de plugin (terceiros) não é verificado.
- Em Release, tudo isso vira zero código.

### D-007 · Log

- Fila MPSC sem lock de 4096 registros de tamanho fixo. Com a fila cheia, o registro é descartado e contado, e a contagem aparece no log e no painel de desempenho.
- Os registros `log::code()` da thread de áudio não leem o relógio, porque a thread de áudio não pode chamar a API do Windows. A hora é carimbada quando a thread de escrita tira o registro da fila, com até 500 ms de atraso.
- A hora fica em UTC (`...Z`), para não carregar a base de fusos horários na abertura.
- A thread de escrita acorda a cada 500 ms ou quando chega mensagem de texto: são 2 despertares por segundo, desprezíveis na medição de CPU parada.

### D-008 · Painel de desempenho

O painel (Ctrl+Shift+P) mostra hoje:

- o tempo de CPU do quadro (último, p50 e máximo dos últimos 240);
- os quadros desenhados;
- a CPU do processo;
- a RAM (conjunto de trabalho e privada);
- a VRAM (uso e orçamento, via `IDXGIAdapter3::QueryVideoMemoryInfo`);
- os registros de log perdidos.

Callback de áudio (p50/p99/máximo), falhas de áudio, quadros perdidos no preview e fila de decodificação ainda não existem: entram nas etapas 1 e 6, junto com os motores que medem. Com o painel aberto, um timer de 500 ms atualiza os números (2 quadros por segundo). Com ele fechado, não há timer.

### D-009 · Modos de medição e de teste do `naar.exe`

| Argumento | Para quê |
|---|---|
| `--measure-startup --out arq.json` | seção 12: tempo até o primeiro quadro e também até a janela visível |
| `--measure-idle N --out arq.json` | **adição:** mede a CPU parada por N s com `GetProcessTimes`, mais os quadros desenhados e os despertares da thread da interface no período, para o CI medir sem o Process Explorer |
| `--data-dir pasta` | **adição:** troca `%LOCALAPPDATA%\NAAR` por outra pasta, para os testes não sujarem a pasta real |
| `--test-crash` | **adição:** provoca uma falha para o teste de integração conferir o minidump |

O `--bench projeto.naar` da seção 12 depende do modelo e do arquivo `.naar`, e fica para a etapa 2.

### D-010 · Redesenho só por evento e o ImGui

- Cada evento de entrada pede 3 quadros (1 + 2 para assentar). Parado, a thread fica em `MsgWaitForMultipleObjectsEx`.
- Consequência: algo do ImGui que dependa só do tempo, como dica com atraso ou cursor piscando, não anda sem evento. Hoje a interface não usa nada disso. Quando usar, o código DEVE pedir um quadro com atraso por timer, e não redesenhar continuamente.

### D-011 · `main_window.cpp` fica em `src/platform/win`, mas compila no alvo `naar.exe`

O laço da janela usa `ui::App`, e a seção 3 diz que `platform` depende só de `core`. Por isso o arquivo não entra na biblioteca `naar_platform`.

### D-012 · CI

- `windows-latest` hoje é a imagem `windows-2025-vs2026`, que tem só o Visual Studio 2026. Ela traz o componente do MSVC 14.44 (VS 2022, toolset v143), e o CI usa esse compilador:
  - o CMake roda com `-G "Visual Studio 18 2026" -T "v143,version=14.44"`;
  - o vcpkg usa o triplet `cmake/triplets/x64-windows-static-md.cmake`, que fixa `VCPKG_PLATFORM_TOOLSET v143` e a versão 14.44, para as bibliotecas saírem do mesmo compilador que o NAAR.
- Localmente, o preset `msvc` continua com o gerador "Visual Studio 17 2022".
- Primeira execução, de 2026-12-09: falhou ao configurar com "could not find any instance of Visual Studio" (gerador do VS 2022 numa imagem só com VS 2026). Corrigido como descrito acima.
- O runner não tem GPU, então o D3D11 usa WARP. Os números de abertura e CPU do CI medem a máquina virtual. Os números oficiais ficam em docs/MEDICOES.md, medidos na máquina de referência.
- O clang-tidy roda no CI com o preset `tidy` (Ninja + `compile_commands.json`) dentro do ambiente do MSVC.

### D-013 · `/wd4324`

O aviso C4324 ("estrutura preenchida por alinhamento") fica desligado: o preenchimento por `alignas(64)` nas filas é intencional, para evitar falso compartilhamento.

### D-014 · Dependência de DLLs do sistema

O backend DX11 do ImGui compila os shaders na abertura com `D3DCompiler_47.dll` (parte do Windows 10/11). Se a medição mostrar custo relevante, os shaders PODEM ser pré-compilados numa etapa futura.

### D-015 · `docs/FORMATO.md`

Ainda não existe, porque o formato `.naar` nasce na etapa 2.

## Etapa 1

### D-016 · Dependências da etapa 1

| Biblioteca | Versão | Licença | Uso | Custo no `naar.exe` |
|---|---|---|---|---|
| VST3 SDK (port `vst3sdk` do vcpkg, com overlay) | 3.8.1 | MIT (desde a 3.8) | host VST3 e os plugins de teste | ver abaixo |
| yyjson | 0.13 | MIT | cache de plugins, configurações, saída do `naar-scan.exe`, medições | ~60 KB |

- O `naar.exe` Release passou de 817 664 bytes (etapa 0) para cerca de 1,4 MB: host VST3, varredura, WASAPI, trilha de teste e yyjson. Continua bem abaixo da meta de 8 MB da seção 12.
- A biblioteca `sdk` do VST3 SDK (AudioEffect, EditController) só entra nos plugins de teste, nunca no `naar.exe`.

### D-017 · Overlay do port `vst3sdk`

- O port do vcpkg instala as bibliotecas do SDK, mas o SDK manda o host compilar três fontes que não entram em nenhuma delas: `module_win32.cpp` (carregar o módulo), `plugprovider.cpp` e `memorystream.cpp`. O plugin precisa de `main/dllmain.cpp`.
- O overlay em `cmake/vcpkg-ports/vst3sdk` instala esses arquivos ao lado dos cabeçalhos, porque eles incluem cabeçalhos por caminho relativo. Instala também os cabeçalhos de `source/main`, `source/common` e `base/thread`.
- `winexport.def` foi retirado: a 3.8 exporta `GetPluginFactory` com `SMTG_EXPORT_SYMBOL`.
- `naar_vst3_hosting` compila essas fontes como C++17, como o build do próprio SDK: no C++20 `u8string()` devolve outro tipo e `module_win32.cpp` não compila. É código de terceiros, sem as regras de aviso do NAAR (`/W0`).

### D-018 · Filas de parâmetros e eventos do VST3 sem alocação

- `ParameterChanges` do SDK (`hosting/parameterchanges.h`) cresce `std::vector` durante o processamento. O NAAR usa `FixedParameterChanges` (`src/plugins/vst3/vst3_param_changes.h`): até 64 pontos por parâmetro, tabela de espalhamento id → fila, tudo reservado em `prepare()`. Fila cheia: o último ponto recebe o valor novo. Parâmetros demais no bloco: o excesso é descartado e registrado (código 1004).
- `EventList` do SDK tem tamanho fixo e é reaproveitada.
- Os valores da interface e do editor (`performEdit`) vão ao processador por uma fila SPSC de 4096 posições. Como `performEdit` pode chegar de mais de uma thread do plugin, os produtores passam por um spinlock curto; a thread de áudio só consome e nunca espera.
- Parâmetros de saída do processador voltam por outra fila SPSC e são aplicados no controller em `idle()`, na thread da interface.

### D-019 · Ciclo de vida do VST3

- `setActive` e `setProcessing` são chamados na thread da interface, com o plugin fora do áudio (a trilha confirma a retirada antes). Assim a thread de áudio só chama `process()`.
- `restartComponent` só guarda as flags num atômico; `idle()` as atende na thread da interface: latência e barramentos mudados → o host prepara o plugin de novo; `kReloadComponent` → recarrega com o estado.
- `setBusLayout` nesta etapa só troca o número de canais (mono/estéreo) dos barramentos que já existem e vale no próximo `prepare()`. Arranjos maiores chegam com o mixer (etapa 2).
- Estado salvo: contêiner próprio "NV3S" versão 1 com o estado do componente e o do controller, cada um com o tamanho na frente.

### D-020 · Plugin que cai

- Toda chamada para dentro do plugin passa por `callGuarded` (`__try/__except`). Uma exceção estruturada marca a instância como caída, com o código. Depois disso ela não é mais chamada: a trilha toca silêncio e a interface mostra o código.
- A instância caída e o seu módulo nunca são liberados (quarentena), porque destruir um objeto num estado desconhecido pode cair de novo. É um vazamento consciente, só depois de uma queda.
- Pausas de depuração (breakpoint e single step) passam adiante, para o depurador funcionar.
- Um plugin que trava dentro de `process()` (laço infinito) não tem recuperação dentro do processo: isso é o isolamento da etapa 4. Na etapa 1 o `naar-hang` é usado na varredura (D-021).

### D-021 · Plugins de teste: variantes de varredura e eco por CC

- `naar-crash` e `naar-hang` da seção 15 só falham depois de N blocos de áudio, e a varredura nunca processa áudio. Para testar a lista de bloqueio foram acrescentadas duas variantes do mesmo fonte: `naar-crash-scan` (acessa memória inválida em `initialize`) e `naar-hang-scan` (laço infinito em `initialize`). Nenhuma das duas tem `moduleinfo.json`, para obrigar a varredura a carregar a DLL.
- O VST3 não tem saída de MIDI bruto. O `naar-params` ecoa cada ponto de parâmetro como `kLegacyMIDICCOutEvent`, com o mesmo deslocamento: canal = id / 128, CC = id % 128, valor = round(v × 127).
- Todos os plugins de teste saem de `tests/plugins/naar_test_plugin.cpp`, escolhidos por `NAAR_TP_KIND` na compilação.

### D-022 · Varredura

- Abertura: lê `plugins.json` e não varre. A conferência roda numa thread de fundo e só abre processos para módulos novos ou alterados (chave: caminho, tamanho e data do binário). Módulos apagados saem do cache.
- `moduleinfo.json` (VST3 3.7+) é lido sem carregar a DLL. Sem ele, um `naar-scan.exe` por módulo, um de cada vez, num Job object com `KILL_ON_JOB_CLOSE`, com limite de 15 s.
- Código de saída do `naar-scan.exe`: 0 = ok; 2 = falhou (a DLL não abriu ou não tem plugin de áudio) → "falhou", tentado de novo na próxima varredura completa; 3, qualquer outro código ou tempo esgotado → lista de bloqueio.
- A lista de bloqueio fica no próprio cache. "Tentar de novo" no navegador tira o módulo do cache e varre de novo.
- O cache é gravado a cada 10 módulos e no fim, por escrita atômica (arquivo temporário + `ReplaceFileW`): uma queda no meio não perde o que já foi varrido.
- Os módulos são varridos um de cada vez, como pede a seção 6. 200 módulos sem `moduleinfo.json` levam cerca de 20 s (docs/MEDICOES.md).

### D-023 · WASAPI

- Por evento, com a thread de áudio em MMCSS "Pro Audio".
- Compartilhado: `IAudioClient3::InitializeSharedAudioStream` quando a taxa pedida é a do mixer do Windows. O período é o bloco pedido, arredondado para cima ao múltiplo do motor de áudio e limitado ao mínimo e ao máximo dele. Com outra taxa, ou se essa chamada falhar: `Initialize` com `AUTOCONVERTPCM` e o período padrão do Windows (o Windows converte a taxa).
- Exclusivo: o formato é negociado na ordem float32, int32, int24 em 32, int24, int16. O período é o bloco pedido, alinhado pelo driver se ele responder `AUDCLNT_E_BUFFER_SIZE_NOT_ALIGNED`.
- Falha de áudio (underrun): no exclusivo, a posição do `IAudioClock` passou das amostras já escritas; no compartilhado, o buffer estava vazio (`padding == 0`) quando o evento chegou. Sobrecarga: o callback levou mais que o período.
- Dispositivo desconectado, padrão trocado ou formato mudado (`IMMNotificationClient`, `IAudioSessionEvents`) geram um evento que a interface atende reabrindo o dispositivo. A troca sem fechar o programa, com teste, é critério da etapa 3.
- O áudio só abre quando a trilha precisa (plugin carregado, tecla tocada ou "Áudio ligado"), não na abertura do programa.

### D-024 · Trilha de teste

- Uma trilha com um slot de plugin. Instrumentos recebem as notas do teclado; efeitos recebem o sinal de um sintetizador interno simples (dente de serra, 16 vozes), tocado pelas mesmas notas.
- O plugin entra e sai do áudio por fila SPSC. O ponteiro antigo volta por outra fila, e só então a interface o destrói. Se o áudio não confirmar em 2 s, o plugin fica vivo para sempre em vez de ser destruído em uso.
- NaN ou infinito na saída de um canal zera o bloco desse canal e conta um aviso (seção 5).
- Teclado do computador: A W S E D F T G Y H U J K O L P Ç (a tecla à direita do L) = Dó 4 a Mi 5; Z/X = oitava; C/V = velocidade em passos de 10. Usa a posição física das teclas. As notas presas são soltas quando a janela perde o foco ou um campo de texto recebe o foco.

### D-025 · Medição de áudio pela linha de comando

- `naar.exe --measure-audio N [--audio-mode shared|exclusive] [--audio-block B] [--audio-rate R] [--audio-plugin caminho.vst3] [--audio-audible] [--out arquivo.json]` toca a trilha por N segundos com um arpejo e uma varredura do parâmetro 0 (exercita as filas de notas e de parâmetros) e grava chamadas, falhas, sobrecargas e carga máxima.
- Por padrão a medição é muda (volume 0; o plugin e a conversão processam normalmente). `--audio-audible` toca alto.
- Se a janela fechar antes do fim, a medição é gravada com `audio_completed: false`.
- Os testes `integration.audio_shared` e `integration.audio_exclusive` (5 s, bloco 128) usam esse modo e são pulados em máquina sem dispositivo de áudio, como o CI.

### D-026 · Relatório de falha em texto

- O verificador da thread de áudio só escrevia em `OutputDebugString`, perdido sem depurador. Agora a mensagem vai como argumento da exceção, e o manipulador de falhas grava um `.txt` ao lado do `.dmp`, com o código, a mensagem e a pilha com símbolos (dbghelp; o processo já vai terminar, então ali se pode alocar).
- Foi assim que apareceu o primeiro erro da etapa: a thread do WASAPI usava `NAAR_AUDIO_THREAD` antes de entrar em `ScopedRealtimeThread`.

### D-027 · Abertura com o áudio e os plugins

- A thread do D3D11 é iniciada antes de tudo; configurações, cache de plugins e a thread da varredura vêm depois de a janela aparecer, em paralelo com o driver de vídeo.
- OLE e COM só são iniciados ao carregar o primeiro plugin ou abrir o áudio. A lista de dispositivos só é lida ao abrir a caixa de seleção.
- `avrt.dll` (MMCSS) tem carga atrasada, como a `dbghelp.dll`.

### D-028 · Plugins de terceiros para o roteiro manual

- `tools/install_test_plugins.ps1` baixa da última release oficial no GitHub o Surge XT e o Airwindows Consolidated (só os `.vst3`, numa pasta do usuário, sem pedir administrador) e o instalador do Odin 2. Essa pasta é acrescentada às pastas de VST3 do NAAR em `settings.json`.
- Vital, TDR Nova, Valhalla Supermassive e MFreeFXBundle não têm link direto estável (o Vital exige conta). O script abre a página oficial de cada um. **Desvio** da seção 15 ("nada depende de arquivo baixado à mão"): esses quatro são instalados pela pessoa que faz o roteiro.
- Sem `-Install`, o script só mostra o que faria.

### D-029 · CI da etapa 1

- O CI compila os plugins de teste e roda o ctest inteiro: unitários, `plugins` (host, editor, trilha e varredura com os plugins de teste) e integração.
- Os testes de áudio são pulados no CI (o runner não tem dispositivo de áudio). Os critérios de 10 minutos rodam na máquina de referência (docs/MEDICOES.md).

### D-030 · Quem consome os comandos da trilha

- As filas do motor da trilha são SPSC: um produtor (interface) e um consumidor. Enquanto o áudio roda, só a thread de áudio consome. Parado o áudio, ou depois de `audioStopped()`, quem consome é a interface (para trocar ou soltar o plugin sem esperar um callback que não vem).
- A revisão achou uma corrida: logo depois de `IAudioDevice::start()` a interface ainda podia consumir a fila junto com a thread de áudio. `TestTrackEngine::setStreaming(true)` passou a ser chamado antes de `start()` e `setStreaming(false)` depois de `stop()`; `audioFinished_` marca a thread que saiu sozinha (dispositivo perdido). O teste `plugins` troca o plugin com uma thread de áudio simulada rodando e depois de ela morrer. Na etapa 2 a mesma regra passou para o `Engine` (D-045).

### D-031 · Lint da etapa 1

- `clang-tidy` com `--warnings-as-errors` nos arquivos novos, testes incluídos. As mensagens das filas da trilha saíram de dentro da classe (`detail::TrackCommand`, `detail::TrackNote`): dentro da classe incompleta o `static_assert` da fila não as via como construíveis por padrão sem exceção.
- Os destrutores de `Vst3Instance` e `Studio` não deixam exceção escapar. Na quarentena de um plugin que falhou, se nem a lista couber na memória, as referências vazam de propósito: nada do plugin é chamado depois da falha.
- Os casts de ponteiro em `GWLP_USERDATA` do editor do plugin de teste levam `NOLINT(performance-no-int-to-ptr)`: é a API do Win32.

## Etapa 2

### D-032 · FFmpeg com lista fechada

- FFmpeg 9.1 do vcpkg, **LGPL**, ligado como DLL (`avcodec`, `avformat`, `avutil`, `swresample`; 2,5 MB no total). O triplet `x64-windows-static-md` liga tudo estático, exceto o FFmpeg (`cmake/triplets`), para cumprir a LGPL.
- Porta sobreposta em `cmake/vcpkg-ports/ffmpeg`: cópia da porta do baseline com uma linha a mais, que inclui `naar-components.cmake`. Ele passa `--disable-everything` e liga só o que a seção 6 pede para áudio: decodificadores PCM, FLAC, MP3, AAC, Opus e Vorbis; demuxers WAV, W64, AIFF, FLAC, MP3, AAC, MOV/MP4, Ogg e Matroska; codificadores PCM e FLAC; muxers WAV e FLAC (exportação, etapa 7). Vídeo entra na etapa 3, na mesma lista.
- O FFmpeg não compila em caminho com espaço (`F:\NAAR DAW`). Os presets mandam o vcpkg instalar e compilar em `%LOCALAPPDATA%\NAAR\vcpkg` (`VCPKG_INSTALLED_DIR` e `--x-buildtrees-root`/`--x-packages-root`). A primeira compilação leva uns 12 min; depois vem do cache binário do vcpkg.
- Cabeçalhos do FFmpeg entram como `SYSTEM` (`/external:I`): eles têm conversões implícitas que o `/W4 /WX` do NAAR recusa.

### D-033 · Desfazer por estados inteiros

- Cada edição roda dentro de uma `Transaction`, que guarda a trilha (ou configurações, mídia, ordem das trilhas, próximo id) na primeira vez que a edição a toca e o estado novo no fim. O comando troca estados inteiros: desfazer volta ao estado exato, sem depender de cada operação saber se inverter.
- Custo: a cópia de uma trilha por edição. Estados de plugin são `Blob` imutáveis e compartilhados, então copiar uma trilha não copia os estados.
- Ids nunca são reaproveitados: `nextId` também volta com o desfazer.

### D-034 · Arquivo .naar

- Caminhos de mídia relativos à pasta do projeto quando estão no mesmo disco; sempre com `/` no arquivo, com `\` na memória.
- Estados de plugin até 64 KB vão em base64 no JSON; acima disso, em `<Projeto>_dados/states/<id>.bin`, e o JSON guarda o nome e o tamanho. Um estado que falta recusa o projeto.
- O campo `sandboxed` de cada slot já é gravado, mas só tem efeito a partir da etapa 4 (processo separado). Guardá-lo desde já evita migração do formato.
- O leitor recusa ids repetidos, referências para ids inexistentes, roteamento em ciclo, `nextId` menor ou igual ao maior id, valores fora da faixa e formato mais novo que o programa.

### D-035 · Motor de áudio: grafo compilado
- A interface monta um `CompiledGraph` a partir do modelo: buffers alocados, plugins preparados, ordem em níveis topológicos e latência de cada entrada já calculada. Ele entra no motor por fila SPSC. O grafo anterior volta por outra fila, e só a interface o destrói.
- Mudo, solo e roteamento são resolvidos na compilação. Fader, pan e nível de envio mudam sem recompilar (`Engine::setParam`), com rampa de um bloco.
- PDC: cada entrada de um somador é atrasada até a latência do caminho mais lento. Os envios pré e pós-fader saem do ponto certo da cadeia e também são compensados.
- NaN ou infinito na saída de um nó zera o bloco desse nó e conta um aviso (seção 5).
- O motor roda na taxa do dispositivo. Mídia em outra taxa é convertida na leitura, pelo `swresample`.

### D-036 · Acordar os workers sem lock
- A thread de áudio publica o trabalho de um nível num estado atômico `(geração << 32) | próximo índice` e acorda os workers com `WakeByAddressAll`, que não bloqueia nem trava lock. Ela também pega índices e espera o fim girando.
- O worker só pega um índice da geração cujos dados leu (CAS no estado inteiro). Os dados de um trabalho ficam em duas posições alternadas: uma geração só é reescrita duas gerações depois.
- O resultado com workers é idêntico bit a bit ao resultado sem workers (teste "motor: workers dão o mesmo resultado bit a bit").

### D-037 · Streaming de disco
- Uma thread de disco pré-lê cada clip ativo num ring de 2 s, já na ordem de reprodução: um loop é uma volta no mapa "índice de reprodução → posição na timeline", e o começo do loop é escrito antes de o transporte chegar lá. Arquivos curtos ficam inteiros na RAM.
- Cada reposicionamento abre uma época. A thread de disco espera o motor adotar a época antes de reencher os rings. Tocar depois de reposicionar espera a pré-carga (indicador "esperando disco" na barra de transporte).
- Mudar o loop reposiciona na posição atual. Assim os rings são refeitos no mapa novo, sem tocar dados velhos.
- Faltar dado no ring é falha de disco: o bloco sai em silêncio nesse clip e a falha é contada.

### D-038 · Sessão e painéis
- `ui::Session` guarda o projeto aberto: modelo, desfazer, instâncias dos plugins por slot, grafo, transporte, medidores, picos e salvamento automático. Ela não desenha nada.
- Os painéis (`timeline`, `mixer`, `inspector`, `browser`, `transport_bar`) desenham a partir da sessão e do `EditorState` (seleção, zoom, cursor, faixa de automação em edição).
- Uma edição de arraste (mover, aparar, fade, fader, pan, ganho) só vira comando de desfazer ao soltar. Durante o arraste, a timeline mostra fantasmas e os controles mandam `setParam` ao motor. Assim, um arraste é uma operação no desfazer e não recompila o grafo a cada quadro.
- Caixas nativas (`MessageBox`, `IFileDialog`) rodam um laço de mensagens próprio. Chamadas dentro do quadro do ImGui, reentravam no desenho. Elas entram numa fila (`Studio::deferred_`), e a janela as executa fora do quadro (`WM_APP+3`).
- O layout inicial é montado com o `DockBuilder`: transporte em cima, navegador à esquerda, inspetor e áudio à direita, mixer embaixo e timeline no centro. Depois, quem manda é o `interface.ini`.

### D-039 · Salvamento automático e recuperação
- A cada 2 min, se houve edição, o projeto é serializado na thread da interface e gravado numa thread própria, de forma atômica: ao lado do projeto (`<projeto>.naar.autosave`) ou, sem título, em `<dados>/autosave/sem-titulo-<pid>.naar.autosave`.
- Cada processo grava `autosave/sessao-<pid>.json` com o caminho do autosave. Salvar ou fechar normalmente apaga os dois.
- Na abertura, um registro cujo processo não existe mais é uma sessão que caiu. O programa oferece recuperar ou descartar. O projeto recuperado fica marcado como alterado, e o autosave antigo só sai depois do primeiro salvamento.
- Teste do critério 5 (`integration.recovery`): `naar.exe --test-edits wav --test-ready pronto.json` faz uma edição por quadro (importar, cortar, mover, volume, barramento com envio, automação, fade, ganho), força o salvamento automático e grava o JSON esperado. O teste mata o processo com `TerminateProcess` e roda `--recover-report`. Os dois JSON precisam ser iguais byte a byte.

### D-040 · Benchmark sem placa de som
- `naar.exe --bench projeto.naar --seconds 30 --out resultado.json [--block 128] [--rate 48000] [--workers N]` roda sem janela. Abre o projeto numa `Session`, toca no dispositivo nulo e grava a carga do callback (p50, p99, máx.), blocos atrasados, falhas de disco, CPU do processo e RAM.
- O dispositivo nulo é uma thread MMCSS "Pro Audio" com temporizador de alta resolução, no ritmo do relógio. Um bloco com mais de um período de atraso conta como atrasado.
- Assim o benchmark da seção 12 roda igual em qualquer máquina, inclusive no CI, sem depender do driver de áudio.
- O teste `integration.bench_audio32` (critério 1) gera uma versão de 1 min do `audio32.naar` em `build/` e toca 10 s. Em Release ele exige carga p99 < 10%, sem bloco atrasado nem falha de disco.

### D-041 · Mídia de teste gerada por um programa C++
- **Desvio** da seção 15, que fala em tons e ruído gerados por script: o gerador é o `naar-gen-media` (`tools/gen_media`), em C++. Ele grava WAV direto (16, 24 e 32f bits; 44,1, 48 e 96 kHz) e usa o `probeMedia` e o `serializeProject` do próprio NAAR. Os `.naar` gerados são, assim, sempre do formato atual.
- `naar-gen-media conjunto <pasta>` gera os 18 arquivos da seção 15. `naar-gen-media bench <pasta>` gera o `vazio.naar` e o `audio32.naar`: 32 pistas estéreo de 48 kHz e 16 bits, com 5 min de tom e ruído determinístico (xorshift), pan alternado, −6 dB e fades de 10 ms.
- Os dois `.naar` ficam no git, com a mídia em caminho relativo (`media/pistaNN.wav`). Com a pasta do projeto dada em caminho relativo, o `.naar` saía com caminhos absolutos: a comparação de unidade (`F:`) via uma pasta sem unidade. Agora a pasta relativa conta a partir da pasta atual, com teste.
- A mídia (cerca de 1,8 GB) não fica no git: `tests/bench/media/` está no `.gitignore`. O `tools/bench.ps1 -GenExe` e o alvo `bench_media` a geram de novo, em 35 s.

### D-042 · Limite de workers e giro curto
- Medido com `--bench audio32.naar --workers N` (32 trilhas, bloco 128, Ryzen 9 5950X com 32 threads lógicas), 15 s cada:

| Workers | Giros | Carga p50 | Carga p99 | CPU do processo (1 núcleo) |
|---|---|---|---|---|
| 0 | 4000 | 2,0% | 5,0% | 10,6% |
| 4 | 4000 | 1,5% | 3,0% | 26,5% |
| 8 | 4000 | 2,0% | 3,5% | 42,8% |
| 30 | 4000 | 3,5% | 6,5% | 106,5% |
| 8 | 400 | 1,5% | 4,0% | 15,6% |
| 30 | 400 | 3,5% | 7,0% | 29,0% |

- Acordar 30 threads para trilhas leves custa mais do que divide. O padrão passou a ser núcleos − 2, **no máximo 8**. O giro depois de cada trabalho caiu de 4000 para 400 pausas: a carga ficou igual e a CPU caiu à metade ou menos.
- Com 32 trilhas, o resultado foi de 106% para 15% de um núcleo, e a carga p99 de 5,5% para 4,0% (30 s, ver MEDICOES).

### D-043 · Atalhos em `atalhos.json`
- Todos os atalhos da seção 10 ficam em `<dados>/atalhos.json`. O arquivo é criado com o padrão na primeira abertura. Cada ação tem uma lista de combinações em texto (`"Ctrl+Shift+S"`); uma lista vazia tira o atalho. O menu Exibir abre o arquivo e o relê.
- Erro no arquivo não impede a abertura. JSON inválido deixa todos os padrões; uma ação ausente fica com o padrão; uma combinação não reconhecida é ignorada, com aviso no log.
- As teclas de letra da seção 10 (S, M, L, G, R) e o teclado do computador da etapa 1 (D-024) usam as mesmas teclas. O teclado musical passou a ser ligado e desligado (Ctrl+K, ou o botão na barra de transporte). Ligado, as letras tocam notas; desligado, são atalhos.

### D-044 · Exportação na etapa 7
- Ctrl+E (seção 10) já está no `atalhos.json` (não estava: corrigido no D-084), e o item "Exportar" aparece desabilitado no menu Arquivo. A exportação em si é da etapa 7. Os muxers WAV e FLAC do FFmpeg já estão na lista fechada (D-032).

### D-045 · Fim da trilha de teste
- O `TestTrackEngine` e o sintetizador interno da etapa 1 (D-024) saíram. A medição `--measure-audio` (D-025) agora monta uma trilha "Medição" na sessão, com o plugin pedido e o teclado apontado para ela, e toca pelo motor de verdade.
- Os testes da trilha foram portados para o `Engine` no teste `plugins`:
  - instrumento com notas do teclado e nenhuma alocação na thread de áudio;
  - troca de grafo com a thread de áudio rodando e depois de ela morrer sozinha (D-030);
  - NaN zerado (já coberto pelo motor).
- O teste do sintetizador interno saiu junto com ele.
- Os testes `integration.audio_*` exigem também que o `naar-params` tenha carregado na trilha. Eles disputam o mesmo dispositivo, por isso rodam um de cada vez (`RESOURCE_LOCK`).

### D-046 · Lint da etapa 2
- `clang-tidy` com avisos como erro em todo o `src` e `tests`. Achou código das etapas anteriores que ainda não tinha passado por ele (motor, modelo, testes do motor):
  - multiplicações em `int` convertidas depois para `size_t` ou `int64`: as contas passaram a ser feitas no tipo largo;
  - `push_back` em laço sem `reserve`;
  - atribuição dentro de `if` no leitor do FFmpeg e no base64;
  - `memcmp` de `float` num teste, trocado por `std::equal`.
- O lambda de abrir projeto solto na janela capturava um `fs::path`. Agora captura o texto do caminho: o `bugprone-exception-escape` não conseguia provar que mover o fecho não lança.

### D-047 · Modos automáticos não tomam o foco
- No primeiro `bench.ps1` da etapa, uma tecla digitada na janela de `--measure-idle` (que tinha tomado o foco de quem usava o computador) ligou o áudio e editou o projeto. Ao fechar, a janela esperou a resposta de "Salvar?" para sempre.
- `--measure-startup`, `--measure-idle`, `--measure-audio`, `--test-edits` e `--recover-report` ligam `StudioOptions::automatic`: a janela abre com `SW_SHOWNOACTIVATE` e fecha sem perguntar nada.
- A abertura medida pelo `bench.ps1` agora é a de uma janela sem foco. Ela segue o mesmo caminho até o primeiro quadro: mediana de 480 ms, contra 676 ms na etapa 1 e 499 ms na etapa 0.
- Etapa 3: `--measure-audio` termina na hora, gravando o motivo, quando o dispositivo não abre (saída ocupada por outro programa, sem dispositivo). Antes, a janela ficava aberta a medição inteira sem áudio. Um teste com a saída ocupada por outro NAAR fechou em 1,8 s.
- Etapa 3: as medições de 10 minutos do critério 2 abriram janelas sem foco que ficaram na frente de quem usava o computador, e foram fechadas no meio. `--measure-audio` passou a abrir a janela minimizada, porque não depende de quadros desenhados. O log diz "Janela fechada pelo usuário" quando o fechamento vem do botão, do Alt+F4 ou da barra de tarefas.

### D-048 · Aquecer o plugin antes do grafo
- Com o Surge XT, toda medição de `--measure-audio` tinha exatamente uma sobrecarga: um bloco de cerca de 2× o período (206%, 212%, 201%, 201% em quatro rodadas), sempre no começo. O plugin monta tabelas no primeiro `process()`.
- Depois de cada `prepare()`, e depois de carregar um estado salvo, a sessão processa dois blocos de silêncio na thread da interface, com o plugin ainda fora do grafo ou com o áudio parado. O trabalho de começo acontece ali.
- Resultado com o Surge XT, 3 rodadas de 20 s em exclusivo com bloco 128: 0 sobrecargas, carga máxima de 58% a 63%. Os plugins do repositório não mudam: o teste `plugins` passa igual.

### D-049 · Plugins de terceiros sem a tela
- O teste "terceiros" (`tests/plugins/third_party_test.cpp`) só roda com `NAAR_THIRD_PARTY_VST3` definida, com os pacotes separados por `;`. Sem ela, ele registra a mensagem e passa: o CI não baixa plugins de terceiros (D-029).
- Para cada classe de áudio:
  - abre e fecha o editor três vezes em janela própria (fora da tela, para não tomar a tela de quem usa o computador);
  - processa 2 s, com notas nos instrumentos e ruído nos efeitos, e exige saída finita, som nos instrumentos e plugin vivo;
  - muda o primeiro parâmetro contínuo, salva o estado, restaura em outra instância e exige o valor de volta.
- Parâmetro discreto que se declara contínuo volta no degrau mais próximo. O "Osc1 Octave" do Odin 2 foi posto em 0,2 e voltou como 0,25. Por isso o teste exige que o valor restaurado esteja mais perto do mudado que do original, a até 0,1 dele.
- Ouvir o som mudar pelo editor e conferir o tamanho na tela continuam no roteiro manual. O roteiro foi atualizado para a interface da etapa 2: insert na trilha, teclado musical, editor pelo Inspetor ou pelo Mixer, estado pelo salvar e abrir.
## Etapa 3

### D-050 · Licença do ASIO: sem ASIO, motor próprio
- O SDK do ASIO tem licença dupla desde outubro de 2025: proprietária da Steinberg ou GPLv3. A espec pedia a decisão registrada antes do backend.
- Decisão do dono do projeto (2026-12-13): o NAAR não usa o ASIO. Não usa código nem SDK da Steinberg e não depende de licença deles. No lugar, um caminho de áudio próprio, só com APIs públicas do Windows: WASAPI exclusivo, WASAPI compartilhado com `IAudioClient3` (etapa 1) e Kernel Streaming direto no driver WaveRT (D-054).
- Desvio da etapa 3: "backend ASIO" vira backend Kernel Streaming. O critério 2 passa a ser "Kernel Streaming a 64 amostras sem falhas por 10 minutos com plugins.naar".
- Do plano do dono do projeto (fases 1 a 8), esta etapa cobre:
  - fases 1 e 2: já existiam;
  - fase 3: Kernel Streaming;
  - fase 4: troca de bloco sem preparar os plugins de novo (D-056);
  - fase 5: AVX2 medido (D-059);
  - fase 6: recuperação de falhas e desconexões (D-055).
- As fases 7 e 8 dependem de hardware e de outro programa com ASIO e ficam no roteiro manual: comparar com o ASIO no mesmo dispositivo e validar em interfaces profissionais de vários fabricantes. O desempenho e a compatibilidade com todo hardware não são garantidos de antemão.

### D-051 · MIDI externo com latência de exatamente um bloco
- Cada mensagem guarda o instante de chegada em `steady_clock` (ns). A thread do driver só empurra numa fila MPSC sem lock (`Engine::pushMidi`).
- No callback que começa em `now`, a mensagem que chegou em `t` entra no deslocamento `frames − round((now − t) · taxa)`, limitado a `[0, frames − 1]`. A nota soa exatamente um callback depois de chegar, com o mesmo espaçamento entre notas que o músico tocou. Sem tremor de um bloco inteiro.
- Callback maior que o bloco do motor: os eventos são divididos entre os pedaços no ponto certo.
- Nota com velocidade 0 vira nota solta. Pitch bend, pressão de canal e pressão polifônica vão ao plugin. O resto (sysex, relógio, mudança de programa) fica de fora nesta etapa.
- O sintetizador de teste `naar-params` passou a tocar na amostra exata do evento, para o teste medir a latência amostra por amostra.

### D-052 · Formato 2: controladores MIDI nos slots
- `PluginSlot::midi`: lista de `{canal, controlador, parâmetro}`, com canal −1 para qualquer canal. O mesmo CC e canal num slot troca de parâmetro; outro canal soma uma entrada.
- Um CC mapeado vira mudança de parâmetro no deslocamento exato (`liveParams`) e não chega ao plugin como MIDI. CC não mapeado segue como MIDI (o plugin pode ter o mapeamento dele, `IMidiMapping`).
- `Project::kFormat` foi para 2. Arquivos do formato 1 abrem sem controladores. No formato 2, `"midi"` é obrigatório em cada slot.
- A mudança vinda do MIDI ou da automação volta ao controlador do VST3 pela fila `fromAudio_`, então o editor do plugin acompanha o botão físico.

### D-053 · Entradas MIDI pelo WinMM
- O WinMM existe em todo Windows 10 e 11. O Windows MIDI Services (MIDI 2.0) também publica os dispositivos para o WinMM e pediria SDK e WinRT novos. A entrada MIDI 2.0 nativa fica para quando houver demanda.
- A identidade de uma entrada é o nome (com " (2)", " (3)"... quando o nome se repete), não o índice do WinMM, que muda quando um aparelho entra ou sai.
- As entradas abrem quando o áudio liga e fecham quando ele desliga. `WM_DEVICECHANGE` faz reler a lista e reabrir se ela mudou. As desligadas ficam em `settings.json` (`midi.disabledInputs`). Uma entrada nova já chega ligada.
- As notas vão para a trilha do teclado: a do último instrumento inserido, a mesma do teclado do computador.
- O `winmm.dll` só é carregado quando o áudio liga (`/DELAYLOAD`), como o `avrt.dll`.

### D-054 · Kernel Streaming WaveRT
- Do endpoint (o mesmo id do WASAPI) ao filtro de onda:
  - pela topologia do dispositivo (`IDeviceTopology`), subindo contra o fluxo pelas partes;
  - a ponte entre o filtro de topologia e o de onda do driver HD Audio aparece como conector `Software_Fixed`;
  - o id devolvido por `GetDeviceId` vem com um prefixo (`{2}.`) antes do caminho `\\?\...`.
- No filtro de onda: o pino de entrada com interface de streaming em laço. `KsCreatePin` tenta float32, int32, int24 em 32, int24 e int16, nessa ordem.
- O buffer vem de `KSPROPERTY_RTAUDIO_BUFFER_WITH_NOTIFICATION`, com duas metades de um período cada e um aviso por metade. A thread de áudio (MMCSS "Pro Audio") escreve direto no buffer do driver, mapeado na memória do processo. O caminho até o DAC não tem nenhuma cópia nem mixer no meio.
- Escolha da metade:
  - o aviso vem quando o DMA passa para a outra metade. Escreve-se a que ele acabou de ler, alternando, começando pela 0;
  - `KSPROPERTY_AUDIO_POSITION` dá duas posições. `WriteOffset` é a do DMA, até onde o hardware já leu. `PlayOffset` é a do DAC, 33 amostras atrás nesta máquina (a FIFO do HD Audio). A fase é conferida pelo DMA. Driver que deixa `WriteOffset` em zero: usa `PlayOffset`;
  - se no aviso o DMA já está no meio da metade que íamos escrever, um aviso se perdeu: conta uma falha e escreve a outra;
  - depois de escrever, a posição é lida de novo. Se o DMA voltou à metade antes de ela ficar pronta, conta uma falha.
- A primeira versão conferia a fase pelo `PlayOffset`. No primeiro aviso ele ainda está na metade que se ia escrever, então a conta trocava de fase e passava a escrever a metade que o DMA estava lendo, logo atrás dele. Funcionava enquanto o bloco era rápido e falhava em todo pico de carga: 946 falhas em 7,7 min a 64 amostras com o `plugins.naar`. Com a fase pelo DMA foram 2 falhas em 30 s, que vieram de um bloco de 120% de carga.
- Pino ocupado: o motor de áudio do Windows segura o pino enquanto algum programa tem som aberto naquela saída. `KsCreatePin` devolve `ERROR_BAD_COMMAND` (22). A mensagem diz quais programas têm sessão aberta e sugere o WASAPI exclusivo. O exclusivo do WASAPI passa na frente das sessões compartilhadas; o Kernel Streaming não consegue.
- Sem aviso por 8 períodos (no mínimo 200 ms), a thread conta o dispositivo como perdido (D-055).
- Limites:
  - só drivers WaveRT com avisos (Windows 7 em diante; drivers só WaveCyclic ficam no WASAPI);
  - não segue o dispositivo padrão do sistema;
  - um pino por vez.
- O `ksuser.dll` só é carregado quando o áudio liga (`/DELAYLOAD`).
- Nesta máquina (HD Audio da Microsoft, codec Realtek): 64 amostras de período, latência de saída de 2,33 ms, int24 em 32 bits. O WASAPI exclusivo não desce abaixo de 128 amostras (período mínimo de 2,667 ms), com 5,33 ms de latência.

### D-055 · Dispositivo que cai e volta
- O `AudioController` (`src/ui/audio_controller.*`) tira do `Studio` o ciclo do dispositivo. Estados:
  - `Off`;
  - `Running`;
  - `Lost`: caiu, esperando o dispositivo voltar;
  - `Failed`: a configuração não abre, e o motivo aparece na interface.
- Viram perda:
  - evento do dispositivo (desconectado, padrão mudou, formato mudou);
  - a thread de áudio terminar;
  - nenhum callback por 2 s (o vigia).
- Na perda: o transporte para (o cursor fica onde estava), o dispositivo fecha e é reaberto na hora.
- Se não reabrir, fica em `Lost` com a mesma configuração e tenta de novo:
  - 300 ms depois de qualquer aviso de dispositivo (`IMMNotificationClient` permanente, mais `WM_DEVICECHANGE`);
  - e a cada 3 s, sem aviso nenhum.
- Quando volta, a reprodução continua se estava tocando. A barra de transporte mostra "Áudio: aguardando o dispositivo" enquanto espera.
- O dispositivo concreto vem de uma fábrica. Os testes usam um dispositivo falso que some, volta, avisa ou para de chamar o callback.

### D-056 · Trocar o bloco sem preparar os plugins de novo
- O motor e os plugins são preparados para `max(bloco do dispositivo, 1024)`. Reabrir com a mesma taxa, a mesma capacidade e os mesmos workers não chama `prepare()`. Isso cobre trocar o bloco até 1024 e reabrir o mesmo dispositivo depois de uma queda.
- Custo: buffers do motor dimensionados para 1024 amostras mesmo tocando a 64 (alguns KB por trilha). Os plugins recebem `maxSamplesPerBlock` de 1024 e processam blocos menores, como a interface VST3 permite.

### D-057 · plugins.naar e a medição com projeto
- `naar-gen-media plugins <pasta> --vst3 <pasta dos plugins>` grava `plugins.naar`:
  - as 16 primeiras trilhas do `audio32.naar`;
  - 4 efeitos por trilha, revezando os efeitos VST3 achados na pasta, com o estado padrão de cada um. Nesta máquina: Surge XT Effects e Airwindows Consolidated, 64 plugins.
- O projeto aponta para os plugins desta máquina, então fica fora do git (`.gitignore`), como a mídia.
- `naar.exe --measure-audio N projeto.naar` abre o projeto e o toca em laço, do começo ao fim do último clip, durante toda a medição. Por padrão o master fica em silêncio. O JSON diz quantos plugins do projeto carregaram e se o transporte estava tocando no fim.
- `--audio-api ks` escolhe o Kernel Streaming na medição. O teste `integration.audio_ks` toca o `naar-params` a 128 amostras por 5 s e aceita até 0,5% de falhas (`MAX_UNDERRUN_PERMILLE`). Com a máquina ocupada, mesmo a 128 amostras houve de 0 a 4 falhas em 5 s, contra no máximo 9 aceitas. Os outros testes de áudio continuam exigindo zero. Ele é pulado quando o pino está ocupado ou não há dispositivo. A 64 amostras ele falhava com a máquina ocupada por outros programas (23 avisos perdidos em 5 s, com 29% de CPU da máquina): o atraso do Windows em acordar a thread (D-059), não o caminho testado. 64 amostras é a medição do critério 2.

### D-058 · Aprender controlador
- O Inspetor lista os controladores de cada plugin da trilha, com o botão de apagar.
- "Aprender..." abre uma janela:
  - o parâmetro é o último mexido no editor do plugin (`IPluginInstance::lastEdit()`, marcado no `performEdit` do VST3) ou o escolhido na lista com busca;
  - o controlador é o primeiro CC que chegar depois de abrir (`Engine::lastController()`);
  - "Vale em qualquer canal" vem marcado.
- Abrir a janela liga o áudio, e com ele as entradas MIDI.
### D-059 · Fase 5 (AVX2) e prioridade da thread do dispositivo
- AVX2 medido: uma segunda build com `/arch:AVX2` em todo o código (C e C++), contra a normal (SSE2, o mínimo do x64). `--bench` de 30 s, bloco 128, dispositivo nulo, duas rodadas alternadas:

  | Projeto | SSE2: carga p50 / p99 | AVX2: carga p50 / p99 |
  |---|---|---|
  | `audio32.naar` | 2,0% / 3,0%; 1,5% / 3,5% | 1,5% / 3,0%; 1,5% / 2,5% |
  | `plugins.naar` | 9,0% / 22,5%; 8,5% / 15,0% | 8,5% / 14,0%; 8,5% / 14,0% |

  A diferença fica dentro do ruído. O nosso código (mixagem, ganho, pan, intercalação) é pouco do tempo: quase tudo está dentro dos plugins, que trazem as próprias rotinas SIMD. Exigir AVX2 deixaria de fora processadores sem ele, sem ganho medido. A build continua SSE2. AVX-512 não foi medido: este processador não tem.
- A thread do dispositivo (WASAPI e Kernel Streaming) passa para `AVRT_PRIORITY_CRITICAL` dentro da tarefa MMCSS "Pro Audio", acima dos workers. É ela que acorda com o aviso do driver.
- No fim de cada sessão, o Kernel Streaming registra no log:
  - o maior atraso entre o aviso e a thread acordar;
  - quantas vezes ela acordou depois de meio período;
  - as falhas separadas em avisos perdidos e escritas tarde.

  É o que separa falha do sistema de falha do processamento, inclusive na validação em outras interfaces (fase 8).
- Medido com a máquina a 80% a 100% de CPU por outros programas: a thread acorda até um período inteiro depois do aviso (1,31 ms de 1,33 ms a 64 amostras) mesmo na prioridade crítica, e boa parte das falhas a 64 amostras vem disso. Ver o critério 2 em `MEDICOES.md`.
### D-060 · Remoção do dispositivo no Kernel Streaming e o que não deu para automatizar
- O Kernel Streaming abre o driver direto. Um handle aberto faz o Windows recusar desligar ou remover o dispositivo de forma ordenada (Gerenciador de Dispositivos, `pnputil`, "remover com segurança"): ele pede reinício. O WASAPI não tem isso, porque o serviço de áudio solta o driver sozinho.
- Agora o dispositivo registra `CM_Register_Notification` no handle do filtro (`cfgmgr32`, biblioteca do sistema presente desde o Windows 8, sem carga atrasada).
- No pedido de remoção (`DEVICEQUERYREMOVE`), ele avisa a perda e espera até 5 s o dono fechá-lo no próximo poll (D-055). O Windows só segue depois disso.
- Por 2 s ele recusa reabrir, senão pegaria o handle de volta e vetaria a remoção. Se a remoção for cancelada (`QUERYREMOVEFAILED`), a trava sai.
- `close()` solta o pedido em espera antes de cancelar o registro, que espera o aviso em andamento terminar.
- Puxar um cabo USB é remoção surpresa, sem pedido: o driver some, a leitura de posição falha e o vigia já cobria esse caso.
- Tentativa de automatizar o critério 1 sem cabo: um script desligava e religava a placa pelo `pnputil` com o NAAR tocando.
  - Nesta máquina, outro programa (não o NAAR, que tocava pelo WASAPI compartilhado nessa rodada) segura a placa da placa-mãe. O Windows respondeu que só desligaria no próximo reinício e deixou a placa marcada como desabilitada, com o religar recusado até o reinício.
  - A marca foi desfeita na hora: `ConfigFlags` sem o bit de desabilitado e a chave do driver conferida, pela API do gerenciador de dispositivos.
  - O script saiu do projeto. Desligar o dispositivo do sistema não serve como teste, porque o resultado depende de outros programas e pode deixar o computador sem som depois do reinício.
- Por isso, o pedido de remoção do Kernel Streaming não foi verificado em hardware. O critério 1 continua coberto pelos testes do `AudioController` com o dispositivo falso.
- `tools/medir_livre.ps1` automatiza o critério 2 com a máquina livre:
  - espera o processador da máquina ficar abaixo de 15% por 3 minutos;
  - mede 10 minutos de Kernel Streaming a 64 amostras com o `plugins.naar`;
  - descarta a rodada se outros programas passarem de 25% em média durante a medição;
  - tenta de novo até um prazo.

  Enquanto mede, a saída de som fica com o NAAR.

## Etapa 4

| Biblioteca | Versão | Licença | Uso | Custo no `naar.exe` |
|---|---|---|---|---|
| CLAP (port `clap-cleveraudio` do vcpkg) | 1.2.10 | MIT | host CLAP e os plugins de teste CLAP | só cabeçalhos; o host CLAP e o lado do NAAR do isolamento somam 98 KB (ver `MEDICOES.md`) |

### D-061 · Host CLAP
- Extensões do host: log, thread-check, params (com `request_flush`), state, latency, audio-ports, note-ports, gui (win32 embutido), timer-support e tail, como pede a seção 6.
- Threads: `process()` só na thread de áudio. `start_processing` acontece no primeiro `process()`. `stop_processing` e `reset` são da thread de áudio, mas a sessão só os chama com o plugin fora do grafo. Nesse caso o host os chama na thread da interface, marcada como thread de áudio só durante a chamada (`thread-check` responde de acordo).
- Os parâmetros do CLAP são valores reais (mín..máx). O resto do NAAR usa 0..1, então o host converte nas duas direções. Parâmetro com degraus vira `stepCount`.
- Todo evento de parâmetro leva o `cookie` que o plugin deu em `get_info`. O Odin 2 caía (0xC0000005) sem ele.
- O host só chama `set_size` e `adjust_size` se `can_resize` for verdadeiro na abertura do editor. O Odin 2 encerra o processo ("Terminate handler called") se o host muda o tamanho de um editor fixo.
- `request_resize` de qualquer thread é guardado e atendido na thread da interface, como o `resizeView` do VST3.
- `request_restart`, `latency.changed` e `audio-ports.rescan` tiram o plugin do grafo, desativam e ativam de novo, como uma mudança de latência do VST3.
- O estado no `.naar` leva um cabeçalho `NCLP`, versão e tamanho antes dos bytes do plugin. Assim um estado de outro formato é recusado em vez de chegar ao plugin.
- Varredura: `%CommonProgramFiles%\CLAP`, `%LOCALAPPDATA%\Programs\Common\CLAP` e as pastas extras do `settings.json` (`clapFolders`), com subpastas. Cada `.clap` passa pelo `naar-scan.exe --clap` em processo separado, com a mesma lista de bloqueio do VST3.
- O navegador mostra o formato ao lado do tipo, porque o mesmo plugin costuma vir em VST3 e em CLAP.
- Problema conhecido, do plugin: o Odin 2 em VST3 e o Odin 2 em CLAP carregados no mesmo processo derrubam o processo quando ele termina (0xC000000D no `ntdll`), depois de tudo descarregado. Provavelmente são as duas cópias do JUCE que ele traz. Cada formato sozinho termina limpo. Com um dos dois isolado também, porque cada um fica num processo. Por isso o teste de terceiros, quando roda os dois formatos do Odin 2 juntos, passa em todas as verificações mas sai com esse código.

### D-062 · VST2 fica de fora
- A espec só aceita VST2 com cabeçalhos de licença compatível com a do NAAR. O SDK oficial da Steinberg não é mais distribuído e não tem licença aberta.
- Os cabeçalhos escritos do zero que existem são GPL: VeSTige (do LMMS, GPLv2 ou posterior) e FST (GPLv3). O NAAR não é GPL (D-050 recusou o ASIO pelo mesmo motivo).
- Sem cabeçalho limpo, o VST2 não entra. `PluginFormat::Vst2` continua no enum, sem host.

### D-063 · Isolamento: um plugin por processo
- Cada slot isolado tem o seu `naar-plughost.exe`. A espec permite "um ou mais plugins" por processo. Um por processo faz a queda derrubar só o próprio slot (critério 2). O custo é a memória de um processo por plugin isolado.
- O processo entra num Job com `KILL_ON_JOB_CLOSE`: se o NAAR cair, os plughosts morrem junto. Sem caixas de erro do Windows (`SetErrorMode`). Exceção não tratada encerra o processo com o código da exceção, que o NAAR mostra.
- Controle: pipe com nome, pedido e resposta com limite de tempo: 5 s nas chamadas comuns, 15 s para carregar, preparar e ler ou gravar o estado. Passou do limite, o slot é dado como travado. Enquanto espera, a thread da interface só atende mensagens enviadas por outras threads. A janela do editor do plughost tem a principal como dona, e as duas pontas não podem se travar.
- Áudio: memória compartilhada com entrada, saída, eventos, parâmetros e transporte do bloco, mais um par de eventos do Windows ("go" e "done"). A thread de áudio do plughost roda em MMCSS "Pro Audio" com prioridade crítica.
- Cada bloco leva um número. Uma resposta atrasada de um bloco antigo nunca é tomada pela do bloco atual.
- Tocando, o NAAR espera "done" no máximo 2 blocos (relógio de espera de alta resolução, seção 6). Se não chegar, o slot toca silêncio naquele bloco e nos seguintes, sem esperar de novo até a resposta chegar.
- Sem resposta por 1 s (`kHangLimit`), o slot é dado como travado (`kCrashHung`). O processo é encerrado na próxima passada da interface.
- Exportando (`ProcessMode::Offline`), cada bloco espera até 1 s. A exportação não perde blocos de um plugin lento, e um plugin travado vira silêncio depois de 1 s.
- Processo que fecha no meio: `kCrashProcessLost`, ou o código da exceção se for uma. O slot fica mudo e o NAAR segue.
- O editor abre como janela própria do plughost, com a janela principal do NAAR como dona (`editorInOwnWindow()`). Fechar a janela no plughost aparece na próxima passada da interface.
- Quem roda isolado:
  - o slot marcado "Isolado" (botão direito no nome do insert, no Inspetor), gravado no `.naar` (`sandboxed`, que existe desde a etapa 2);
  - todo módulo na lista de bloqueio da varredura, mesmo sem a marca.
- Ligar ou desligar "Isolado" pode ser desfeito. O plugin abre de novo do outro jeito, com o estado de agora.
- Queda: o slot fica mudo e mostra "plugin caiu" no Inspetor, no Mixer e no cabeçalho da trilha. "Recarregar" abre o plugin de novo (isolado, se era) com o último estado salvo no projeto.

### D-064 · Versão 0.1.0 e créditos

A especificação só numera a versão 1.0, na etapa 10. Com as etapas 0 a 4 prontas, o usuário pediu que o estado atual se chamasse versão 0.1, com o crédito "NAAR DAW by Unlimited Data Games".

- A versão fica no `project()` do `CMakeLists.txt` da raiz: 0.1.0 (1.0.0 desde a etapa 10, D-109). O CMake gera o `naar_version.h` a partir de `src/core/naar_version.h.in`, com o nome do produto (NAAR DAW), a empresa (Unlimited Data Games) e a versão.
- O mesmo cabeçalho alimenta:
  - o Sobre (Ajuda > Sobre o NAAR DAW), que mostra "NAAR DAW by Unlimited Data Games" e a versão;
  - o título da janela;
  - o log de abertura;
  - o nome, o fabricante e a versão que os hosts VST3 e CLAP informam aos plugins (o CLAP antes dizia "0.4", escrito à mão);
  - as informações de versão de `naar.exe`, `naar-scan.exe` e `naar-plughost.exe` (`src/app/version_info.rc`), que aparecem nas propriedades do arquivo e no Gerenciador de Tarefas.
- `tests/unit/version_test.cpp` confere o texto dos créditos e as informações de versão dos três executáveis.
- A pasta de dados continua `%LOCALAPPDATA%\NAAR`, e o formato `.naar` não muda.

## Etapa 5

### D-065 · Clips MIDI: notas presas à origem do conteúdo

- O clip ganha um tipo (áudio ou MIDI). As notas de um clip MIDI contam o tempo a partir da origem do conteúdo (`Clip::origin()`), como a posição na fonte de um clip de áudio: aparar o começo do clip não move as notas.
- Cortar um clip MIDI divide as notas entre as duas metades. Uma nota que atravessa o corte fica na metade em que começa.
- Ganho e fades não valem para clips MIDI (o Inspetor nem os mostra). O volume é o da trilha e o do instrumento.
- Clip MIDI só existe em trilha de áudio, a que tem a cadeia de inserts onde está o instrumento. O formato do projeto passou a 3, com migração do 2.

### D-066 · Andamento editável: o MIDI segue a música, o áudio segue o relógio

- Mudar, acrescentar ou tirar um ponto do mapa de andamento deixa os pontos seguintes nas mesmas semínimas. Os clips MIDI e as notas também ficam nas mesmas posições musicais (`remapTime`). Os clips de áudio e a automação ficam no mesmo instante, porque o áudio gravado não muda de andamento sozinho.
- A conta passa por semínimas em `double`. O erro de cada remapeamento é de no máximo 1 flick, verificado nos testes do modelo.
- Um ponto novo nasce com o andamento e o compasso que já valiam ali, então nada muda de lugar até ele ser editado. Na régua, os pontos são criados no começo de um compasso.
- O critério 3 é testado no modelo e no motor: com o andamento mudando no meio do projeto, cada nota cai no mesmo compasso e tempo, e o instrumento a recebe na amostra certa.

### D-067 · Notas que já soavam: sem perseguição

- Ao posicionar no meio de uma nota longa, ela não é disparada a partir dali. Só soam as notas que começam depois do ponto de partida. A perseguição de notas ("chase") fica para quando houver pedido.
- Toda nota que está soando é solta quando o tempo pula (posicionar, volta do loop), quando o transporte para e quando o grafo é trocado. Nenhuma tecla fica presa.

### D-068 · Entrada de áudio só pelo WASAPI, na taxa e no modo da saída

- Nesta etapa a entrada existe só no WASAPI, compartilhado ou exclusivo. O Kernel Streaming WaveRT (D-054) continua só de saída.
- A entrada abre na mesma taxa de amostragem e no mesmo modo da saída. Se a entrada não aceitar o formato, o motor segue só com a saída e o painel Áudio mostra o motivo.
- A fonte é escolhida no painel Áudio: nenhuma, um dispositivo de captura ou o loopback da própria saída.
- Entrada e saída em dispositivos diferentes têm relógios diferentes e derivam com o tempo. Nesta etapa não há reamostragem para compensar. Para gravar sem deriva, use entrada e saída da mesma interface.

### D-069 · Alinhamento da gravação: relógio do dispositivo mais calibração

- O dispositivo mede a ida e volta R pelos carimbos de tempo do QPC: o instante de captura do primeiro pacote e a âncora de saída de `IAudioClock::GetPosition`. R é medida uma vez, quando a fila da entrada enche.
- A amostra i que chega com o bloco na posição P vai para a posição P + i − (latência total do PDC + R + calibração).
- A calibração mede o que o relógio não vê (conversores, cabo). O NAAR toca um impulso, procura onde ele volta pela entrada e guarda a diferença por combinação de API, modo, saída, entrada, dispositivo de entrada e taxa. "Calibrar" fica no painel Áudio.
- Se R muda no meio da gravação (o dispositivo refez a fila), o motor pula ou completa amostras para manter o alinhamento. Callbacks sem entrada viram silêncio e são contados (`inputGaps`).
- Limite encontrado no WASAPI compartilhado em loopback: dentro de um mesmo início do dispositivo, os carimbos de entrada e saída concordam em ±1 amostra, e a calibração deixa o erro em 0 amostra. A cada novo início, porém, o Windows desloca o conteúdo do loopback em 0 ou cerca de 36 a 43 amostras (0,75 a 0,9 ms a 48 kHz), e nenhum relógio ou posição revela esse deslocamento. Depois de reiniciar o dispositivo, o erro medido foi de 42 amostras.
- Por isso o critério 1 é cumprido dentro do mesmo início do dispositivo. O teste com hardware (`NAAR_HARDWARE_TESTS=1`) exige erro ≤ 1 amostra nas tomadas do mesmo início e aceita até 1 ms depois de reiniciar. A dica do botão Calibrar diz para calibrar de novo depois de trocar ou reiniciar o dispositivo.
- O critério 1 completo, com o cabo simulado, é testado sem hardware: atraso real de 777 amostras, ida e volta informada de 740, PDC de 1000 amostras, latência mudando 100 amostras no meio da tomada e 5 callbacks sem entrada. Todos os cliques caem na amostra exata.

### D-070 · Gravação de áudio: arquivos, loop, monitoração e metrônomo

- Cada trilha armada com entrada de áudio grava um WAV float de 32 bits, que vira RF64 acima de 4 GiB. O arquivo fica em `<Projeto>_dados/gravacoes`, ou em `gravacoes` na pasta de dados se o projeto ainda não foi salvo. O nome é o da trilha, mais data e hora.
- A thread de áudio só copia para filas de 5 s por trilha. Uma thread própria escreve no disco. Fila cheia ou erro de escrita é contado e mostrado (`diskFailures`), nunca bloqueia o áudio.
- O loop fica desligado durante a gravação, sem tomadas por volta nesta etapa.
- Parar põe os clips gravados nas trilhas num único passo de desfazer, "Gravar". A parte gravada antes do zero da timeline (latências) é cortada pelo começo do clip.
- A entrada monitorada passa pela trilha e pelo PDC como qualquer som. A latência que se ouve (ida e volta, calibração e PDC) aparece no painel Áudio.
- O metrônomo toca na posição da timeline compensada pelo PDC, para casar com o que sai das trilhas.

### D-071 · Gravação de MIDI e de automação

MIDI:
- As notas do teclado do computador e do MIDI externo vão para as trilhas armadas ou monitoradas com entrada MIDI, além da trilha do teclado. Armar uma trilha com instrumento ou clips MIDI escolhe a entrada MIDI sozinho.
- Gravando, cada nota vai para a posição que o músico ouvia quando tocou: o bloco seguinte ao da chegada, menos o PDC e a latência de saída do dispositivo.
- Parar cria, em cada trilha armada com entrada MIDI, um clip do começo ao fim da gravação, no mesmo passo "Gravar" do áudio. Cada nota liga com o próximo soltar da mesma tecla e canal. Nota que ficou presa termina no stop.
- Só as notas são gravadas. Controladores, pitch bend e pressão tocam ao vivo mas não entram no clip, porque o clip MIDI desta etapa só guarda notas.

Automação:
- Escrever, Toque e Trava gravam enquanto o transporte anda. Parados, tocam como Ler.
  - Escrever grava do play ao stop. Começa no valor fixo do controle (o da trilha ou o atual do plugin).
  - Toque grava enquanto o controle está pego e volta à curva antiga ao soltar.
  - Trava grava do primeiro toque até o stop, no último valor depois de soltar.
- O toque é o fader ou o pan pego na interface: o controle avisa a cada quadro enquanto está pego, e soltar o mouse solta. Nos parâmetros de plugin, o toque é a edição no editor do próprio plugin, vista pelo `lastEdit` que os três hosts (VST3, CLAP e o isolado) já informam. Sem edição por 400 ms, o parâmetro é dado como solto.
- A faixa sendo escrita fica segurada no motor: não toca, e o valor ao vivo do controle vale. Soltar o fader enquanto escreve não muda o valor fixo da trilha.
- Os pontos entram só quando o valor muda. O valor anterior vale até o quadro anterior, então a rampa entre dois valores dura um quadro da interface.
- Parar grava tudo num passo de desfazer, "Gravar automação". O trecho gravado substitui a curva antiga e, no fim, ela volta em rampa de 100 ms. Posicionar no meio da escrita fecha o trecho e abre outro. Na volta do loop, o trecho também é fechado e outro é aberto do começo.

### D-072 · Critério 2 em 30 minutos fica fora do CI

- O teste do critério 2 grava 16 trilhas estéreo e confere cada amostra dos arquivos. No CI ele roda 60 s de áudio a 8 vezes a velocidade real, o que já força a thread de disco 8 vezes mais que o normal.
- Os 30 minutos em tempo real (`NAAR_RECORD_SECONDS=1800`, `NAAR_RECORD_SPEED=1`) escrevem uns 22 GB e rodam na máquina de referência. O resultado está no MEDICOES.

### D-073 · Trilha que dorme: o que acorda

O motor deixa de chamar os plugins de uma trilha quando entrada e saída ficam em silêncio por um tempo (etapa 3). Nesta etapa apareceram três casos em que ela dormia cedo demais:
- Um plugin com latência ainda guarda o som que entrou. O silêncio exigido agora soma a latência da cadeia à maior cauda. Antes, um clique isolado saía no lugar errado ou sumia.
- A automação de parâmetro não chegava ao plugin com a trilha dormindo: o editor não mostrava a curva, e ela só era mandada quando o som voltava. Agora um valor novo da automação acorda a trilha, como já acontecia com os controladores MIDI.
- O plugin CLAP que pede para rodar (`request_process` ou `request_flush`, por exemplo depois de uma edição no próprio editor) era ignorado com o plugin ativo. Agora o pedido acorda a trilha. No plugin isolado, o plughost repassa o pedido na passada de manutenção.
## Etapa 6

### D-074 · FFmpeg com vídeo

- A lista fechada (D-032) ganha os decodificadores de vídeo da seção 2 (H.264, HEVC, VP9, AV1, ProRes, DNxHD, MJPEG, PNG), os parsers deles e os hwaccels D3D11VA de H.264, HEVC, VP9 e AV1. Entram também o `swscale`, os codificadores MJPEG (miniaturas e mídia de teste) e ProRes (só mídia de teste) e os muxers MOV e MP4 (mídia de teste; a exportação é da etapa 7).
- As DLLs do FFmpeg passam de 2,5 MB para 8,2 MB, quase tudo no `avcodec` por causa dos decodificadores. Continuam bem abaixo do limite de 25 MB da seção 12. É a piora acima de 10% registrada no MEDICOES.

### D-075 · Mídia de teste de vídeo: escritor H.264 próprio

- O FFmpeg LGPL não tem codificador H.264 nem HEVC (o x264 e o x265 são GPL). O `naar-gen-media` (D-041) escreve o H.264 sozinho (`tools/gen_media/h264_writer`): perfil Baseline, CAVLC, sem deblocking.
  - Fundo plano: o primeiro macrobloco em I_PCM, o resto Intra16x16 DC sem resíduo, e P_Skip nos quadros P. Muda o fundo, o quadro é repintado inteiro. É o arquivo flash+bip.
  - Textura (`--textura`, medições): ruído em I_PCM no quadro IDR e quadros P com um vetor de movimento global em quarto de pixel, para a decodificação trabalhar como num vídeo de verdade.
  - Cada quadro leva o próprio número em 24 blocos I_PCM na última fileira de macroblocos. Os testes leem esse número na textura convertida e conferem quadro a quadro.
- O FFmpeg só empacota (MP4 com FLAC ou MOV com PCM). Os arquivos MJPEG e ProRes saem dos codificadores do próprio FFmpeg.
- **Desvio** da seção 12 e da seção 15: sem codificador LGPL de HEVC, não há HEVC 10 bits de teste. O `video4k.naar` usa H.264 4K de 8 bits a 30 qps, e as variantes de sincronia são as de H.264, ProRes 4:2:2 de 10 bits e MJPEG. A decodificação HEVC/VP9/AV1 pela GPU passa pelo mesmo caminho (texturas NV12 e P010) e fica conferida quando houver arquivo.
- O `video1080.naar` desta etapa tem uma trilha, como pede o critério 1. As três trilhas com opacidade da seção 12 dependem do compositor (etapa 8).
- `naar-gen-media video-bench tests/bench` grava os dois `.naar` (no git) e os dois vídeos (fora do git, 66 MB e 162 MB com 40 s), em uns 8 s. O `tools/bench.ps1 -GenExe` gera os vídeos na primeira vez.

### D-076 · Um dispositivo D3D11, uma trava e a decodificação

- O programa tem um só `ID3D11Device`, criado com `D3D11_CREATE_DEVICE_VIDEO_SUPPORT` (sem suporte, cria sem ele e decodifica por software). A interface, o FFmpeg e as threads de vídeo usam o mesmo contexto imediato, protegido pelo `ID3D11Multithread`. O FFmpeg recebe as funções de trava do `AVD3D11VADeviceContext`, e o desenho da interface, a conversão e a cópia dos quadros seguram a mesma trava (`platform::DeviceLock`).
- D3D11VA só nos formatos 4:2:0 (NV12 e P010), que o conversor lê em dois planos. O resto (ProRes, DNxHD, MJPEG, PNG, 4:2:2 e 4:4:4) decodifica por software com threads de quadro e de fatia.
- O quadro da GPU é copiado para uma textura própria antes de converter: a textura do decodificador volta logo para o pool do FFmpeg. Um shader converte YUV em BGRA na resolução do preview (cheia, 1/2 ou 1/4).
- Cores: BT.601, BT.709 ou BT.2020, faixa limitada ou cheia, pelo que o arquivo diz. Sem informação, HD é 709 e SD é 601. PQ e HLG viram SDR no preview, com aviso no painel.

### D-077 · Cache de quadros e leitura antecipada

- Um decodificador por clip ativo, cada um com a sua thread, no máximo 8. Os parados há 10 s fecham. A cada quadro da interface, o player pede o quadro do instante e os 7 seguintes. Tocando, também pede os primeiros do próximo clip quando ele começa dentro dessa janela.
- Os quadros convertidos ficam num cache LRU na VRAM, com chave mídia + fluxo + quadro + qualidade. O orçamento é 1/4 da VRAM dedicada, entre 256 MB e 2 GB. Texturas que saem do cache são reaproveitadas.
- O cache enche até o orçamento ao tocar (2 GB numa RTX 3060 de 12 GB). É de propósito: voltar o cursor mostra os quadros na hora. O valor aparece no `--bench` (`video_cache_mb`).
- Busca: o decodificador vai ao quadro-chave anterior pelo índice do arquivo e decodifica até o quadro pedido. Também busca quando o quadro-chave do pedido está depois da posição atual, em vez de decodificar o GOP inteiro.

### D-078 · Trilhas de vídeo, clips vinculados e edição

- Trilhas de vídeo ficam sempre antes das outras na lista do projeto (`edits::addTrack` garante) e aparecem acima das de áudio na timeline. Clip de vídeo só em trilha de vídeo; áudio e MIDI só em trilha de áudio. O formato do projeto passou a 4: clips de vídeo e fluxos com tamanho e taxa de quadros, com migração do 3.
- Importar um arquivo com vídeo e áudio põe os dois clips vinculados. Mover, cortar, aparar, apagar, copiar, colar e duplicar valem para clips de vídeo como para os de áudio, e os vinculados vão juntos. Trocar de trilha anda entre as do mesmo tipo, com um deslocamento só para todos os vinculados: se um não tem para onde ir, nenhum troca. Colar cria a trilha de vídeo que faltar.
- Ganho e fades não valem para clip de vídeo. Opacidade, transformações e transições são do compositor (etapa 8). Até lá, a trilha de vídeo de cima cobre as outras, e o botão M da trilha a esconde do preview.
- O primeiro vídeo posto no projeto define a taxa de quadros e o tamanho, no mesmo passo de desfazer. O preview mostra um quadro do projeto por vez, então a grade precisa ser a do vídeo.

### D-079 · O relógio do vídeo

- O motor publica, a cada callback ao vivo, a amostra da timeline em que o bloco começa, o instante do início do callback (`steady_clock`, que no Windows é o QueryPerformanceCounter) e se o transporte anda. A publicação usa um seqlock: a leitura nunca mistura dois callbacks e a thread de áudio não trava nem aloca.
- O tempo audível é a amostra publicada mais o tempo desde o callback, menos a latência de saída informada pelo dispositivo. O tempo decorrido é limitado a dois blocos: se o dispositivo parar, a imagem não corre sozinha.
- O instante publicado é suavizado. O callback acorda com atraso variável (fração de ms), e com vídeo de 60 qps num monitor de 60 Hz esse tremor fazia quadros pularem e repetirem quando a fase ficava perto da borda: numa rodada do `--bench video1080.naar`, 1800 vsyncs mostraram só 1470 quadros distintos, sem nenhum "perdido". Agora cada callback publica o instante previsto pelas amostras entregues no anterior, corrigido em 1/32 do erro medido. Erro acima de 4 ms (dispositivo parado ou reiniciado) recomeça do medido.
- A interface pede o quadro do instante em que a imagem vai aparecer: o próximo vblank, calculado pelo último vblank e pelo período que o DWM informa, e não pelo momento em que a thread da interface rodou. O `--bench` faz o mesmo com o instante agendado de cada tique.
- O `--bench` conta os quadros pulados (`video_skipped_frames`): no cache, mas nenhum vsync os mostrou. A meta tolera 1 por rodada: os relógios do dispositivo de áudio e do monitor não andam exatamente juntos, e a cada batimento um quadro é pulado ou repetido.
- Com vídeo tocando, a janela desenha a cada vsync. Parada, desenha quando um quadro pedido chega (a thread de vídeo acorda a interface, seção 10).

### D-080 · Como os critérios são medidos

- Critério 2: o teste toca o arquivo flash+bip pela sessão de verdade (motor, disco, player), com um dispositivo simulado que chama o motor a cada 10 ms no ritmo real e informa 20 ms de latência de saída. Ele anota quando cada quadro entra no preview e quando cada bip sai no "alto-falante", e confere a diferença em 60, 29,97, 23,976 e 25 qps (ProRes). O `tools/check_sync.py` da seção 15 mede arquivo exportado: fica para a etapa 7.
- Critérios 1, 3 e 4: testes com o player e o `--bench` dos dois projetos. Sem janela, o `--bench` cria o dispositivo D3D11 sem cadeia de troca e pede o quadro do instante audível 60 vezes por segundo, como a janela faz a cada vsync.
- O runner do CI não tem GPU (driver básico, WARP) e decodifica por software. Lá, quadros perdidos, tempo de busca e CPU são medidos e mostrados, mas só são exigidos onde há D3D11VA, que é a condição dos critérios. A exatidão de cada quadro mostrado e a sincronia de cada flash mostrado são exigidas sempre; os 3 pares flash/bip, só quando o player acompanha o vídeo (no máximo 1 quadro perdido em 10). `NAAR_TESTE_VIDEO_SOFTWARE=1` repete localmente a condição do CI.
- Em Debug, o runner decodifica 1080p60 mais devagar que o vídeo. Perseguir o relógio nunca o alcançava: nenhum quadro pedido ficava pronto e a imagem parava. Agora, tocando, se o relógio anda meio segundo e o atraso só cresce, o player pula para um quadro-chave à frente, tão longe quanto o atraso (mais longe se o salto anterior chegou tarde), adianta até 32 quadros e espera o relógio. A imagem anda aos saltos em PC fraco; o teste `a imagem continua andando` mede o decodificador por software da máquina e toca 3 vezes mais rápido que ele (sem o salto: 0 quadros exatos). Na etapa 7, o salto passou a valer também quando o atraso fica igual (D-091).

### D-081 · Miniaturas

- Uma miniatura por quadro-chave: cada fatia do clip na timeline mostra o quadro-chave em ou antes do seu começo. Assim, o zoom não pede miniaturas novas a cada passo e cada uma custa só um quadro decodificado.
- Uma thread de prioridade baixa decodifica por software, para não disputar a GPU com o preview, reduz para 160 px de largura e grava JPEG (MJPEG do FFmpeg). A textura de cada uma é criada na thread da interface. Até 1500 ficam na memória (uns 60 KB cada); as mais antigas saem.
- **Desvio** da seção 4: o cache fica em `%LOCALAPPDATA%\NAAR\thumbs`, como o dos picos, e não em `Projeto_dados/`. A chave é o hash rápido da mídia: o mesmo arquivo em dois projetos usa as mesmas miniaturas, e projeto ainda não salvo também tem cache.

### D-082 · Scrub de áudio

- Desligado por padrão. A caixa fica no painel Áudio e vale na hora, sem "Aplicar".
- Com o transporte parado, arrastar o cursor na régua toca 70 ms a partir do mouse. Segurando o mouse parado, o trecho se repete. O cursor fica onde está o mouse.
- O trecho usa o caminho normal de reprodução, com o disco. A primeira vez num lugar novo pode sair muda enquanto o disco carrega.
## Etapa 7

### D-083 · Codificadores do FFmpeg

- A lista fechada (D-032, D-074) ganha os codificadores da seção 11: PCM de 16 e 24 bits e float de 32 bits, FLAC, AAC, MP3 (`libmp3lame`, LGPL), ProRes (`prores_ks`), DNxHR (`dnxhd`) e o H.264 e o HEVC por hardware: NVENC, AMF, QSV e o do Media Foundation. O MP3 ganha o muxer dele. Nenhum codificador GPL: sem x264 e sem x265.
- O vcpkg traz os cabeçalhos do NVENC (`ffnvcodec`), do AMF (`amd-amf`) e o `libvpl` do QSV (MIT), todos carregados em tempo de execução: a máquina sem a GPU daquele fabricante só não tem o codificador. Ficam de fora o Opus e o AV1, que nenhuma predefinição usa.
- As DLLs do FFmpeg passam de 8,2 MB para 9,4 MB, ainda abaixo de 40% do limite de 25 MB da seção 12.
- A detecção roda uma vez por processo e tenta nesta ordem: NVENC, AMF, QSV, Media Foundation. Cada tentativa abre o codificador e codifica um quadro preto de 640x360: o codificador existir no FFmpeg não diz que o driver o aceita. O do Media Foundation conta como software (seção 11: "sem GPU dedicada"). A janela de exportação mostra o codificador escolhido e desabilita, com uma dica, a predefinição sem codificador.

### D-084 · Motor da exportação

- A exportação tem um `Engine` e um `DiskStreamer` próprios, sem dispositivo, que rodam o mais rápido que a CPU permite (`renderOffline`). O motor ao vivo fica com um grafo sem plugins enquanto isso; os plugins da sessão passam para o motor da exportação, preparados em modo offline (VST3 `kOffline`, CLAP não tempo real), e voltam ao tempo real quando ela acaba ou é cancelada.
- A compensação de latência (D-059) é aplicada como na reprodução: o motor começa na posição pedida e as primeiras amostras, tantas quanto a latência total do grafo, são descartadas. A primeira amostra do arquivo é a do início do intervalo.
- Durante a exportação a edição fica bloqueada: o `commit` recusa a transação e a reverte no modelo, desfazer e refazer não andam, tocar e gravar ficam desligados, e a janela mostra o progresso, o tempo restante e Cancelar num modal. Os arquivos são escritos com a extensão `.parcial` e renomeados (`MoveFileExW`) só no fim; cancelar ou falhar apaga os parciais.
- Ctrl+E abre a janela de exportação. O D-044 dizia que o atalho já estava no `atalhos.json`; não estava, e entra agora (correção do D-044).

### D-085 · Vídeo da exportação

- Cada quadro N da saída leva exatamente as amostras de [N, N+1) da regra da seção 9: o quadro N começa na amostra `ceil(N · taxa · den / num)`. A soma não acumula erro em 29,97 nem em 23,976.
- O quadro da timeline de cada quadro da saída é escolhido pela mesma função do preview (`locateClip`). O que se vê tocando é o que sai no arquivo.
- Tamanho e taxa diferentes dos do projeto (seção 11) são feitos na GPU: a mesma conversão do preview desenha no tamanho da saída, esticando como o preview estica. Proporção diferente estica; barras pretas dependem do compositor (etapa 8).
- Web H.264 e HEVC: a GPU converte para NV12 (BT.709, faixa limitada), que vai direto ao codificador. Masters: a GPU entrega BGRA de 8 bits e o `swscale` converte para o 4:2:2 do ProRes (10 bits) e do DNxHR (8 bits). Com fontes de 8 bits não se perde nada; fontes de 10 bits, que só chegam com o compositor da etapa 8, vão precisar de um intermediário de 16 bits.
- A exportação com vídeo usa três threads: o áudio (motor), as imagens (decodificação e conversão na GPU) e a gravação (codificadores e contêiner), ligadas por filas curtas. Medido no `export.naar` com NVENC, em série: 2,1x o tempo real; com as três threads: 3,2x; reaproveitando o buffer de cada quadro em vez de alocar 3 MB por quadro: 4,5x.

### D-086 · Stems

- A predefinição Stems grava um WAV de 24 bits por trilha de áudio e por bus audíveis (mute e solo como na mixagem), com o som depois do fader e do pan, sem o master. O nome é `<arquivo> - NN <nome da trilha>.wav`, na ordem das trilhas.
- Cada stem é copiado do grafo do motor da exportação a cada bloco (`OfflineTap`), descontando a latência daquele nó. Somar os stems de trilhas que vão direto ao master dá a mixagem, amostra por amostra até o arredondamento de 24 bits.

### D-087 · Formatos de áudio

- WAV de 16 bits leva dither TPDF (seção 11) com um gerador de números fixo: a mesma exportação dá os mesmos bytes (critério 2). O de 24 bits e o FLAC são inteiros de 24 bits sem dither; o float de 32 bits é o que sai do motor.
- AAC e MP3 a 320 kbps. O MP3 só aceita 32, 44,1 e 48 kHz: projeto em 88,2 ou 96 kHz exporta MP3 em 44,1 ou 48 kHz, com o motor da exportação preparado nessa taxa (sem reamostrar depois).
- A cauda padrão é de 2 s (seção 11), de 0 a 30 s na janela.

### D-088 · MP4 que o Windows toca em sincronia

- Os MP4 saem com `faststart` (o índice no começo, para tocar enquanto baixa) e `negative_cts_offsets`. Sem esta opção, os quadros B do NVENC deixam o primeiro quadro em 50 ms e uma lista de edição o puxa de volta para 0. O Media Foundation, que o player do Windows usa, ignora essa lista: o vídeo ficava 50 ms atrasado e o áudio 29 ms adiantado em relação a ele. Com os deslocamentos negativos, o primeiro quadro já está em 0.
- O AAC tem um atraso de 1024 amostras no início que o próprio formato não marca: só a lista de edição o desconta. O FFmpeg, o VLC e os navegadores descontam; o Media Foundation não, e toca o áudio 21 ms atrasado, como todo MP4 com AAC. Fica assim: atraso de áudio é o lado tolerado (EBU R37: até 60 ms), e compensar no arquivo erraria nos players que descontam. O teste confere que pelo Media Foundation o desvio é exatamente essas 1024 amostras.

### D-089 · Como os critérios são medidos

- Critério 1: `tools/check_sync.py` (seção 15). O `naar-gen-media analisar` decodifica o arquivo com o FFmpeg e grava o brilho de cada quadro com o instante dele e o áudio em mono; o script acha os flashes e o começo de cada bip por correlação com o bip original, e mede em amostras. O teste exporta o flash+bip em ProRes, num trecho (2,5 s a 8 s), a 30 qps e em H.264, e exige desvio zero. Um desvio proposital de 100 amostras sai medido como 100.
- Critério 2: dois WAV de 24 bits e dois de 16 bits seguidos do `audio32.naar` (pistas de 1 minuto no teste) com o mesmo SHA-256.
- Critério 3: a velocidade do `export.naar` (2 minutos de 1080p60 e duas trilhas, gerado pelo `naar-gen-media exportacao`) em Release, exigida com NVENC. O runner do CI não tem GPU: lá o teste é pulado, como os de GPU do D-080.
- Critério 4, player do Windows: o `naar-gen-media abrir-mf` decodifica o arquivo inteiro pelo Media Foundation, o caminho do player do Windows, e confere tamanho, quadros e amostras, e o `check_sync.py --leitor mf` mede a sincronia por ele. Vale para o que o Windows decodifica: MP4 H.264, MP4 HEVC (com a extensão HEVC da loja), WAV, FLAC e MP3. O Windows não tem decodificador de ProRes nem de DNxHR: os masters são conferidos só no VLC.
- Critério 4, VLC: o VLC toca cada arquivo (2 s) com os demuxers e decodificadores dele, sem janela e sem som: a saída de vídeo `yuv` grava cada quadro mostrado, em I420, num arquivo (o tamanho vem da linha de cabeçalho) e a de áudio `afile` grava o som num WAV. Nenhum quadro pode faltar (descartar quadros atrasados fica desligado). Do áudio, tocando em tempo real, o VLC pode descartar um bloco: faltam no máximo 1 024 amostras (21 ms; no CI, 788 no H.264). A contagem exata das amostras é a do FFmpeg e a do Media Foundation. Converter com o `--sout` não serve: o VLC do Chocolatey não abre os codificadores de vídeo do avcodec (opção `rc_buffer_aggressivity` desconhecida). O VLC não está na máquina de desenvolvimento; o CI o instala (`choco install vlc`) e o teste roda lá. Sem VLC, o teste é pulado.

### D-090 · Exportação pela linha de comando

- `naar.exe --export projeto.naar --preset <chave> --out arquivo` exporta sem janela, pela mesma sessão e com os mesmos plugins da janela. Opções: `--start`, `--end`, `--tail` (segundos), `--width`, `--height`, `--fps`, `--wav 16|24|32f`, `--software-decode`, `--workers` e `--report` (JSON com velocidade, codificador e arquivos). As chaves: `web-h264`, `web-hevc`, `master-prores`, `master-dnxhr`, `wav`, `flac`, `mp3`, `stems`.
- Códigos de saída: 0 exportou, 2 o projeto não abriu, 3 opção inválida, 4 o relatório não foi gravado, 5 sem Direct3D 11, 6 a máquina não tem o codificador da predefinição, 7 a exportação falhou. Os testes usam o 6 para pular o que depende de GPU.

### D-091 · Salto do preview com o decodificador no passo do relógio

- No CI, em Debug e por software, o teste do 1080p60 mostrou 598 quadros, todos atrasados. O decodificador andava no passo do relógio, mas sempre uma fração de quadro atrás: o quadro pedido ficava pronto logo depois do vsync que o pedia. O atraso não crescia, então o salto da D-080 nunca disparava, e nenhum quadro saía exato. Reproduzido localmente com WARP e 3 núcleos.
- Agora o salto vale quando o atraso não diminui em meio segundo (cresce ou fica igual), e o decodificador parado no próprio quadro do relógio conta como atrás. Com o decodificador mais rápido que o vídeo, o quadro do relógio já está no cache e nada muda: pela GPU, o teste do 1080p60 continua com 0 perdido.
- Com isso, por software e com o player sem acompanhar o vídeo (mais de 1 quadro perdido em 10), um flash pode ficar pronto no meio do próprio intervalo e entrar na tela até 1 quadro depois do bip. Somado ao tremor do relógio do runner, deu 18,6 ms num 60 qps no CI. Esse atraso é do decodificador, e já aparece nos quadros perdidos. Nesse caso, o teste de sincronia conta à parte os flashes que não entraram logo depois do quadro anterior e exige a diferença de no máximo 1 quadro nos demais. Pela GPU, ou quando o player acompanha, todo flash mostrado continua exigido (D-080).

## Etapa 8

### D-092 · Composição

- Cada trilha de vídeo mostra um clip por instante. Na sobreposição de dois clips da mesma trilha, fica por cima o que começou por último. Uma transição de entrada (dissolver, fade para preto ou OFX) dura exatamente essa sobreposição; sem transição, o corte é seco no início do clip de cima. Entre trilhas, a de cima cobre a de baixo.
- A posição padrão encaixa a imagem inteira no quadro do projeto, mantendo a proporção (escala 1 = cabe inteira, com barras quando a proporção difere). X e Y são deslocamentos do centro em pixels do projeto, com Y para baixo. A rotação é em graus, no sentido horário. O recorte é uma fração de cada borda da imagem da fonte.
- Os fades de vídeo do clip (os mesmos do áudio, seção 4) entram como opacidade: a opacidade do instante é a curva (ou o valor fixo) vezes os fades.
- Fade para preto: na primeira metade da sobreposição, o clip de saída escurece até o preto; na segunda, o de chegada clareia a partir do preto. A mistura usada é a do clip de chegada.
- A composição roda na GPU em R16G16B16A16_FLOAT, com uma passada por camada em dois alvos alternados. As misturas usam a cor não pré-multiplicada, como a espec pede: normal `a + (b − a)·α`; somar `a + b·α`; multiplicar `a·(1 − α + b·α)`; tela `a + (1 − a)·b·α`.
- Quando uma única camada cobre o quadro sem mudança, a imagem vai direto do cache para a tela, sem compor.
- A exportação compõe do mesmo jeito, no tamanho da exportação.

### D-093 · Efeitos OFX na CPU, numa thread por camada

- Os plugins OFX recebem e devolvem imagens float RGBA na memória (seção 8). Uma camada com efeitos, um gerador ou uma transição OFX tem uma thread própria (`LayerProcessor`), que:
  - lê o quadro da GPU;
  - roda a cadeia;
  - devolve a imagem processada ao mesmo cache de quadros do preview.
- O processamento vai até 8 quadros à frente, como a decodificação.
- A qualidade do preview (cheia, 1/2 e 1/4) vira a escala de renderização do OFX.
- Não há acesso temporal: cada render recebe só a imagem do próprio instante. A região de interesse pedida é sempre a imagem inteira.

### D-094 · Host OFX

- O host se identifica como `com.unlimiteddatagames.naar`, com o rótulo `NAAR` e a versão do programa. Nunca usa o nome de outro host.
- Contextos: filtro, gerador e transição. O General e o Interact ficam para a etapa 9.
- O tamanho canônico do filtro é o da fonte (a imagem da camada). O do gerador e o da transição é o do projeto.
- Na transição, o parâmetro `Transition` é do host: ele recebe o progresso e fica escondido na interface.
- Threads de render:
  - **fully safe:** renderiza em várias threads ao mesmo tempo. Com host frame threading e pelo menos 64 linhas, o host divide o quadro em faixas entre as threads da suíte MultiThread.
  - **instance safe:** uma thread por instância.
  - **unsafe:** uma thread por plugin, com uma trava do plugin.
- Parâmetros animados viram faixas de automação do clip (0..1). O 0..1 é mapeado na faixa de exibição do parâmetro; sem ela, na faixa mínima e máxima; sem nenhuma das duas, numa faixa em volta do padrão.
- Os quadros-chave ficam no projeto, não no plugin: `paramDeleteKey` responde `kOfxStatErrBadIndex`.
- A edição na interface passa por uma instância própria (`ofx::Editor`):
  - cada mudança manda `InstanceChanged` (`kOfxChangeUserEdited`) e depois `SyncPrivateData`;
  - o projeto guarda só os valores que ficaram diferentes do padrão, inclusive os que o próprio plugin mudou.
- Perguntas da suíte Message recebem "não". As mensagens vão para o log.
- Os binários abertos continuam carregados até o host acabar (`Unload` no fim), para não recarregar a DLL a cada clip.
- O naar-scan descreve cada binário OFX num processo à parte (Load, Describe e DescribeInContext). Um que cai fica na lista de bloqueio, como os VST3.
- O cache de plugins ganhou o formato `ofx`, com a lista de plugins e de parâmetros por contexto.
- A suporte do SDK (`OfxSupport`, usada pelo naar-ofx-test) ainda usa `std::auto_ptr`. O alvo do plugin de teste define `_HAS_AUTO_PTR_ETC=1`. O host não usa a biblioteca de suporte.

### D-095 · Escolha por texto do OpenFX 1.5

- O host segue a API 1.4, mas aceita o tipo `OfxParamTypeStrChoice` do 1.5: uma escolha cujo valor é o texto da opção (`OfxParamPropChoiceEnum`). Na interface, vira uma lista.
- Motivo: o exemplo ColourSpace do SDK 1.5 define esse tipo sem conferir a versão do host. Recusado, o plugin usa um handle de parâmetro não inicializado e derruba o processo.

### D-096 · Proxies

- Formato:
  - vídeo em MJPEG intra (todo quadro é chave), na metade da resolução (arredondada para par) e na faixa cheia;
  - áudio copiado sem recodificar;
  - contêiner MOV (`.mov`), com a base de tempo do fluxo original: o quadro n do proxy é o quadro n do original. O FFmpeg do build não tem o muxer Matroska. O MOV não aceita FLAC nem Opus (o FLAC é o áudio dos MP4 de teste): com eles, o arquivo é gravado no modo MP4 da mesma família (experimental no FFmpeg, como os MP4 de teste), e o demuxer lê os dois.
- Quando a fonte tem um áudio que o contêiner escolhido não aceita, esse fluxo fica de fora (fica registrado no log).
- Geração:
  - numa thread de prioridade de fundo (`THREAD_MODE_BACKGROUND_BEGIN`, CPU e disco), um arquivo por vez;
  - o decodificador usa no máximo metade dos núcleos;
  - o proxy é gravado como `.part` e só é renomeado no fim, então um proxy cancelado ou pela metade nunca aparece.
- Automático ao importar: acima de 1080p, ou HEVC/AV1 de GOP longo (algum dos 32 primeiros pacotes de vídeo não é quadro-chave). Também há "Gerar proxy" no menu da mídia.
- Os proxies ficam em `<Projeto>_dados/proxies/`. O nome vem do arquivo, do hash rápido e do fluxo, então a mesma mídia não é refeita. Num projeto sem título, ficam na pasta de dados do programa.
- O caminho do proxy entra no projeto (formato 5, relativo) fora do desfazer, porque o proxy vale para qualquer estado do projeto. Ao abrir o projeto, um proxy que sumiu é esquecido e o preview usa o original.
- O botão global "Proxies" fica no preview e vale só para o preview. A exportação lê sempre o original.

### D-097 · Plugins OFX de terceiros no teste

- `tools/install_test_plugins.ps1 -Ofx` baixa:
  - os exemplos do SDK da release `OFX_Release_1.5.1` da AcademySoftwareFoundation/openfx (`openfx_plugins-windows-no-cuda-*.tar.gz`);
  - o openfx-misc da pré-release `natron_testing` da NatronGitHub/openfx-misc: o `.zip` principal x86_64 MSVC mais novo, conferido pelo `.sha256` publicado ao lado.
- O CI instala os dois. O teste os lê pelo `NAAR_THIRD_PARTY_OFX`.
- O teste descreve e renderiza cada plugin em cada contexto suportado (640x360). Exige que os da seção 15 renderizem e aceita só três recusas, todas do lado do plugin:
  - **PIK:** com os valores padrão, pede a entrada C (placa limpa), que o contexto de filtro não tem. Responde com uma mensagem de erro.
  - **Exemplo OpenGL:** só renderiza por OpenGL. O host anuncia que não tem OpenGL.
  - **PropertyTestPlugin:** exige `inArgs` no GetClipPreferences, que a especificação manda nulo.
- O exemplo ColourSpace desenha texto 250 linhas abaixo do topo sem conferir a borda. Em quadros com menos de uns 300 pixels de altura, escreve fora do buffer, e por isso o teste usa 640x360.
- Plugins que não têm nenhum dos três contextos (Custom, DrawSuite e Retimer do SDK) não aparecem na lista.

### D-098 · 4K HEVC de teste

- O FFmpeg do build é LGPL, sem x265 (D-075). O `naar-gen-media` grava o 4K HEVC do teste de proxy com o primeiro codificador de hardware que abrir: NVENC, AMF, Quick Sync ou Media Foundation.
- O runner do CI não tem nenhum desses. Lá, o teste do critério 3 é pulado com uma mensagem. O mesmo caminho de proxy é exercido no CI com um H.264 1080p60, quadro a quadro.

### D-099 · Como os critérios são medidos

- **Critério 1:** o naar-ofx-test, com filtro, gerador e transição, numa sessão de verdade. O filtro tem o valor animado por uma faixa de automação do clip. Cada quadro leva o próprio número e o valor desenhados em blocos, e o teste os lê no preview e no arquivo exportado (ProRes). Os plugins de terceiros seguem o D-097.
- **Critério 2:** três vídeos 1080p30 diferentes, em três trilhas: as duas de cima com opacidade 0,6, e a de cima com o filtro do naar-ofx-test. O preview toca 8 s num relógio de 60 Hz, com a leitura antecipada pronta. Em Release, decodificando pela GPU, o teste exige 30 qps mostrados (quadros exatos por segundo de relógio) e nenhum quadro perdido. Em Debug e no runner do CI (WARP, decodificação por software), só mede e registra.
- A máquina de desenvolvimento é compartilhada: durante as medições, outro processo usava de 8 a 12 núcleos o tempo todo. O teste faz até 3 tentativas de 8 s e vale a melhor; todas aparecem na saída.
- **Critério 3:** o 4K HEVC importado numa sessão gera o proxy sozinho. Enquanto isso, a "interface" chama `tick()` e `present()` a cada 16 ms, e nenhuma volta pode passar de 100 ms. O proxy pronto tem 1920x1080, áudio e todos os quadros com o número certo.

### D-101 · video1080.naar com três camadas

- Como pede a seção 12, o `video1080.naar` agora tem três trilhas de vídeo 1080p60 sobrepostas, as duas de cima com opacidade 0,6 (a D-075 deixou isto para o compositor). Cada trilha usa uma cópia do mesmo arquivo (`video1080_2.mp4`, `video1080_3.mp4`): três mídias, três decodificadores. Na comparação com a etapa 7, o projeto mede três vezes a decodificação e a composição.

### D-100 · Camada com efeitos mais lenta que o vídeo

- Tocando, a thread de uma camada com efeitos recebia sempre o quadro do relógio. Se processar um quadro demora mais que um quadro do vídeo, esse quadro fica pronto depois de sair da tela, e o próximo também: a camada nunca aparecia na hora. No teste do critério 2, em Debug, isso deu 0,1 qps.
- Agora, tocando e com o quadro do relógio fora do cache, o trabalho começa adiante dele. O avanço é o tempo médio de um quadro (decodificar, efeitos e enviar à GPU), medido pela própria thread. Os quadros intermediários são pulados e os processados chegam antes da vez deles, como no salto do decodificador (D-080 e D-091).
- Parado, e para o clip que vai entrar, nada muda: o quadro pedido é o primeiro a ser feito.
- As camadas com efeitos vão para o cache em RGBA de 16 bits float, o formato da composição: o efeito não perde precisão e a conversão de float para meio float é feita pelo F16C, 8 valores por instrução. A leitura da GPU também é em 16 bits float. Num processador sem F16C, a camada volta ao que era: leitura em float de 32 bits e cache em BGRA.
- Cada cópia para ou da memória da CPU vai seguida de `Flush`. Sem ele, a cópia esperava na fila até a tela mandar os comandos à GPU, e a leitura levava de 30 a 47 ms.
- Enquanto a CPU faz os efeitos de um quadro, a pista já decodifica o próximo dela e pede a cópia à GPU (prefetch). Tocando, faz isso também além da janela de leitura antecipada, onde a pista passa quase todo o tempo. O envio alterna entre três texturas, para não esperar a cópia dos quadros anteriores.
- A trava do dispositivo fica só no `Map` e no `Unmap` das texturas de cópia, não na conversão entre elas e a imagem da CPU (de 5 a 30 ms num quadro 1080p). As texturas de cópia são de uma pista só, então só ela escreve ou lê nelas enquanto estão mapeadas. Com a conversão dentro da trava, o `present()` da tela esperava atrás das pistas: o relógio do teste chegava atrasado, pulava quadros que estavam prontos, e a reprodução dava de 23 a 29 qps.
- Cada camada com efeitos tem duas pistas (threads), cada uma com o próprio processador e a própria instância do efeito: uma faz os quadros pares e a outra os ímpares. Em Release, um quadro 1080p leva uns 30 ms na pista (decodificar 2, ler da GPU 11, efeito 10, enviar 6), perto demais dos 33 ms de um quadro a 30 qps; com duas pistas, a camada tem o dobro do ritmo. Plugins "unsafe" continuam com uma renderização por vez, mas a leitura e o envio das duas pistas ainda se sobrepõem.
- A leitura antecipada de uma camada com efeitos é de 16 quadros, o dobro da de um vídeo: o tempo de um quadro nela varia muito (p90 de 90 ms numa máquina carregada), e com 8 quadros a primeira reprodução ainda perdia quadros em metade das rodadas.
- Parado, o player já pede a leitura antecipada de cada camada. O teste do critério 2 começa o relógio com ela pronta, como na janela ao apertar o play com o cursor parado: a primeira instância de um efeito leva de 150 a 290 ms para ser criada.
- Fora da janela de renderização, o host limpa a saída. Quando a janela cobre a imagem inteira, não limpa: o plugin escreve tudo.

### D-102 · Renderização OFX por OpenGL

- A GPU do OFX é o OpenGL, a renderização que a API 1.4 define (suíte `OfxImageEffectOpenGLRenderSuiteV1`). O CUDA e o OpenCL ficam de fora: são da API 1.5, os cabeçalhos do port `openfx` do vcpkg são da 1.4, e nenhum plugin de teste da seção 15 renderiza por eles (o GPUGain do pacote do SDK sem CUDA só renderiza na CPU).
- O host anuncia OpenGL quando a máquina tem OpenGL 3.0 (framebuffers, texturas float de qualquer tamanho), `WGL_ARB_pbuffer` e um formato de pixel para pbuffer. O contexto é o do `wglCreateContext`, com o perfil de compatibilidade: o exemplo do SDK usa `glBegin` e o Shadertoy usa `glOrtho` e GLSL 1.20.
- Um plugin que renderiza por OpenGL (`"true"` ou `"needed"`) renderiza pela GPU sempre que há OpenGL. Um que só renderiza por OpenGL (`"needed"`, ou o `OfxImageEffectPropCPURenderSupported` do 1.5 em `"false"`) é recusado com o motivo quando não há.
- Cada instância tem o próprio contexto, num pbuffer de 1x1: a instância renderiza em qualquer pista, uma vez por vez, e torna o contexto corrente só durante a renderização. O `OpenGLContextAttached` vai na primeira renderização por OpenGL e o `Detached` antes do `DestroyInstance`, com o mesmo contexto corrente.
- O dispositivo dos pbuffers vem de uma janela oculta (nunca mostrada) numa thread própria, que atende as mensagens enquanto o programa roda.
- A saída é uma textura float RGBA do tamanho da janela de renderização, presa a um framebuffer, com a viewport e a projeção em pixels (`glOrtho(0, w, 0, h)`), como o exemplo do SDK espera. As entradas viram texturas `GL_TEXTURE_2D` float RGBA da imagem inteira, apagadas no fim da renderização se o plugin não as devolveu. O resultado volta para a imagem da camada pelo `glReadPixels`: o resto da cadeia e a composição não mudam.
- O runner do CI não tem OpenGL 3.0 (só o OpenGL 1.1 do Windows). Lá, o teste confere a recusa do exemplo OpenGL com o motivo; a renderização pela GPU é testada na máquina de desenvolvimento, como o 4K HEVC da D-098.

### D-103 · OFX no contexto geral

- No NAAR, um efeito no contexto geral é um filtro da cadeia do clip. A entrada principal (a `Source`, ou a primeira entrada que o plugin declara) recebe a imagem da cadeia, como no contexto de filtro. Cada entrada extra fica ligada a uma trilha de vídeo do projeto ou a nenhuma.
- A entrada extra recebe a imagem da trilha ligada no mesmo instante: o clip dela com os filtros dele, sem a composição. Os efeitos dos clips dessas trilhas não recebem entradas extras, o que impede ciclos. Uma trilha muda continua dando imagem: é o jeito de usar uma máscara que não aparece no quadro. Uma entrada sem trilha fica desconectada, e uma trilha apagada desliga a entrada. Uma trilha sem clip no instante deixa a entrada conectada, mas sem imagem: o `clipGetImage` falha, como num clip vazio naquele ponto.
- Um plugin com os dois contextos entra como filtro. A caixa "Entradas de outras trilhas" troca para o geral. Um plugin só do contexto geral entra direto nele. O formato 6 do projeto grava `general` e `inputs`; os formatos anteriores abrem sem eles.
- As entradas só de alfa (as máscaras do openfx-misc) recebem o alfa da imagem ligada. O host também aceita a saída só de alfa, que vira cinza com o mesmo alfa.
- A chave do cache da camada inclui os clips das trilhas ligadas: uma mudança numa trilha de máscara invalida os quadros que a usam.
- O cache de plugins passa ao formato 2 com as entradas de cada contexto. Um cache do formato 1 é descartado e tudo é varrido de novo.

### D-104 · Overlays OFX

- O host implementa a `OfxInteractSuiteV1` e anuncia `kOfxImageEffectPropSupportsOverlays`. O overlay é o da própria instância do editor que o inspetor abre: mostra os valores que o inspetor mostra, e o que muda no mouse volta pelo mesmo caminho.
- O plugin desenha por OpenGL, no contexto da D-102: um framebuffer fora da tela com o tamanho na tela da imagem da camada e a projeção no quadro canônico da instância. O host lê o desenho de volta e a interface o põe sobre o preview como uma textura, nos quatro cantos da imagem posicionada (posição, escala e rotação do clip, as mesmas contas do compositor). O recorte não corta o overlay. O desenho só é refeito quando o tamanho ou o quadro mudam, quando um parâmetro muda ou quando o plugin pede (`interactRedraw`).
- Os cabeçalhos 1.4 não têm a `OfxDrawSuite` (1.5): os plugins que só desenham por ela ficam sem overlay. Sem OpenGL 3.0, nenhum overlay aparece. Como no CI não há OpenGL (D-102), lá os testes conferem os eventos do mouse e a recusa do desenho; o desenho e o arrasto pela interface são testados na máquina de desenvolvimento.
- O mouse vai ao overlay de cima (o último efeito da cadeia) e desce até um deles usar o evento. Esse overlay fica com o arrasto até soltar. Sem botão apertado, o movimento vai a todos, para destacarem o que está sob o mouse. Os parâmetros que o plugin muda num evento recebem `InstanceChanged` com `kOfxChangePluginEdited`. Ao soltar, o que mudou vira uma edição do projeto, com um passo de desfazer: valor fixo, ou quadro-chave no cursor se o parâmetro tem faixa de automação. É o mesmo que os controles do inspetor fazem ao soltar.
- O teclado e o foco não vão aos overlays nesta etapa: o preview não tem foco de teclado próprio, e os atalhos do programa usariam as mesmas teclas.
- Os overlays aparecem para o clip selecionado, com o inspetor aberto. Cada efeito tem a caixa "Overlay no vídeo", ligada por padrão.
- Junto veio a conversão dos padrões em coordenadas normalizadas (`kOfxParamPropDefaultCoordinateSystem`, OFX 1.2). O host anuncia a API 1.4 e não convertia: o centro do Transform do openfx-misc começava no canto do quadro, e não no meio. Agora o padrão de um parâmetro X, Y ou XY normalizado é multiplicado pelo quadro canônico da instância ao criá-la.
- O overlay do NoOp do openfx-misc pede parâmetros que o NoOp não define (`bottomLeft`), e por isso é recusado. O inspetor mostra o motivo.

### D-105 · OFX isolado

- Cada slot OFX (efeito, gerador ou transição) tem a opção "Isolado". Isolado, o efeito roda no `naar-ofxhost.exe`, um processo novo do mesmo pacote. A espec diz "processo separado" sem dizer quantos; um processo por efeito faz a queda levar só aquele efeito, como no áudio (D-063). O custo é a memória e o carregamento de um processo por instância isolada.
- O processo isolado roda o mesmo host OFX do NAAR. Cada cadeia de camada e cada editor do inspetor abre o seu processo: o preview, que renderiza em duas pistas, abre dois por efeito isolado; a exportação, mais um; o inspetor, mais um.
- O controle é um pipe com nome; as imagens de cada renderização (as entradas, as entradas extras do contexto geral e a saída) vão e voltam numa memória compartilhada que o NAAR cria e só troca quando uma imagem maior não cabe. A cópia da imagem para lá e de volta é o custo do isolamento em cada quadro.
- Uma queda do plugin encerra o processo (uma exceção não tratada termina o processo com o código dela). O NAAR percebe pelo pipe quebrado e lê o código. Uma renderização que passa de 10 s é dada como trava, e o processo é encerrado. O erro do efeito diz o que houve e o código; a camada fica sem aquele quadro, como em qualquer erro de efeito, e a exportação para com o erro. O NAAR não reabre o processo sozinho: o efeito volta quando muda (um parâmetro, a ordem, o isolamento), o que cria uma cadeia nova.
- O editor isolado responde pelos mesmos pedidos do editor do processo do NAAR, overlay incluído. Se o processo dele se perde, o inspetor mostra o motivo e o botão "Reabrir o editor".
- A varredura já descreve os binários OFX num processo à parte (`naar-scan.exe`, etapa 8); o isolamento cobre a criação da instância, a renderização e a edição.
- O formato 6 do projeto, ainda desta etapa, ganha `isolated` nos slots OFX. O plugin `net.naar.ofxtest.crash` do `naar-ofx-test` copia a entrada até o quadro do parâmetro "quadro" e dali em diante cai (acesso inválido) ou trava, conforme o parâmetro "falha". Os testes usam esse plugin.

### D-106 · Expressão por nota e modulação polifônica

- Cada nota de um clip MIDI pode ter pontos de expressão: afinação (±48 semitons), volume (ganho linear 0 a 4), pan, pressão e brilho. São os tipos comuns ao Note Expression do VST3 e às expressões do CLAP, nas unidades do CLAP. O valor vale do ponto até o próximo do mesmo tipo, em degraus, como o MPE chega. Os pontos ficam entre o início e o fim da nota: encurtar a nota tira os que sobram, e o mapa de andamento os leva junto com a nota.
- O motor dá um id a cada nota dos clips e manda a expressão como evento da nota, na amostra do ponto. O VST3 recebe `NoteExpressionValueEvent` só dos tipos padrão que o `INoteExpressionController` do plugin anuncia; a pressão vai como `PolyPressure`, que é o caminho do VST3 para ela. O CLAP recebe `CLAP_EVENT_NOTE_EXPRESSION` quando aceita o dialeto de notas do CLAP. O MIDI 1.0 não tem como dizer a expressão de uma nota; um plugin só MIDI não a recebe.
- A modulação polifônica é uma rota por slot: um tipo de expressão modula, nota a nota, um parâmetro que o plugin marca como modulável por nota (`CLAP_PARAM_IS_MODULATABLE_PER_NOTE_ID` ou `_PER_KEY`), com uma profundidade de -1 a 1 da faixa do parâmetro. O motor transforma cada expressão de nota com rota num `CLAP_EVENT_PARAM_MOD` daquela nota. O VST3 não tem modulação por nota de parâmetros e ignora as rotas. As rotas ficam no inspetor da trilha, em "Modulação por nota".
- A gravação MIDI guarda o MPE: o pitch bend (±48 semitons), a pressão do canal e o CC74 de um canal de 2 a 16 vão à nota que soa nele; o que chega antes do tocar vira o valor inicial dela. A pressão da tecla vai à nota da tecla em qualquer canal. O canal 1, global no MPE, não vira expressão de nota. O MPE tocado ao vivo segue para o plugin como MIDI, sem conversão.
- O editor de notas ganha o seletor "Faixa": a faixa de baixo mostra a velocidade ou um tipo de expressão. Arrastar sobre uma nota desenha os pontos dela, e o botão direito apaga os do tipo.
- O formato 6 do projeto, ainda desta etapa, grava a expressão como sétimo item da nota e as rotas em `polyMods`. O protocolo do `naar-plughost.exe` passa à versão 2, porque o `PluginEvent` cresceu.
- Os plugins de teste `naar-params` (VST3 e CLAP) aplicam a expressão de volume e afinação ao seno da nota que soa, e o CLAP modula o nível (o parâmetro 1) por nota. Os testes comparam a saída com o mesmo projeto sem expressão, amostra a amostra, com o plugin no processo e no `naar-plughost.exe`.

### D-107 · Ponte de 32 bits

- Um plugin VST3 ou CLAP de 32 bits roda no `naar-plughost32.exe`, compilado do mesmo código do `naar-plughost.exe` para x86. O protocolo é o mesmo (D-063): pipe de controle e memória compartilhada. Os tipos que vão nela não têm ponteiros nem `size_t`, e o MSVC alinha `double` e `int64` em 8 bytes nas duas arquiteturas; `protocol.h` trava o leiaute com `static_assert` dos tamanhos e deslocamentos, que valem nos dois builds.
- A arquitetura sai do cabeçalho PE do binário, sem carregar a DLL: num pacote VST3, o de `Contents/x86_64-win`, ou o de `Contents/x86-win` quando só ele existe. Um plugin de 32 bits sempre roda isolado: a opção "Isolado" fica marcada e travada. Um pacote com os dois binários usa o de 64 bits.
- A varredura lê os módulos de 32 bits com o `naar-scan32.exe`, o `naar-scan.exe` compilado para x86, com os mesmos códigos de saída: um plugin de 32 bits que cai na varredura vai para o bloqueio, como os de 64. As pastas padrão ganham `%CommonProgramFiles(x86)%\VST3` e `\CLAP`. O cache passa ao formato 3, para que os módulos de 32 bits que falhavam antes sejam lidos de novo.
- Build: o principal (x64) chama um segundo build do mesmo repositório com `-A Win32` e `NAAR_BRIDGE_ONLY` (`cmake/Bridge32.cmake`), e copia os dois executáveis para a pasta do `naar.exe`. O build x86 só compila o núcleo, a plataforma, os plugins, a varredura e o isolamento, mais três plugins de teste VST3 e CLAP. As dependências que só o NAAR inteiro usa (imgui, FFmpeg, doctest) passaram para a feature padrão `app` do `vcpkg.json`, que o build x86 desliga. Ele usa o triplet `x86-windows-static-md` numa pasta `installed-x86` própria, porque o modo manifesto do vcpkg apaga da pasta o que o manifesto não pediu. O preset `tidy` (Ninja) desliga a ponte.
- O OFX de 32 bits não entra: a espec pede a ponte para os plugins de áudio, e o host OFX usa OpenGL no processo do NAAR (D-102).
- O teste de integração copia os plugins de teste de 32 bits e um de 64 bits para pastas temporárias. A varredura acha os dois tipos; os de 32 bits passam pelo `naar-scan32.exe`, e o que cai na varredura vai para o bloqueio. O NAAR e o `naar-plughost.exe` não carregam o plugin de 32 bits, e o `naar-plughost32.exe` (um processo WOW64) toca ele com o mesmo som do plugin de 64 bits. Na sessão, o slot fica isolado mesmo desmarcando, e a queda derruba só ele.

### D-108 · Host LV2 pelo lilv: só 64 bits, só a interface do tipo Windows

- O LV2 entra pelo lilv 0.28 (ISC) do vcpkg, com serd 0.32.10, sord 0.16.22, sratom 0.6.22 e zix 0.8.2 (todos ISC) e os cabeçalhos lv2 1.18.10 (ISC). As cinco bibliotecas são C estáticas e o vcpkg só traz pkg-config para elas: o CMake liga a Debug ou a Release de cada uma, em vez de exigir o pkgconf no build.
- Peso: ligadas direto, elas somavam ≈ 235 KB ao `naar.exe` (+12,8% sobre a etapa 8, acima dos 10% da seção 12). Por isso vão numa DLL própria, `naar-lilv.dll`, só com as funções do lilv que o host chama (`src/plugins/lv2/naar_lilv.def`), carregada com `/DELAYLOAD` pelo `naar.exe`, `naar-scan.exe` e `naar-plughost.exe` na primeira varredura ou abertura de um plugin LV2. Quem não usa LV2 não paga nem o disco do executável nem a RAM. O código do host (portas, átomos, estado, interface) fica no executável, com o registro e a proteção contra quedas dele. Antes da primeira chamada, o host confere que a DLL carrega (`__HrLoadAllImportsForDll`); sem ela, o LV2 dá erro em vez de derrubar o processo. O `tools/bench.ps1` mede a DLL (`lilv_dll_bytes`).
- Um `LilvWorld` por processo, que carrega só os pacotes pedidos (`lilv_world_load_bundle`), nunca o `LV2_PATH` inteiro: o NAAR já sabe o pacote de cada plugin pelo cache. O lilv não é seguro entre threads; as chamadas dele ficam atrás de uma trava, fora da thread de áudio.
- Pastas: `%CommonProgramFiles%\LV2` e `%APPDATA%\LV2` (o `LV2_PATH` padrão do Windows), mais `lv2Folders` do settings.json. O módulo do cache é a pasta do pacote; a chave de mudança soma os tamanhos e pega a data mais nova dos arquivos do pacote (Turtle e DLLs).
- Parâmetro do LV2 é porta de controle: o id é o índice da porta. A porta de latência (`lv2:latency`) e a de roda livre (`lv2:freeWheeling`) são do host e não aparecem como parâmetro. Portas de controle de saída viram parâmetros só de leitura.
- O LV2 lê o controle uma vez por `run()`. Para a automação cair na amostra certa, o bloco é cortado onde um parâmetro muda (até 64 cortes por bloco; o plugin recebe `bufsz:boundedBlockLength`).
- MIDI e posição (`time:Position`, mandada quando o transporte muda ou pula) vão na primeira porta de átomos de entrada que aceita um dos dois, montados com o forge do LV2. Expressão por nota e modulação polifônica não têm equivalente no LV2 e não vão.
- A latência sai num `run()`: o host roda um bloco de silêncio logo depois de ativar, lê a porta e reativa o plugin.
- Taxa e bloco máximo vão no `instantiate()`. Mudar a taxa, ou passar do bloco máximo (no mínimo 4096), cria uma instância nova com o estado da anterior.
- Estado: `lilv_state` (portas de controle e `state:interface`) em Turtle, com um cabeçalho do NAAR. O `restore()` não roda junto com `run()` (a espec do LV2 proíbe): o áudio pula o bloco em que o estado entra.
- Recursos oferecidos: `urid:map`/`unmap`, `options` (taxa, bloco máximo e nominal, tamanho da sequência), `boundedBlockLength`, `log` (o texto do plugin é descartado), `state:loadDefaultState`. Um plugin que exige outro recurso (por exemplo `worker:schedule`) não abre, e a mensagem diz qual falta; na varredura, ele fica fora da lista e os outros do pacote entram.
- Interface: só `ui:WindowsUI`, filha da janela do editor (`ui:parent`), com `ui:resize`, `ui:idleInterface`, `instance-access` e `data-access`; valores vão e voltam por `write_function` e `port_event`. Interfaces de outros toolkits (Gtk, Qt, X11) não abrem no Windows sem uma camada como o suil, que não existe no vcpkg; para esses plugins, e para qualquer plugin sem editor, dois cliques no slot abrem o editor genérico de parâmetros (`ui/generic_editor`).
- Só 64 bits: a ponte de 32 bits (D-107) não leva o lilv, e um pacote LV2 de 32 bits não abre.
- O `naar-scan.exe` passou a ter o manifesto do NAAR (página de código UTF-8), para o lilv abrir pacotes em caminhos com acento; o `naar.exe` e o `naar-plughost.exe` já tinham.

### D-109 · Instalador por usuário, com a CRT ao lado do programa

- O instalador é do Inno Setup 6 (`installer/naar.iss`), gerado pelo `installer/build_installer.cmake`: o alvo `naar_installer` (build Release) e o teste `integration.installer` chamam o mesmo script. Sem o Inno Setup no computador, o alvo não existe e o teste é pulado.
- Instala só para o usuário (`PrivilegesRequired=lowest`), sem pedir administrador, em `%LOCALAPPDATA%\Programs\NAAR`, a pasta padrão do Windows para programas por usuário. A espec pede que a instalação e a desinstalação não deixem arquivos fora de `%LOCALAPPDATA%\NAAR`. A leitura adotada: os arquivos do programa ficam numa pasta por usuário, que a desinstalação apaga inteira, e os dados que o NAAR cria (configurações, cache, logs, salvamento automático) ficam em `%LOCALAPPDATA%\NAAR`. Apagar os dados na desinstalação levaria os atalhos e as configurações do usuário sem perguntar; o manual diz que a pasta pode ser apagada à mão.
- A CRT do Visual C++ vai ao lado do `naar.exe` (as quatro DLLs x64), como permite a licença do redistributable, em vez do instalador do redistributable, que pediria administrador. A CRT estática não serve: a porta `vst3sdk` do vcpkg não aceita `staticcrt`. O `cmake/NaarCrt.cmake` acha as DLLs do compilador em uso ou, se não houver, as mais novas da instalação do Visual Studio (o runner do CI tem o VS 2026 com o MSVC 14.44; as DLLs mais novas rodam o que as anteriores compilaram).
- A associação do `.naar` fica em `HKCU\Software\Classes` (`.naar` → `NAAR.Projeto`, mais `OpenWithProgids`), com o ícone do projeto e o comando `"naar.exe" "%1"`. O `naar.exe` já abria um projeto passado na linha de comando. A desinstalação apaga as chaves.
- Vão junto as licenças das bibliotecas do vcpkg (`share/<porta>/copyright`, menos as ferramentas de build `vcpkg-*`), na pasta `licencas`, e o manual curto (`docs/MANUAL.md`).
- O teste instala em modo silencioso, confere arquivos, atalho, associação (pelo `AssocQueryString` do Windows), ícones e as DLLs que cada executável importa: tudo vem da pasta do programa ou do Windows, e a CRT nunca do Windows. Abre um projeto pelo comando registrado, desinstala e confere que nada ficou. Se o NAAR (ou outro programa com o `.naar`) já estiver instalado no usuário, o teste é pulado para não mexer nele.
- A versão passa a 1.0.0 (D-064).
- O instalador publicado sai do CI, na tag `v<versão>`: o job `publicar` pega o instalador que o `integration.installer` acabou de testar e cria a versão no GitHub com o SHA-256. Um instalador gerado numa máquina de desenvolvimento não é publicado: as DLLs do FFmpeg guardam o caminho da pasta em que foram compiladas, com o nome do usuário do Windows.

### D-110 · Ícones gerados por script

- Os ícones do programa e do projeto (`src/app/naar.ico` e `naar_doc.ico`) saem do `tools/make_icons.py`, só com a biblioteca padrão do Python: desenho vetorial simples (barras de forma de onda num quadrado arredondado; no do projeto, uma folha com o canto dobrado), em 16, 20, 24, 32, 40, 48, 64 e 256 pixels, cada tamanho rasterizado à parte com superamostragem 4×4. Sem arte de terceiros e sem ferramenta a instalar.
- Até 64 pixels, as imagens vão em bitmap de 32 bits com alfa; só a de 256 vai em PNG. Com todas em PNG, o Windows decodificava o PNG de 32 pixels ao criar a janela, e a janela aparecia uns 10 ms depois (+20% sobre a etapa 9, medido A/B). Em bitmap, a abertura voltou à da etapa 9 (mediana de 15 aberturas alternadas: 47,9 ms contra 51,9 ms), e o `naar.exe` ganha 74 KB.
- Os dois vão no `naar.exe` como recursos 1 e 2 (`version_info.rc`): o 1 é o do programa (janela, barra de tarefas, atalho), o 2, pelo índice 1, é o dos arquivos `.naar`. A janela carrega o ícone no tamanho do sistema (`SM_CXICON` e `SM_CXSMICON`).

### D-111 · A ponte de 32 bits na subpasta x86

- O `naar-scan32.exe` e o `naar-plughost32.exe` passam da pasta do `naar.exe` para a subpasta `x86` (`plugins::bridge32Dir`), com as três DLLs x86 da CRT do Visual C++. Na mesma pasta do programa elas teriam os mesmos nomes das de 64 bits; o Windows procura as DLLs primeiro na pasta do executável, então cada arquitetura acha a sua.
- O build copia a CRT x86 só fora do Debug, porque o Debug usa as DLLs de depuração, que vêm com o Visual Studio.

### D-112 · Teste de uso contínuo sem janela

- O critério de 8 horas tocando `plugins.naar` e `video1080.naar` em loop roda no `naar.exe --soak-project <projeto> ... --soak-hours 8`, sem janela, pelo mesmo caminho do `--bench` (áudio num dispositivo nulo no ritmo do relógio, vídeo no D3D11 sem swap chain, a 60 Hz): uma janela aberta por 8 horas ficaria na frente do usuário. Os projetos se revezam a cada 10 minutos, cada vez numa sessão nova (abre, toca em loop, fecha), e a RAM do processo é medida a cada 30 s.
- O crescimento de RAM compara a mediana da memória privada no segundo ciclo de cada projeto com a do último ciclo dele (o primeiro ciclo ainda carrega os plugins, os decodificadores e os caches pela primeira vez). Vale o pior dos projetos. Queda: o processo termina com 0 e nenhum slot de plugin caiu.
- O JSON é regravado a cada amostra (`completed=false` até o fim), então uma queda no meio deixa o registro até ali. O `tools/soak.ps1` roda as horas pedidas (8 por padrão); o ctest roda o mesmo caminho por 2 minutos (`integration.soak`), com um projeto de plugins de teste.
- Desvio: a pedido do usuário, a medição registrada desta etapa durou 1 hora, não 8, com os projetos se revezando a cada 5 minutos (6 ciclos de cada). Uma primeira rodada de 8 horas foi interrompida aos 56 minutos, quando o aplicativo que a rodava fechou, sem queda e com a RAM +0,24% até ali. Uma rodada posterior de 8 horas chegou a 6,84 horas, até o computador ser desligado, também sem queda e com a RAM +1,11%. As 8 horas continuam disponíveis no script (`-Hours 8`).

### D-113 · Comparação com outros programas

- A seção 12 pede a comparação com dois concorrentes na mesma máquina. Os instalados nela são o DaVinci Resolve 21 (editor de vídeo com áudio, o Fairlight) e o Audacity 3.7 (editor de áudio). O Ableton Live não está instalado (só o driver USB dele), e nenhum outro foi baixado.
- Os projetos do bench não abrem nos outros programas, e cada um tem formato próprio. O equivalente medido em todos é o que não depende de projeto: tempo até a primeira janela, tempo até assentar, RAM e CPU parado com o programa aberto sem projeto (o Resolve abre no Gerenciador de Projetos), e o tamanho da instalação. O `tools/comparar.ps1` mede todos do mesmo jeito, pelo processo e os filhos dele, e fecha cada um pela janela.

### D-114 · Benchmark do CI por processador e perdas por amostra no soak

- O GitHub sorteia o processador do runner. O mesmo código deu 308 s de exportação num EPYC 9V74 e 371 s num EPYC 7763, e a regra dos 10% (seção 12) reprovou três execuções que só caíram na máquina mais lenta. O `tools/bench.ps1` agora só compara tempos, CPU e RAM quando o processador é o mesmo da referência; os tamanhos dos binários valem sempre.
- O CI procura, nas 10 últimas execuções da `main` que passaram, o benchmark mais novo feito no mesmo processador. Sem nenhum, usa o mais novo, só pelos tamanhos: nesse caso uma piora de velocidade passa sem aviso, até a `main` ter uma referência naquele processador.
- Cada amostra do soak (D-112) guarda também os quadros mostrados e perdidos desde a anterior e a CPU da máquina inteira, para dizer quando os quadros se perderam. Os totais do JSON passam a incluir o projeto que está tocando.
- A leitura antecipada do vídeo continua em 8 quadros (D-077): com 24, a perda foi a mesma (`docs/MEDICOES.md`).
- Limite conhecido: o loop perde 1 quadro na volta, porque a leitura antecipada não conhece o começo do loop.

### D-115 · Trava das ações OFX por binário

- **Defeito corrigido** (estava na versão 1.0.0): a trava das ações fora da renderização era de cada plugin (D-094), mas os plugins de um mesmo `.ofx` dividem as globais dele. Na biblioteca de apoio do OpenFX, que muitos plugins usam, o primeiro Load busca as suítes do host e os outros só contam: com dois efeitos do mesmo binário criados ao mesmo tempo, o segundo usava uma suíte ainda nula e derrubava o processo. O caminho existe no preview, em que cada camada com efeitos cria as cadeias nas próprias threads. A exportação sozinha cria todas numa thread só, mas divide o host com o preview.
- Apareceu como uma queda do teste "várias cadeias renderizam em paralelo", que repetido caiu em 3 de 60 vezes em Debug e em 5 de 60 em Release. Depois da correção, 0 de 120, e 0 de 36 no teste novo, que carrega e descarrega o binário 100 vezes em quatro threads.
- As ações passam a segurar também uma trava do módulo, comum a todas as aberturas do binário no processo. A ordem é sempre a do plugin e depois a do módulo. A renderização não muda: os plugins "unsafe" continuam com a trava do plugin, e os outros sem trava.
- Uma abertura nova espera a anterior terminar de descarregar: o Unload dela zeraria as globais e apagaria os `OfxPlugin` que a nova já usaria.
- A versão passa a 1.0.1 (D-064), publicada pelo CI (D-109). A 1.0.0 continua na página de versões.
