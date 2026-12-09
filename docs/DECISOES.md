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
