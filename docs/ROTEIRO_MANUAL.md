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

### Desconectar e reconectar (critério 1)

- [ ] Com uma interface USB (Ableton Push 3 ou Move, ou outra) como saída, tocar um projeto e puxar o cabo. O programa não cai, a barra de transporte mostra "Áudio: aguardando o dispositivo" e o transporte para onde estava.
- [ ] Reconectar o cabo: em até 3 s o áudio volta sozinho e a reprodução continua de onde parou.
- [ ] Repetir em Compartilhado, Exclusivo e Kernel Streaming.
- [ ] Trocar o dispositivo padrão do Windows com o Compartilhado tocando: o som passa para o dispositivo novo.
- [ ] Desconectar com a janela "Áudio" aberta: a lista de dispositivos se atualiza, e escolher outro funciona.

### Kernel Streaming (critério 2, no lugar do ASIO; D-050, D-054)

- [ ] Janela "Áudio", "Kernel Streaming", bloco 64, "Aplicar": a linha de estado mostra período de 64 amostras e a latência.
- [ ] Com outro programa tocando som na mesma saída (navegador com vídeo), o Kernel Streaming não abre. A mensagem diz quais programas estão usando a saída e sugere o Exclusivo.
- [ ] `plugins.naar` (gerado pelo `naar-gen-media plugins`) tocando por 10 minutos a 64 amostras, ouvindo: sem estalos, e a linha "falhas" do painel de desempenho continua em 0.
- [ ] Fase 7 do motor próprio: no mesmo computador e na mesma interface, comparar com um programa que use ASIO (latência que o programa informa, estalos em 64 e 128 amostras, carga). Anotar em `docs/MEDICOES.md`.
- [ ] Fase 8: repetir o Kernel Streaming em interfaces de fabricantes diferentes (Focusrite, RME, Behringer, Native Instruments, a placa da placa-mãe) e anotar quais abrem, o formato e a menor latência.

### MIDI externo (critério 3)

- [ ] Ligar um teclado MIDI USB com o programa aberto: ele aparece na janela "Áudio", em "Entradas MIDI", já marcado. O contador de mensagens sobe ao tocar.
- [ ] Inserir um instrumento (Surge XT) numa trilha: as notas do teclado tocam nele, com velocidade, pitch bend e pressão.
- [ ] Desmarcar a entrada: as notas param de chegar. Fechar e abrir o programa mantém a escolha.
- [ ] Desconectar e reconectar o teclado com o áudio ligado: a entrada volta sozinha.
- [ ] Tocar notas rápidas a bloco 64 e a 1024: a 1024 a demora é maior, mas o ritmo entre as notas é o mesmo que foi tocado (sem notas emboladas no começo do bloco).

### Aprender controlador

- [ ] Inspetor, plugin da trilha, "Aprender...": mexer num botão do editor do plugin e depois num botão do controlador. "Ligar" cria a linha na lista de controladores.
- [ ] Girar o botão físico: o parâmetro muda no som e o editor do plugin acompanha.
- [ ] Salvar, fechar e abrir o projeto: o controlador continua ligado. Apagar pelo "x" desfaz a ligação, e Ctrl+Z a traz de volta.