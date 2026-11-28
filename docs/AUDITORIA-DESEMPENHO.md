# PTZ Studio para OBS – Auditoria de desempenho (v1.0.0 → v1.0.1)

Base: commit `5b50b87` (versão publicada como 1.0.0). Nenhuma função nova foi acrescentada. Watchdog, guardião, reforço
da parada e parada de segurança foram mantidos sem nenhum enfraquecimento.

## 1. Resumo

| # | Achado | Gravidade | Situação |
|---|---|---|---|
| 1 | Com a câmera desligada, a porta fechada ou um erro de rede, a thread que recebe as respostas da câmera **girava sem parar: ~50% de um núcleo** (medido: 48–69%) | **CRÍTICO** | Corrigido + teste automático |
| 2 | Com a câmera fora do ar, o estado alternava Erro ↔ Desconectada; a cada volta repetia a parada de segurança, 5,5 s de ciclo rápido e um aviso no painel | **ALTO** | Corrigido |
| 3 | Painel: `setStyleSheet` a cada 100 ms refazia o estilo e **redesenhava o painel ~39×/s** mesmo sem nada mudar, na thread da tela do OBS | **ALTO** | Corrigido |
| 4 | Painel continuava trabalhando escondido/fechado (timer de 100 ms ativo) | **ALTO** | Corrigido |
| 5 | GameSir desconectado: a busca de controles do DirectInput (`EnumDevices`, que costuma levar de dezenas a centenas de ms) rodava **dentro do ciclo de controle** a cada 2 s, travando a câmera nesse intervalo | **ALTO** | Corrigido (thread própria) |
| 6 | Mexer na velocidade recriava os 12 botões de preset e a lista de câmeras | MÉDIO | Corrigido |
| 7 | Ciclo de controle a 100 Hz o tempo todo, mesmo parado e sem controle | MÉDIO | Corrigido (adaptativo, acorda na hora) |
| 8 | Zoom consultado na câmera a cada 0,6 s o tempo todo | MÉDIO | Corrigido (só quando faz diferença) |
| 9 | Monitor de conexão perguntava à câmera mesmo com respostas chegando | MÉDIO | Corrigido |
| 10 | "No ar" consultava as fontes do OBS 4×/s | MÉDIO | Corrigido (eventos do OBS + reserva 1×/s) |
| 11 | Gravação do arquivo de configurações na thread da tela do OBS | MÉDIO | Corrigido (thread à parte) |
| 12 | Trocar o IP/remover câmera esperava as threads da conexão (até ~0,5 s) na thread da tela do OBS | MÉDIO | Corrigido (em segundo plano) |
| 13 | ~900–1.250 alocações de memória por segundo no ciclo com o GameSir conectado | MÉDIO | Corrigido (2–42/s) |
| 14 | Recepção de rede acordava 5×/s por câmera só para ver se devia sair | BAIXO | Ajustado (2×/s) |
| 15 | Pesquisa ONVIF podia girar até o fim do prazo em caso de erro de rede | BAIXO | Corrigido |

Nada do plug-in roda na thread de vídeo/renderização nem na de codificação do OBS. Ele não usa GPU nem desenha
vídeo: só interface Qt comum. Por isso não há caminho para interferir no encoding, no frametime ou no FPS, a não ser
por CPU, e essa ficou bem abaixo de 0,5% de um núcleo.

## 2. Mapa de consumo – medições antes/depois

### Como foi medido

* **Motor** (`tests/perf-bench.cpp`): o motor real do plug-in contra uma câmera e um GameSir **simulados**. Mede só as
  threads do plug-in, pelo tempo de CPU de cada thread (`/proc/.../schedstat`), além de despertares/s, alocações/s,
  pacotes/s e memória. Cada cenário dura 10 s, depois do tempo de estabilização.
* **Painel** (`tests/ui-bench`): o painel Qt real fora do OBS (plataforma "offscreen") com câmera simulada. Mede a
  thread da tela: CPU, repinturas/s e alocações/s.
* Máquina: Linux, Intel Xeon 2,1 GHz, 2 núcleos (máquina de desenvolvimento). Os valores são **% de UM núcleo**.
  No notebook Dell G5 (mais rápido e com 8 a 12 núcleos lógicos), a fatia do processador inteiro é bem menor:
  0,1% de um núcleo ≈ 0,01% do processador.
* **Não medido aqui:** GPU, frametime, render lag e FPS do OBS no Windows. Ver a seção 9 (roteiro para o PC da
  igreja).

### Motor (threads do plug-in)

| Cenário | CPU antes | CPU depois | Redução | Despertares/s antes → depois | Alocações/s antes → depois | Pacotes/s antes → depois |
|---|---|---|---|---|---|---|
| Câmera não responde, sem controle | **48,6%** | **0,11%** | −99,8% | 136 → 24 | 26 → 1 | 0 → 0 |
| Câmera conectada, parada, sem controle | 0,46% | 0,11% | −77% | 138 → 23 | 15 → 3 | 2,1 → 0,5 |
| Câmera conectada + GameSir em repouso | 0,48% | 0,31% | −36% | 138 → 75 | 904 → 2 | 2,1 → 0,3 |
| PTZ em movimento pelo GameSir | 0,52% | 0,44% | −16% | 141 → 115 | 1.248 → 42 | 6,8 → 5,3 |
| PTZ em movimento pelas setas do painel | 0,50% | 0,45% | −10% | 142 → 117 | 80 → 52 | 8,6 → 6,6 |

Memória residente: ~4 MB, igual antes e depois, e sem crescimento ao longo do tempo.

Em movimento o ganho é pequeno de propósito: a cadência de 100 Hz e o envio de comandos são o que dá suavidade e parada
rápida, então não foram reduzidos.

### Painel (thread da tela do OBS)

| Situação | CPU antes | CPU depois | Repinturas/s antes → depois | Alocações/s antes → depois |
|---|---|---|---|---|
| Painel visível, câmera parada | 0,64% | 0,08% (−88%) | 38,8 → 0,4 | 1.099 → 44 |
| Painel escondido / fechado | 0,32% | 0,009% (−97%) | 0 → 0 | 367 → 3 |
| Painel visível, câmera em movimento | 0,67% | 0,06% (−91%) | 41,6 → 0 | 1.178 → 13 |

### Total estimado do plug-in (motor + painel)

| Cenário | Antes | Depois |
|---|---|---|
| Plug-in instalado, painel fechado, câmera conectada, parada | ~0,8% de um núcleo | **~0,12%** |
| Painel aberto, câmera conectada, parada | ~1,1% | **~0,19%** |
| Câmera desligada (painel aberto) | **~49%** | **~0,19%** |
| GameSir conectado, em repouso, painel aberto | ~1,1% | ~0,39% |
| PTZ em movimento, painel aberto | ~1,2% | ~0,50% |

## 3. Threads (versão nova)

As threads agora têm nome, visível no Process Explorer (aba Threads do `obs64.exe`).

| Thread | Finalidade | Frequência | Ociosa | Custo medido | Orientada a evento? |
|---|---|---|---|---|---|
| **PTZ controle** | Lê o GameSir, aplica zona morta/curva/rampa, envia comandos, reforça a parada | 100 Hz ativo · 60 Hz com GameSir parado · até 10 Hz sem controle | Dorme e acorda **na hora** com setas, atalhos, presets e configurações | 0,05% (ocioso) · 0,27% (GameSir parado) · 0,39% (movendo) | Parcial: o DirectInput não avisa mudanças, então o controle precisa ser lido em ciclo (ver seção 6) |
| **PTZ guardião** | Para a câmera se o ciclo de controle travar com ela em movimento | 10 Hz fixo | Só leituras atômicas, não envia nada | 0,03% | **Mantido assim de propósito** (segurança) |
| **PTZ trabalho** | Lê a posição do zoom (redução de velocidade, número no painel) e o brilho | Sob demanda; 1 leitura a cada 10 s de reserva; 150 ms só enquanto o zoom anda | Bloqueada esperando pedido | 0,001% | Sim (antes: a cada 50 ms) |
| **PTZ rede rx** (1 por câmera) | Recebe as respostas da câmera | Bloqueada no socket; acorda 2×/s para checar se deve sair | Sem CPU enquanto não chega nada | 0,01% | Sim (bloqueio no socket) |
| **PTZ rede saúde** (1 por câmera) | Monitor de conexão (perda e volta da câmera) | 3 s na câmera ativa · 10 s nas outras · não pergunta se houve resposta nos últimos 2,5 s | Dormindo | 0,005% | Parcial (necessário para detectar queda) |
| **PTZ busca controle** | Procura o GameSir (`EnumDevices`) | Só enquanto não há controle conectado, no máximo a cada 2 s | Bloqueada (zero CPU) com o controle conectado | não medido (só Windows) | Sim |
| **PTZ gravação** | Grava o arquivo de configurações | Só depois de mudar uma configuração (agrupa 2 s) | Não existe fora disso | desprezível | Sim |
| **PTZ desliga conexão** | Encerra a conexão de câmera removida/alterada | Só ao trocar IP/porta/remover câmera | Não existe fora disso | desprezível | Sim |

Com 1 câmera, em repouso, ficam **5 threads permanentes**, todas paradas a maior parte do tempo: 23–25 despertares/s
somadas, contra 138/s antes.

## 4. Timers e pontos de polling

| Onde | Antes | Depois |
|---|---|---|
| Painel (`ptz-dock.cpp`) | 100 ms sempre, inclusive escondido; `setStyleSheet` + textos + tooltip a cada vez | 200 ms só com o painel visível e o OBS não minimizado; só atualiza o que mudou |
| "No ar" e câmera trocada pelo controle (`plugin-state.cpp`) | 250 ms (busca de cada fonte por nome no OBS) | Na hora, nos eventos de troca de cena, fim de transição e troca de coleção, mais uma verificação de reserva 1×/s |
| Gravação das configurações | 0,8 s após mudar, na thread da tela | 2 s após mudar, numa thread à parte |
| Janela de configurações | 50 ms (leitura ao vivo do controle) | Igual: só existe com a janela aberta. Ao fechá-la, o motor também para de copiar a leitura detalhada do controle |
| Zoom na câmera | 0,6 s sempre | Ao conectar, enquanto o zoom anda, ao começar um movimento, após preset/Home e 1×/10 s |
| Monitor de conexão | 3 s (todas as câmeras) | 3 s na ativa, 10 s nas demais; pula a pergunta se a câmera respondeu há pouco |
| Leitura do GameSir | 100 Hz sempre | 100 Hz em uso, 60 Hz parado |
| Busca do GameSir | a cada 2 s dentro do ciclo de controle | a cada 2 s numa thread à parte, só sem controle conectado |

## 5. Rede (VISCA)

* Os sockets são criados uma vez por câmera; só são recriados depois de 2 falhas seguidas do monitor (ex.: troca de
  rede do PC). O socket antigo agora fecha sozinho quando a thread de recepção o solta. Antes ele era fechado com a
  thread ainda esperando nele.
* Comandos de movimento só saem quando a velocidade muda (limitados a 1 a cada 40 ms) e há um reenvio de segurança a
  cada 0,4 s enquanto a câmera se move. **Mantido**: se um pacote UDP se perder, a câmera continua obedecendo.
* Reforço da parada: 8 repetições em 5,5 s depois de soltar. **Mantido**: o UDP não garante entrega.
* Timeouts: consulta de saúde 1,2 s, zoom 0,4 s, brilho 0,5 s. Não são agressivos e foram mantidos.
* Tráfego em repouso: de ~2 para ~0,5 pacotes/s.

## 6. GameSir (DirectInput)

| Uso | Frequência adotada | Por quê |
|---|---|---|
| Pan/Tilt e zoom pelo analógico | 100 Hz (10 ms) enquanto fora da zona morta | Suavidade da rampa e parada imediata ao soltar |
| Gatilhos (zoom) e botões | 100 Hz enquanto apertados; 60 Hz parados | O primeiro toque é percebido em no máximo ~16 ms (a cadência do PTZ Studio, já aprovada em uso) |
| Segurar para confirmar (Home/preset) | 100 Hz durante a contagem | Precisão do tempo |
| Perda do controle | Por tempo: 0,3 s seguidos sem leitura | Antes dependia da quantidade de leituras e mudaria com a frequência |
| Procurar controle (desconectado) | 1 busca a cada 2 s, fora do ciclo | `EnumDevices` é lento e não pode travar o controle da câmera |

Cada leitura do controle é um `GetDeviceState`, que custa microssegundos. 60–100 leituras/s ficam em torno de 0,3% de
UM núcleo nesta máquina, bem longe de "milhares de vezes por segundo".

**Observação para o Windows:** sem um ajuste do temporizador do sistema, o Windows arredonda as esperas para
~15,6 ms. Na prática o ciclo "100 Hz" roda a 64–100 Hz, conforme o OBS tenha ou não ajustado o temporizador. A lógica
usa o tempo real de cada passo (`dt`), então a suavidade não depende disso.

## 7. Memória

* Sem vazamentos: os testes com AddressSanitizer não acusam nada.
* Sem crescimento: a fila de mensagens é limitada a 50 e os demais contêineres têm tamanho fixo pela configuração.
* Antes: ~900 alocações/s no ciclo (listas de eixos recriadas a cada passo, nome do controle copiado a cada leitura,
  cópia da leitura ao vivo para uma tela que podia nem estar aberta). Depois: 2/s parado e 42/s em movimento.
* Painel: deixou de recriar os 12 botões de preset e a lista de câmeras a cada ajuste de velocidade.

## 8. Integração com o OBS

* **Thread de renderização/vídeo/codificação:** o plug-in não registra nenhuma fonte, filtro ou callback de
  renderização. Zero trabalho nelas.
* **Thread da tela do OBS:** sobrou só o painel (5×/s, se visível) e a verificação de reserva do "no ar" (1×/s). Disco
  e encerramento de conexões saíram dela. O envio de um comando UDP ao clicar num botão continua na thread da tela,
  mas leva microssegundos e não bloqueia.
* **Chamadas à API do OBS:** busca de fonte por nome 1×/s por câmera com fonte configurada (antes 4×/s), mais uma
  vez a cada troca de cena/transição.
* **Atalhos (thread de atalhos do OBS):** só marcam um estado e acordam o ciclo.

## 9. Como medir no PC da igreja (o que não dá para medir aqui)

No Windows, o próprio plug-in agora grava no **log do OBS ao fechar** o tempo de CPU de cada thread dele e do painel
(*Ajuda > Arquivos de log > Mostrar arquivos de log*, procurar "desempenho do PTZ Studio"). Esse é o número exato do
plug-in no PC real, sem custo durante o uso.

Para comparar o OBS inteiro (CPU, RAM, GPU), use o script `medir-desempenho.ps1`. Ele vem na pasta
`C:\ProgramData\obs-studio\plugins\ptz-studio-obs\ferramentas` e também no .zip. Mantenha as mesmas cenas e fontes do
culto em todos os cenários:

```
powershell -ExecutionPolicy Bypass -File medir-desempenho.ps1 -Cenario "1 - OBS sem plug-in"
powershell -ExecutionPolicy Bypass -File medir-desempenho.ps1 -Cenario "2 - Plug-in, painel fechado"
powershell -ExecutionPolicy Bypass -File medir-desempenho.ps1 -Cenario "3 - Painel aberto, sem câmera"
powershell -ExecutionPolicy Bypass -File medir-desempenho.ps1 -Cenario "4 - Câmera conectada, parada"
powershell -ExecutionPolicy Bypass -File medir-desempenho.ps1 -Cenario "5 - PTZ em movimento"
powershell -ExecutionPolicy Bypass -File medir-desempenho.ps1 -Cenario "6 - GameSir ativo"
```

* Cenário 1: desative o plug-in pelo gerenciador de plug-ins do OBS 32 (menu Ferramentas), se disponível, ou
  desinstale-o temporariamente. Reinicie o OBS.
* Cenário 5: mantenha a câmera se movendo pelas setas ou pelo controle durante os 60 s.
* Cada execução grava uma linha em `medicoes-ptz.csv` e mostra a diferença em pontos e em % contra o cenário 1.
* Anote também, no OBS (*Docks > Estatísticas*): tempo médio de renderização, quadros perdidos por atraso de
  renderização e quadros pulados por atraso de codificação. Com o plug-in eles devem ficar iguais ao cenário 1.

A variação natural do OBS entre duas medições iguais costuma ser maior que o consumo do plug-in. Uma diferença dentro
de ±0,5 ponto de CPU entre os cenários significa "imperceptível".

## 10. Critério de aceitação

| Critério | Situação |
|---|---|
| Em repouso, impacto praticamente imperceptível | ✔ Medido: ~0,12% de um núcleo com o painel fechado (antes ~0,8%; ~49% com a câmera desligada) |
| Sem carga relevante durante a transmissão | ✔ Medido: ≤ 0,5% de um núcleo movendo a câmera com o painel aberto |
| Não interfere no encoding / frametime / FPS | ✔ Pela análise do código (nada nas threads de vídeo/codificação); **confirmar no PC** com o roteiro acima |
| Controle PTZ responsivo | ✔ Teste automático: partida e parada em < 1 ms com o ciclo em repouso (limite do teste: 40 ms) |
| Parada de segurança sob carga | ✔ Guardião mantido a 10 Hz com teste automático novo; watchdog, reforço da parada e parada por perda de controle/câmera inalterados |

## 11. Implementado agora × deixado para depois

**Implementado agora (v1.0.1):** itens 1 a 15 da seção 1, nomes das threads, resumo de CPU no log, script de medição,
`tests/perf-bench.cpp`, `tests/ui-bench` e os testes novos (guardião, ciclo rápido só quando necessário, tempo de
partida/parada, CPU com a câmera desligada).

**Para depois (ganho pequeno ou precisa de teste no PC real):**

| Item | Gravidade | Motivo de esperar |
|---|---|---|
| Temporizador de alta resolução no Windows (ciclo exato de 10 ms sem mexer no sistema todo) | BAIXO | Suavidade já depende do `dt`; mudar só com medição no PC |
| Detectar o GameSir pelo aviso do Windows de "dispositivo conectado" em vez da busca a cada 2 s | BAIXO | A busca já está fora do ciclo; ganho só com o controle desligado |
| "No ar" pelos sinais de ativação de cada fonte, sem a verificação de reserva | BAIXO | Reserva custa ~1 busca/s; sinais exigem cuidado com fontes renomeadas/removidas |
| Uma única thread de recepção para todas as câmeras | BAIXO | Só faz diferença com muitas câmeras |
| Guardião sem despertar quando a câmera está parada | BAIXO | Economia de ~0,03% contra um risco de segurança, mesmo que pequeno: não vale |
