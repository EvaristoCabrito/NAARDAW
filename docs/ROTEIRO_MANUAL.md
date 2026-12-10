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

### Para cada plugin: Surge XT, Airwindows Consolidated, Odin 2, Vital, TDR Nova, Valhalla Supermassive e um do MFreeFXBundle

1. Dois cliques no plugin: ele aparece na "Trilha de teste" e o áudio liga sozinho.
2. Tocar notas com A S D F G H J K (instrumentos) ou ouvir o efeito sobre o sintetizador interno (efeitos).
3. "Abrir editor".

- [ ] O editor abre numa janela própria, que fica à frente da janela principal e minimiza junto com ela.
- [ ] Mexer num controle do editor muda o som na hora.
- [ ] Editores redimensionáveis (Surge XT, Vital, TDR Nova): arrastar a borda redimensiona sem tremer e respeita o tamanho mínimo; o botão de zoom do próprio plugin muda o tamanho da janela.
- [ ] Monitor com escala de 150% ou mais: o editor aparece no tamanho certo, sem texto borrado nem cortado.
- [ ] "Salvar estado", mudar vários controles, "Restaurar estado": o som e o editor voltam ao que estava.
- [ ] "Recarregar com o estado": o plugin é destruído e criado de novo com o mesmo som.
- [ ] TDR Nova em fase linear: a linha "Latência" da trilha muda de 0 para o valor do modo, e o log registra "preparado de novo".
- [ ] Valhalla Supermassive: "Cauda" mostra um valor grande ou "infinita".
- [ ] Fechar o editor pelo X e abrir de novo funciona várias vezes seguidas.

### Teclado do computador

- [ ] As 17 teclas tocam notas; segurar várias faz acordes; soltar para a nota.
- [ ] Z/X mudam a oitava e C/V a velocidade (o texto da trilha acompanha).
- [ ] Segurar uma nota e trocar de janela (Alt+Tab): a nota para.
- [ ] Digitando na busca de plugins, as letras não tocam notas.

### Áudio

- [ ] Janela "Áudio": trocar entre Compartilhado e Exclusivo, taxa e bloco, "Aplicar". O som continua, e a linha de estado mostra o formato e a latência novos. Fechar e abrir o programa mantém a escolha.
- [ ] Exclusivo com bloco 128 e um plugin pesado (Vital): 10 minutos tocando sem estalos. A linha "falhas" continua em 0.
- [ ] Com o áudio tocando, desconectar o fone USB ou trocar o dispositivo padrão do Windows: o programa não cai, e o áudio volta no dispositivo novo (a troca completa é da etapa 3).
- [ ] Painel de desempenho (Ctrl+Shift+P): a seção "Áudio" mostra dispositivo, período, carga e falhas.

### CPU com áudio parado

- [ ] Sem plugin carregado e com o áudio desligado, o Process Explorer mostra o `naar.exe` abaixo de 0,1% por 60 s, como na etapa 0.