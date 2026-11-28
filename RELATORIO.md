# PTZ Studio para OBS – Relatório de implementação e testes (versão 1.2.0)

## Versão 1.2.0: rastreamento por IA, velocidade do preset e teste de recursos

| Recurso | Como funciona | Onde está | Teste automático |
|---|---|---|---|
| Teste de recursos da câmera | Tenta os formatos conhecidos de rastreamento (VISCA 81 0A 11 54, 81 0A 11 A3, página web) e de velocidade do preset (81 01 06 01, 81 01 7E 01 0B). Só marca com prova: estado lido da câmera, tempo de viagem medido (Home → preset, rápido e devagar) ou resposta Sim/Não do operador. Descobre se a câmera responde "aceito" para tudo. Só roda com a câmera fora do ar; devolve a câmera e o rastreamento como estavam | `src/core/features.cpp`, aba Câmeras | `features-test` [1]–[6] |
| Botão IA | Ao lado do ⚙; roxo = ligado; estado lido da câmera a cada 2 s (acompanha o controle remoto); etiqueta IA nas outras câmeras que rastreiam; some se a câmera não tiver rastreamento | `ptz-dock.cpp`, `engine.cpp` | `features-test` [7], `plugin-tests` [L] |
| Regra 1 | Setas, analógico e zoom desligam o rastreamento antes do primeiro movimento | `controller.cpp` | `features-test` [7], `plugin-tests` [L] |
| Regra 2 | Nenhuma parada automática para a câmera rastreando (reforço de parada, troca de câmera, reconexão, fechar o OBS) | `controller.cpp` | `features-test` [7], [9] |
| Regra 3 | Preset e Home desligam o rastreamento antes de mover | `controller.cpp`, `engine.cpp` | `features-test` [7], [10] |
| Regra 4 | Ligar com a câmera no ar pede confirmação (desligar nunca é bloqueado) | `engine.cpp` | `features-test` [8] |
| Rastreamento por cena | Coluna "Rastreamento IA" (Ligar/Desligar); "Ligar" espera a câmera chegar ao preset (posição parada por 0,6 s ou 3 s) | `plugin-state.cpp` | `features-test` [10], `plugin-tests` [N] |
| GameSir e atalhos | Função "Rastreamento por IA (liga/desliga)"; atalhos "liga/desliga" e "Desligar" | `input`, `plugin-main.cpp` | — |
| Velocidade do preset | Barra Preset; caixa "Preset na mesma velocidade do controle" (grau = máximo do analógico × barra P/T); no ar com o limite ligado, reduzida igual; enviada antes de cada preset (também nas cenas) | `controller.cpp`, `ptz-dock.cpp` | `features-test` [11], `plugin-tests` [M] |

Consumo medido depois das mudanças (Linux, câmera simulada): de 0,12% a 0,50% de um núcleo, igual à 1.1.1. Há uma
thread a mais ("PTZ rastreamento"), que fica dormindo enquanto nenhuma câmera tem rastreamento configurado.

**Ainda não verificado na LJ510 real:** qual formato ela aceita para o rastreamento e para a velocidade do preset, se
ela informa o estado do rastreamento e a posição de pan/tilt, e quanto tempo leva para obedecer depois de sair do
rastreamento. O teste de recursos foi feito justamente para descobrir isso no PC da igreja.

## Versão 1.1.1: correções da auditoria técnica da 1.1.0

Os números são os dos problemas do relatório da auditoria. Cada correção tem um teste automático, que falhava na 1.1.0.

| # | Problema na 1.1.0 | Correção | Teste |
|---|---|---|---|
| 1 | Sem "Fonte no OBS" (ou com a fonte renomeada), o preset de cena na Prévia ia para a câmera que estava no ar | Na dúvida, a câmera conta como no ar: o preset não é enviado e o painel mostra um aviso laranja. Fonte renomeada no OBS é acompanhada sozinha | `plugin-tests` [A], [C] |
| 2 | Um clique no centro das setas mandava a câmera ao Home | Home só segurando meio segundo | `plugin-tests` [E] |
| 3 | Seta podia ficar presa se a janela perdesse o foco | O painel confere a cada 100 ms e solta tudo se a janela perder o foco, abrir uma janela por cima ou o botão do mouse já estiver solto | `plugin-tests` [F], [G], [H] |
| 1b | Preset e Home moviam a câmera no ar sem aviso | Nova opção "Presets e Home no ar": pedir confirmação (padrão), bloquear ou permitir | `engine-safety-test` [9], `plugin-tests` [J] |
| 4, 5 | Zoom parado de 1% a 10%; gatilhos ignoravam a % | A % do zoom vale na velocidade de saída, para todos os comandos de zoom | `core-tests` |
| 6 | Uma leitura falha do GameSir virava desconexão | Falhas por menos de 0,15 s só pulam a leitura; acima disso, desconexão e parada | `engine-safety-test` [4] |
| 7 | Combinação dependia da ordem dos botões | Vale a combinação em qualquer ordem; o botão sozinho espera 0,15 s (Parar nunca espera) | `core-tests` |
| 8 | Tela e controle mudando configurações juntos perdiam mudanças (50 de 150) | Ler-alterar-aplicar numa trava só; a velocidade mudada pelo controle não é desfeita pela tela nem pela janela de configurações | `engine-safety-test` [7] |
| 9 | "Gravado na câmera" sem conexão | Sem conexão: "NÃO foi gravado"; "gravado" só depois da resposta da câmera | `core-tests`, `engine-safety-test` [10] |
| 10 | Vigia de 600 ms nunca disparava | O painel confirma o botão a cada 100 ms; sem confirmação por 0,6 s, o motor para sozinho (também se a tela do OBS travar) | `core-tests`, `engine-safety-test` [8], `plugin-tests` [I] |
| 11 | Preset de cena bloqueado nunca era reenviado; câmera que não é a ativa não confirmava | Preset bloqueado espera a câmera sair do ar (se a cena ainda estiver na Prévia); câmera não ativa recebe até 3 envios e o painel avisa sem resposta | `plugin-tests` [B], `engine-safety-test` [11] |
| 14 | Estado do foco automático em 3 lugares, com acessos simultâneos sem proteção | Um lugar só (o motor); o botão AF acompanha o controle e os atalhos | `engine-safety-test` [13] (ThreadSanitizer), `plugin-tests` [K] |
| 15 | Arquivo principal ausente com cópia .bak: padrões carregados | A cópia de segurança vale também quando o arquivo principal some | `plugin-tests` [D] |
| 16 | Atalhos gravados só ao fechar o OBS | Gravados 1 s depois de mudar | (só no OBS real) |
| 17 | Busca e teste de câmera em threads soltas | O OBS espera essas tarefas terminarem antes de fechar | (só no OBS real) |
| 18 | UDP puro: resposta atrasada lida como outra (brilho lido 0 em vez de 55) | Espera de 1 s depois de uma consulta sem resposta; formato do brilho conferido; tempo de espera acompanha a câmera (câmera com 600 ms de atraso volta a ter o zoom lido) | `engine-safety-test` [5], [12] |

Ainda pendentes (grupos 3 e 4 do plano): ações próprias para o Stream Deck (12), mais de uma fonte por câmera (13),
ONVIF em todas as placas de rede (19), 100% de Pan/Tilt = velocidade máxima da câmera (20), instalador assinado (21),
timer de alta resolução e aviso de USB do Windows (desempenho).

## 1. O que foi feito

Um plug-in nativo do OBS Studio (C++ com Qt 6, igual aos plug-ins oficiais) que reaproveita a lógica do PTZ Studio
(repositório `ptz7`), reescrita em C++:

| Pedido | Onde está |
|---|---|
| Painel no OBS com as 8 setas e Home no centro (sem joystick virtual); deitado embaixo, em pé na lateral; câmeras em botões | `src/plugin/ptz-dock.cpp` (`PtzDock`) |
| Presets em lista de texto (duplo clique aciona; + Novo, Gravar, Renomear, tirar da lista) | `src/plugin/ptz-dock.cpp` (`PtzPresetsDock`) |
| Velocidade pelo controle/atalho (passo ou valor exato, botão escolhido pelo usuário) | `src/core/engine.cpp` (`adjustSpeed`) |
| Pesquisa das câmeras (ONVIF na rede + teste de porta/protocolo) | `src/core/net.cpp` (`discovery`), aba Câmeras |
| Protocolos: VISCA por UDP puro e VISCA over IP (cabeçalho Sony, número de sequência) | `src/core/visca.cpp`, `net.cpp` |
| Controles graduais: zona morta, curva, velocidade mín./máx., aceleração e desaceleração | `src/core/motion.cpp` |
| Controle pelo joystick (GameSir Nova 2 Lite, DirectInput, USB/Bluetooth) | `src/platform/joystick-dinput.cpp`, `src/core/input.cpp` |
| Configuração e mapeamento dos controles (Detectar entrada, combinações, gatilhos analógicos) | aba Controle e mapeamento |
| Velocidade de zoom/pan/tilt de 1% a 100% (painel e configurações) | painel + aba Movimento |
| Evitar movimentos indevidos (tolerância contra diagonal, um eixo por vez, preset ganha do analógico, sem soma painel + controle) | `motion.cpp`, `controller.cpp` |
| **Extra:** Pan/Tilt mais lento conforme o zoom fecha (posição lida da câmera) | `controller.cpp`, `engine.cpp` |
| **Extra:** Preset ligado à cena (Prévia ou Programa; não envia se a câmera da cena já estiver no ar) | `plugin-state.cpp`, aba Cenas e ao vivo |
| **Extra:** Aviso "NO AR" e velocidade limitada com a câmera no ar | `plugin-state.cpp`, painel |
| **Extra:** Atalhos do OBS (servem para Stream Deck) | `src/plugin-main.cpp` |

Também vieram do PTZ Studio: foco (manual, automático, um toque), brilho/exposição, presets com nome, várias câmeras,
reforço da parada (UDP), watchdog, guardião em thread própria, parada ao perder o controle ou a câmera, confirmação e
reenvio de presets, "segurar para confirmar" no Home e no Gravar preset.

### Como o plug-in roda

* O ciclo de controle roda numa **thread própria**, separada da tela do OBS: a cada 10 ms quando algo se move, mais
  espaçado em repouso, e acorda na hora com qualquer comando (ver `docs/AUDITORIA-DESEMPENHO.md`). Se a tela do OBS travar,
  a câmera continua obedecendo ao controle e para quando ele é solto.
* Um **guardião** (outra thread) manda parar a câmera se o ciclo de controle travar com ela em movimento.
* Uma thread de trabalho lê a posição do zoom (para a redução de velocidade) e o brilho, só quando faz diferença.
* Consumo medido (v1.0.1): ~0,12% de um núcleo em repouso com o painel fechado e ≤ 0,5% movendo a câmera com o painel
  aberto. Detalhes, medições antes/depois e roteiro de medição no PC: `docs/AUDITORIA-DESEMPENHO.md`.
* Cada câmera tem a sua conexão; o painel e o controle comandam a câmera escolhida na lista.

### Instalação e compatibilidade

* Compilado contra o OBS 32.0.4 (Qt 6.8), o que permite usar no OBS 32 e no 33.
* O instalador coloca a DLL na estrutura nova de pastas do OBS 33 (`ProgramData\obs-studio\plugins\ptz-studio-obs\`)
  e também na estrutura antiga (`bin\64bit`) usada pelo OBS 32. O OBS 33 carrega a nova e ignora a antiga.
* O GitHub Actions compila, roda os testes e gera o **instalador .exe** e um **.zip** para instalação manual
  (artefato "PTZ-Studio-OBS-Windows" de cada execução).

## 2. Testes automáticos (rodam a cada envio ao GitHub)

**Lógica (Linux e Windows), 25 testes, 143 verificações, todos aprovados** (inclui guardião, ciclo adaptativo, lista de presets, funções de velocidade, zoom em qualquer %, combinações em qualquer ordem, vigia e confirmação da gravação):

* bytes VISCA de pan/tilt/zoom/preset/Home, cabeçalho do VISCA over IP e leitura das respostas;
* analógico para a direita move só o Pan; ao soltar, a parada sai no mesmo ciclo e é reforçada e depois termina;
* aceleração gradual (a velocidade sobe aos poucos);
* **sem inversão vertical**: analógico para cima = tilt para cima;
* **sem diagonal indesejada**: horizontal com pequeno desvio não mexe o tilt;
* preset ganha do analógico (o analógico é ignorado até voltar ao centro);
* watchdog para a câmera sem entrada;
* velocidade menor com a câmera no ar e com o zoom fechado (nunca chega a zero);
* painel e controle não somam velocidade;
* leitura do DirectInput (eixo Y, direcional, gatilhos no eixo Z);
* "segurar para confirmar" no Home (toque curto não dispara; segurado dispara uma vez);
* zoom pelos gatilhos proporcional à pressão e zerado ao soltar;
* configurações com valores fora da faixa são corrigidas.

**Rede com câmera SIMULADA (Linux), aprovado:** um programa de teste se faz passar por câmera em UDP local. Confere a
descoberta de porta e protocolo, a conexão, que a seta da direita gera comandos para a direita, que soltar gera a
parada e o reforço, a leitura da posição do zoom e o preset por cena. O mesmo teste roda com os detectores de erros de
memória (AddressSanitizer) e de concorrência entre threads (ThreadSanitizer), sem nenhum problema encontrado.

**Segurança do motor com câmeras e GameSir SIMULADOS (Linux), 13 cenários, com AddressSanitizer e ThreadSanitizer:**
fechar o OBS em movimento, queda de rede, GameSir desconectando, soluços do GameSir, câmera lenta (600 ms), troca
rápida de câmera, tela e controle mudando configurações juntos, painel travado com a seta apertada, presets e Home com
a câmera no ar, gravar com e sem conexão, preset de cena para outra câmera, resposta atrasada no UDP puro e foco
chamado por duas threads (`tests/engine-safety-test.cpp`).

**Lado OBS/Qt fora do OBS (funções do OBS simuladas), 11 grupos, 29 verificações:** proteção de cena na Prévia (com e
sem fonte, fonte renomeada), preset esperando a câmera sair do ar, Home só segurando, seta segurada com perda de foco,
janela por cima e tela travada, confirmação no ar, foco automático e arquivo de configurações (`tests/plugin-tests`).

**Compilação:** o plug-in inteiro também compila sem erros e sem avisos no Linux (OBS 30 / Qt 6.4), além do Windows
pelo GitHub Actions.

## 3. Testes que dependem da câmera, do controle e do OBS reais

Nenhum destes foi simulado ou dado como aprovado. Eles precisam ser feitos no PC da igreja:

| # | Teste | Como fazer | Resultado esperado |
|---|---|---|---|
| 1 | O OBS carrega o plug-in | Abrir o OBS; **Ajuda > Arquivos de log** | "PTZ Studio carregado"; painel em Docks |
| 2 | Pesquisa ONVIF | Configurações > Procurar câmeras na rede | A LJ510 aparece (depende de a câmera anunciar ONVIF e de o roteador permitir multicast) |
| 3 | Porta e protocolo | Descobrir porta e protocolo com o IP da câmera | Pelo menos uma combinação "respondeu" |
| 4 | Setas do painel | Segurar cada uma das 8 setas | A câmera vai na direção certa e para ao soltar |
| 5 | Home | Clicar rápido na casinha; depois segurar meio segundo | O clique rápido não faz nada; segurando, a câmera vai para a posição inicial |
| 6 | GameSir por USB e por Bluetooth | Ligar o controle | "Controle: …" no painel; eixos se mexendo na leitura ao vivo |
| 7 | Movimento gradual | Inclinar o analógico aos poucos | Velocidade proporcional, partida suave, sem tranco |
| 8 | Sem diagonal / sem inversão | Mover só na horizontal e só na vertical | Nenhum eixo extra; cima = cima |
| 9 | Gatilhos RT/LT | Apertar aos poucos e soltar | Zoom proporcional à pressão; para ao soltar |
| 10 | Redução com o zoom | Zoom no máximo e mover | Movimento bem mais lento; "P/T ×…" no painel |
| 11 | Presets | Gravar e acionar pelo painel, controle e atalho | A câmera vai ao preset |
| 12 | Preset por cena | Ligar uma cena a um preset e trocar de cena | A câmera vai ao preset (Prévia no Modo Estúdio) |
| 12b | Proteção da cena | No Modo Estúdio, pôr na Prévia uma cena com a câmera que está no Programa | O preset não é enviado; aviso no painel |
| 13 | NO AR | Escolher a fonte da câmera e colocar a cena no Programa | "NO AR" aparece; velocidade limitada |
| 14 | Brilho e exposição | Botões Brilho/Exp | Se a LJ510 não aceitar o brilho (04 A1), o painel avisa |
| 15 | Controle em segundo plano | Usar o controle com outra janela em primeiro plano | O controle continua funcionando |
| 16 | Queda de rede | Tirar o cabo da câmera com ela em movimento | A câmera para; a bolinha fica vermelha e volta sozinha |
| 17 | Fechar o OBS com a câmera movendo | Fechar o OBS segurando uma seta/analógico | A câmera recebe a parada |
| 18 | Formato do painel | Arrastar o "PTZ Studio" para a faixa de baixo e depois para a lateral | Deitado embaixo, em pé na lateral |
| 19 | Lista de presets | Um clique numa linha; depois duplo clique | Um clique só seleciona; duplo clique move a câmera |
| 20 | + Novo / Gravar / Renomear / − | Criar, regravar, renomear e tirar um preset | Lista atualizada; a câmera grava a posição |
| 21 | Velocidade pelo controle | Mapear "Velocidade Pan/Tilt +" num botão (ou combinação) e apertar | A barra do painel sobe 10% e a câmera fica mais rápida |
| 22 | Configuração antiga | Instalar sobre a 1.0.x ou 1.1.0 | Os presets e as configurações continuam |
| 23 | Seta presa | Segurar uma seta e dar Alt+Tab | A câmera para na hora |
| 24 | Câmera no ar | Com a câmera no Programa, duplo clique num preset; no GameSir, apertar o botão do preset | No painel aparece a pergunta ("Não" não move); no GameSir, só move apertando de novo em até 2 s |
| 25 | Sem "Fonte no OBS" | Apagar a fonte da câmera e pôr na Prévia uma cena com preset | Preset não enviado; aviso laranja no painel |
| 26 | Gravar sem rede | Tirar o cabo da câmera e clicar em Gravar | "NÃO foi gravado" |
| 27 | Soluço do Bluetooth | Mover pelo GameSir por Bluetooth longe do PC | Nenhum tranco nem "Controle desconectado" em falhas curtas |
| 28 | Atalhos | Mudar um atalho e fechar o OBS pelo Gerenciador de Tarefas | O atalho continua lá ao abrir o OBS |
| 29 | Teste de recursos | Com a câmera fora do ar, escolher um preset longe do Home e clicar em **Testar recursos da câmera** | O resultado diz qual comando de rastreamento e de velocidade a LJ510 aceita (ou que não aceita) |
| 30 | Botão IA | Ligar pelo painel, pelo GameSir e pelo controle remoto da câmera (F3); desligar pelos três | A câmera segue a pessoa; o botão fica roxo e apaga junto com o controle remoto |
| 31 | Assumir o comando | Com o rastreamento ligado, mover pelas setas e pelo analógico | O rastreamento desliga e a câmera obedece na hora (se demorar, anotar quanto) |
| 32 | Preset com rastreamento | Com o rastreamento ligado, chamar um preset | O rastreamento desliga e a câmera vai ao preset |
| 33 | Cena "Pregação" | Ligar a uma cena preset + "Ligar" rastreamento e colocar a cena no Programa | A câmera vai ao preset e só depois começa a seguir |
| 34 | Velocidade do preset | Barra Preset em 20% e em 100%; depois a caixa "mesma do controle" | A ida ao preset fica mais lenta/rápida; com a caixa, acompanha a barra P/T |

## 4. Limitações conhecidas

* Só VISCA (UDP puro e VISCA over IP). VISCA por TCP, serial, Pelco e ONVIF PTZ não estão incluídos.
* A pesquisa automática depende do ONVIF. Câmeras que não anunciam na rede precisam do IP digitado.
* O OBS 31 ou mais antigo não é suportado (Windows 7 também não).
* O brilho usa o comando de "ajuste de vídeo" (04 A1) do PTZ Studio. Se a câmera não responder à consulta, só a
  exposição funciona.
