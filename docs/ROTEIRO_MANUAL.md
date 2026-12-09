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
