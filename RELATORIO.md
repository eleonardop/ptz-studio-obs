# PTZ Studio para OBS – Relatório de implementação e testes (versão 1.1.0)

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

**Lógica (Linux e Windows), 21 testes, 87 verificações, todos aprovados** (inclui guardião, ciclo adaptativo, lista de presets e funções de velocidade):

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
| 5 | Home | Clicar na casinha | A câmera vai para a posição inicial |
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
| 22 | Configuração antiga | Instalar sobre a 1.0.x | Os presets 1 a 12 viram a lista, com os nomes que já tinham |

## 4. Limitações conhecidas

* Só VISCA (UDP puro e VISCA over IP). VISCA por TCP, serial, Pelco e ONVIF PTZ não estão incluídos.
* A pesquisa automática depende do ONVIF. Câmeras que não anunciam na rede precisam do IP digitado.
* O OBS 31 ou mais antigo não é suportado (Windows 7 também não).
* O brilho usa o comando de "ajuste de vídeo" (04 A1) do PTZ Studio. Se a câmera não responder à consulta, só a
  exposição funciona.
