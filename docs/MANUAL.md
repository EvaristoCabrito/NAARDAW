# Manual do NAAR DAW

NAAR DAW by Unlimited Data Games, versão 1.0. Áudio multipista e vídeo na mesma timeline, para Windows 10 22H2 e Windows 11 (64 bits). O NAAR não tem instrumentos nem efeitos próprios: o som e a imagem passam por plugins VST3, CLAP, LV2 e OpenFX instalados no computador. VST2 não é suportado (sem SDK de licença aberta).

## Instalar e desinstalar

- Rode `naar-1.0.0-instalador.exe`. Ele instala só para o seu usuário, sem pedir administrador, em `%LOCALAPPDATA%\Programs\NAAR`, e cria o atalho "NAAR DAW" no menu Iniciar. Os projetos `.naar` passam a abrir no NAAR com dois cliques.
- Para desinstalar: Configurações > Aplicativos > NAAR DAW > Desinstalar. Ficam só os seus dados, em `%LOCALAPPDATA%\NAAR` (configurações, atalhos, cache de plugins, logs e salvamento automático). Apague essa pasta se não for usar mais o NAAR.
- O NAAR não acessa a internet: sem conta, sem telemetria e sem procurar atualizações.

## Primeira abertura

- Na primeira vez, a janela "Plugins" varre os plugins em segundo plano ("Varrendo N de M") e o programa já pode ser usado. Nas aberturas seguintes, a lista sai do cache, sem varrer de novo.
- Pastas lidas: VST3 em `%CommonProgramFiles%\VST3`, CLAP em `%CommonProgramFiles%\CLAP`, LV2 em `%CommonProgramFiles%\LV2` e `%APPDATA%\LV2`, OpenFX em `%CommonProgramFiles%\OFX\Plugins`. Plugins de 32 bits em `%CommonProgramFiles(x86)%` rodam pela ponte de 32 bits. Pastas a mais vão no `settings.json`.
- Um plugin que cai ou trava na varredura vai para "Lista de bloqueio e falhas", com o motivo. "Tentar de novo" varre só ele.
- Janela "Áudio" (Exibir > Áudio): dispositivo, modo Compartilhado ou Exclusivo, taxa e tamanho do bloco. Blocos menores dão menos latência e pedem mais da CPU.

## Projetos

- Arquivo > Novo (Ctrl+N), Abrir (Ctrl+O), Salvar (Ctrl+S), Salvar como (Ctrl+Shift+S). O projeto é um arquivo `.naar` com caminhos relativos à mídia: copie a pasta inteira para levar o projeto a outro computador.
- O NAAR salva sozinho a cada 2 minutos numa cópia à parte. Se ele fechar sem salvar (queda, falta de energia), a próxima abertura oferece recuperar.
- Mídia que sumiu aparece como fora do lugar, e o NAAR oferece localizar o arquivo.

## Trilhas e clips

- Trilha > Nova trilha de áudio, Nova trilha de vídeo ou Novo barramento. Arraste arquivos do Explorer ou do Navegador para a timeline, ou use Importar (Ctrl+I).
- Cortar no cursor (S), apagar (Delete), copiar, colar e duplicar (Ctrl+C, Ctrl+V, Ctrl+D), desfazer e refazer (Ctrl+Z, Ctrl+Y). Ajustar à grade (G) e edição ripple (R) ligam e desligam no menu Editar.
- Cada clip tem ganho e fades nas bordas. Clips de áudio e vídeo do mesmo arquivo ficam vinculados (Editar > Vincular ou Desvincular clips).
- Mudo (M) e solo (Shift+S) da trilha selecionada. Volume, pan, envios e inserts ficam no Mixer e no Inspetor.
- Loop (L) toca o trecho marcado em laço. Espaço toca e para; Home e End vão ao começo e ao fim.

## Gravação e MIDI

- Arme a trilha, escolha a entrada no Inspetor e grave pelo transporte. A latência do dispositivo é compensada: o que você toca cai onde você ouviu. Os arquivos gravados ficam na pasta `gravacoes` do projeto, e parar a gravação vira um passo de desfazer.
- Teclado musical (Ctrl+K): as letras tocam o instrumento da trilha (Z/X mudam a oitava, C/V a velocidade). Teclados MIDI ligados ao computador também tocam, inclusive MPE.
- Clips MIDI abrem no editor de notas (Exibir > Notas). A régua de andamento muda o tempo e a fórmula de compasso, e o metrônomo acompanha.
- Automação: cada parâmetro de trilha ou de plugin tem uma faixa, que se desenha com o mouse ou se grava tocando (Escrever, Toque e Trava).

## Plugins de áudio

- Insira um plugin arrastando do Navegador para a trilha ou pelo Inspetor. Dois cliques no slot abrem o editor do plugin. Plugins sem editor (e LV2 sem interface do tipo Windows) abrem o editor genérico de parâmetros.
- "Isolado", por slot, roda o plugin num processo à parte (`naar-plughost.exe`). Se ele cair ou travar, só aquele slot cala e mostra "plugin caiu"; Recarregar volta com o estado salvo. Plugins de 32 bits rodam sempre isolados.
- A latência dos plugins é compensada em todas as trilhas, tocando e exportando.

## Vídeo

- O preview (Exibir > Vídeo) toca preso ao áudio, com decodificação pela GPU quando o formato permite. O seletor de qualidade (cheia, 1/2, 1/4) alivia máquinas mais fracas, e os proxies de arquivos pesados (4K, HEVC 10 bits) são gerados em segundo plano.
- Cada clip de vídeo tem posição, escala, rotação, recorte, opacidade e modo de mistura (normal, somar, multiplicar, tela). Entre clips: dissolver e fade para preto.
- Efeitos, geradores e transições OpenFX ficam no Inspetor de vídeo, com os parâmetros automatizáveis. Os que desenham sobre a imagem (overlays) aceitam o mouse no preview.

## Exportar

- Arquivo > Exportar (Ctrl+E). Predefinições: Web H.264 e Web HEVC (pelo codificador da GPU), masters ProRes e DNxHR, WAV, FLAC, MP3 e stems (um arquivo por trilha). O arquivo só aparece com o nome final quando a exportação termina bem.
- Sem janela, pela linha de comando:

```powershell
naar.exe --export projeto.naar --preset web-h264 --out video.mp4
```

## Atalhos

| Ação | Atalho |
|---|---|
| Tocar e parar | Espaço |
| Cortar no cursor | S |
| Apagar | Delete, Backspace |
| Desfazer, refazer | Ctrl+Z; Ctrl+Y ou Ctrl+Shift+Z |
| Novo, abrir, salvar, salvar como | Ctrl+N, Ctrl+O, Ctrl+S, Ctrl+Shift+S |
| Importar áudio | Ctrl+I |
| Copiar, colar, duplicar, selecionar tudo | Ctrl+C, Ctrl+V, Ctrl+D, Ctrl+A |
| Mudo, solo da trilha | M, Shift+S |
| Loop | L |
| Aproximar, afastar | = ou +, - |
| Início, fim | Home, End |
| Ajustar à grade, edição ripple | G, R |
| Teclado musical | Ctrl+K |
| Exportar | Ctrl+E |
| Painel de desempenho | Ctrl+Shift+P |

Exibir > Editar atalhos abre o `atalhos.json`, onde cada ação aceita até três combinações; Exibir > Recarregar atalhos aplica sem fechar o programa.

## Quando algo dá errado

- Painel de desempenho (Ctrl+Shift+P): carga do áudio, falhas, tempo de quadro e memória.
- Logs em `%LOCALAPPDATA%\NAAR\logs\naar.log`. Se o programa cair, um relatório (minidump) fica em `%LOCALAPPDATA%\NAAR\crashes`.
- Licenças das bibliotecas usadas: pasta `licencas` da instalação.
