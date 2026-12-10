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