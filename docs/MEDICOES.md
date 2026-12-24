# Medições

Cada etapa termina com `tools/bench.ps1` comparado ao resultado da etapa anterior (seção 12). Uma piora acima de 10% bloqueia a etapa até ser explicada aqui. Os resultados brutos ficam em `docs/medicoes/etapaN.json`.

Pisos de ruído do `bench.ps1`: diferenças menores que estes valores não contam como piora.

- abertura: 10 ms
- RAM: 2 MB
- CPU parado: 0,01 ponto percentual
- `naar.exe`: 16 KB

## Máquina de referência

| Item | Valor |
|---|---|
| CPU | AMD Ryzen 9 5950X (16 núcleos, 32 threads) |
| GPU | NVIDIA GeForce RTX 3060 |
| Sistema | Windows 11 Pro 10.0.26200 |
| Compilador | MSVC 19.44 (VS 2022 Build Tools 17.14), Release `/O2 /Gy /Gw`, `/OPT:REF /OPT:ICF` |

## Etapa 0 — 2026-12-09

Projeto equivalente a `vazio.naar`: janela vazia, sem projeto. Abertura com 10 execuções e o cache de disco quente (1 execução de aquecimento descartada). CPU parado medido por 60 s com `naar.exe --measure-idle 60` (`GetProcessTimes`, todas as threads do processo).

| Métrica | Meta | Medido | Situação |
|---|---|---|---|
| Janela visível (critério da etapa 0) | < 300 ms | mediana 84,6 ms (máx. 126,3) | ok |
| Janela utilizável, 1º quadro do ImGui (seção 1) | < 1000 ms | mediana 498,5 ms (mín. 481, máx. 588) | ok |
| CPU parado, 60 s (etapa 0) | < 0,1% | 0,0033% a 0,0179% da máquina (3 rodadas, ver abaixo) | ok |
| RAM, janela vazia (seção 1: < 150 MB) | < 150 MB | 47,0 MB conjunto de trabalho; 57,2 MB privada | ok |
| `naar.exe` (seção 12: < 8 MB) | < 8 MB | 817 664 bytes (0,78 MB) | ok |

### CPU parado: as três rodadas

| Rodada | CPU (máquina) | CPU (1 núcleo) | Quadros no período | Despertares da thread da interface |
|---|---|---|---|---|
| 1 | 0,0033% | 0,104% | 0 | 3 |
| 2 | 0,0090% | 0,286% | 50 | 20 |
| 3 (oficial, `etapa0.json`) | 0,0179% | 0,573% | 26 | 19 |

- Na rodada 1 não houve nenhuma entrada: nenhum quadro foi desenhado.
- Nas rodadas 2 e 3 houve eventos do sistema ou do mouse sobre a janela. Cada evento gera 3 quadros (seção 10), e mesmo assim a CPU ficou 5 vezes abaixo da meta.
- O resto do consumo vem da thread de log (2 despertares por segundo) e das threads do driver de vídeo.

**Pendente (manual):** o critério da etapa pede a medição de 60 s no Process Explorer. O roteiro está em docs/ROTEIRO_MANUAL.md.

### Onde vai o tempo da abertura

Medido pelo log, que registra cada fase em ms desde a criação do processo:

| Fase | ms |
|---|---|
| Entrada do `wWinMain` (carga do processo, CRT, log) | 33 a 48 |
| Janela criada e visível | 85 a 115 |
| `D3D11CreateDevice` (thread `gpu-init`, em paralelo) | +400 a 450 |
| Swap chain + ImGui + fonte | +5 a 10 |
| Primeiro quadro apresentado | 480 a 590 |

Quase todo o tempo até a janela ficar utilizável é a inicialização do driver NVIDIA dentro de `D3D11CreateDevice`. Num programa de teste mínimo, só com essa chamada, ela leva de 402 a 456 ms (docs/DECISOES.md, D-005).

### Testes (Release)

| Teste | Tempo |
|---|---|
| Estresse SPSC, 100 milhões de itens entre duas threads | 2,9 s (Debug: dentro dos 10 s do conjunto) |
| MPSC, 4 produtores × 1 milhão | 1,1 s |
| Conversões de tempo, todas as taxas da seção 4, 1 h de quadros × 40 combinações | 0,13 s |

### Comparação

Esta é a primeira etapa, então não há resultado anterior para comparar. `docs/medicoes/etapa0.json` é a base da etapa 1.

A comparação com programas concorrentes (seção 12) usa os 6 projetos de benchmark e fica para quando eles existirem.

## Etapa 1 — 2026-12-09

Build Release, mesma máquina de referência. Dispositivo de áudio: "Alto-falantes (High Definition Audio Device)", 48 kHz, 2 canais; no exclusivo o driver aceita int24 em 32 bits.

### Critérios da etapa

| Critério | Como foi medido | Resultado | Situação |
|---|---|---|---|
| Plugins da seção 15 carregam, abrem o editor, mudam o som pelo editor, salvam e recuperam o estado | Com os plugins de teste do repositório: teste `plugins` (host, editor em janela própria, estado em outra instância). Plugins de terceiros: roteiro manual | ver "Testes" abaixo | parcial: terceiros pendentes (manual) |
| Plugin que trava de propósito vai para a lista de bloqueio sem derrubar a varredura | teste `plugins`, caso "varredura": `naar-hang-scan` (laço infinito) e `naar-crash-scan` (acesso inválido) | os dois bloqueados; a varredura segue e termina | ok |
| Varredura de 200 plugins termina; a segunda abertura não varre | teste `plugins`, caso "200 plugins": 200 cópias do `naar-latency` sem `moduleinfo.json` | primeira varredura 25,7 s (200 processos `naar-scan`); segunda abertura 128 ms, 0 processos | ok |
| Callback sem alocação: o verificador de Debug não dispara em 10 minutos | `naar.exe` Debug `--measure-audio 600 --audio-mode exclusive --audio-block 128 --audio-plugin naar-params.vst3` (arpejo e varredura de parâmetro o tempo todo; janela oculta e ganho zero, para ninguém fechar nem ouvir) | 600 s completos; 225 009 chamadas; 0 falhas; 0 sobrecargas; carga máx 74,1%; 0 blocos NaN; nenhuma violação (uma violação derruba o processo com 0xE0AA0003 e grava `.dmp` + `.txt`: nada foi gravado) | ok |
| Bloco de 128 em WASAPI exclusivo sem falhas por 10 minutos | o mesmo em Release | 600 s completos; 225 004 chamadas; 0 falhas; 0 sobrecargas; carga máx 41,3%; int24 em 32 bits, período 128, latência 5,33 ms | ok |

O verificador também roda dentro dos testes em Debug: o caso "10 s de processamento" processa 1875 blocos do `naar-params` com notas e um parâmetro por bloco dentro de `ScopedRealtimeThread`, e conta as violações (0).

### Benchmark (seção 12)

`tools/bench.ps1` contra `docs/medicoes/etapa0.json` (bruto em `docs/medicoes/etapa1.json`):

| Métrica | Etapa 0 (07/12) | Etapa 1 (09/12) | Variação | Situação |
|---|---|---|---|---|
| Janela visível, mediana | 84,6 ms | 160,3 ms | +89,5% | ver comparação intercalada |
| Primeiro quadro, mediana | 498,5 ms | 675,8 ms | +35,6% | ver comparação intercalada |
| RAM, working set | 47,0 MB | 46,4 MB | −1,3% | ok |
| CPU parado (máquina) | 0,0179% | 0,0049% | −72,6% | ok |
| RAM privada parado | 57,2 MB | 57,2 MB | 0% | ok |
| `naar.exe` | 817 664 bytes | 1 413 120 bytes | +72,8% | explicado (D-016); meta 8 MB |
| `naar-scan.exe` | — | 460 288 bytes | — | meta 2 MB |

**Explicação da piora de abertura.** A máquina mudou entre os dois dias, não o programa. O binário da etapa 0 foi recompilado do commit `b61a742` numa worktree separada e os dois rodaram intercalados (A, B, A, B…, 15 de cada, mais aquecimento), duas vezes com a ordem trocada:

| Rodada | Janela visível, mediana (etapa 0 → etapa 1) | Primeiro quadro, mediana (etapa 0 → etapa 1) |
|---|---|---|
| etapa 0 primeiro | 130,0 → 99,2 ms (−23,7%) | 578,4 → 565,9 ms (−2,2%) |
| etapa 1 primeiro | 106,2 → 97,4 ms (−8,3%) | 532,7 → 544,1 ms (+2,1%) |

Na mesma máquina e no mesmo momento, a etapa 1 abre igual à etapa 0 (dentro de ±10%, sem direção constante). A etapa 0 de hoje mede 106 a 130 ms e 533 a 578 ms, contra 84,6 e 498,5 ms no dia 07: é o piso da máquina que subiu. A abertura da etapa 1 ainda ganhou ordem nova (D-027): janela e D3D primeiro, trilha depois; OLE, COM e MMCSS só quando usados.

### Testes (Release)

| Teste | Tempo |
|---|---|
| unit | 4,7 s |
| integration.startup | 0,8 s |
| integration.audio_shared (5 s de áudio) | 5,4 s |
| integration.audio_exclusive (5 s de áudio) | 5,4 s |
| integration.crash_dump | 0,7 s |
| plugins (host, editor, trilha, varredura, 200 plugins) | 33,9 s |
| total | 51,0 s |

## Etapa 2 — 2026-12-12

Build Release, mesma máquina de referência. Os projetos de benchmark tocam no dispositivo nulo (D-040), sem depender do driver de áudio.

### Critérios da etapa

| Critério | Como foi medido | Resultado | Situação |
|---|---|---|---|
| 1. `audio32.naar` toca com carga do callback < 10% em bloco 128 | `naar.exe --bench tests/bench/audio32.naar --seconds 30 --block 128` (32 pistas estéreo de 48 kHz e 5 min, do disco) pelo `tools/bench.ps1`. Teste `integration.bench_audio32`: versão de 1 min, 10 s, meta conferida em Release | bench de 30 s: carga p50 2,0%, p99 5,5%, máx. 9,4%; 0 blocos atrasados; 0 faltas de disco. Teste: p99 4,5% | ok |
| 2. PDC com plugin de 1000 amostras: soma invertida < −100 dB | teste `plugins`, caso "PDC": a mesma mídia em duas trilhas, o `naar-latency` (1000 amostras) numa delas, render de cada trilha sozinha | diferença zero (o teste registra −400 dB, o valor usado para diferença nula); as duas saem atrasadas exatamente 1000 amostras | ok |
| 3. Salvar, fechar e reabrir: projeto idêntico (JSON) e render bit a bit | teste `unit`, caso "salvar e abrir": 4 trilhas com fades das 4 curvas, envio para barramento, volume e automação de pan; serializa, lê e serializa de novo; render de 2 s dos dois | JSON igual byte a byte; projeto lido igual ao original; render igual bit a bit | ok |
| 4. Desfazer 200 operações volta ao estado inicial exato | teste `unit`, caso "desfazer 200 operações": 200 edições aleatórias (gerador com semente fixa), 200 desfazer, 200 refazer | igual ao inicial pelo `operator==` e pelo JSON byte a byte; refazer volta ao estado editado | ok |
| 5. Matar o processo durante a edição e reabrir recupera o salvamento automático | teste `integration.recovery` (D-039): edições automáticas, salvamento automático, `TerminateProcess`, reabertura com `--recover-report` | projeto recuperado igual ao editado byte a byte (2876 bytes de JSON) | ok |

### Benchmark (seção 12)

`tools/bench.ps1 -GenExe ...` contra `docs/medicoes/etapa1.json` (bruto em `docs/medicoes/etapa2.json`):

| Métrica | Etapa 1 (09/12) | Etapa 2 (12/12) | Variação | Situação |
|---|---|---|---|---|
| Janela visível, mediana | 160,3 ms | 50,7 ms | −68,4% | ok |
| Primeiro quadro, mediana | 675,8 ms | 480,3 ms | −28,9% | ok |
| RAM, working set | 46,4 MB | 44,7 MB | −3,7% | ok |
| CPU parado (máquina) | 0,0049% | 0,0106% | +0,006 ponto | ok: abaixo do piso de ruído de 0,01 ponto; meta 0,1% |
| RAM privada parado | 57,2 MB | 58,4 MB | +2,1% | ok |
| `naar.exe` | 1 413 120 bytes | 1 936 896 bytes | +37,1% | explicado abaixo; meta 8 MB |
| DLLs do FFmpeg | — | 2 496 000 bytes | — | meta 25 MB |
| `vazio.naar`: carga p50 / p99 | — | 0,5% / 1,0% | — | |
| `audio32.naar`: carga p50 / p99 / máx. | — | 2,0% / 5,5% / 9,4% | — | meta p99 < 10% |
| `audio32.naar`: CPU do processo | — | 20,0% de um núcleo (0,62% da máquina) | — | |
| `audio32.naar`: RAM privada | — | 46,4 MB | — | |
| `audio32.naar`: abrir o projeto | — | 2,45 ms | — | |

Em duas rodadas de 30 s fora do `bench.ps1`, o `audio32.naar` mediu p99 de 4,0% e 15% de um núcleo. O CPU parado oscila entre rodadas com eventos do sistema: outra rodada do mesmo binário deu 0,0049%.

**Explicação do `naar.exe` (+37,1%).** Na etapa 1, o modelo e o motor existiam como bibliotecas, mas o `naar.exe` não os usava e o linker os descartava. Na etapa 2 eles entram no executável pela primeira vez: modelo e edições, leitura e gravação do `.naar`, motor com grafo, streaming de disco e leitor do FFmpeg (stubs de importação; o código do FFmpeg fica nas DLLs), sessão com salvamento automático e picos, os sete painéis e o modo bench. São +511 776 bytes de código novo pedido pela etapa. Não é o mesmo código ficando maior. O executável está em 24% da meta de 8 MB.

**Workers (D-042).** O primeiro bench do `audio32.naar` mostrou 106% de um núcleo com 30 workers. Com no máximo 8 workers e giro curto, a mesma medição caiu para 15%, e a carga p99 de 5,5% para 4,0%.

### Testes (Release)

| Teste | Tempo |
|---|---|
| unit (inclui salvar e abrir, desfazer 200 operações, motor, atalhos) | 6,3 s |
| integration.startup | 0,6 s |
| integration.audio_shared (5 s de áudio) | 5,3 s |
| integration.audio_exclusive (5 s de áudio) | 5,2 s |
| integration.crash_dump | 0,4 s |
| integration.recovery | 1,4 s |
| integration.bench_audio32 (10 s tocando) | 10,1 s |
| plugins (host, editor, varredura, PDC, motor com instrumento e troca de grafo) | 25,9 s |
| total | 55,4 s |

Os testes rodam também em Debug (8 de 8). O lint (`tools/lint.ps1`: clang-format e clang-tidy com avisos como erro) passa limpo (D-046).

### Critério 1 da etapa 1: plugins de terceiros

Instalados pelo `tools/install_test_plugins.ps1 -Install`: Surge XT (instrumento e efeitos), Airwindows Consolidated e Odin 2. Vital, TDR Nova, Valhalla Supermassive e MFreeFXBundle não têm link direto e continuam pendentes (instalação à mão, D-028).

Teste "terceiros" (D-049), Release, 118 verificações sem falha, 17 s:

| Plugin | Editor (3 vezes) | 2 s de áudio | Parâmetros | Estado em outra instância |
|---|---|---|---|---|
| Surge XT | abre e fecha | pico 0,44, sem NaN | 2855 | "M1" 0 → 0,8, volta 0,8 (51 916 bytes) |
| Surge XT Effects | abre e fecha | pico 0,17, sem NaN | 14 | "Input Channel" 0,5 → 0,2, volta 0,2 (1169 bytes) |
| Airwindows Consolidated | abre e fecha | pico 0,07, sem NaN | 14 | "Replace" 0,5 → 0,2, volta 0,2 (376 bytes) |
| Odin 2 | abre e fecha | pico 0,45, sem NaN | 2339 | "Osc1 Octave" 0,5 → 0,2, volta no degrau 0,25 (48 742 bytes) |

`naar.exe --measure-audio 10 --audio-mode exclusive --audio-block 128 --audio-plugin <pacote>`, pelo motor da etapa 2:

| Plugin | Chamadas | Falhas | Sobrecargas | Carga máx. |
|---|---|---|---|---|
| Surge XT, antes do aquecimento | 3757 | 0 | 1 | 206,2% |
| Surge XT, com aquecimento (D-048; 3 rodadas de 20 s) | 7506 a 7515 | 0 | 0 | 57,6% a 63,1% |
| Surge XT Effects | 3755 | 0 | 0 | 4,9% |
| Airwindows Consolidated | 3751 | 0 | 0 | 17,3% |
| Odin 2 | 3753 | 0 | 0 | 25,6% |

Situação do critério: carregar, abrir o editor e levar o estado para outra instância estão conferidos nos quatro plugins instalados. Ainda pendentes (manual): ouvir o som mudar pelo editor, conferir o tamanho na tela e os quatro plugins sem link direto.
## Etapa 3 — 2026-12-13

Build Release, mesma máquina de referência (Ryzen 9 5950X, 32 threads lógicas). A saída de áudio é a placa da placa-mãe ("Alto-falantes", HD Audio da Microsoft, codec Realtek). Não havia interface USB nem teclado MIDI ligados. Durante as medições de áudio, outros programas (não do NAAR) ocupavam de 50% a 100% do processador. A carga foi anotada em cada rodada.

### Critérios da etapa

| Critério | Como foi medido | Resultado | Situação |
|---|---|---|---|
| 1. Desconectar a interface USB tocando não derruba; reconectar retoma o áudio | teste `unit`, casos "dispositivo:" (D-055). O dispositivo falso some no meio da reprodução, falha na volta e reaparece; vigia de callback parado; troca de formato e de padrão | o transporte para, o estado vai a `Lost` com o motivo, nenhuma tentativa antes do intervalo, aviso do Windows reabre e a reprodução continua (1 reconexão) | automático ok; cabo USB de verdade não verificado (sem interface; desligar a placa pelo Windows foi tentado e descartado, D-060) |
| 2. ASIO a 64 amostras sem falhas por 10 min com `plugins.naar` (desvio D-050: Kernel Streaming no lugar do ASIO) | `naar.exe --measure-audio 600 --audio-api ks --audio-block 64 tests/bench/plugins.naar` (16 trilhas, 64 efeitos VST3, D-057) | 64 amostras de período, 2,33 ms de saída. Com a máquina ocupada por outros programas: 38, 73 e 115 falhas em 10 min (até 0,026% dos 450 mil períodos). A maior parte é a thread acordando mais de um período depois do aviso (D-059). Com a máquina livre (`tools/medir_livre.ps1`, D-060): 3 falhas em 10 min, com e sem os plugins | não cumprido: 3 falhas em 10 min mesmo com a máquina livre, por atraso do Windows em acordar a thread nesta placa; a 128 amostras, 0 a 2 |
| 3. Nota do teclado MIDI externo toca o instrumento com latência igual à do bloco | teste `plugins`, casos "MIDI externo:" (D-051). Notas chegam 1, 17, 64, 100, 127 e 128 amostras antes do callback, e o sintetizador de teste toca na amostra exata | início do som em `bloco − idade` em todos os casos: latência de exatamente um bloco, sem variação. O callback maior que o bloco divide os eventos no ponto certo. CC mapeado vira parâmetro na amostra exata | automático ok; teclado de verdade não verificado (sem teclado) |

### Critério 2: as rodadas de 10 minutos

`plugins.naar` tocando em laço, master em silêncio, mais o `naar-params` com um parâmetro mexido a cada passo. Carga do processador da máquina amostrada a cada 20 s (média; pico).

| Rodada | API e período | Latência | Chamadas | Falhas | Sobrecargas | Carga do callback p50 / p99 / máx. | Máquina |
|---|---|---|---|---|---|---|---|
| fase pelo `PlayOffset` (erro, D-054) | KS 64 | 2,33 ms | 345 225 (fechada em 7,7 min) | 946 | 8 | — / — / 172,8% | não medida |
| fase pelo DMA | KS 64 | 2,33 ms | 449 990 | 38 | 0 | 12,5% / 25,0% / 92,3% | não medida |
| fase pelo DMA | KS 128 | 3,67 ms | 225 016 | 2 | 2 | 10,0% / 21,5% / 139,9% | não medida |
| fase pelo DMA | WASAPI exclusivo 128 | 5,33 ms | 224 960 | 0 | 1 | 12,0% / 33,5% / 119,1% | não medida |
| prioridade crítica (D-059) | KS 64 | 2,33 ms | 449 837 | 73 | 1 | 11,0% / 20,5% / 107,3% | 56%; 96% |
| prioridade crítica, de novo | KS 64 | 2,33 ms | 449 474 | 115 | 4 | 10,0% / 20,5% / 114,1% | 61%; 99% |
| máquina livre (`tools/medir_livre.ps1`, 16/12) | KS 64 | 2,33 ms | 450 017 | 3 | 1 | 11,0% / 14,0% / 158,3% | 3,1%; 50% |
| máquina livre, sem o projeto (só a trilha de medição) | KS 64 | 2,33 ms | 450 027 | 3 | 0 | — / — / 26,3% | livre; não amostrada |

No log da última rodada: maior atraso ao acordar de 1,312 ms, para um período de 1,333 ms; 87 acordadas depois de meio período; 90 avisos perdidos e 25 escritas tarde. A carga do nosso processamento (p99 de 20%) cabe com folga no período. As falhas vêm do tempo que o Windows leva para pôr a thread para rodar com o processador cheio. A 128 amostras a folga dobra e as falhas quase somem. O WASAPI exclusivo desta placa não desce abaixo de 128 amostras (período mínimo de 2,667 ms).

Com a máquina livre ficaram 3 falhas em 10 minutos (0,0007% dos períodos), com e sem os 64 plugins. Na rodada sem o projeto, a carga máxima foi de 26%, e o log separou as falhas em 2 avisos perdidos e 1 escrita tarde, com 4 acordadas depois de meio período. Ou seja, mesmo sem carga nenhuma, a thread ainda acorda um período inteiro atrasada algumas vezes em 10 minutos. Isso é do Windows e dos drivers desta máquina (tempo de DPC), não do processamento. O critério de zero falhas não foi cumprido nesta placa a 64 amostras. A 128 amostras, as rodadas mais longas tiveram 0 a 2 falhas com a máquina ocupada.

As três primeiras rodadas de 10 minutos, antes destas, foram fechadas no meio porque a janela ficou na frente de quem usava o computador. Não entram na tabela. Desde então, a medição abre minimizada (D-047).

### Benchmark (seção 12)

`tools/bench.ps1` contra `docs/medicoes/etapa2.json` (bruto em `docs/medicoes/etapa3.json`). A máquina estava a 100% de CPU no começo e a 5% no fim.

| Métrica | Etapa 2 (12/12) | Etapa 3 (13/12) | Variação | Situação |
|---|---|---|---|---|
| Janela visível, mediana | 50,7 ms | 46,9 ms | −7,5% | ok |
| Primeiro quadro, mediana | 480,3 ms | 452,8 ms | −5,7% | ok |
| RAM, working set | 44,7 MB | 44,6 MB | −0,2% | ok |
| CPU parado (máquina) | 0,0106% | 0,0000% | −0,011 ponto | ok; meta 0,1% |
| RAM privada parado | 58,4 MB | 59,5 MB | +1,9% | ok |
| `naar.exe` | 1 936 896 bytes | 2 017 792 bytes | +4,2% | ok; meta 8 MB |
| DLLs do FFmpeg | 2 496 000 bytes | 2 496 000 bytes | 0 | ok |
| `vazio.naar`: carga p99 | 1,0% | 0,5% | −50% | ok |
| `audio32.naar`: carga p50 / p99 / máx. | 2,0% / 5,5% / 9,4% | 1,5% / 4,0% / 12,3% | p99 −27,3% | ok; meta p99 < 10% |
| `audio32.naar`: CPU do processo | 20,0% de um núcleo | 12,2% de um núcleo | −38,8% | ok |
| `plugins.naar`: carga p50 / p99 / máx. | — | 9,0% / 18,0% / 52,5% | — | novo |
| `plugins.naar`: CPU do processo | — | 67,9% de um núcleo | — | |
| `plugins.naar`: RAM privada | — | 447,6 MB | — | 64 instâncias de plugins |
| `plugins.naar`: abrir o projeto | — | 2,26 s | — | carregar os 64 plugins |

O máximo do `audio32.naar` (12,3%, contra 9,4%) é um bloco isolado com a máquina a 100%. A meta é sobre o p99, que melhorou. O `naar.exe` cresceu com o Kernel Streaming, as entradas MIDI, o controle de dispositivo e o aprender.

### Fase 5: AVX2

Ver D-059. Sem ganho medido: `audio32.naar` p50 de 1,5% a 2,0% (SSE2) contra 1,5% (AVX2); `plugins.naar` p50 de 8,5% a 9,0% contra 8,5%. A build continua SSE2.
### Testes (Release)

| Teste | Tempo |
|---|---|
| unit (inclui o controle de dispositivo e o formato 2 com controladores MIDI) | 6,3 s |
| integration.startup | 1,8 s |
| integration.audio_shared (5 s de áudio) | 5,3 s |
| integration.audio_exclusive (5 s de áudio) | 5,2 s |
| integration.audio_ks (5 s de áudio, Kernel Streaming a 128 amostras, até 0,5% de falhas; D-057) | 5,2 s |
| integration.crash_dump | 0,3 s |
| integration.recovery | 2,6 s |
| integration.bench_audio32 (10 s tocando) | 10,2 s |
| plugins (inclui MIDI externo com latência de um bloco) | 24,4 s |
| total | 61,4 s |

Os testes rodam também em Debug (9 de 9, 112,8 s; o `audio_ks` com 128 amostras passou de novo em Debug). O clang-tidy com avisos como erro passa limpo em todos os arquivos da etapa e no `naar-gen-media`. O clang-format também passa.

## Etapa 4 — 2026-12-17

Build Release, mesma máquina de referência (Ryzen 9 5950X, 32 threads lógicas). Durante as medições, outros programas (não do NAAR) ocupavam de 4% a 93% do processador. A carga foi anotada onde mudou o resultado.

### Critérios da etapa

| Critério | Como foi medido | Resultado | Situação |
|---|---|---|---|
| 1. Os CLAP da seção 15 (Surge XT, Airwindows Consolidated, Odin 2) passam nos critérios da etapa 1 | teste "terceiros: CLAP" e "terceiros: os mesmos VST3 e CLAP isolados" (D-061): carregar, abrir o editor 3 vezes, processar 2 s, mudar um parâmetro e levar o estado para outra instância | Todos passam, no processo e isolados (3 casos, 244 verificações, 27 s). Em CLAP: Surge XT, pico 0,447, 775 parâmetros, "M1" 0 → 0,8 restaurado (estado de 51 881 bytes). Surge XT Effects, pico 0,174, 13 parâmetros, "FX Parameter 0" 0,5 → 0,2 restaurado (1 105 bytes). Airwindows Consolidated, pico 0,067, 14 parâmetros, "Replace" 0,5 → 0,2 restaurado (341 bytes). Odin 2, pico 0,447, 258 parâmetros, "Osc1 Octave" 0,5 → 0,25 restaurado (48 678 bytes). Latência 0 em todos. Surge XT 1.3.4 e Airwindows de 2026-12-13, dos zips oficiais. Os mesmos em VST3 também passam isolados | ok |
| 2. O plugin de teste que trava, isolado, derruba só o próprio slot; o resto segue tocando | testes "critério 2, tocando" e "critério 2, exportando" (D-063). Tocando: blocos no ritmo do tempo real, `naar-hang` isolado e `naar-params` no processo. Exportando: render de 2 s com duas trilhas | tocando: a outra trilha sai igual amostra por amostra, nenhum bloco atrasado antes de travar, o slot cai 1,008 s depois de travar e o processo é encerrado. A maior espera num bloco foi de 5,51 a 5,61 ms para um limite de 2 blocos de 5,33 ms: o relógio de espera dispara no limite e a thread acorda até 0,3 ms depois. Exportando: as duas trilhas até o quadro 11 880 (o bloco que travou), depois só a outra, sem erro; o render leva 1,01 a 1,02 s, o limite de 1 s do bloco travado | ok |
| 3. Isolar custa no máximo 1 bloco de latência e menos de 3% de CPU por plugin | teste "critério 3": `naar-params` no processo e isolado, 1 500 blocos de 128 a 48 kHz no ritmo do tempo real, com MMCSS. Ciclos de CPU desta thread mais os do plughost (`QueryProcessCycleTime`) | latência: 0 blocos a mais (o som isolado é idêntico ao do processo bloco a bloco, teste "tocam igual ao processo"). Custo a mais por plugin, em 5 rodadas: 0,60% a 1,56% do período em espera e 0,70% a 1,53% de CPU. Por bloco: 1,4 a 6,6 µs no processo, 17,5 a 48,3 µs isolado. As rodadas mais altas foram com a máquina a 66% a 93% | ok |

### Benchmark (seção 12)

`tools/bench.ps1` contra `docs/medicoes/etapa3.json` (bruto em `docs/medicoes/etapa4.json`, a segunda rodada).

| Métrica | Etapa 3 (13/12) | Etapa 4 (17/12) | Variação | Situação |
|---|---|---|---|---|
| Janela visível, mediana | 46,9 ms | 38,2 ms | −18,6% | ok |
| Primeiro quadro, mediana | 452,8 ms | 452,6 ms | 0 | ok |
| RAM, working set | 44,6 MB | 44,9 MB | +0,7% | ok |
| CPU parado (máquina) | 0,0000% | 0,0252% | +0,025 ponto | ok; meta 0,1% |
| RAM privada parado | 59,5 MB | 60,0 MB | +0,8% | ok |
| `naar.exe` | 2 017 792 bytes | 2 118 144 bytes | +5,0% | ok; meta 8 MB |
| `naar-plughost.exe` | — | 479 232 bytes | — | novo |
| DLLs do FFmpeg | 2 496 000 bytes | 2 496 000 bytes | 0 | ok |
| `vazio.naar`: carga p99 | 0,5% | 0,5% | 0 | ok |
| `audio32.naar`: carga p50 / p99 / máx. | 1,5% / 4,0% / 12,3% | 2,0% / 3,0% / 16,2% | p99 −25% | ok; meta p99 < 10% |
| `audio32.naar`: CPU do processo | 12,2% de um núcleo | 14,3% de um núcleo | +16,4% | ver abaixo |
| `plugins.naar`: carga p50 / p99 / máx. | 9,0% / 18,0% / 52,5% | 8,0% / 12,0% / 18,6% | p99 −33% | ok |
| `plugins.naar`: CPU do processo | 67,9% de um núcleo | 62,0% de um núcleo | −8,7% | ok |
| `plugins.naar`: RAM privada | 447,6 MB | 436,1 MB | −2,6% | ok |

Piora acima de 10%:
- `audio32.naar`, CPU do processo: 12,19% na primeira rodada e 14,25% na segunda, no mesmo binário. O motor e a leitura de mídia não mudaram nesta etapa e o projeto não tem plugins. A variação é da máquina entre as rodadas, e o p99 da carga melhorou.
- Na primeira rodada, com a máquina a 66%, a janela e o primeiro quadro pioraram 136% e 61%. Na segunda, com a máquina a 16%, voltaram ao nível da etapa 3. A tabela usa a segunda.
- CPU parado: 11 a 112 quadros desenhados em 60 s, contra 0 na etapa 3. Um registro temporário das mensagens (tirado depois) mostrou que eram `WM_MOUSEMOVE` e `WM_NCMOUSEMOVE`: o mouse de quem usava o computador passando sobre a janela da medição. Continua abaixo da meta.

### Testes (Release)

| Teste | Tempo |
|---|---|
| unit | 5,8 s |
| integration.startup | 2,6 s |
| integration.audio_shared | 5,3 s |
| integration.audio_exclusive | 5,3 s |
| integration.audio_ks | 5,3 s |
| integration.crash_dump | 0,4 s |
| integration.recovery | 2,8 s |
| integration.bench_audio32 | 10,2 s |
| plugins (inclui CLAP, isolamento e os critérios 2 e 3) | 39,7 s |
| total | 77,3 s |

Os testes rodam também em Debug (9 de 9, 89,3 s). Numa rodada com a máquina a 93%, o `bench_audio32` deu p99 de 10,5% (meta < 10%) e passou na seguinte. O clang-tidy com avisos como erro passa limpo em todos os arquivos da etapa. O clang-format também passa.

## Etapa 5 — 2026-12-18

Build Release, mesma máquina de referência (Ryzen 9 5950X, 32 threads lógicas).

### Critérios da etapa

| Critério | Como foi medido | Resultado | Situação |
|---|---|---|---|
| 1. Gravar a própria saída por um cabo de loopback dá no máximo 1 amostra de atraso depois da compensação | teste "critério 1" (cabo simulado, D-069): atraso real de 777 amostras, ida e volta informada de 740, PDC de 1000 amostras, calibração, latência subindo 100 amostras no meio e 5 callbacks sem entrada. Teste "loopback real do WASAPI" com `NAAR_HARDWARE_TESTS=1`, no loopback compartilhado da saída padrão a 48 kHz | Simulado: os 5 cliques gravados caem nas amostras exatas (erro 0); calibração de 37 amostras; 5 faltas de entrada contadas. WASAPI de verdade: ida e volta medida de 1 293 amostras, calibração de 53; nas duas tomadas do mesmo início do dispositivo, erro de 0 amostra em todos os cliques. Depois de reiniciar o dispositivo, a ida e volta mudou para 1 251 e o erro foi de 42 amostras (0,9 ms), o deslocamento escondido do loopback compartilhado (D-069) | ok no mesmo início do dispositivo; ver D-069 |
| 2. 16 trilhas gravam 30 min sem falha de disco | teste "critério 2: 16 trilhas" com `NAAR_RECORD_SECONDS=1800` e `NAAR_RECORD_SPEED=1`: 16 trilhas estéreo de 48 kHz em tempo real (cerca de 22 GB), conferindo amostra por amostra o começo, o meio e o fim de cada arquivo | 1 800 s de áudio em 1 800,03 s; nenhuma fila cheia, nenhum erro de escrita, nenhuma falta de entrada; fila mais cheia em 1,56% (5 s de fila por trilha); o laço nunca atrasou. Na versão curta do CI (60 s a 8 vezes a velocidade), rodada nesta máquina: fila mais cheia entre 6,2% e 7,7% | ok |
| 3. Uma mudança de andamento mantém o MIDI nos compassos certos | teste "critério 3" no modelo e "critério 3, no motor" (D-066) | cada nota fica no mesmo compasso e tempo depois de mudar o andamento no meio do projeto, e o instrumento a recebe na amostra calculada pelo mapa novo | ok |

### Benchmark (seção 12)

`tools/bench.ps1` contra `docs/medicoes/etapa4.json` (bruto em `docs/medicoes/etapa5.json`).

| Métrica | Etapa 4 (17/12) | Etapa 5 (18/12) | Variação | Situação |
|---|---|---|---|---|
| Janela visível, mediana | 38,2 ms | 39,5 ms | +3,4% | ok |
| Primeiro quadro, mediana | 452,6 ms | 456,9 ms | +1,0% | ok |
| RAM, working set | 44,9 MB | 44,8 MB | −0,2% | ok |
| CPU parado (máquina) | 0,0252% | 0,0057% | −0,02 ponto | ok; meta 0,1% |
| RAM privada parado | 60,0 MB | 57,9 MB | −3,5% | ok |
| `naar.exe` | 2 118 144 bytes | 2 265 600 bytes | +7,0% | ok; meta 8 MB |
| `naar-plughost.exe` | 479 232 bytes | 480 256 bytes | +0,2% | ok |
| DLLs do FFmpeg | 2 496 000 bytes | 2 496 000 bytes | 0 | ok |
| `vazio.naar`: carga p99 | 0,5% | 0,5% | 0 | ok |
| `audio32.naar`: carga p50 / p99 / máx. | 2,0% / 3,0% / 16,2% | 1,5% / 3,0% / 16,6% | p99 0 | ok; meta p99 < 10% |
| `audio32.naar`: CPU do processo | 14,3% de um núcleo | 10,9% de um núcleo | −23,7% | ok |
| `audio32.naar`: RAM privada | 39,2 MB | 41,7 MB | +6,4% | ok |
| `plugins.naar`: carga p50 / p99 / máx. | 8,0% / 12,0% / 18,6% | 8,0% / 10,0% / 19,7% | p99 −16,7% | ok |
| `plugins.naar`: CPU do processo | 62,0% de um núcleo | 59,6% de um núcleo | −3,8% | ok |
| `plugins.naar`: RAM privada | 436,1 MB | 448,1 MB | +2,8% | ok |

Nenhuma métrica piorou mais de 10%. O `naar.exe` cresceu 7,0% com a gravação, o editor de notas e a régua de andamento.

### Testes (Release)

| Teste | Tempo |
|---|---|
| unit | 6,8 s |
| integration.startup | 2,6 s |
| integration.audio_shared | 5,3 s |
| integration.audio_exclusive | 5,2 s |
| integration.audio_ks | 5,2 s |
| integration.crash_dump | 0,3 s |
| integration.recovery | 2,7 s |
| integration.bench_audio32 | 10,1 s |
| plugins (inclui gravação, MIDI e automação) | 69,6 s |
| total | 108,0 s |

O teste `plugins` passou de 39,7 s para 69,6 s com os casos novos que rodam no ritmo do tempo real: o critério 1 com o cabo simulado, o critério 2 a 8 vezes a velocidade (cerca de 8 s) e a automação de parâmetro com o editor do plugin, no processo e isolado. Os testes rodam também em Debug (9 de 9). Numa das quatro rodadas completas em Debug, o teste "isolado: editor em janela própria" falhou uma vez: o plughost ficou 5 s sem responder logo depois de fechar o editor. Ele passou nas outras três e em 25 repetições seguidas. O clang-tidy com avisos como erro passa limpo em todos os arquivos, e o clang-format também.

## Etapa 6 — 2026-12-19

Build Release, mesma máquina de referência (Ryzen 9 5950X, 32 threads lógicas, RTX 3060 de 12 GB, monitor de 60 Hz).

### Critérios da etapa

| Critério | Como foi medido | Resultado | Situação |
|---|---|---|---|
| 1. video1080.naar toca sem quadros perdidos com uma trilha; video4k.naar toca a 1/2 de qualidade sem perda | `--bench` dos dois projetos, 30 s, quadro pedido a cada vsync de 60 Hz (D-080). Testes "1080p60 toca sem quadros perdidos" (10 s) e "4K a 1/2 de qualidade" (7 s) | video1080: 1 799 quadros distintos em 1 800 vsyncs, 0 perdido, 0 pulado. video4k a 1/2: 899 quadros (30 qps), 0 perdido, 0 pulado. Nos testes: 0 perdido nos dois. Por software (condição do CI), também 0 perdido nos testes | ok |
| 2. Arquivo flash+bip com desvio de no máximo 1 quadro na reprodução | teste "imagem e som no máximo 1 quadro fora, pela sessão": sessão inteira com dispositivo simulado a cada 10 ms e 20 ms de latência de saída; 5 pares flash/bip por arquivo | pior diferença entre o flash na tela e o bip no alto-falante: 1,1 ms (60 qps), 1,0 ms (29,97), 1,7 ms (23,976) e 1,1 ms (25 qps, ProRes 4:2:2 10 bits). Por software: até 1,6 ms | ok; menos de 1/10 de quadro |
| 3. Busca em qualquer ponto mostra o quadro exato em menos de 150 ms (H.264 1080p) | teste "busca em qualquer ponto": 40 buscas ao acaso num H.264 1080p60 de 20 s com GOP de 1 s, conferindo o número gravado no quadro | pela GPU: média 17,7 ms, pior 51,6 ms (Debug: pior 62,7 ms). Por software: média 43,0 ms, pior 72,9 ms | ok |
| 4. CPU abaixo de 10% numa máquina de 6 núcleos com decodificação pela GPU | CPU do processo dividida por 6 núcleos, no teste do 1080p60 e no `--bench video1080.naar` | teste: 1,3% de 6 núcleos; `--bench`: 0,24% (video4k a 1/2: 0,68%) | ok |

Os quadros pulados (no cache, mas que nenhum vsync mostrou) apareceram nesta etapa: numa rodada do `--bench video1080.naar`, 1 800 vsyncs mostraram só 1 470 quadros distintos. Com o relógio do áudio suavizado e o quadro pedido para o vblank seguinte (D-079), as rodadas seguintes deram 0. O `--bench` agora informa `video_skipped_frames`.

### Benchmark (seção 12)

`tools/bench.ps1` contra `docs/medicoes/etapa5.json` (bruto em `docs/medicoes/etapa6.json`).

| Métrica | Etapa 5 (18/12) | Etapa 6 (19/12) | Variação | Situação |
|---|---|---|---|---|
| Janela visível, mediana | 39,5 ms | 43,4 ms | +9,9% | ok |
| Primeiro quadro, mediana | 456,9 ms | 502,7 ms | +10,0% | ruído; ver abaixo |
| RAM, working set | 44,8 MB | 45,5 MB | +1,6% | ok |
| CPU parado (máquina) | 0,0057% | 0,013% | +0,007 ponto | ok; meta 0,1% |
| RAM privada parado | 57,9 MB | 59,6 MB | +2,9% | ok |
| `naar.exe` | 2 265 600 bytes | 2 358 272 bytes | +4,1% | ok; meta 8 MB |
| DLLs do FFmpeg | 2 496 000 bytes | 8 158 208 bytes | +226,9% | decodificadores de vídeo (D-074); limite 25 MB |
| `vazio.naar`: carga p99 | 0,5% | 0,5% | 0 | ok |
| `audio32.naar`: carga p50 / p99 / máx. | 1,5% / 3,0% / 16,6% | 2,0% / 3,0% / 8,0% | p99 0 | ok; meta p99 < 10% |
| `audio32.naar`: CPU do processo | 10,9% de um núcleo | 13,4% de um núcleo | +23,5% | ruído; ver abaixo |
| `audio32.naar`: RAM privada | 41,7 MB | 40,6 MB | −2,6% | ok |
| `plugins.naar`: carga p50 / p99 / máx. | 8,0% / 10,0% / 19,7% | 7,0% / 11,5% / 18,0% | p99 +15,0% | ruído; ver abaixo |
| `plugins.naar`: CPU do processo | 59,6% de um núcleo | 59,9% de um núcleo | +0,5% | ok |
| `plugins.naar`: RAM privada | 448,1 MB | 448,9 MB | +0,2% | ok |
| `video1080.naar`: quadros (vsyncs / distintos / perdidos / pulados) | — | 1 800 / 1 799 / 0 / 0 | — | ok |
| `video1080.naar`: CPU, de 6 núcleos | — | 0,24% | — | ok; meta 10% |
| `video4k.naar` a 1/2: quadros (vsyncs / distintos / perdidos / pulados) | — | 1 800 / 899 / 0 / 0 | — | ok |
| `video4k.naar` a 1/2: CPU, de 6 núcleos | — | 0,68% | — | ok |
| Cache de quadros na VRAM (os dois) | — | 2 041 MB de 2 048 MB | — | orçamento cheio, de propósito (D-077) |

Pioras acima de 10%:
- **DLLs do FFmpeg**: os decodificadores de vídeo da seção 2, o `swscale` e os codificadores MJPEG e ProRes (D-074). Esperado; continuam abaixo de um terço do limite.
- **Primeiro quadro, CPU do audio32 e carga p99 do plugins**: são da máquina, não do código. Durante as medições, um player de mídia do usuário usava cerca de 57% de um núcleo. Para separar, o `naar.exe` da etapa 5 (commit 8266d24) foi compilado à parte e medido alternado com o da etapa 6, nas mesmas condições:
  - Primeiro quadro, 8 aberturas de cada: mediana de 550 ms na etapa 5 e 516 ms na etapa 6.
  - `audio32.naar`, 7 rodadas de cada: CPU média de 12,6% na etapa 5 e 12,8% na etapa 6; carga p99 de 2,5% a 3,0% nas duas.
  - `plugins.naar`, 3 rodadas de cada: carga p99 de 10,5% a 12,0% nas duas.
  - Parado, 30 s de cada: 4 quadros desenhados nas duas. Os 32 quadros desenhados parado na rodada do `bench.ps1` vieram do mouse sobre a janela.
- O caminho do áudio só ganhou a publicação do relógio do vídeo (D-079): algumas contas e cinco escritas atômicas por callback.

### Testes (Release)

| Teste | Tempo |
|---|---|
| unit | 6,6 s |
| video (critérios 1 a 4, miniaturas e scrub) | 45,2 s |
| integration.startup | 2,2 s |
| integration.audio_shared | 5,3 s |
| integration.audio_exclusive | 5,3 s |
| integration.audio_ks | 5,2 s |
| integration.crash_dump | 0,3 s |
| integration.recovery | 2,7 s |
| integration.recovery_video | 2,8 s |
| integration.bench_audio32 | 10,2 s |
| plugins | 75,0 s |
| total | 160,6 s |

O teste `video` roda no ritmo do tempo real (10 s de 1080p60, 7 s de 4K e 4 arquivos de sincronia). Os testes rodam também em Debug (11 de 11, 177 s). O clang-tidy com avisos como erro passa limpo em todos os arquivos, e o clang-format também.
## Etapa 7 — 2026-12-19

Build Release, mesma máquina de referência (Ryzen 9 5950X, 32 threads lógicas, RTX 3060 de 12 GB, monitor de 60 Hz). Durante as medições, um processo Python do usuário usava de 5 a 6 núcleos e a máquina ficou entre 49% e 65% de carga: ver as pioras abaixo.

### Critérios da etapa

| Critério | Como foi medido | Resultado | Situação |
|---|---|---|---|
| 1. Flash+bip exportado com desvio zero, medido pelo `tools/check_sync.py` | teste `integration.export_sync`: 10 s a 60 qps com 9 pares flash/bip, exportados em ProRes, num trecho (2,5 s a 8 s), a 30 qps e em Web H.264 (NVENC) | 0 amostra de desvio em todos os pares. Pelo Media Foundation, o H.264 dá exatamente as 1 024 amostras do atraso do AAC (D-088). Um desvio proposital de 100 amostras sai medido como +100 | ok |
| 2. Duas exportações seguidas de `audio32.naar` idênticas bit a bit | teste `integration.export_determinism`: WAV de 24 bits e de 16 bits (com dither), duas vezes cada | mesmo SHA-256 nas duas de cada formato | ok |
| 3. `export.naar` em Web H.264 a 3x o tempo real ou mais com NVENC | teste `integration.export_speed` e `tools/bench.ps1`: 2 min de 1080p60 com duas trilhas, mais 2 s de cauda (7 320 quadros) | 4,1x no teste (29,8 s) e 4,05x no benchmark (30,1 s), com `h264_nvenc` e decodificação pela GPU | ok |
| 4. Abre no VLC e no player do Windows | `integration.export_player_windows` (Media Foundation) e `integration.export_player_vlc` (CI) | Media Foundation: H.264 e HEVC com 300 quadros 1920x1080, WAV, FLAC e MP3 com o áudio inteiro. ProRes e DNxHR não têm decodificador no Windows. VLC: no CI (D-089) | ok |

Medidas de cada passo do `export.naar`, para chegar aos 3x (D-085):

| Versão | Tempo | x tempo real |
|---|---|---|
| Uma thread: áudio, imagem e codificação em série | 57,1 s | 2,14x |
| Três threads (áudio, imagens, gravação) | 38,3 s | 3,18x |
| E o buffer de cada quadro reaproveitado (antes, 3 MB alocados por quadro) | 27,1 s | 4,50x |

Outras predefinições, flash+bip de 10 s: Web HEVC 4,3x (`hevc_nvenc`), Master ProRes 0,60x e Master DNxHR 0,66x (codificadores por CPU, 1080p60 4:2:2), WAV de 90x a 97x, FLAC 79x, MP3 69x. O `audio32.naar` (32 trilhas de 5 min) sai em WAV a 39,5x.

### Benchmark (seção 12)

`tools/bench.ps1` contra `docs/medicoes/etapa6.json` (bruto em `docs/medicoes/etapa7.json`, tirado da saída do script: nesta rodada, a variável do arquivo exportado apagava o JSON, corrigido no mesmo commit do benchmark).

| Métrica | Etapa 6 (19/12) | Etapa 7 (19/12) | Variação | Situação |
|---|---|---|---|---|
| Janela visível, mediana | 43,4 ms | 46,7 ms | +7,6% | ok |
| Janela utilizável, mediana | 502,7 ms | 523,6 ms | +4,2% | ok |
| RAM ao abrir | 45,5 MB | 45,8 MB | +0,7% | ok |
| CPU parado (máquina) | 0,013% | 0,0008% | −93,8% | ok; meta < 0,1% |
| RAM privada parado | 59,6 MB | 60,8 MB | +2,0% | ok |
| `naar.exe` | 2 358 272 bytes | 2 500 096 bytes | +6,0% | ok; meta < 8 MB |
| DLLs do FFmpeg | 8,2 MB | 9,4 MB | +15,8% | esperado; ver abaixo |
| `audio32.naar`: carga p99 | 3,0% | 6,0% | +100% | máquina; ver abaixo |
| `audio32.naar`: CPU do processo | 13,4% de um núcleo | 17,2% de um núcleo | +27,9% | máquina; ver abaixo |
| `audio32.naar`: RAM privada | 40,6 MB | 45,7 MB | +12,6% | máquina; ver abaixo |
| `plugins.naar`: carga p99 | 11,5% | 35,0% | +204% | máquina; ver abaixo |
| `video1080.naar`: quadros (vsyncs / perdidos / pulados) | 1 800 / 0 / 0 | 1 799 / 0 / 0 | — | ok |
| `video1080.naar`: CPU, de 6 núcleos | 0,24% | 0,87% | +0,63 ponto | ok (abaixo do piso de 1 ponto); meta 10% |
| `video4k.naar` a 1/2: CPU, de 6 núcleos | 0,68% | 0,84% | +0,16 ponto | ok |
| `audio32.naar` exportado em WAV | — | 7,65 s (39,5x) | — | novo |
| `export.naar` exportado em Web H.264 | — | 30,1 s (4,05x, NVENC) | — | novo; meta 3x |

Pioras acima de 10%:
- **DLLs do FFmpeg**: os codificadores da exportação (D-083). Continuam abaixo de 40% do limite de 25 MB.
- **`audio32.naar` e `plugins.naar`**: são da máquina, não do código. O `naar.exe` da etapa 6 (commit fbdcce8) foi compilado à parte e medido alternado com o da etapa 7, nas mesmas condições:
  - `audio32.naar` com pistas de 1 minuto, 10 s, 11 rodadas de cada: carga p99 média de 6,3% na etapa 6 e 6,5% na etapa 7; CPU média de 20,2% e 21,7% de um núcleo, com rodadas de 14% a 28% nas duas.
  - `audio32.naar` com pistas de 5 minutos, 30 s, 3 rodadas de cada: carga p99 de 10% a 12% na etapa 6 e de 8% a 12% na etapa 7; RAM de 40,3 a 49,6 MB e de 40,6 a 48,6 MB.
  - `plugins.naar`, 30 s, 3 rodadas de cada: carga p99 de 38,5% a 41,5% na etapa 6 e de 40,5% a 44,5% na etapa 7; CPU de 96% a 112% e de 105% a 118% de um núcleo; RAM de 436 MB nas duas.
- No caminho do áudio, a etapa 7 só acrescentou ao motor um teste por bloco (`tap_` da exportação, sempre nulo tocando).

### Testes (Release)

| Teste | Tempo |
|---|---|
| unit (com a janela de exportação) | 7,0 s |
| video | 45,0 s |
| integration.startup | 2,2 s |
| integration.audio_shared | 5,3 s |
| integration.audio_exclusive | 5,3 s |
| integration.audio_ks | 5,3 s |
| integration.crash_dump | 0,4 s |
| integration.recovery | 2,8 s |
| integration.recovery_video | 2,9 s |
| integration.bench_audio32 | 10,2 s |
| integration.export_sync | 39,6 s |
| integration.export_determinism | 8,1 s |
| integration.export_speed | 32,8 s |
| integration.export_player_windows | 11,2 s |
| integration.export_player_vlc | pulado (sem VLC; roda no CI) |
| plugins (com a exportação com latência) | 69,9 s |
| total | 251,5 s |

Os testes rodam também em Debug (15 de 16, o do VLC pulado, 275 s). Com a máquina carregada, o `integration.bench_audio32` em Release passou em 4 de 6 rodadas (p99 de 6% a 11%; meta < 10%). O clang-tidy com avisos como erro passa limpo nos arquivos novos e alterados, e o clang-format em todos.

## Etapa 8 — 2026-12-21

Build Release, mesma máquina de referência (Ryzen 9 5950X, 32 threads lógicas, RTX 3060 de 12 GB, monitor de 60 Hz). Durante as medições, um processo Python do usuário usava de 8 a 12 núcleos o tempo todo (D-099).

### Critérios da etapa

| Critério | Como foi medido | Resultado | Situação |
|---|---|---|---|
| 1. Plugins OFX da seção 15 (exemplos do SDK, openfx-misc, naar-ofx-test) carregam, mostram os parâmetros e renderizam no preview e na exportação | `naar_video_tests` "OFX: filtro animado, gerador e transição do naar-ofx-test no preview e na exportação" e `naar_ofx_tests` "terceiros" (D-097) | naar-ofx-test: o número do quadro e o valor automatizado lidos certos no preview e no ProRes exportado, nos três contextos. Terceiros: 24 binários, 244 plugins, 5 162 parâmetros, 244 contextos renderizados em 640x360; os 11 exigidos (4 do SDK, 7 do openfx-misc, com gerador e transição) passam. As 6 recusas são as esperadas: PIK (precisa da entrada C), o exemplo só OpenGL e o PropertyTest (D-097) | ok |
| 2. 3 camadas 1080p com opacidade + 1 efeito OFX a 30 qps ou mais | `naar_video_tests` "composição: 3 camadas 1080p…": 8 s num relógio de 60 Hz, decodificação pela GPU (D-099) | 30 qps mostrados, 0 perdido, 480 composições, na 1ª tentativa, em todas as 4 rodadas registradas depois da correção da trava (D-100), e o teste passou nas suítes completas de Release. Antes dela: de 23 a 29 qps | ok |
| 3. Proxy de 4K HEVC em segundo plano sem travar a interface | `naar_video_tests` "proxies: 4K HEVC importado…" | importar 2,2 ms; proxy MJPEG 1080p pronto em 3,2 s a 4,0 s; pior volta da interface 0,28 ms (limite de 100 ms) | ok |

Medidas do critério 2 em Release, para chegar aos 30 qps (D-100):

| Versão | qps mostrados |
|---|---|
| Uma thread por camada com efeitos, sempre no quadro do relógio | 4,3 |
| Meio float com F16C, `Flush` depois das cópias, duas pistas, sem limpar a saída inteira | de 23 a 30 (com perdas) |
| E prefetch do próximo quadro de cada pista | de 23 a 29 (com perdas) |
| E a trava do dispositivo só no `Map`/`Unmap`, leitura antecipada de 16 quadros | 30, sem perda |

### Benchmark (seção 12)

`tools/bench.ps1` contra `docs/medicoes/etapa7.json` (bruto em `docs/medicoes/etapa8.json`).

| Métrica | Etapa 7 (19/12) | Etapa 8 (21/12) | Variação | Situação |
|---|---|---|---|---|
| Janela visível, mediana | 46,7 ms | 42,6 ms | −8,8% | ok |
| Janela utilizável, mediana | 523,6 ms | 542,2 ms | +3,6% | ok |
| RAM ao abrir | 45,8 MB | 46,0 MB | +0,4% | ok |
| CPU parado (máquina) | 0,0008% | 0,0033% | +0,0025 ponto | ok; meta < 0,1% |
| RAM privada parado | 60,8 MB | 59,6 MB | −2,0% | ok |
| `naar.exe` | 2 500 096 bytes | 2 920 960 bytes | +16,8% | esperado; ver abaixo |
| DLLs do FFmpeg | 9,4 MB | 9,4 MB | 0% | ok |
| `audio32.naar`: carga p99 | 6,0% | 8,0% | +33% | máquina; ver abaixo |
| `audio32.naar`: CPU do processo | 17,2% de um núcleo | 18,1% de um núcleo | +5,5% | ok |
| `audio32.naar`: RAM privada | 45,7 MB | 40,3 MB | −11,8% | ok |
| `plugins.naar`: carga p99 | 35,0% | 39,5% | +12,9% | máquina; ver abaixo |
| `video1080.naar`: quadros (vsyncs / perdidos / pulados) | 1 799 / 0 / 0 | 1 799 / 0 / 0 | — | ok, agora com 3 camadas |
| `video1080.naar`: CPU, de 6 núcleos | 0,87% (1 camada) | 2,26% (3 camadas) | +1,39 ponto | esperado; ver abaixo; meta 10% |
| `video4k.naar` a 1/2: CPU, de 6 núcleos | 0,84% | 0,74% | −11,9% | ok |
| `audio32.naar` exportado em WAV | 7,65 s (39,5x) | 7,57 s (39,9x) | −1,0% | ok |
| `export.naar` exportado em Web H.264 | 30,1 s (4,05x) | 29,2 s (4,18x) | −3,1% | ok; meta 3x |

Pioras acima de 10%:
- **`naar.exe`**: o host OpenFX, a composição, as transições e os proxies (D-092 a D-096). Continua abaixo de 37% do limite de 8 MB.
- **`video1080.naar`**: desde esta etapa o projeto tem três trilhas sobrepostas com opacidade (D-101), com três decodificadores; antes tinha uma. Por camada, 0,75% de 6 núcleos, abaixo dos 0,87% da camada única da etapa 7. A RAM privada (2 723 MB, antes 2 299 MB) é quase toda o cache de quadros, que fica no orçamento de 2 041 MB.
- **`audio32.naar` e `plugins.naar`, carga p99**: são da máquina. Nenhum arquivo do caminho do áudio mudou nesta etapa (`src/audio`, `src/platform`, `src/sandbox`); em `src/plugins` só entrou o valor `Ofx` na lista de formatos, que o áudio não abre. Os dois ficam dentro das faixas medidas na etapa 7 com o mesmo tipo de carga: de 8% a 12% no `audio32.naar` e de 38,5% a 44,5% no `plugins.naar`.

### Testes (Release)

| Teste | Tempo |
|---|---|
| unit (com o formato 5 do projeto e as curvas) | 7,8 s |
| video (com a composição, o OFX e os proxies) | 71,2 s |
| ofx (host, naar-ofx-test e terceiros) | 7,8 s |
| integration.startup | 2,2 s |
| integration.audio_shared | 5,4 s |
| integration.audio_exclusive | 5,2 s |
| integration.audio_ks | 5,2 s |
| integration.crash_dump | 0,3 s |
| integration.recovery | 2,7 s |
| integration.recovery_video | 2,9 s |
| integration.bench_audio32 | 10,2 s |
| integration.export_sync | 39,7 s |
| integration.export_determinism | 7,8 s |
| integration.export_speed | 32,9 s |
| integration.export_player_windows | 10,6 s |
| integration.export_player_vlc | pulado (sem VLC; roda no CI) |
| plugins (com o naar-scan descrevendo OFX) | 77,7 s |
| total | 289,7 s |

Os testes rodam também em Debug (16 de 17, o do VLC pulado, 349 s). O clang-tidy com avisos como erro passa limpo nos arquivos novos e alterados, e o clang-format em todos.

## Etapa 9 — 2026-12-22

Build Release, mesma máquina de referência (Ryzen 9 5950X, 32 threads lógicas, RTX 3060 de 12 GB, monitor de 60 Hz), com o mesmo processo Python do usuário usando de 8 a 12 núcleos (D-099).

### Critérios da etapa

| Critério | Como foi medido | Resultado | Situação |
|---|---|---|---|
| 1. Cada item entregue tem teste de integração próprio | Um ou mais casos por item, listados no [roteiro](ROTEIRO_MANUAL.md#etapa-9--ofx-por-gpu-overlays-e-isolado-lv2-expressão-por-nota-ponte-de-32-bits) | OFX por GPU (D-102), contexto geral (D-103), overlays (D-104), OFX isolado (D-105), Note Expression e modulação polifônica (D-106), a ponte de 32 bits (D-107) e o LV2 pelo lilv (D-108): todos com casos em `ofx`, `video`, `plugins` e `unit` | ok |
| 2. Nenhuma métrica da seção 12 piora mais que 10% | `tools/bench.ps1` contra a etapa 8 | Uma passou de 10% (a RAM do `audio32.naar`); é variação entre rodadas, explicada abaixo | ok |

A ponte de 32 bits toca os plugins de teste compilados para x86 com o mesmo som dos de 64 bits: diferença 0 em todas as amostras, no VST3 e no CLAP.

O LV2 (D-108) toca o pacote de teste no processo e no `naar-plughost.exe` com o mesmo som, aplica a mudança de parâmetro na amostra certa dentro do bloco e informa a latência da porta `lv2:latency`. O lilv e as bibliotecas dele ficam na `naar-lilv.dll` (179 712 bytes, Release), carregada só quando um plugin LV2 é usado. Ligadas direto, elas levariam o `naar.exe` a 3 296 256 bytes, +12,8% sobre a etapa 8. Com a DLL, o `naar.exe` fica em 3 142 144 bytes (+7,6% sobre a etapa 8, +2,6% sobre a medição da manhã, que não tinha o LV2).

### Benchmark (seção 12)

`tools/bench.ps1` contra `docs/medicoes/etapa8.json` (bruto em `docs/medicoes/etapa9.json`).

| Métrica | Etapa 8 (21/12) | Etapa 9 (22/12) | Variação | Situação |
|---|---|---|---|---|
| Janela visível, mediana | 42,6 ms | 44,1 ms | +3,5% | ok |
| Janela utilizável, mediana | 542,2 ms | 548,1 ms | +1,1% | ok |
| RAM ao abrir | 46,0 MB | 47,2 MB | +2,6% | ok |
| CPU parado (máquina) | 0,0033% | 0,0057% | +0,0024 ponto | ok; meta < 0,1% |
| RAM privada parado | 59,6 MB | 61,5 MB | +3,2% | ok |
| `naar.exe` | 2 920 960 bytes | 3 061 248 bytes | +4,8% | ok |
| DLLs do FFmpeg | 9,4 MB | 9,4 MB | 0% | ok |
| `audio32.naar`: carga p99 | 8,0% | 4,5% | −43,8% | ok |
| `audio32.naar`: CPU do processo | 18,1% de um núcleo | 11,2% de um núcleo | −37,9% | ok |
| `audio32.naar`: RAM privada | 40,3 MB | 46,3 MB | +14,9% | variação entre rodadas; ver abaixo |
| `plugins.naar`: carga p99 | 39,5% | 37,0% | −6,3% | ok |
| `video1080.naar`: quadros (vsyncs / perdidos / pulados) | 1 799 / 0 / 0 | 1 799 / 0 / 0 | — | ok |
| `video1080.naar`: CPU, de 6 núcleos | 2,26% | 1,85% | −18,1% | ok; meta 10% |
| `video4k.naar` a 1/2: CPU, de 6 núcleos | 0,74% | 0,77% | +4,1% | ok |
| `audio32.naar` exportado em WAV | 7,57 s (39,9x) | 7,33 s (41,2x) | −3,2% | ok |
| `export.naar` exportado em Web H.264 | 29,2 s (4,18x) | 24,8 s (4,93x) | −15,2% | ok; meta 3x |

Piora acima de 10%:
- **`audio32.naar`, RAM privada**: é variação entre rodadas do mesmo build. Na etapa 7, o mesmo projeto com o mesmo `naar.exe` mediu de 40,3 a 49,6 MB em rodadas seguidas, e as etapas 6 a 9 deram 40,6, 45,7, 40,3 e 46,3 MB. Três rodadas a mais do `audio32.naar` com o build desta etapa deram 45,7, 45,6 e 45,1 MB, dentro da mesma faixa. No caminho do áudio, só o `PluginEvent` cresceu (16 para 24 bytes, com a expressão por nota da D-106): 8 KB a mais por nó do grafo, nada perto de 6 MB.

### LV2: o mesmo bench antes e depois (A/B)

O LV2 entrou depois da medição acima. Nesse meio-tempo, os processos Python do usuário subiram para 13 a 18 núcleos ocupados, e um bench do build com LV2 contra a etapa 8 deu pioras em métricas que o LV2 não toca: o export do `export.naar` foi de 29 s para 49 a 84 s, e o `video1080.naar` perdeu quadros. Para separar a carga da máquina do efeito do LV2, o build sem LV2 (commit 8b8a839, mesmo `naar.exe` de 3 061 248 bytes medido acima, num worktree à parte) e o build com LV2 rodaram o `tools/bench.ps1` em seguida, sob a mesma carga. Bruto em `docs/medicoes/etapa9-lv2-antes.json` e `docs/medicoes/etapa9-lv2.json`; a próxima etapa compara com o `etapa9-lv2.json`.

| Métrica | Sem LV2 | Com LV2 | Variação | Situação |
|---|---|---|---|---|
| Janela visível, mediana | 45,6 ms | 43,6 ms | −4,4% | ok |
| Janela utilizável, mediana | 557,4 ms | 535,5 ms | −3,9% | ok |
| RAM ao abrir | 47,1 MB | 47,1 MB | 0% | ok |
| CPU parado (máquina) | 0,0024% | 0,0049% | +0,0025 ponto | ok; meta < 0,1% |
| RAM privada parado | 61,2 MB | 61,2 MB | 0% | ok |
| `naar.exe` | 3 061 248 bytes | 3 142 144 bytes | +2,6% | ok |
| `naar-lilv.dll` | — | 179 712 bytes | nova | ok |
| DLLs do FFmpeg | 9,4 MB | 9,4 MB | 0% | ok |
| `audio32.naar`: carga p99 | 10,5% | 11,0% | +4,8% | os dois acima da meta de 10% com a máquina ocupada |
| `audio32.naar`: CPU do processo | 17,2% de um núcleo | 17,7% de um núcleo | +3,3% | ok |
| `audio32.naar`: RAM privada | 40,8 MB | 45,7 MB | +12,0% | variação entre rodadas (a mesma da etapa 7 e da medição acima) |
| `plugins.naar`: carga p99 | 37,5% | 40,0% | +6,7% | ok |
| `video1080.naar`: CPU, de 6 núcleos | 3,30% | 3,21% | −2,7% | ok |
| `video4k.naar` a 1/2: CPU, de 6 núcleos | 1,01% | 0,98% | −3,0% | ok |
| `audio32.naar` exportado em WAV | 7,99 s | 6,09 s | −23,8% | ok |
| `export.naar` exportado em Web H.264 | 28,3 s | 28,7 s | +1,3% | ok |

O LV2 só muda o tamanho: o `naar.exe` leva o código do host (portas, átomos, estado, interface), e o lilv fica na DLL, que nenhum dos projetos de bench carrega. A carga p99 do `audio32.naar` acima de 10% aparece nos dois builds e some com a máquina livre (4,5% na medição acima); o teste `integration.bench_audio32`, que confere a mesma meta em 10 s, falhou pelo mesmo motivo nas rodadas com a máquina ocupada (p99 de 12 a 13%, nenhum bloco atrasado) e passou na de manhã.

### Testes (Release)

| Teste | Tempo |
|---|---|
| unit (com a expressão por nota, as contas de 128 bits do x86 e as versões do plughost32) | 7,5 s |
| video (com o contexto geral, os overlays e o OFX isolado) | 77,9 s |
| ofx (com a GPU, os overlays e o naar-ofxhost.exe) | 26,9 s |
| integration.startup | 2,2 s |
| integration.audio_shared | 5,4 s |
| integration.audio_exclusive | 5,3 s |
| integration.audio_ks | 5,3 s |
| integration.crash_dump | 0,3 s |
| integration.recovery | 3,0 s |
| integration.recovery_video | 2,8 s |
| integration.bench_audio32 | 10,2 s |
| integration.export_sync | 38,9 s |
| integration.export_determinism | 8,4 s |
| integration.export_speed | 31,2 s |
| integration.export_player_windows | 11,1 s |
| integration.export_player_vlc | pulado (sem VLC; roda no CI) |
| plugins (com a Note Expression, a modulação polifônica, a ponte de 32 bits e o LV2) | 91,1 s |
| total | 332,7 s |

Os testes rodam também em Debug (16 de 17, o do VLC pulado, 492 s). Os builds Release e Debug incluem o build x86 da ponte. O clang-tidy com avisos como erro passa limpo nos arquivos novos e alterados, e o clang-format em todos.

Com o LV2, os builds Release e Debug passam limpos. Em Debug, o `plugins` passa inteiro (66 de 66 casos). Numa rodada com a máquina ocupada, dois casos do `naar-plughost.exe` com VST3 e CLAP falharam e passaram ao rodar de novo, sozinhos e com a suíte inteira. Em Release, com o build final, os 16 testes passam (o do VLC pulado), inclusive o `integration.bench_audio32`, que só falhou nas rodadas com a máquina mais ocupada (ver acima).

## Etapa 10 — 2026-12-22

Build Release, mesma máquina de referência (Ryzen 9 5950X, 32 threads lógicas, RTX 3060 de 12 GB, monitor de 60 Hz). Durante as medições, o processo Python do usuário usava de 8 a 9 núcleos, e outros programas abertos (um motor de jogo, navegadores) deixavam a GPU em torno de 50% de uso.

### Critérios da etapa

| Critério | Como foi medido | Resultado | Situação |
|---|---|---|---|
| 1. Instalador abaixo de 40 MB; instala e desinstala sem deixar arquivos fora de `%LOCALAPPDATA%\NAAR` | Teste `integration.installer` (D-109) | 6 488 272 bytes (6,2 MB), com o FFmpeg, a CRT x64 e x86 e 18 licenças. Instala em `%LOCALAPPDATA%\Programs\NAAR` sem administrador; arquivos, atalho, associação do `.naar`, ícones e DLLs conferidos; o projeto abre pelo comando da associação; a desinstalação apaga a pasta, o atalho e as chaves | ok |
| 2. Metas da seção 1 cumpridas e registradas | `tools/bench.ps1` (bruto em `docs/medicoes/etapa10.json`) | Tabela abaixo | ok com a máquina livre; ver o callback e o preview |
| 3. 8 horas em loop (`plugins.naar` + `video1080.naar`) sem queda e com a RAM crescendo menos de 5% | `tools/soak.ps1` (D-112), registrado com 1 hora a pedido do usuário (bruto em `docs/medicoes/etapa10-soak.json`) | 1 hora, 5 minutos por projeto, 6 ciclos de cada (12 aberturas). Nenhuma queda de plugin, falta de disco nem NaN. RAM privada: +0,56% no pior projeto (`video1080.naar`: 2 523,6 → 2 537,7 MB entre o 2º e o 6º ciclo; `plugins.naar`: 2 940,4 → 2 927,3 MB). Vídeo: 102 669 quadros mostrados, 121 perdidos (0,12%). Uma segunda rodada, pedida para 8 horas, parou com 6,84 (abaixo) | ok, com 1 hora e com 6,84 horas; as 8 horas completas não foram medidas |

A rodada de 8 horas anterior, interrompida aos 56 minutos quando o aplicativo que a rodava fechou, ia sem queda e com +0,24%.

Depois, em 23 e 24/12/2026, uma rodada de 8 horas com 10 minutos por projeto chegou a 6,84 horas e parou porque o computador foi desligado pelo menu Iniciar (bruto em `docs/medicoes/etapa10-soak-8h.json`, com `completed=false`). Até ali: 41 aberturas, nenhuma queda de plugin, falta de disco nem NaN. RAM privada: +1,11% no pior projeto (`video1080.naar`: 2 524,7 → 2 552,6 MB entre o 2º e o 20º ciclo; `plugins.naar`: 2 935,0 → 2 961,0 MB entre o 2º e o 21º, +0,89%). Ela subiu até o 7º ciclo de cada projeto, recuou e ficou estável dali em diante, sem crescimento contínuo. Vídeo: 685 329 quadros mostrados e 13 283 perdidos (1,9%), contra 0,12% na rodada de 1 hora. O registro dessa rodada só guarda o total, não o momento de cada perda. As leituras feitas durante ela dão 0,7% até 1,6 h, 2,9% entre 1,6 e 4,8 h e 1,3% dali em diante: a perda vai e volta, não cresce com o tempo.

Em 24/12/2026, o `video1080.naar` foi medido em trechos curtos, com o registro por amostra (D-114), na mesma máquina:

| Condição | Quadros | Perdidos |
|---|---|---|
| Sem carga nossa, 1 min (CPU da máquina em 50%, por outros programas) | 3 486 | 42 (1,20%), 41 deles em duas rajadas de 13 e 28 |
| 24 processos ocupando a CPU (99%), 40 s | 2 162 | 6 (0,28%) |
| Outras três instâncias decodificando (decodificador da GPU em 99%), 40 s | 2 185 | 9 (0,41%) |
| Duas instâncias lado a lado, 3 min (CPU em 32%): leitura antecipada de 8 quadros | 10 725 | 11 (0,10%) |
| A outra, com 24 quadros | 10 338 | 10 (0,10%) |

Com a máquina calma, sobram uns 6 quadros ao abrir o projeto (a primeira chamada ao decodificador da GPU leva de 65 a 99 ms) e 1 a cada volta do loop de 40 s, o que dá o 0,12% da rodada de 1 hora. CPU cheia, decodificador cheio e leitura antecipada maior não explicam o 1,9%: nenhum chegou perto dele. A diferença vem de rajadas curtas como as da primeira linha. A origem delas não foi identificada, porque não se repetiram com a cronometragem ligada.

A memória privada do soak inclui as alocações do Direct3D do vídeo (o cache de quadros de 2 GB, como no `video1080_ram_private_mb` do bench). Ela fica no processo depois do primeiro projeto com vídeo, por isso o `plugins.naar` aparece com 2,9 GB no soak e 437 MB no bench, que abre um projeto por processo. O conjunto de trabalho ficou entre 110 e 210 MB.

### Metas da seção 1

| Métrica | Meta | Medido | Situação |
|---|---|---|---|
| Instalador | menor que 40 MB, com FFmpeg | 6,2 MB (6 488 272 bytes), com as 5 DLLs do FFmpeg | ok |
| Abertura até a janela utilizável, projeto vazio | menor que 1 s | 531 ms, mediana de 10 aberturas | ok |
| CPU parado, projeto aberto | menor que 0,5% | 0,0024% da máquina (0,078% de um núcleo), 60 s | ok |
| RAM, projeto vazio | menor que 150 MB | 47,2 MB ao abrir; 61,1 MB de memória privada parado | ok |
| Callback de áudio, 32 trilhas, bloco 128 | menor que 10% | p99 de 15% com a máquina ocupada; 4,5% com a máquina livre (etapa 9, 22/12 de manhã). O build da etapa 9, medido junto, deu os mesmos 13,5 a 14,5% (A/B abaixo). O teste `integration.bench_audio32` passa | ok com a máquina livre |
| Preview 1080p H.264 | 60 qps sem queda, decodificação por hardware | 1 796 quadros mostrados, 0 perdidos, 3 pulados, 3 decodificadores de hardware. Em 3 rodadas alternadas de cada build, os dois tiveram uma rodada com perdas (etapa 9: 19; etapa 10: 24) e duas com 0; com a máquina livre, 0 (etapa 9) | ok com a máquina livre |

### Benchmark (seção 12)

`tools/bench.ps1` contra `docs/medicoes/etapa9-lv2.json` (bruto em `docs/medicoes/etapa10.json`).

| Métrica | Etapa 9 (22/12) | Etapa 10 (22/12) | Variação | Situação |
|---|---|---|---|---|
| Janela visível, mediana | 43,6 ms | 48,0 ms | +10,1% | ok no A/B (abaixo) |
| Janela utilizável, mediana | 535,5 ms | 531,0 ms | −0,8% | ok |
| RAM ao abrir | 47,1 MB | 47,2 MB | +0,2% | ok |
| CPU parado (máquina) | 0,0049% | 0,0024% | −0,0025 ponto | ok |
| RAM privada parado | 61,2 MB | 61,1 MB | −0,2% | ok |
| `naar.exe` | 3 142 144 bytes | 3 265 536 bytes | +3,9% | ok (os ícones, D-110) |
| DLLs do FFmpeg | 9,4 MB | 9,4 MB | 0% | ok |
| `audio32.naar`: carga p99 | 11,0% | 15,0% | +36,4% | carga da máquina; o A/B dá o mesmo nos dois builds |
| `audio32.naar`: CPU do processo | 17,7% de um núcleo | 18,1% de um núcleo | +1,7% | ok |
| `audio32.naar`: RAM privada | 45,7 MB | 47,7 MB | +4,4% | ok |
| `plugins.naar`: carga p99 | 40,0% | 41,0% | +2,5% | ok |
| `video1080.naar`: CPU, de 6 núcleos | 3,21% | 2,75% | −14,3% | ok |
| `video4k.naar` a 1/2: CPU, de 6 núcleos | 0,98% | 1,01% | +3,1% | ok |
| `audio32.naar` exportado em WAV | 6,09 s | 7,72 s | +26,8% | carga da máquina; ver o A/B |
| `export.naar` exportado em Web H.264 | 28,7 s | 81,6 s | +184,5% | GPU ocupada por outros programas; ver o A/B |

Nada desta etapa passa pelo caminho do áudio, do vídeo ou da exportação: ela muda a versão, os ícones, a pasta da ponte de 32 bits e acrescenta o `--soak-project`, que o bench não usa. As pioras acima de 10% vêm da carga da máquina, que mudou muito entre rodadas: duas rodadas seguidas do mesmo build deram a janela em 65 e 356 ms, e a exportação Web H.264 em 82 e 70 s, contra 34 s no A/B e 43 s no teste `integration.export_speed`, que passou (acima de 3x) logo antes. Para separar o código da máquina, o build da etapa 9 (35de482) foi compilado numa pasta temporária e medido alternado com o desta etapa.

### A/B: etapa 9 e etapa 10 alternadas, na mesma hora

Duas rodadas completas do `tools/bench.ps1` de cada build, alternadas (9, 10, 9, 10), com os ícones ainda em PNG; depois, com os ícones finais, 15 aberturas alternadas de cada um, 3 rodadas alternadas do `video1080.naar` e 3 da exportação Web H.264.

| Métrica | Etapa 9 | Etapa 10 | Situação |
|---|---|---|---|
| Janela visível, mediana (15 aberturas alternadas, ícones finais) | 51,9 ms | 47,9 ms | ok |
| Janela utilizável, mediana (as mesmas 15) | 598,8 ms | 560,6 ms | ok |
| `audio32.naar`: carga p99 (2 rodadas) | 14,5% e 13,5% | 15,0% e 14,5% | igual |
| `video1080.naar`: quadros perdidos (3 rodadas) | 0, 19, 0 | 24, 0, 0 | igual |
| `export.naar` em Web H.264 (3 rodadas) | 63,1 s, 39,1 s, 37,3 s | 45,4 s, 40,0 s, 38,5 s | igual |
| `audio32.naar` em WAV (2 rodadas) | 7,91 s e 7,57 s | 5,72 s e 9,18 s | igual |

Com os ícones em PNG, a janela aparecia uns 10 ms depois da etapa 9 nas duas rodadas (64 e 61 ms contra 57 e 47 ms): o Windows decodificava o PNG de 32 pixels ao criar a janela. Os ícones passaram a bitmap até 64 pixels (D-110), e a diferença sumiu.

### Comparação com outros programas (seção 12, D-113)

`tools/comparar.ps1` (bruto em `docs/medicoes/etapa10-comparacao.json`): cada programa aberto 4 vezes, a primeira descartada (aquece o disco), sem projeto; mediana das outras 3. RAM e CPU são da árvore de processos de cada um, parado por 30 s depois de assentar. Mesma máquina, mesma hora, com a mesma carga de fundo.

| Programa | Versão | Primeira janela | Assentado (CPU < 2% de um núcleo) | RAM privada | CPU parado | Instalação |
|---|---|---|---|---|---|---|
| NAAR DAW | 1.0.0 | 0,37 s | 2,6 s | 62,1 MB | 0,10% de um núcleo | 15,6 MB (instalador de 6,2 MB) |
| Audacity | 3.7.8 | 1,11 s | não assenta (fica entre 3 e 8% de um núcleo parado) | 35,3 MB | 6,2% de um núcleo | 91,5 MB |
| DaVinci Resolve | 21.0.3.7 | 10,4 s (de 3,5 a 46 s) | 85 s em 1 de 3 aberturas; nas outras, não assenta em 90 s | 2 763,5 MB | 12,3% de um núcleo | 5 079 MB |

- O conjunto de trabalho não entra na tabela: ele variou de 3,7 a 80 MB entre aberturas do mesmo Audacity, e de 4,4 a 1 875 MB no Resolve. O Windows costuma aparar o de janelas minimizadas, o que explicaria a variação, mas isso não foi conferido. A memória privada do Audacity ficou estável (35,1 a 36,3 MB); a do Resolve deu 586 MB na abertura mais lenta e 2 764 e 2 772 MB nas outras duas.
- O Audacity é só de áudio e o Resolve é de vídeo com áudio (Fairlight); o NAAR fica entre os dois em escopo, abre 3 vezes mais rápido que o Audacity e quase 30 vezes mais rápido que o Resolve, e parado gasta 60 vezes menos CPU que o Audacity e 120 vezes menos que o Resolve. O Audacity usa menos memória privada (35 MB contra 62 MB): o NAAR já abre o dispositivo de vídeo (D3D11) e o ImGui.
- O Ableton Live não está instalado nesta máquina, e nenhum outro programa foi baixado para a comparação.
- Na primeira tentativa, as janelas do Audacity e do Resolve foram fechadas à mão no meio da medição. O script passou a descartar e contar as aberturas em que o programa fecha antes do fim (nenhuma na rodada registrada).

### Testes (Release)

| Teste | Tempo |
|---|---|
| unit | 9,1 s |
| video | 86,1 s |
| ofx | 10,7 s |
| integration.startup | 3,6 s |
| integration.audio_shared | 5,5 s |
| integration.audio_exclusive | 5,4 s |
| integration.audio_ks | 5,4 s |
| integration.crash_dump | 0,4 s |
| integration.recovery | 3,5 s |
| integration.recovery_video | 3,3 s |
| integration.bench_audio32 | 10,4 s |
| integration.export_sync | 59,2 s |
| integration.export_determinism | 11,2 s |
| integration.export_speed | 43,1 s |
| integration.export_player_windows | 18,0 s |
| integration.export_player_vlc | pulado (sem VLC; roda no CI) |
| integration.soak (novo, 2 minutos) | 110,9 s |
| integration.installer (novo) | 20,6 s |
| plugins | 101,1 s |

Na rodada da suíte inteira, com o soak de 8 horas e a comparação rodando ao mesmo tempo, o `integration.export_speed` (2,9x, meta 3x) e dois casos do `plugins` falharam; os dois passaram sozinhos, sem o soak (export a mais de 3x; `plugins` 66 de 66). Em Debug, os 18 testes passam (o do VLC e o do instalador pulados: o instalador só sai do Release), e o `integration.soak` também. Os builds Release e Debug passam limpos, e o lint completo (clang-format e clang-tidy) também.
