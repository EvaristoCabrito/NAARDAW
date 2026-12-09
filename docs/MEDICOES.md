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
