# Roteiro de teste manual

Fazer ao fim de cada etapa, com o build Release. Marcar cada item e anotar o que falhar.

## Etapa 0 — Fundação

### Janela e redesenho

- [ ] `naar.exe` abre uma janela escura com o título "NAAR", com barra de menu (Arquivo, Exibir) e área vazia de acoplamento.
- [ ] Ctrl+Shift+P abre e fecha o painel "Desempenho". Exibir > Painel de desempenho faz o mesmo.
- [ ] O painel pode ser arrastado e acoplado nas bordas da janela. Ao fechar e reabrir o programa, a posição é mantida (`%LOCALAPPDATA%\NAAR\interface.ini`).
- [ ] Redimensionar a janela pela borda redesenha sem tremer nem mostrar lixo.
- [ ] Minimizar e restaurar volta a desenhar normalmente.
- [ ] Arquivo > Sair e Alt+F4 fecham o programa.

### CPU parado (critério da etapa 0)

1. Abra o Process Explorer (coluna CPU, que já mostra 2 casas decimais).
2. Abra `naar.exe` e não toque no mouse nem no teclado.
3. Observe a linha do `naar.exe` por 60 s.

- [ ] CPU abaixo de 0,1% durante os 60 s (normalmente aparece vazia ou "< 0.01").
- [ ] Com o painel de desempenho aberto, o valor sobe um pouco (atualização a cada 500 ms). Fechando o painel, volta ao valor anterior.

### DPI por monitor

- [ ] Com dois monitores de escala diferente (ex.: 100% e 150%), arrastar a janela de um para o outro reescala texto e espaçamentos sem reiniciar.
- [ ] Mudar a escala do Windows (Configurações > Tela) com o programa aberto reescala a interface.

### Perda do dispositivo gráfico

Precisa do Windows SDK (dxcap) ou de trocar o driver de vídeo com o programa aberto.

- [ ] `dxcap -forcetdr` com o NAAR aberto: a janela volta a desenhar e o log registra "Dispositivo D3D11 perdido; recriando".

### Falhas e logs

- [ ] `naar.exe --test-crash` termina e cria um `.dmp` em `%LOCALAPPDATA%\NAAR\crashes`.
- [ ] `%LOCALAPPDATA%\NAAR\logs\naar.log` tem as linhas de abertura com os tempos de cada fase.

## Etapa 1 — Áudio e VST3

Antes: `./tools/install_test_plugins.ps1 -Install` (D-028). Ele instala Surge XT, Airwindows Consolidated e Odin 2 e abre as páginas de Vital, TDR Nova, Valhalla Supermassive e MFreeFXBundle, que se instalam à mão na pasta VST3 padrão.

### Varredura e navegador

- [ ] Primeira abertura depois da instalação: a janela "Plugins" mostra "Varrendo N de M" e o programa continua usável durante a varredura.
- [ ] Ao fim, todos os plugins da lista aparecem. A busca filtra por nome, fabricante e categoria (ex.: "synth", "airwindows", "reverb").
- [ ] Fechar e abrir o programa: a lista aparece na hora, sem "Varrendo" (a segunda abertura não varre).
- [ ] Se algum plugin aparecer em "Lista de bloqueio e falhas", anotar o motivo. "Tentar de novo" varre só ele.

### Parte automática (sem ninguém na frente da tela)

Com os pacotes na variável de ambiente, o teste "terceiros" abre e fecha o editor de cada classe três vezes (fora da tela) e processa 2 s: notas nos instrumentos, ruído nos efeitos. Ele confere que não sai NaN, que o plugin não cai e que um parâmetro mudado chega a outra instância pelo estado salvo (D-049):

```powershell
$env:NAAR_THIRD_PARTY_VST3 = "$env:LOCALAPPDATA\NAAR\VST3-teste\Surge XT.vst3;$env:LOCALAPPDATA\NAAR\VST3-teste\Surge XT Effects.vst3;$env:LOCALAPPDATA\NAAR\VST3-teste\Airwindows Consolidated.vst3;C:\Program Files\Common Files\VST3\Odin2.vst3"
build\msvc\tests\plugins\Release\naar_plugin_tests.exe -tc="terceiros*"
```

`naar.exe --measure-audio 20 --audio-mode exclusive --audio-block 128 --audio-plugin <pacote.vst3>` toca o plugin numa trilha por 20 s, com arpejo e varredura de parâmetro. O resultado grava falhas, sobrecargas e carga máxima.

O que só uma pessoa confere (ouvir o som mudar pelo editor, o tamanho na tela) está abaixo.

### Para cada plugin: Surge XT, Airwindows Consolidated, Odin 2, Vital, TDR Nova, Valhalla Supermassive e um do MFreeFXBundle

1. Navegador > Plugins, dois cliques no plugin. Ele entra como insert da trilha selecionada (ou de uma trilha nova), e o áudio liga sozinho.
2. Instrumentos: ligar "Teclado musical" na barra de transporte (Ctrl+K) e tocar com A S D F G H J K. Efeitos: arrastar um arquivo de áudio para a trilha (por exemplo um da mídia de teste: `naar-gen-media conjunto <pasta>`) e tocar (Espaço).
3. Abrir o editor: dois cliques no insert no Inspetor, ou clique no botão do insert no Mixer.

- [ ] O editor abre numa janela própria, que fica à frente da janela principal e minimiza junto com ela.
- [ ] Mexer num controle do editor muda o som na hora.
- [ ] Editores redimensionáveis (Surge XT, Vital, TDR Nova): arrastar a borda redimensiona sem tremer e respeita o tamanho mínimo; o botão de zoom do próprio plugin muda o tamanho da janela.
- [ ] Monitor com escala de 150% ou mais: o editor aparece no tamanho certo, sem texto borrado nem cortado.
- [ ] Mudar vários controles, Ctrl+S, fechar o NAAR e abrir o projeto: o som e o editor voltam ao que estavam.
- [ ] Desligar o insert (menu do botão no Mixer > Desligar): o som volta ao original. Ligar: volta o efeito.
- [ ] TDR Nova em fase linear: a latência do insert no Inspetor muda de 0 para o valor do modo, e o log registra "preparado de novo".
- [ ] Fechar o editor pelo X e abrir de novo funciona várias vezes seguidas.

### Teclado do computador

- [ ] Com "Teclado musical" ligado, as 17 teclas tocam notas; segurar várias faz acordes; soltar para a nota. Desligado, as letras voltam a ser atalhos (S corta, M muda...).
- [ ] Z/X mudam a oitava e C/V a velocidade (a oitava aparece na barra de transporte).
- [ ] Segurar uma nota e trocar de janela (Alt+Tab): a nota para.
- [ ] Digitando na busca de plugins, as letras não tocam notas.

### Áudio

- [ ] Janela "Áudio": trocar entre Compartilhado e Exclusivo, taxa e bloco, "Aplicar". O som continua, e a linha de estado mostra o formato e a latência novos. Fechar e abrir o programa mantém a escolha.
- [ ] Exclusivo com bloco 128 e um plugin pesado (Vital): 10 minutos tocando sem estalos. A linha "falhas" continua em 0.
- [ ] Com o áudio tocando, desconectar o fone USB ou trocar o dispositivo padrão do Windows: o programa não cai, e o áudio volta no dispositivo novo (a troca completa é da etapa 3).
- [ ] Painel de desempenho (Ctrl+Shift+P): a seção "Áudio" mostra dispositivo, período, carga e falhas.

### CPU com áudio parado

- [ ] Sem plugin carregado e com o áudio desligado, o Process Explorer mostra o `naar.exe` abaixo de 0,1% por 60 s, como na etapa 0.
## Etapa 3 — Dispositivos e MIDI externo

Nesta etapa não há teste à mão: o que dava para automatizar virou teste ou script, e o resto está registrado como não verificado, com o motivo.

### Automatizado

- Critério 1 (desconectar e reconectar): teste `unit`, casos "dispositivo:" (D-055). O dispositivo falso some tocando, falha na volta, reaparece, para de chamar o callback e muda de formato. Confere o transporte parado, a espera, a reabertura e a reprodução continuando.
- Critério 2 (64 amostras por 10 minutos): `tools/medir_livre.ps1 -Exe build/msvc/src/Release/naar.exe -Out criterio2.json` espera a máquina livre e mede o `plugins.naar` no Kernel Streaming (D-060). O resultado vai para `docs/MEDICOES.md`.
- Critério 3 (MIDI com latência de um bloco): teste `plugins`, casos "MIDI externo:" (D-051), amostra por amostra.
- Kernel Streaming abrindo e tocando: teste `integration.audio_ks` (D-057).
- Controladores MIDI no projeto (salvar, abrir, desfazer): teste `unit`, formato 2 (D-052).

### Não verificado (falta hardware nesta máquina)

- Puxar o cabo de uma interface USB tocando e reconectar. Não há interface USB ligada. Desligar a placa pelo Windows não serve de substituto (D-060).
- Pedido de remoção do Windows no Kernel Streaming (D-060): mesmo motivo.
- Teclado MIDI de verdade: notas, pitch bend, pressão, entrada que some e volta, e o aprender com um botão físico. Não há teclado ligado. O caminho do motor está nos testes; a leitura do WinMM, não.
- Fase 7 (comparar com o ASIO na mesma interface) e fase 8 (interfaces de vários fabricantes): faltam a interface e um programa com ASIO.

## Etapa 4 — CLAP, VST2 e isolamento

Também sem teste à mão. Os plugins de terceiros vêm de `./tools/install_test_plugins.ps1 -Install -ZipsOnly`, que extrai os `.vst3` e os `.clap` dos zips oficiais do Surge XT e do Airwindows Consolidated. O Odin 2 já instala o `.clap` em `%CommonProgramFiles%\CLAP`.

### Automatizado

- Critério 1 (CLAP de terceiros): teste "terceiros: CLAP" e, com cada plugin isolado, "terceiros: os mesmos VST3 e CLAP isolados". Cada um carrega, abre o editor, processa, muda um parâmetro e leva o estado para outra instância:

```powershell
$env:NAAR_THIRD_PARTY_CLAP = "$env:LOCALAPPDATA\NAAR\CLAP-teste\Surge XT.clap;$env:LOCALAPPDATA\NAAR\CLAP-teste\Surge XT Effects.clap;$env:LOCALAPPDATA\NAAR\CLAP-teste\Airwindows Consolidated.clap;C:\Program Files\Common Files\CLAP\Odin2.clap"
build\msvc\tests\plugins\Release\naar_plugin_tests.exe -tc="terceiros*"
```

- Host CLAP com os plugins de teste do repositório: teste `plugins`, casos "CLAP:" (D-061).
- Critério 2 (plugin travado isolado): teste `plugins`, casos "critério 2". Tocando, o bloco nunca espera mais que 2 blocos, a outra trilha não muda nenhuma amostra, e o slot cai em 1 s. Exportando, só a trilha do plugin fica muda depois de travar. Também os casos "isolado:" (queda no plughost, processo que fecha) e "sessão:" ("Isolado", "plugin caiu", Recarregar, desfazer, lista de bloqueio) (D-063).
- Critério 3 (custo): teste `plugins`, caso "critério 3", com os blocos no ritmo do tempo real. Os números vão para `docs/MEDICOES.md`.
- Editor isolado em janela do plughost com a janela do NAAR como dona: teste "isolado: editor em janela própria".

## Etapa 5 — Gravação, MIDI e automação

Também sem teste à mão. Tudo roda nos testes `unit` e `plugins`; a gravação usa um cabo de loopback simulado, sem dispositivo.

### Automatizado

- Critério 1 (loopback com no máximo 1 amostra de atraso): teste `plugins`, caso "critério 1". O sinal sai, volta pelo cabo simulado 777 amostras depois, com ida e volta informada de 740, PDC de 1000 amostras, calibração, latência mudando no meio e 5 callbacks sem entrada. Cada clique gravado cai na amostra exata (D-069).
- Critério 1 no dispositivo de verdade, pelo loopback do WASAPI compartilhado (D-069):

```powershell
$env:NAAR_HARDWARE_TESTS = "1"
build\msvc\tests\plugins\Release\naar_plugin_tests.exe -tc="loopback real*"
```

- Critério 2 (16 trilhas, 30 min, sem falha de disco): teste `plugins`, caso "critério 2: 16 trilhas". No CI roda 60 s a 8 vezes a velocidade. Os 30 minutos em tempo real (D-072), que escrevem uns 22 GB na pasta temporária:

```powershell
$env:NAAR_RECORD_SECONDS = "1800"
$env:NAAR_RECORD_SPEED = "1"
build\msvc\tests\plugins\Release\naar_plugin_tests.exe -sf="*record_test*" -tc="*16 trilhas*"
```

- Critério 3 (andamento mudando mantém o MIDI nos compassos): teste `unit`, caso "critério 3: mudança de andamento no meio do projeto", e teste `plugins`, caso "critério 3, no motor" (D-066).
- Gravação pela interface (armar, entrada, desfazer "Gravar", pasta `gravacoes`), monitoração e WAV/RF64: teste `plugins`, casos "gravação" e "monitoração".
- Gravação MIDI e automação Escrever, Toque e Trava (fader, pan e editor do plugin, no processo e isolado): teste `plugins`, arquivo `automation_record_test.cpp` (D-071).
- Editor de notas e régua de andamento: teste `unit`, casos com o ImGui sem tela.

## Etapa 6 — Vídeo: importação, preview e sincronia

Também sem teste à mão. A mídia é gerada pelo `naar-gen-media` (D-075); os testes de vídeo ficam no `naar_video_tests` (teste `video`).

### Automatizado

- Critério 1 (sem quadros perdidos): teste `video`, casos "1080p60 toca sem quadros perdidos" e "4K a 1/2 de qualidade", e o `tools/bench.ps1` com `video1080.naar` e `video4k.naar` (`--quality 1`). As perdas só são exigidas com decodificação pela GPU (D-080).
- Critério 2 (imagem e som no máximo 1 quadro fora): teste `video`, caso "imagem e som no máximo 1 quadro fora, pela sessão", em 60, 29,97, 23,976 e 25 qps.
- Critério 3 (quadro exato em menos de 150 ms): teste `video`, caso "busca em qualquer ponto", 40 buscas ao acaso num H.264 1080p com GOP de 1 s.
- Critério 4 (CPU abaixo de 10% em 6 núcleos): teste `video`, caso do 1080p60, e o campo `process_cpu_percent_6_cores` do `--bench video1080.naar`.
- Janela de verdade com vídeo (importar, clips vinculados, preview, miniatura, queda e recuperação): teste `integration.recovery_video`.
- Clips vinculados, trilhas de vídeo, formato 4: teste `unit`, casos "etapa 6".
- A condição do CI (sem GPU) repete-se assim:

```powershell
$env:NAAR_TESTE_VIDEO_SOFTWARE = "1"
build\msvc\tests\Release\naar_video_tests.exe
```
## Etapa 7 — Exportação

Também sem teste à mão. Os arquivos são exportados pela linha de comando (`naar.exe --export`, D-090), pela mesma sessão que a janela usa.

### Automatizado

- Critério 1 (flash+bip exportado com desvio zero): teste `integration.export_sync`, com o `tools/check_sync.py` em ProRes, num trecho, a 30 qps e em Web H.264, e pela leitura do Media Foundation (D-088, D-089).
- Critério 2 (duas exportações de `audio32.naar` idênticas bit a bit): teste `integration.export_determinism`, WAV de 24 e de 16 bits.
- Critério 3 (`export.naar` a 3x o tempo real ou mais com NVENC): teste `integration.export_speed`, em Release; pulado sem NVENC.
- Critério 4 (abre no VLC e no player do Windows): testes `integration.export_player_windows` (Media Foundation: H.264, HEVC, WAV, FLAC, MP3) e `integration.export_player_vlc` (todas as predefinições; roda no CI, que instala o VLC).
- Compensação de latência no arquivo e nos stems: teste `plugins`, caso "exportação: plugin de 1000 amostras de latência".
- Janela de exportação num ImGui sem tela: Enter exporta, o progresso abre e fecha com o resultado, e editar e desfazer ficam bloqueados até o fim (teste `unit`, caso "janela de exportação").

### Não verificado

- O seletor de arquivo do Windows ("Escolher...") e as ações de "Ao terminar" (abrir a pasta no Explorer ou tocar no player padrão) abrem janelas de outros programas e não têm teste.
- AMF e QSV: a máquina de desenvolvimento só tem NVIDIA. A escolha e as opções desses codificadores seguem as do NVENC (D-083).

## Etapa 8 — Composição, proxies e OpenFX

Também sem teste à mão.

### Automatizado

- Critério 1 (os plugins OFX da seção 15 carregam, mostram os parâmetros e renderizam no preview e na exportação):
  - teste `video`, caso "OFX: filtro animado, gerador e transição do naar-ofx-test no preview e na exportação". Numa sessão de verdade, o filtro tem o valor animado por uma faixa do clip, e o número do quadro e o valor desenhados são lidos no preview e no ProRes exportado;
  - teste `ofx`, caso "terceiros": os exemplos do SDK e o openfx-misc (`tools/install_test_plugins.ps1 -Ofx`, D-097), cada plugin em cada contexto;
  - teste `plugins`, caso "varredura: OFX com Describe no naar-scan".
- Critério 2 (três camadas 1080p com opacidade e um efeito OFX a 30 qps): teste `video`, caso "composição: 3 camadas 1080p", em Release com decodificação pela GPU (D-099, D-100).
- Critério 3 (proxy de um 4K HEVC em segundo plano sem travar a interface): teste `video`, caso "proxies: 4K HEVC importado". Pulado onde não há codificador HEVC de hardware, como no CI (D-098); o caso "proxies: MJPEG em 1/2" roda em toda parte.
- Composição nos pixels (opacidade, misturas, posição, escala, rotação, recorte, dissolver e fade para preto): teste `video`, caso "composição: opacidade, misturas...".
- Projeto no formato 5 (propriedades de vídeo, efeitos, transições, geradores, faixas de clip): teste `unit`, casos "vídeo (etapa 8)".

### Não verificado

- O inspetor de vídeo e o editor de parâmetros OFX são desenhados pela janela (o `integration.recovery_video` a abre com vídeo), mas os controles de cada tipo de parâmetro não têm teste de clique.
- Plugins OFX com interface própria (overlay), OpenGL, CUDA ou contexto General: ficam para a etapa 9 ou não são suportados (D-094, D-097).


## Etapa 9 — OFX por GPU, overlays e isolado; LV2; expressão por nota; ponte de 32 bits

Também sem teste à mão. Cada item entregue tem o seu teste de integração.

### Automatizado

- Renderização OFX por GPU (D-102): teste `ofx`, caso "GPU: o exemplo OpenGL do SDK e o Shadertoy renderizam por OpenGL". Pulado onde não há OpenGL 3.0, como no CI.
- OFX no contexto geral (D-103): teste `ofx`, caso "OFX: contexto geral na cadeia"; teste `video`, caso "OFX (etapa 9): contexto geral com a máscara de outra trilha no preview e na exportação".
- Overlays OFX (D-104): teste `ofx`, casos "OFX: overlay do naar-ofx-test" e "terceiros: os overlays do openfx-misc"; teste `video`, caso "overlay OFX: o quadrado do filtro aparece no preview e o mouse o arrasta".
- OFX isolado (D-105): teste `ofx`, casos "OFX isolado: os quatro contextos renderizam no naar-ofxhost.exe igual ao NAAR", "OFX isolado: o editor e o overlay" e "OFX isolado: o plugin que cai ou trava leva só o efeito"; teste `video`, caso "OFX isolado (etapa 9): o efeito que cai no naar-ofxhost.exe falha só a camada"; teste `unit`, caso "vídeo (etapa 9): efeito, gerador e transição isolados".
- Note Expression do VST3 e modulação polifônica do CLAP (D-106): teste `plugins`, casos "Note Expression (etapa 9)", "modulação polifônica (etapa 9)" e "gravação MPE (etapa 9)"; teste `unit`, casos "expressão por nota e modulação polifônica (etapa 9)" e "editor de notas com o mouse (etapa 9)".
- LV2 (D-108): teste `plugins`, casos "LV2 (etapa 9)", com o pacote de teste `naar-lv2-test.lv2` (`tests/plugins/lv2`): varredura pelo `naar-scan.exe` (inclusive numa pasta com acento, e o plugin que exige um recurso desconhecido fica de fora); parâmetros, latência e mudança de parâmetro no meio do bloco na amostra certa; MIDI e `time:Position` por átomos; estado das portas e do `state:interface`; troca de taxa com o mesmo estado; a interface `ui:WindowsUI` numa janela escondida (valores nos dois sentidos, idle e tamanho); o editor genérico com o mouse (ImGui sem janela); erro claro para recurso que falta; a queda que só marca o plugin; o mesmo som no `naar-plughost.exe`; e o instrumento tocando um clip MIDI pelo motor. Teste `unit`, caso "settings: ida e volta pelo JSON" (as pastas LV2).
- Ponte de 32 bits (D-107): teste `plugins`, caso "ponte de 32 bits (etapa 9)": varredura pelo `naar-scan32.exe`, som igual ao do plugin de 64 bits no `naar-plughost32.exe`, isolamento travado e queda na sessão; teste `unit`, casos "time (etapa 9)" (as contas de 128 bits do x86) e "versão (etapa 9)".

### Não verificado

- Plugins de 32 bits comerciais: o teste usa os plugins de teste do repositório, compilados para x86.
- Os overlays e o OpenGL não rodam no CI (sem OpenGL); rodam na máquina de desenvolvimento.
- Plugins LV2 de terceiros: o teste usa o pacote de teste do repositório. Interfaces LV2 de outros toolkits (Gtk, Qt) não abrem; esses plugins usam o editor genérico (D-108).
- A janela do editor genérico no inspetor (abrir com dois cliques, fechar, slot removido) não tem teste de clique; o desenho dos controles e a edição com o mouse têm.

## Etapa 10 — Versão 1.0

Também sem teste à mão.

### Automatizado

- Critério 1 (instalador abaixo de 40 MB, instala e desinstala sem deixar arquivos; D-109): teste `integration.installer`, em Release, com o Inno Setup 6. Gera o instalador, confere o tamanho, instala em modo silencioso, confere arquivos, atalho, associação do `.naar` (pelo Windows), os dois ícones, as DLLs de cada executável (a CRT vem da pasta do programa, a ponte x86 da subpasta `x86`, D-111), abre um projeto pelo comando registrado e desinstala, conferindo que não ficou nada. Pulado se o NAAR já estiver instalado no usuário. Para gerar só o instalador: `cmake --build --preset release --target naar_installer`.
- Critério 2 (metas da seção 1 cumpridas e registradas): `tools/bench.ps1` e a tabela de metas em `docs/MEDICOES.md`.
- Critério 3 (8 horas em loop sem queda e com a RAM crescendo menos de 5%; D-112, registrado com 1 hora a pedido do usuário e com 6,84 horas numa rodada interrompida pelo desligamento do computador): `tools/soak.ps1` com `plugins.naar` e `video1080.naar`, sem janela:

```powershell
./tools/soak.ps1 -Exe build/msvc/src/Release/naar.exe -Out soak.json -Hours 8
```

  O mesmo caminho roda por 2 minutos no teste `integration.soak`.
- Relatório comparativo (seção 12; D-113): `tools/comparar.ps1`, com o DaVinci Resolve e o Audacity instalados na máquina.
- Ícones no `naar.exe` e na janela (D-110): teste `integration.installer` (os dois ícones carregam do executável instalado).

### Não verificado

- A tela do instalador (assistente com cliques): o teste usa o modo silencioso, que passa pelas mesmas etapas sem janela.
- O Explorer mostrando o ícone do `.naar` depois de instalar: o teste confere o registro e que o ícone carrega do executável, não a tela do Explorer.
- O instalador não é assinado digitalmente (não há certificado): o Windows SmartScreen pode avisar na primeira execução.
