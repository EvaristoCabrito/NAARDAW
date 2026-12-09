# NAAR — Especificação técnica para o desenvolvedor

9 de dez. de 2026 · @Nameless

NAAR é um DAW e editor de vídeo em um único programa para Windows. A prioridade é ser leve e hospedar os formatos de plugin existentes. Este documento é a especificação completa para quem vai programar, seja uma pessoa ou um agente de código.

## Como usar este documento

- Siga as etapas da seção "Etapas de implementação" na ordem. Uma etapa só começa quando a anterior cumpre todos os critérios de aceite.
- As seções 2 a 13 são a referência técnica. Toda decisão de código precisa respeitá-las.
- As palavras DEVE e NÃO DEVE marcam regras obrigatórias. PODE marca uma opção.
- Se uma regra parecer impossível ou errada, pare e registre a dúvida em docs/DECISOES.md antes de desviar dela.
- Ao fim de cada etapa: build Release limpo, testes passando, medição de desempenho registrada em docs/MEDICOES.md.
- A seção final traz um prompt pronto para iniciar um agente de código.

## 1. Objetivo e regras não negociáveis

O produto edita áudio multipista e vídeo na mesma timeline. Não tem instrumentos nem efeitos próprios: todo o processamento vem de plugins externos.

### Plataforma

- Windows 10 22H2 e Windows 11, x64. ARM64 fica para depois.
- O código DEVE isolar o que é específico do sistema em platform/, para permitir macOS e Linux mais tarde.

### Formatos de plugin obrigatórios

| Domínio | Formato | Prioridade |
|---|---|---|
| Áudio | VST3 | Etapa 1 |
| Áudio | CLAP | Etapa 4 |
| Áudio | VST2 (só carregar plugins já instalados) | Etapa 4, opcional |
| Áudio | LV2 | Etapa 9, opcional no Windows |
| Vídeo | OpenFX (OFX) | Etapa 8 |

AAX fica fora: exige aprovação e assinatura da Avid. AU não existe no Windows.

### Leveza (metas que DEVEM ser medidas a cada etapa)

| Métrica | Meta |
|---|---|
| Instalador | menor que 40 MB, com FFmpeg |
| Abertura até a janela utilizável, projeto vazio | menor que 1 s, depois da primeira varredura |
| CPU parado, projeto aberto, transporte parado | menor que 0,5% |
| RAM, projeto vazio | menor que 150 MB |
| Callback de áudio, 32 trilhas sem plugins, bloco de 128 | menor que 10% do tempo do bloco |
| Preview de vídeo 1080p H.264 | 60 fps sem queda, decodificação por hardware |

### Proibido

- Electron, WebView, Qt Quick/QML, .NET ou qualquer runtime gerenciado.
- Telemetria, login, conta online ou checagem de atualização na abertura.
- Recursos fora do escopo: loja de sons, colaboração online, IA embutida, instrumentos próprios.

## 2. Stack e dependências

C++20, MSVC 2022, CMake 3.25 ou mais novo e vcpkg em modo manifest. Todo o gráfico passa por Direct3D 11, para que o vídeo decodificado vá da GPU à tela sem cópia.

| Função | Biblioteca | Licença | Observação |
|---|---|---|---|
| Hospedar VST3 | VST3 SDK v3.8.1 | MIT | Compilar só pluginterfaces, base e public.sdk/source/vst/hosting. Sem VSTGUI |
| Hospedar CLAP | CLAP 1.2.x | MIT | Só headers C |
| Hospedar OFX | OpenFX | BSD-3 | Headers da API. O host é escrito no projeto |
| Áudio WASAPI | Implementação própria em platform/win/wasapi | — | Modos compartilhado e exclusivo, evento (AUDCLNT_STREAMFLAGS_EVENTCALLBACK) |
| Áudio ASIO | ASIO SDK da Steinberg | Verificar antes de distribuir | Se a licença for GPLv3, o NAAR inteiro precisa ser GPLv3. Decidir na etapa 3 |
| Decodificar e codificar mídia | FFmpeg 7.1 ou mais novo (libavformat, libavcodec, libswresample, libswscale) | LGPL 2.1 | Link dinâmico. Sem --enable-gpl e sem --enable-nonfree |
| Interface | Dear ImGui (branch docking) + backend D3D11 | MIT | Redesenho só por evento (seção 10) |
| Projeto e configurações | yyjson | MIT | JSON rápido, sem exceções |
| Testes | doctest | MIT | |
| Medição | Tracy | BSD-3 | Só em builds com NAAR_PROFILE=ON |

### Regras de dependência

- Nenhuma biblioteca nova sem registro em docs/DECISOES.md: motivo, licença e tamanho no binário.
- JUCE, Qt, Boost e frameworks completos NÃO DEVEM entrar.
- O FFmpeg DEVE ser compilado com uma lista fechada de componentes. Decodificadores: H.264, HEVC, VP9, AV1, ProRes, DNxHD, MJPEG, PNG, WAV/PCM, FLAC, MP3, AAC, Opus, Vorbis. Codificadores: os nativos da etapa 7 mais o acesso a NVENC, AMF e QSV.

## 3. Arquitetura e threads

O modelo do projeto pertence à thread da interface. Os motores recebem cópias imutáveis compiladas a partir dele e nunca o leem diretamente.

A thread de áudio dita o tempo. A interface só envia grafos prontos, e o compositor pergunta ao áudio qual quadro mostrar.

### Módulos

| Módulo | Pasta | Responsabilidade | Depende de |
|---|---|---|---|
| core | src/core | Tempo racional, IDs, filas sem lock, log, memória | nada |
| model | src/model | Projeto, trilhas, clips, automação, desfazer/refazer, arquivo .naar | core |
| audio | src/audio | Grafo de áudio, mixer, streaming de disco, automação em tempo real | core |
| plugins | src/plugins | Interface comum IPluginInstance e hosts VST3, CLAP, VST2, LV2 | core |
| sandbox | src/sandbox | Processo naar-plughost.exe, memória compartilhada, protocolo | plugins |
| scanner | src/scanner | Processo naar-scan.exe e cache de plugins | plugins |
| video | src/video | Decodificação, cache de quadros, composição, proxies | core |
| ofx | src/ofx | Host OpenFX | video |
| render | src/render | Exportação offline de áudio e vídeo | audio, video |
| ui | src/ui | Janela, timeline, mixer, preview, navegador de mídia | todos |
| platform | src/platform/win | WASAPI, ASIO, D3D11, janelas, MMCSS, caminhos | core |

### Threads

| Thread | Prioridade | Faz | NÃO DEVE |
|---|---|---|---|
| Interface (principal) | normal | Eventos, desenho, edição do modelo, compilação de grafos | Processar áudio |
| Áudio | MMCSS "Pro Audio" | Executa o grafo compilado a cada bloco | Alocar, travar lock, ler disco, chamar a API do Windows além do driver, logar |
| Workers de áudio (núcleos − 2) | MMCSS "Pro Audio" | Processam trilhas independentes em paralelo dentro do bloco | O mesmo que a thread de áudio |
| Disco | acima do normal | Pré-lê áudio em ring buffers com 2 s de antecedência | Bloquear a thread de áudio |
| Decodificação de vídeo (1 por clip ativo) | normal | Decodifica quadros na GPU e preenche o cache | Tocar no modelo |
| Picos | baixa | Gera arquivos de pico de forma de onda | — |

### Comunicação entre threads

1. A interface altera o modelo e marca o que mudou.
2. A interface compila um AudioGraph imutável: lista de nós em ordem topológica, buffers alocados e plugins já preparados.
3. O ponteiro do novo grafo vai para a thread de áudio por uma fila SPSC. A troca acontece no início do próximo bloco.
4. O grafo antigo volta por outra fila SPSC e é destruído na thread da interface.
5. Mudanças contínuas (fader, parâmetro de plugin, transporte) NÃO recompilam o grafo. Elas vão por filas SPSC de comandos com tamanho fixo.
6. Telemetria do áudio para a interface (níveis, posição, carga) usa variáveis atômicas lidas a cada quadro desenhado.

## 4. Modelo de dados, tempo e arquivo de projeto

Todo tempo do modelo é um int64 em flicks (1 s = 705 600 000). Essa unidade divide exatamente todas as taxas de amostragem comuns (44,1k, 48k, 88,2k, 96k, 192k) e todas as taxas de quadro (23,976, 24, 25, 29,97, 30, 50, 59,94, 60), então áudio e vídeo nunca acumulam erro de arredondamento.

- Conversão para amostras ou quadros só acontece nas bordas dos motores, com arredondamento definido em core/time.h.
- double NÃO DEVE ser usado para posições na timeline.
- O mapa de andamento (BPM e compasso) converte flicks em compassos para a interface e para o ProcessContext dos plugins.

### Entidades

| Entidade | Campos principais |
|---|---|
| Project | versão do formato, taxa de amostragem, taxa de quadros, resolução, mapa de andamento, MediaPool, trilhas, barramento master |
| Media | id, caminho relativo ao projeto, hash rápido (tamanho + data + 64 KB iniciais), fluxos (áudio/vídeo), duração, caminho do proxy |
| Track | id, tipo (Audio, Video, Bus, Master), nome, clips, cadeia de inserts, volume, pan, mudo, solo, saída, envios, faixas de automação |
| Clip | id, mídia, fluxo, início na timeline, duração, deslocamento na fonte, ganho, fades, grupo de vínculo (áudio+vídeo do mesmo arquivo) |
| VideoClip (além de Clip) | opacidade, posição, escala, rotação, recorte, modo de mistura, cadeia OFX |
| PluginSlot | formato, id do plugin, estado binário, bypass, isolado (sandbox) sim/não |
| AutomationLane | alvo (parâmetro de plugin, volume, pan, opacidade), pontos (tempo, valor normalizado 0..1, curva) |

### Regras do modelo

- Trilhas de vídeo compõem de baixo para cima. A trilha de cima cobre a de baixo.
- Ao importar um arquivo com áudio e vídeo, o programa cria dois clips vinculados. Mover ou cortar um move ou corta o outro, até o usuário desvincular.
- Toda edição passa por um Command com apply() e revert(). Desfazer e refazer são ilimitados por sessão.
- Arrastos contínuos (mover clip, fader) geram um único comando ao soltar o mouse.

### Arquivo de projeto

- Projeto.naar: JSON UTF-8 com campo "format": 1. Cada mudança de formato soma 1 e ganha uma função de migração.
- Estados de plugin com mais de 64 KB vão para Projeto_dados/states/<id>.bin. Os menores ficam no JSON em base64.
- Projeto_dados/ também guarda picos, proxies e o cache de miniaturas. Tudo nessa pasta pode ser apagado e regenerado, exceto states/.
- Gravação atômica: escreve em arquivo temporário e troca com ReplaceFileW.
- Salvamento automático a cada 2 minutos em Projeto.naar.autosave, feito por uma thread de fundo sobre uma cópia do modelo.
- Mídia não encontrada ao abrir: o projeto abre mesmo assim, com os clips marcados como offline e um diálogo para localizar os arquivos.

## 5. Motor de áudio

O motor executa, a cada bloco, um grafo pré-compilado em ponto flutuante de 32 bits planar, sem nenhuma alocação. Mixagem interna em float; o somatório de barramentos PODE usar double se a medição mostrar ganho audível.

### Dispositivos

- Interface abstrata IAudioDevice com open(config), start(callback), stop(), latency().
- WASAPI compartilhado: padrão. WASAPI exclusivo: opção. ASIO: opção, a partir da etapa 3.
- A thread do callback entra no MMCSS com AvSetMmThreadCharacteristicsW(L"Pro Audio").
- Troca de dispositivo, desconexão e mudança de taxa são tratadas sem fechar o programa: o motor para, recompila o grafo e reinicia.
- Entrada de áudio para gravação: etapa 5. Monitoração de entrada com a latência informada na interface.

### Grafo

- Nós: fonte de clip, cadeia de inserts, fader/pan, envio, barramento, master, medidor.
- A ordem de execução é topológica. Trilhas sem dependência entre si vão para os workers.
- Compensação de latência de plugins (PDC) DEVE existir desde a etapa 2: cada caminho recebe o atraso que falta para igualar o caminho mais lento.
- Plugins suspensos: trilha sem clip tocando e sem entrada por mais que a cauda do plugin (getTailSamples no VST3, tail no CLAP) deixa de chamar process.
- Um plugin que devolve NaN ou infinito tem a saída zerada naquele bloco, e a interface mostra aviso na trilha.

### Streaming de disco

- Arquivos de áudio são lidos pelo FFmpeg na thread de disco e convertidos para a taxa do projeto com libswresample.
- Cada clip ativo tem um ring buffer de 2 s. A thread de áudio só lê do ring. Se faltar dado, ela toca silêncio e incrementa um contador de falhas exibido na interface.
- Ao reposicionar o cursor, a thread de disco recebe o novo ponto e pré-carrega antes de o transporte andar.
- Arquivos curtos (menos de 10 s) PODEM ficar inteiros na RAM.

### Automação

- A interface compila cada faixa de automação em segmentos (início, fim, curva) e envia ao grafo junto com ele.
- O motor avalia a automação por bloco e envia ao plugin com o deslocamento em amostras exato (VST3 IParamValueQueue, CLAP CLAP_EVENT_PARAM_VALUE).
- Modos: leitura, escrita, toque e trava. Gravação de automação: etapa 5.

### Transporte

- Tocar, parar, loop, posicionar, metrônomo. A posição é contada em amostras pelo motor e convertida para flicks.
- O ProcessContext (VST3) e o clap_event_transport (CLAP) são preenchidos a cada bloco com andamento, compasso, posição e loop.

## 6. Hospedagem de plugins de áudio

Todos os formatos ficam atrás de uma única interface, IPluginInstance. O resto do programa nunca sabe qual formato está usando.

### Interface comum (src/plugins/plugin_instance.h)

| Grupo | Métodos |
|---|---|
| Ciclo de vida | prepare(sampleRate, maxBlock, processMode), release(), reset() |
| Áudio | process(ProcessBlock&): buffers planares, eventos de entrada e saída, parâmetros com deslocamento, transporte |
| Barramentos | busLayout(), setBusLayout(): entrada principal, sidechain, saídas extras |
| Parâmetros | paramCount(), paramInfo(i), paramValue(id), setParam(id, value) (da interface, vai por fila) |
| Estado | saveState() → bytes, loadState(bytes) |
| Latência e cauda | latencySamples(), tailSamples() |
| Editor | hasEditor(), openEditor(parentHwnd), closeEditor(), editorSize() |
| Notificações | callback para latência mudou, parâmetros mudaram, barramentos mudaram, plugin pediu reprocessamento |

### Varredura (naar-scan.exe)

- Roda em processo separado, um plugin por vez, com limite de 15 s por plugin. Se o processo travar ou cair, o plugin entra na lista de bloqueio e a varredura continua.
- VST3: ler Contents/Resources/moduleinfo.json quando existir, sem carregar a DLL. Sem ele, carregar e ler a fábrica.
- Pastas padrão: VST3 em %CommonProgramFiles%\VST3; CLAP em %CommonProgramFiles%\CLAP e %LOCALAPPDATA%\Programs\Common\CLAP; VST2 e pastas extras configuradas pelo usuário.
- Cache em %LOCALAPPDATA%\NAAR\plugins.json, com chave caminho + tamanho + data. A abertura do programa lê o cache e NÃO DEVE varrer. A varredura de arquivos novos roda em segundo plano.
- Cada entrada guarda: formato, id, nome, fabricante, versão, categoria, se é instrumento, barramentos, se tem editor.

### VST3

- Usar VST3::Hosting::Module e PlugProvider do SDK. Componente e controller podem ser objetos separados: conectar os dois via IConnectionPoint.
- Edições do editor chegam por IComponentHandler::performEdit e entram na fila de parâmetros do processador.
- restartComponent: kLatencyChanged recompila a PDC; kIoChanged refaz barramentos e o grafo; kParamValuesChanged atualiza a interface; kReloadComponent recarrega o plugin preservando o estado.
- Estado salvo = estado do componente + estado do controller, em blocos separados.
- MIDI CC e pitch bend vão por IMidiMapping para parâmetros. Note Expression: etapa 9.
- Editor: IPlugView em HWND, IPlugFrame::resizeView, IPlugViewContentScaleSupport com o DPI do monitor.

### CLAP

- Carregar clap_entry, pegar clap_plugin_factory, criar com um clap_host próprio.
- Extensões do host obrigatórias: log, thread-check, params (incluindo request_flush), state, latency, audio-ports, note-ports, gui (modo embutido win32), timer-support, tail.
- Respeitar as regras de thread da especificação CLAP: chamadas marcadas como [main-thread] só na thread da interface, [audio-thread] só na de áudio. request_callback agenda on_main_thread na thread da interface.
- Modulação polifônica de parâmetros: etapa 9.

### VST2 (opcional)

- Só para carregar plugins antigos já instalados. O SDK oficial não é mais distribuído.
- Usar apenas headers com licença compatível com a do NAAR. Sem header limpo, o formato fica fora. Registrar a decisão em docs/DECISOES.md.

### LV2 (opcional)

- Via lilv (ISC). Interface própria do plugin só quando ele oferecer UI do tipo Windows. Sem isso, editor genérico de parâmetros.

### Isolamento (sandbox)

- Cada PluginSlot tem a opção "isolado". O padrão é no mesmo processo, para menor latência. Plugins da lista de bloqueio ou marcados pelo usuário rodam isolados.
- naar-plughost.exe hospeda um ou mais plugins. Áudio e eventos passam por memória compartilhada. A sincronização por bloco usa um par de eventos do Windows, com espera máxima de 2 blocos.
- Se o processo isolado cair ou estourar o tempo, o slot toca silêncio, a trilha mostra "plugin caiu" e o usuário PODE recarregar com o último estado salvo. O programa principal NÃO DEVE cair.
- O editor de um plugin isolado abre como janela própria do processo isolado, com a janela principal como dona.
- Ponte para plugins de 32 bits: mesmo mecanismo, com naar-plughost32.exe. Opcional, etapa 9.

### Exportação

- Na exportação, os plugins são preparados com kOffline (VST3) ou com o estado não tempo real (CLAP), e o grafo roda o mais rápido que a CPU permitir.

## 7. Motor de vídeo

O vídeo é decodificado na GPU, composto na GPU e mostrado na GPU. O quadro só vai para a CPU quando o codec não tem decodificação por hardware ou na exportação.

### Dispositivo gráfico

- Um único ID3D11Device, compartilhado entre interface, decodificação e composição, com ID3D10Multithread::SetMultithreadProtected(TRUE).
- Perda de dispositivo (DXGI_ERROR_DEVICE_REMOVED): recriar o dispositivo e todos os recursos sem fechar o projeto.

### Decodificação

- FFmpeg com hw_device_ctx do tipo D3D11VA. Os quadros saem como texturas NV12 (8 bits) ou P010 (10 bits).
- Codec sem suporte no hardware (ProRes, DNxHD, MJPEG): decodificação por software em threads do FFmpeg e envio da imagem para textura.
- Um decodificador por clip ativo. Clips do mesmo arquivo em posições próximas PODEM compartilhar decodificador.
- Posicionar: buscar o quadro-chave anterior e decodificar até o quadro pedido. Durante a reprodução, decodificar 8 quadros à frente.
- Ler metadados de cor de cada fluxo: matriz (BT.601, BT.709, BT.2020), faixa (limitada ou completa), função de transferência. Sem metadado, assumir BT.709 limitado para HD e BT.601 para SD.

### Cache de quadros

- Cache LRU em memória de vídeo com orçamento configurável. Padrão: 25% da VRAM dedicada, no máximo 2 GB.
- Chave: mídia + índice do quadro + resolução (completa, 1/2, 1/4).

### Proxies

- Gerados em segundo plano sob demanda ou automaticamente para arquivos acima de 1080p ou com GOP longo em HEVC/AV1.
- Formato: MJPEG intra, metade da resolução, áudio copiado. Ficam em Projeto_dados/proxies/.
- Botão global alterna entre proxy e original. A exportação sempre usa o original.

### Composição

- Alvo de renderização na resolução do projeto, formato R16G16B16A16_FLOAT.
- Por camada, de baixo para cima: conversão YUV→RGB por shader (conforme matriz e faixa), efeitos OFX do clip, transformação (posição, escala, rotação, recorte), opacidade, modo de mistura (normal, somar, multiplicar, tela).
- Transições básicas: dissolver e fade para preto. Outras transições vêm de plugins OFX.
- Preview: o resultado é escalado para o painel com qualidade selecionável (completa, 1/2, 1/4).
- HDR (PQ/HLG) fica fora do escopo inicial. Arquivos HDR são convertidos para SDR com aviso.

### Áudio dos arquivos de vídeo

- O áudio de um arquivo de vídeo vira um clip de áudio normal e passa pelo motor de áudio, com plugins e mixer.

## 8. Plugins de vídeo: host OpenFX

O NAAR implementa um host OpenFX completo para efeitos, geradores e transições de vídeo. A primeira versão processa na CPU em float RGBA. A renderização por GPU do OFX (OpenGL, CUDA, OpenCL) entra na etapa 9.

### Descoberta

- Pacotes *.ofx.bundle, DLL em Contents\Win64\*.ofx.
- Pastas: %CommonProgramFiles%\OFX\Plugins e as da variável OFX_PLUGIN_PATH.
- A mesma naar-scan.exe varre OFX e grava no mesmo cache, com a ação Describe executada no processo da varredura.

### Suítes que o host DEVE fornecer

| Suíte | Uso |
|---|---|
| OfxPropertySuiteV1 | Propriedades de host, efeito, clip, imagem, parâmetro |
| OfxImageEffectSuiteV1 | Clips, imagens, contextos |
| OfxParameterSuiteV1 | Parâmetros e quadros-chave |
| OfxMemorySuiteV1 | Alocação pedida pelo plugin |
| OfxMultiThreadSuiteV1 | Pool de threads do host para o plugin dividir o render |
| OfxMessageSuiteV1 e V2 | Mensagens, avisos e erros na interface |
| OfxInteractSuiteV1 | Desenho sobre o preview (alças, pontos). Etapa 9 |

### Contextos suportados

- Filtro (uma entrada): obrigatório.
- Gerador (sem entrada): obrigatório. Aparece como clip próprio na timeline.
- Transição (duas entradas + parâmetro de progresso): obrigatório. Aplicada na sobreposição de dois clips da mesma trilha.
- Geral (várias entradas): etapa 9.

### Ações implementadas

Load, Describe, DescribeInContext, CreateInstance, GetRegionOfDefinition, GetRegionsOfInterest, GetClipPreferences, GetTimeDomain, IsIdentity, BeginSequenceRender, Render, EndSequenceRender, InstanceChanged, PurgeCaches, SyncPrivateData, DestroyInstance, Unload.

### Imagens e parâmetros

- O host oferece float RGBA. Se o plugin só aceitar 8 ou 16 bits, o host converte.
- Imagem não pré-multiplicada, com alpha.
- Respeitar kOfxImageEffectPluginRenderThreadSafety: inseguro = uma instância por vez; seguro por instância = paralelo entre instâncias; totalmente seguro = paralelo livre.
- Cada tipo de parâmetro (double, int, choice, boolean, RGB/RGBA, 2D/3D, string, custom, page, group, push button) tem um controle genérico na interface.
- Parâmetros animados viram faixas de automação do clip de vídeo, no mesmo sistema do áudio.

### Limites conhecidos

- Alguns plugins OFX comerciais checam o nome do host e só funcionam em programas específicos. O NAAR informa o próprio nome e NÃO DEVE se passar por outro host.
- Um plugin OFX que cair derruba o programa na primeira versão. O isolamento de OFX em processo separado entra na etapa 9.

## 9. Sincronia áudio e vídeo

O áudio é o relógio mestre. O vídeo mostra o quadro que corresponde ao que está saindo no alto-falante, e o áudio nunca espera o vídeo.

### Na reprodução

1. O motor de áudio publica, de forma atômica, a amostra que acabou de entregar ao dispositivo e o instante (QueryPerformanceCounter) da entrega.
2. A cada vsync (swap chain com DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT), a interface calcula o tempo audível: amostra publicada − latência de saída do dispositivo + tempo decorrido desde a publicação.
3. O compositor pede o quadro desse tempo, arredondado para baixo na grade de quadros do projeto.
4. Quadro ausente no cache: mostrar o último quadro disponível e somar 1 no contador de quadros perdidos exibido no preview.

### Parado e arrastando o cursor

- O preview mostra o quadro exato da posição, decodificado sob demanda.
- Scrub de áudio (trechos curtos repetidos durante o arrasto): etapa 6, opcional nas configurações.

### Na exportação

- Não há relógio real. Para cada quadro de vídeo N, o motor de áudio processa exatamente as amostras de [N, N+1) convertidas por flicks. Sem deriva, por construção.

### Critério

- Exportação: desvio zero entre um flash e um bip gerados juntos, medido automaticamente (seção 15).
- Reprodução: desvio de no máximo 1 quadro, conferido com o mesmo arquivo de teste.

## 10. Interface

Uma janela Win32 com Direct3D 11 e Dear ImGui. A interface só redesenha quando algo muda. Com o programa parado e sem entrada, a thread da interface fica bloqueada em MsgWaitForMultipleObjectsEx e usa 0% de CPU.

### Quando redesenhar

| Situação | Taxa |
|---|---|
| Sem entrada, transporte parado | nenhum quadro |
| Mouse, teclado, redimensionamento | um quadro por evento, mais 2 quadros para animações do ImGui assentarem |
| Reprodução com vídeo visível | taxa do monitor (vsync) |
| Reprodução sem vídeo visível | 30 Hz (cursor e medidores) |
| Tarefa de fundo terminou (picos, proxy, miniatura) | um quadro, pedido com PostMessage(WM_APP_REDRAW) |

### Layout (painéis acopláveis)

- Barra de transporte no topo: tocar, parar, gravar, loop, posição (tempo e compassos), BPM, carga de CPU do áudio, quadros perdidos.
- Timeline no centro: trilhas de vídeo acima, de áudio abaixo, régua de tempo, zoom horizontal e vertical.
- Preview de vídeo: painel redimensionável, com seletor de qualidade.
- Navegador à esquerda: arquivos do disco, mídia do projeto, lista de plugins com busca.
- Inspetor à direita: propriedades do clip ou da trilha selecionada, cadeia de plugins, parâmetros OFX.
- Mixer embaixo, recolhível: fader, pan, medidor de pico, mudo, solo, inserts e envios por trilha.
- Editores de plugin abrem em janelas próprias, com a janela principal como dona.

### Desenho da timeline

- Desenhada com ImDrawList, só a parte visível.
- Forma de onda a partir de arquivos de pico com três níveis (256, 2048 e 16384 amostras por ponto). O nível é escolhido pelo zoom.
- Miniaturas de vídeo: JPEG de 160 px de largura, geradas em segundo plano, uma a cada N pixels de clip.

### Operações de edição obrigatórias

Importar (arrastar do Explorer ou do navegador), mover, cortar no cursor, aparar as bordas, fades por alça, ganho do clip, apagar, copiar e colar, duplicar, ajuste à grade, seleção múltipla, mover entre trilhas, vincular e desvincular áudio e vídeo, edição ripple ligada ou desligada.

### Atalhos padrão

| Tecla | Ação |
|---|---|
| Espaço | tocar / parar |
| S | cortar no cursor |
| Ctrl+Z / Ctrl+Y | desfazer / refazer |
| Delete | apagar seleção |
| Ctrl+S | salvar |
| Ctrl+E | exportar |
| M / Shift+S | mudo / solo da trilha |
| L | ligar loop |
| + / − | zoom |
| Home / End | início / fim |

Todos os atalhos ficam em atalhos.json e PODEM ser alterados pelo usuário.

### Estilo

- Tema escuro único, fonte Segoe UI carregada de C:\Windows\Fonts (nenhuma fonte embutida no binário).
- DPI por monitor (Per Monitor V2). Mudar a janela de monitor reescala sem reiniciar.

## 11. Exportação

A exportação roda offline, mais rápido que o tempo real quando a máquina permitir, com barra de progresso, tempo restante e botão de cancelar. A edição fica bloqueada durante a exportação.

### Codificadores (todos compatíveis com FFmpeg LGPL)

- Vídeo H.264/HEVC/AV1 por hardware: *_nvenc (NVIDIA), *_amf (AMD), *_qsv (Intel). O programa detecta qual existe.
- H.264 sem GPU dedicada: h264_mf (codificador do Media Foundation do Windows).
- Master: ProRes (prores_ks), DNxHR (dnxhd).
- Áudio: AAC (nativo do FFmpeg), FLAC, PCM 16/24/32f, MP3 (libmp3lame, LGPL), Opus (libopus, BSD).
- libx264 e libx265 NÃO DEVEM entrar: são GPL.

### Predefinições

| Nome | Contêiner | Vídeo | Áudio |
|---|---|---|---|
| Web H.264 | MP4 | H.264 por hardware, VBR, taxa por resolução | AAC 320 kbps |
| Web HEVC | MP4 | HEVC por hardware | AAC 320 kbps |
| Master ProRes | MOV | ProRes 422 HQ | PCM 24 bits |
| Master DNxHR | MOV | DNxHR HQ | PCM 24 bits |
| Só áudio WAV | WAV | — | PCM 24 bits ou 32f |
| Só áudio FLAC | FLAC | — | FLAC 24 bits |
| Só áudio MP3 | MP3 | — | 320 kbps |
| Stems | WAV por trilha | — | PCM 24 bits, um arquivo por trilha ou barramento |

### Opções

- Intervalo: projeto inteiro, região de loop ou seleção.
- Resolução e taxa de quadros: as do projeto, ou escolhidas na exportação com redimensionamento na GPU.
- Cauda: segundos extras ao fim para reverbs e delays (padrão 2 s).
- Dither TPDF ao exportar em 16 bits.
- Ao terminar: abrir a pasta, ou tocar o arquivo no player padrão.

### Regras

- O arquivo é escrito com nome temporário e renomeado só ao terminar com sucesso.
- Cancelar apaga o temporário.
- Exportar o mesmo projeto duas vezes DEVE gerar áudio idêntico bit a bit, se os plugins forem determinísticos.

## 12. Orçamento de desempenho e medição

Leveza só vale com medição automática. Toda etapa termina com o relatório de benchmark comparado ao da etapa anterior. Uma piora acima de 10% em qualquer métrica bloqueia a etapa até ser explicada em docs/MEDICOES.md.

### Medições embutidas

- Painel de desempenho (Ctrl+Shift+P): tempo do callback de áudio (p50, p99, máximo), contagem de falhas de áudio, tempo de quadro da interface, quadros perdidos no preview, RAM do processo, VRAM em uso, fila de decodificação.
- Modo de benchmark sem janela: naar.exe --bench projeto.naar --seconds 30 --out resultado.json.
- Modo de abertura: naar.exe --measure-startup grava o tempo até o primeiro quadro desenhado e fecha.

### Projetos de benchmark (em tests/bench/, com mídia gerada por script)

| Projeto | Conteúdo | Mede |
|---|---|---|
| vazio.naar | nada | abertura, RAM e CPU parado |
| audio32.naar | 32 trilhas de áudio estéreo 48 kHz, sem plugins, 5 min | carga do callback, disco |
| plugins.naar | 16 trilhas, 4 plugins gratuitos cada | carga com plugins, PDC |
| video1080.naar | 3 trilhas de vídeo H.264 1080p60 sobrepostas, com opacidade | quadros perdidos, VRAM |
| video4k.naar | 1 trilha HEVC 4K 10 bits | decodificação por hardware |
| export.naar | 2 min de áudio e vídeo 1080p | velocidade de exportação (x tempo real) |

### Orçamento de tamanho

| Componente | Máximo |
|---|---|
| naar.exe | 8 MB |
| naar-plughost.exe e naar-scan.exe | 2 MB cada |
| DLLs do FFmpeg (lista fechada) | 25 MB no total |
| Instalador completo | 40 MB |

### Comparação com a concorrência

- Medir os mesmos 6 projetos (ou o equivalente) em pelo menos dois programas concorrentes, na mesma máquina, com o mesmo dispositivo e o mesmo tamanho de bloco.
- Ferramentas: Process Explorer para RAM e CPU parado, o medidor de carga do próprio programa, cronômetro de abertura com cache de disco quente.
- Registrar máquina, versões e resultados em docs/MEDICOES.md.

## 13. Repositório e padrões de código

### Estrutura

```
naar/
  CMakeLists.txt          projeto raiz, opções NAAR_*
  vcpkg.json              dependências com versões fixas
  cmake/                  módulos auxiliares, lista de componentes do FFmpeg
  src/
    core/ model/ audio/ plugins/ sandbox/ scanner/
    video/ ofx/ render/ ui/ platform/win/
    app/main.cpp          naar.exe
    app/plughost.cpp      naar-plughost.exe
    app/scan.cpp          naar-scan.exe
  tests/
    unit/                 doctest, um arquivo por módulo
    integration/          projetos e plugins reais
    bench/                projetos de benchmark + script que gera a mídia
  tools/                  bench.ps1, geração de mídia de teste, empacotamento
  docs/                   DECISOES.md, MEDICOES.md, FORMATO.md (arquivo .naar)
  installer/              script Inno Setup
```

### Padrões

- C++20, /W4 /permissive- /utf-8, avisos tratados como erro nos módulos próprios.
- Sem exceções entrando ou saindo da thread de áudio nem de callbacks de plugin. Erros como valor de retorno (std::expected ou tipo próprio).
- Sem RTTI no código de áudio. Sem std::function no caminho de áudio.
- Todo código que roda na thread de áudio fica marcado com NAAR_AUDIO_THREAD e, em Debug, um verificador falha se ele alocar ou travar lock (substituição de operator new por thread).
- Toda chamada para dentro de plugin fica envolvida em __try/__except no processo principal, para registrar a falha e marcar o plugin antes de o programa cair.
- Nomes: PascalCase para tipos, camelCase para funções e variáveis, kConstante, arquivos em snake_case.
- clang-format com arquivo no repositório. clang-tidy com as regras bugprone-\*, performance-\* e concurrency-\*.
- Log em arquivo rotativo em %LOCALAPPDATA%\NAAR\logs, com fila sem lock. A thread de áudio só grava códigos numéricos na fila.
- Despejo de memória (minidump) automático em falha, em %LOCALAPPDATA%\NAAR\crashes.

### Git

- Um branch por etapa. Commits pequenos, mensagem no imperativo.
- A main só recebe etapa concluída: build, testes e benchmark aprovados.
- CI no GitHub Actions (windows-latest): build Debug e Release, testes unitários e de integração, benchmark comparado ao último da main.

## 14. Etapas de implementação

São 11 etapas, de 0 a 10, executadas em ordem. Cada uma termina com um programa que funciona e com todos os critérios de aceite marcados. Nenhuma etapa deixa código provisório sem registro em docs/DECISOES.md.

### Etapa 0 — Fundação

Entrega: repositório, CMake + vcpkg, CI, core/ (tempo em flicks, filas SPSC, log, verificador da thread de áudio), janela Win32 + D3D11 + ImGui vazia com redesenho por evento, painel de desempenho.

- [ ] Build Debug e Release limpos no CI
- [ ] Testes de core/time cobrem todas as taxas da seção 4 sem erro de conversão
- [ ] Teste de estresse da fila SPSC: 100 milhões de itens entre duas threads, sem perda
- [ ] Janela abre em menos de 0,3 s
- [ ] CPU parado menor que 0,1%, medido por 60 s no Process Explorer

### Etapa 1 — Áudio e VST3

Entrega: IAudioDevice com WASAPI compartilhado e exclusivo, IPluginInstance, host VST3 completo (seção 6), editor em janela própria, naar-scan.exe com cache e lista de bloqueio, navegador de plugins com busca, uma trilha de teste com entrada de MIDI pelo teclado do computador.

- [ ] Os plugins VST3 da lista da seção 15 carregam, abrem o editor, mudam o som pelo editor e salvam e recuperam o estado
- [ ] Um plugin de teste que trava de propósito (feito no repositório) vai para a lista de bloqueio sem derrubar a varredura
- [ ] Varredura de 200 plugins termina; a segunda abertura do programa não varre de novo
- [ ] Callback sem alocação: o verificador de Debug não dispara em 10 minutos de uso
- [ ] Bloco de 128 amostras em WASAPI exclusivo sem falhas por 10 minutos

### Etapa 2 — Timeline de áudio e mixer

Entrega: modelo completo de áudio (seção 4), comandos com desfazer, importação por arrastar, streaming de disco, picos, todas as operações de edição da seção 10 para áudio, cadeia de inserts, mixer, barramentos, envios, PDC, medidores, salvar, abrir, salvamento automático, automação em leitura.

- [ ] audio32.naar toca com carga de callback abaixo de 10% em bloco de 128
- [ ] PDC: um plugin com 1000 amostras de latência numa trilha mantém o alinhamento com outra trilha, conferido por cancelamento de fase (soma invertida abaixo de −100 dB)
- [ ] Salvar, fechar e abrir reproduz o projeto idêntico (comparação do JSON e render de áudio bit a bit)
- [ ] Desfazer 200 operações seguidas volta ao estado inicial exato
- [ ] Matar o processo durante a edição e reabrir recupera o salvamento automático

### Etapa 3 — Dispositivos e MIDI externo

Entrega: decisão de licença do ASIO registrada, backend ASIO, troca e desconexão de dispositivo sem fechar o programa, entrada MIDI de dispositivos externos, mapeamento de controladores para parâmetros.

- [ ] Desconectar a interface USB durante a reprodução não derruba o programa; reconectar retoma o áudio
- [ ] ASIO a 64 amostras sem falhas por 10 minutos com plugins.naar
- [ ] Nota do teclado MIDI externo toca o instrumento com latência igual à do bloco

### Etapa 4 — CLAP, VST2 e isolamento

Entrega: host CLAP completo, VST2 conforme decisão de licença, naar-plughost.exe com memória compartilhada, opção "isolado" por slot, recuperação após queda.

- [ ] Os plugins CLAP da lista da seção 15 passam nos mesmos critérios da etapa 1
- [ ] O plugin de teste que trava, quando isolado, derruba só o próprio slot; o resto continua tocando
- [ ] Custo do isolamento: no máximo 1 bloco de latência extra e menos de 3% de CPU extra por plugin

### Etapa 5 — Gravação, MIDI e automação

Entrega: gravação de áudio multipista com compensação da latência de entrada, clips MIDI com editor de notas básico (desenhar, mover, apagar, velocidade, quantizar), gravação de MIDI, gravação de automação (escrita, toque, trava), mapa de andamento editável, metrônomo.

- [ ] Gravar o próprio sinal de saída por cabo (loopback) resulta em atraso de no máximo 1 amostra após a compensação
- [ ] 16 trilhas gravando por 30 minutos sem falha de disco
- [ ] Mudança de andamento no meio do projeto mantém as notas MIDI nos compassos certos

### Etapa 6 — Vídeo: importação, preview e sincronia

Entrega: trilhas de vídeo, decodificação D3D11VA, fallback por software, cache de quadros, miniaturas, clips vinculados, preview com seletor de qualidade, sincronia (seção 9), operações de edição para vídeo, scrub de áudio opcional.

- [ ] video1080.naar toca sem quadros perdidos com uma trilha; video4k.naar toca a 1/2 de qualidade sem perda
- [ ] Arquivo de teste flash+bip: desvio de no máximo 1 quadro na reprodução
- [ ] Posicionar o cursor em qualquer ponto mostra o quadro exato em menos de 150 ms (H.264 1080p)
- [ ] CPU com vídeo tocando abaixo de 10% num processador de 6 núcleos com GPU que decodifica H.264

### Etapa 7 — Exportação

Entrega: render offline de áudio e vídeo, todas as predefinições da seção 11, stems, detecção de codificador por hardware.

- [ ] Arquivo flash+bip exportado: desvio zero, medido por tools/check_sync.py
- [ ] Duas exportações seguidas de audio32.naar são idênticas bit a bit
- [ ] export.naar exporta em Web H.264 a pelo menos 3x o tempo real com NVENC
- [ ] O arquivo exportado abre corretamente no VLC e no player do Windows

### Etapa 8 — Composição, proxies e OpenFX

Entrega: transformação, opacidade, modos de mistura, dissolver e fade, proxies, host OFX (seção 8) nos contextos filtro, gerador e transição, parâmetros OFX automatizáveis.

- [ ] Os plugins OFX da lista da seção 15 carregam, mostram parâmetros, renderizam no preview e na exportação
- [ ] 3 camadas 1080p com opacidade e um efeito OFX simples tocam a 30 fps ou mais
- [ ] Proxy de um arquivo 4K HEVC é gerado em segundo plano sem travar a interface

### Etapa 9 — Formatos e recursos complementares

Entrega, em ordem de prioridade: renderização OFX por GPU, OFX no contexto geral, overlays OFX, OFX isolado, LV2, Note Expression (VST3), modulação polifônica (CLAP), ponte de 32 bits.

- [ ] Cada item entregue tem teste de integração próprio
- [ ] Nenhuma métrica da seção 12 piora mais que 10%

### Etapa 10 — Versão 1.0

Entrega: instalador Inno Setup, associação do .naar, ícones, manual curto em docs/, relatório comparativo de desempenho.

- [ ] Instalador abaixo de 40 MB, instala e desinstala sem deixar arquivos fora de %LOCALAPPDATA%\NAAR
- [ ] Todas as metas da seção 1 atingidas e registradas
- [ ] 8 horas de uso contínuo (reprodução em loop de plugins.naar + video1080.naar) sem queda e sem crescimento de RAM acima de 5%

## 15. Testes e validação

Os testes usam plugins reais gratuitos, plugins de teste feitos no próprio repositório e mídia gerada por script. Nada depende de arquivo baixado à mão.

### Plugins de teste do repositório (tests/plugins/, compilados em VST3 e CLAP)

| Plugin | Comportamento | Testa |
|---|---|---|
| naar-crash | Acessa memória inválida após N blocos (N por parâmetro) | Lista de bloqueio, isolamento, recuperação |
| naar-hang | Entra em laço infinito após N blocos | Limite de tempo do isolamento e da varredura |
| naar-latency | Atrasa o sinal em L amostras e informa L | PDC, mudança de latência em tempo real |
| naar-nan | Emite NaN por parâmetro | Proteção contra NaN |
| naar-params | 1000 parâmetros, ecoa valores na saída MIDI | Filas de parâmetros, automação com deslocamento exato |
| naar-ofx-test (OFX) | Desenha o número do quadro e o valor de um parâmetro | Tempo, parâmetros e render OFX |

### Plugins gratuitos de terceiros (instalados pelo script tools/install_test_plugins.ps1, com link oficial de cada um)

| Plugin | Formatos usados no teste | Por quê |
|---|---|---|
| Surge XT | VST3, CLAP | Sintetizador grande, muitos parâmetros, editor redimensionável |
| Airwindows Consolidated | VST3, CLAP | Centenas de efeitos num módulo |
| Odin 2 | VST3, CLAP | Sintetizador com editor pesado |
| Vital | VST3 | Editor com GPU |
| TDR Nova | VST3 | Latência variável (modo de fase linear) |
| Valhalla Supermassive | VST3 | Cauda longa |
| MeldaProduction MFreeFXBundle | VST3 | Varredura de dezenas de plugins de uma vez |
| Plugins OFX do OpenFX SDK (exemplos) e openfx-misc | OFX | Filtros, geradores, transições |

### Mídia gerada (tools/make_test_media.ps1, usando o ffmpeg.exe da própria build)

- sync_1080p60.mp4: tela preta com flash branco de 1 quadro e bip de 1 kHz de 10 ms no mesmo instante, a cada segundo, 60 s.
- Versões do mesmo em 23,976, 25, 29,97 e 50 fps; em HEVC 10 bits e ProRes.
- Tons e ruído em WAV 44,1/48/96 kHz, 16/24/32f bits, para audio32.naar.
- tools/check_sync.py: encontra cada flash e cada bip no arquivo exportado e informa o desvio em amostras e em quadros.

### Tipos de teste

| Tipo | Onde roda | Exemplos |
|---|---|---|
| Unitário | CI, toda mudança | Conversões de tempo, filas, comandos de desfazer, leitura e escrita do .naar |
| Integração | CI, toda mudança | Carregar cada plugin de teste, processar 10 s, salvar e recuperar estado |
| Render dourado | CI | Exportar projetos fixos e comparar com arquivos de referência por hash |
| Robustez | Noturno | Abrir arquivos .naar corrompidos aleatoriamente (o programa recusa sem cair); carregar e descarregar 1000 vezes o mesmo plugin sem vazamento |
| Benchmark | CI na main | Os 6 projetos da seção 12 |
| Manual | Fim de cada etapa | Roteiro em docs/ROTEIRO_MANUAL.md com cada operação de edição e cada atalho |

## 16. Prompt para iniciar o coder

Exporte este documento em Markdown, salve como docs/ESPEC.md na raiz do repositório e cole o texto abaixo no agente de código. Para cada nova etapa, troque apenas o número.

```
Você vai implementar o NAAR, um DAW e editor de vídeo para Windows.
A especificação completa está em docs/ESPEC.md. Ela é obrigatória.

Tarefa desta sessão: implementar a Etapa 0 da seção 14.

Regras:
1. Leia docs/ESPEC.md inteiro antes de escrever código.
2. Implemente somente a etapa pedida. Não adiante partes de etapas futuras.
3. Respeite todas as regras DEVE e NÃO DEVE, as dependências permitidas
   (seção 2), as regras de thread (seção 3) e os padrões (seção 13).
4. Nada de código provisório, TODO sem registro ou função vazia fingindo
   funcionar. Se algo não puder ser feito, registre em docs/DECISOES.md
   com motivo e alternativa, e continue com o resto.
5. Escreva os testes de cada critério de aceite da etapa antes de
   declarar a etapa pronta.
6. Rode build Release, todos os testes e o benchmark. Registre os números
   em docs/MEDICOES.md.
7. Ao terminar, responda com:
   - cada critério de aceite da etapa, marcado como cumprido ou não,
     com a evidência (saída do teste ou número medido);
   - arquivos criados e alterados;
   - decisões registradas em docs/DECISOES.md;
   - o que precisa de teste manual meu.
8. Se um critério não for cumprido, a etapa não está pronta: diga o que
   falta e pare.
```

Sobre o esqueleto já entregue (naar-daw-v0.zip): ele PODE servir de referência para o host VST3 da etapa 1, mas não segue esta especificação (usa miniaudio e não tem IPluginInstance). O coder DEVE começar o repositório do zero pela etapa 0.
