# PTZ Studio para OBS – Relatório de implementação e testes (versão 1.2.4)

## Versão 1.2.4: correções da auditoria da 1.2.3 (sem mudar a arquitetura)

Correção de manutenção antes do teste físico. Os IDs são os do relatório da auditoria da 1.2.3. Nada mudou no
compartilhamento do DirectInput, no ativar/desativar, nos STOPs, na IA, no ON AIR, nos presets, nas cenas, nas setas,
no teclado, no VISCA nem na instalação.

| ID | Problema na 1.2.3 | Correção na 1.2.4 | Teste |
|---|---|---|---|
| M1 | O "centro" do analógico (ao conectar ou reativar) era a zona morta pura: com 0% (ou abaixo da folga do analógico), o GameSir nunca mais movia e o painel ficava em "Solte o analógico" | Centro = `max(2%, zona morta)` em Pan, Tilt e Zoom (`interp::sticksCentered`), o mesmo piso de 2% que o controlador usa para "parado". Os padrões (12%, 12%, 10%) não mudaram | `core-tests` `centro_do_controle_com_piso_de_2_por_cento`; `j8-zona-morta-baixa` |
| B2 | Se o GameSir caía enquanto o plug-in esperava o centro, o painel continuava em "Solte o analógico" sem controle | Na queda, `joyNeedCenter_` e `joyHeldAtConnect_` são limpos. Na volta, tudo é calculado de novo: centro exigido e botão que já estava apertado só vale depois de solto e apertado de novo | `j9-queda-esperando-centro` |

**Textos corrigidos (sem mudança de comportamento):**
* **I1.** Desativado, o plug-in solta o dispositivo (`Unacquire` + `Release`) e o DirectInput da thread do ciclo. A
  thread de busca **continua viva, dormindo**, com o objeto DirectInput dela, que não abre nenhum dispositivo.
* **I2.** Um pedido de busca que já estava na fila pode ainda fazer **uma** enumeração depois de desativar. Enumerar
  só lista os controles: abrir e adquirir só acontece em `poll()`, que não é chamado com o joystick desativado.
* **I5.** Os totais de testes têm duas medidas: **linhas `[ok]`** (o `core-tests` conta 1 por grupo e o
  `engine-sim-test` imprime "ok:" e não entra) e **verificações individuais** (cada conferência). Elas não são a
  mesma coisa; a tabela abaixo dá as duas.
* **I7.** O nome do passo do Actions passou a citar também a auditoria da 1.2.3 (as anteriores continuam no nome).
* **B1.** Os reforços de STOP da 1.2.2 continuam iguais: depois do último movimento que o plug-in mandou (GameSir,
  setas ou atalhos, inclusive ao desativar no meio do movimento), STOPs saem por cerca de **6 s** (aos 0,03, 0,09,
  0,25, 0,6, 1,2, 2,0, 3,5 e 5,5 s). Se o PTZ Studio Windows mover a mesma câmera nesse intervalo, ela pode dar
  trancos. Espere uns 6 s depois do último movimento pelo plug-in antes de mover pelo outro programa.

**Resultado da suíte (Linux, ASan/UBSan e TSan):**

| Suíte | Linhas `[ok]` | Verificações individuais |
|---|---|---|
| `core-tests` (lógica; também no Windows) | 27 (1 por grupo) | 308 |
| `engine-sim-test` (ASan/UBSan e TSan) | 0 (imprime "ok:") | 32 |
| `engine-safety-test` (ASan/UBSan e TSan) | 90 | 90 |
| `features-test` (ASan/UBSan e TSan) | 104 | 104 |
| `ia-safety-test` (ASan/UBSan e TSan) | 348 | 348 |
| `plugin-tests` (ASan) | 57 | 57 |
| **Total** | **626** | **939** |

Na 1.2.3, as mesmas medidas eram 563 linhas `[ok]` e 719 verificações individuais. Nenhum teste foi retirado ou
afrouxado: a 1.2.4 só acrescenta (o grupo `centro_do_controle_com_piso_de_2_por_cento` com 158 verificações, e os
cenários `j8` e `j9` com 31). Os cenários novos falham na 1.2.3 (19 de 23 no `j8`, 1 de 8 no `j9`) e passam na 1.2.4.

## Versão 1.2.3: joystick ativo/desativado (usar o mesmo GameSir no PTZ Studio Windows)

**O que mudou.** Um ícone de controle no topo do painel, entre o **IA** e o ⚙ (30 × 30, o mesmo tamanho do IA). Azul
= **Joystick ativo**; cinza e riscado = **Joystick desativado**. Um clique alterna, e a preferência é gravada na hora
(`joystickEnabled`, que já existia na caixa "Usar controle físico" das Configurações; instalação nova e arquivo
antigo = ativo).

**Como o GameSir é liberado.** O plug-in lê o controle pelo DirectInput 8 no modo *não exclusivo* e *em segundo plano*
(`DISCL_BACKGROUND | DISCL_NONEXCLUSIVE`), o mesmo modo do PTZ Studio Windows (`DirectInputPad.cs`: `Background |
NonExclusive`). Nenhum dos dois pega o controle com exclusividade. Ao desativar:
1. no mesmo ciclo de controle, eixos, gatilhos e botões do GameSir são zerados e o controlador manda o STOP do
   movimento dele, como ao soltar o analógico (setas, atalhos, presets, cenas e IA não mudam; não é o Parar geral);
2. logo depois desse ciclo, `Joystick::suspend()` faz `Unacquire` e `Release` do dispositivo e `Release` do
   DirectInput da thread do ciclo: nenhum dispositivo fica aberto e o plug-in para de ler (zero leituras). A thread
   de busca continua viva, dormindo, com o objeto DirectInput dela (sem dispositivo); um pedido de busca que já
   estava na fila pode fazer uma enumeração, que só lista os controles (texto corrigido na 1.2.4). Soltar não espera
   nada (o ciclo de controle não para).

Ao reativar, a leitura abre tudo do zero (DirectInput, busca e dispositivo). Valores antigos não são reaproveitados.
Se o analógico estiver inclinado, ele só move depois de passar pelo centro. Um botão que já estava apertado só vale
depois de solto e apertado de novo. Se o controle não aparecer em 4 s, o painel avisa e a busca continua (a
preferência não muda sozinha). A mesma proteção do analógico vale quando o GameSir reconecta sozinho.

**Usar no PTZ Studio Windows.** Com o OBS aberto, clique no ícone (Joystick desativado) e use o GameSir no PTZ Studio
Windows. Para voltar, solte (ou feche) o PTZ Studio Windows e clique de novo no ícone. Como os dois usam o modo não
exclusivo, o Windows deixa os dois abrirem o controle ao mesmo tempo; a alternância serve para **só um** programa
mandar comandos à câmera por vez.

| Teste (`tests/ia-safety-test.cpp`, ASan/UBSan e TSan) | Confere |
|---|---|
| `j1-desativar-em-movimento` | STOP do movimento do GameSir em menos de 100 ms; controle solto; zero leituras e zero comandos depois, com o analógico ainda inclinado; sem "parada de segurança" |
| `j2-desativado-sem-mexer-no-resto` | IA continua ligada (nenhum STOP para a câmera rastreando); setas do painel, atalho de teclado, preset e Parar funcionam |
| `j3-reativar-inclinado` | Analógico inclinado e X apertado ao reativar: nada se move e nada dispara; depois do centro, move; botão solto e apertado de novo funciona |
| `j4-reativar-centro` | Reativa e conecta; nenhum movimento sozinho; o analógico move e para |
| `j5-reativar-sem-controle` | GameSir indisponível: avisa, a preferência continua "ativo"; quando ele aparece, volta a funcionar |
| `j6-desconectar-reconectar` | Queda do controle no movimento = STOP (como na 1.2.2); volta inclinado: só move depois do centro |
| `j7-alternar-varias-vezes` | 20 alternâncias com o analógico mexendo: 20 solturas, nenhum movimento com o joystick desativado |
| `core-tests` `controle_fisico_soltar_e_reabrir` | No Windows (Actions), com o leitor DirectInput de verdade: soltar e reabrir 5 vezes sem travar (menos de 250 ms) |
| `plugin-tests` [D] e [Q] | Ícone sem texto, 30 × 30; um clique alterna e grava na hora (o arquivo relido tem o mesmo estado); instalação nova e arquivo antigo = ativo |

**Depende do GameSir e do Windows reais** (não dá para simular aqui):
* o PTZ Studio Windows lendo o GameSir com o plug-in desativado (e também ativo, já que os dois são não exclusivos);
* a alternância entre os programas, fechar e abrir o PTZ Studio Windows, reativar e desativar sem reiniciar o OBS;
* o controle pelo Bluetooth e pelo cabo;
* o tempo real que o Windows leva para devolver o controle depois do `Release`.

**Limitações:**
* Com o joystick ativo nos dois programas, os dois mandam comandos para a câmera ao mesmo tempo: use um de cada vez.
* Reforços de STOP por cerca de 6 s depois do último movimento do plug-in (ver B1 na 1.2.4).
* Mesmo com o joystick desativado, o plug-in continua conectado à câmera. Se essa conexão cair e voltar enquanto o PTZ
  Studio Windows estiver movendo a câmera, o plug-in manda o STOP de reconexão da 1.2.2, e a câmera para. É só mover
  de novo.

## Versão 1.2.2: correções da auditoria técnica e de segurança da 1.2.1

Os IDs são os do relatório da auditoria da 1.2.1. Cada correção tem um teste automático novo em
`tests/ia-safety-test.cpp` (cenários `a…` e `s1`, com ASan/UBSan e ThreadSanitizer) ou em `tests/plugin-tests`
(grupos O e P). Os cenários falhavam na 1.2.1 ou não existiam. Nenhuma proteção de STOP foi retirada.

| ID | Problema na 1.2.1 | Correção na 1.2.2 | Teste |
|---|---|---|---|
| N01 | IA pela página web, estado **IA?** e página fora do ar: nenhum movimento manual saía e o aviso se repetia dezenas de vezes | Depois de um "desligar" que falhou, o movimento sai na hora; o "desligar" é tentado de novo a cada movimento (um por vez na fila); o aviso sai uma vez. A espera de até 2 s pelo "desligar" volta quando a página responder | `a11-http-fora-do-ar`, `a11b-http-volta` |
| P01 | O instalador era publicado antes de os testes de segurança terminarem | Publicação num job próprio, que só roda com o job Linux (testes) e o Windows aprovados | workflow |
| A10 | Durante a pergunta Sim/Não do teste de recursos, a câmera que entrava no ar seguia com a IA ligada (6 s no teste) | A pergunta confere o "no ar" a cada 200 ms; no ar, ela sai da tela e o teste desliga a IA na hora (0,2 s no teste) | `a10-pergunta-no-ar` |
| A7 | Sem saber se a câmera está no ar, a velocidade não era limitada | O limite de velocidade do no ar vale também para "sem saber" (Pan/Tilt, zoom e preset); o painel mostra | `a7-velocidade-desconhecido` |
| S1 | "Aplicar configurações" que reconecta a câmera ativa retomava o movimento com o analógico inclinado | Exige passar pelo centro | `s1-aplicar-com-analogico` |
| S2, S3 | "Movimentos parados" com a IA ainda ligada (rede caída, página fora do ar) | A mensagem diz o que aconteceu: sem conexão, a parada não chegou; IA não desligada; página ainda confirmando. Pela página, "ligado/desligado" só aparece quando ela responde | `a6-parar-sem-mentir` |
| R10 (A6b) | Pela página web, "resposta 200" valia como "desligado" mesmo se a página não obedecesse | Só diz "confirmado" quando o texto da página bate com o estado pedido. Se ela mostra o estado oposto (textos já conhecidos, ou página que o teste provou mostrar o estado), avisa uma vez e o botão fica **IA?**. Sem como conferir, diz só que a página aceitou | `a6-parar-sem-mentir` (A6c) |
| S4 | Parar não dizia que outra câmera continuava rastreando | Mantido o comportamento (Parar vale para a câmera ativa); a mensagem lista as outras câmeras com a IA ligada | `a6-parar-sem-mentir` |
| A1 | Trocar de câmera não cancelava a IA agendada pela cena | Cancela, na câmera anterior e na nova | `a1-troca-cancela-agendada` |
| A2 | Foco à mão não cancelava a IA agendada | Cancela | `a2-foco-cancela-agendada` |
| A16 | No teste pela página web, o "ligar" saía mesmo se o teste fosse parado durante a 1ª leitura | Confere o cancelamento e o no ar entre os passos; o "desligar" sai sempre | `a16-sonda-pagina-cancelada` |
| R06 | O teste do repositório passava sem reproduzir o risco (original igual à barra) | Teste novo com original 20 e barra 12. A original continua sem poder voltar (não há leitura padrão); o aviso aparece também antes de começar | `a15-velocidade-original` |
| R08 | Sem teste do lado do plug-in | Sem fonte ou com fonte apagada, o motor recebe "sem saber"; no Programa, "no ar" | `plugin-tests` [O] |
| R17 | Sem teste | "Desligar IA" da cena com a câmera no ar vai na hora | `plugin-tests` [P] |
| R26 | Formato `81 01 06 01` (fora do padrão) podia ser escolhido à mão sem prova | Aviso na lista e no manual; continua possível (o teste comprova) | — |

Não mudou nesta versão: **R14** (câmera de suporte parcial não é marcada como IA?: sem comando que a desligue, o IA?
não teria saída; o aviso do teste continua), **R18** (mais de uma fonte por câmera), **R19** (fechar o OBS deixa a IA
ligada, por projeto) e **R26** no hardware (só a câmera real dirá como ela trata os comandos fora do padrão). A
velocidade original de ida ao preset continua sem poder ser devolvida.

## Versão 1.2.1: correções da auditoria técnica e de segurança da 1.2.0

Os IDs são os da matriz de risco da auditoria. Cada correção tem um teste automático em `tests/ia-safety-test.cpp`
(câmeras, página web e GameSir simulados, com ASan/UBSan e ThreadSanitizer), que falhava na 1.2.0.

**Arquitetura das paradas (STOP).** Três tipos, com regras diferentes:
1. *Fim de um movimento que o plug-in mandou:* sai **sempre**, mesmo com a câmera rastreando ou em teste, para a
   câmera que recebeu o movimento. Na troca de câmera, os reforços vão para a câmera antiga ("despedida"), não para
   a nova. Se a conexão cai no meio de um movimento, o STOP sai assim que ela volta.
2. *Reforços automáticos* (repetições e a parada ao reconectar): **não** vão para câmera rastreando, em teste ou com o
   estado da IA desconhecido (regra 2).
3. *Parar movimentos* (atalho do OBS e botão X do GameSir, agora a mesma função): desliga a IA da câmera ativa,
   cancela a IA agendada pelas cenas e o teste de recursos, manda o STOP e exige o analógico no centro antes de
   mover de novo.

| ID | Problema na 1.2.0 | Correção na 1.2.1 | Teste |
|---|---|---|---|
| R01 | IA agendada pela cena ligava depois de Parar, de outro preset, do Home ou com o operador movendo (aos 12 s) | Cancelada por qualquer ação do operador; espera a câmera parar (±2 unidades por 0,6 s, até 60 s) em vez de ligar aos 12 s; aparece no painel como **IA…** | `ia-depois` (5 casos) |
| R02 | IA agendada ligava no ar sem confirmação (até em "Bloquear") | Revalida na hora: câmera no ar ou sem saber → não liga e avisa (cenas do Programa continuam ligando) | `p6-no-ar`, `p7-troca` |
| R03 | Teste de recursos engolia todo STOP | Tipo 1 sempre sai; Parar cancela o teste | `sonda-parar`, mapa do STOP |
| R04 | Teste não parava ao entrar no ar nem ao fechar a janela | Confere o "no ar" antes de cada movimento (para com STOP); fechar a janela interrompe | `sonda-parar` |
| R05 | "Parar teste" mandava Home, preset e posição | Interrompido = STOP e nenhum movimento depois | `p9-velocidade` |
| R06 | Teste deixava a velocidade de preset no máximo ou no mínimo | Todo formato aceito fica com a velocidade da barra Preset; o resultado lista o que mudou | `p9-velocidade` |
| R07 | X do GameSir não desligava a IA | Mesma função do atalho Parar | `p1b-parar-gamesir` |
| R08 | "No ar desconhecido" valia como "fora" | Vale como no ar para pedir confirmação (preset, Home e IA); painel mostra "Sem saber se está no ar" | `p6-no-ar` |
| R09 | Ao abrir com a câmera rastreando: 21 a 27 STOPs e painel "desligado" | Estado inicial **IA?**: nenhum reforço até ler o estado (54 lê na hora); A3/página web ficam IA? até o operador agir | `p3-fechar` |
| R10 | Comando de IA sem confirmação | 54: confirmado pela leitura em ~1,6 s; "desligar" perdido é reenviado uma vez ("ligar" nunca é reenviado sozinho); página web que não respondeu não deixa o painel "ligado" | `p2-rede`, `http` |
| R11 | A3 e página web divergiam para sempre | Queda de conexão → IA?; página web lida a cada 5 s (comparando com os textos aprendidos dos nossos comandos) | `p2-rede`, `p3-fechar` |
| R12 | Pela página web, o movimento manual começava 700 ms antes de a IA desligar | O primeiro movimento (e o preset/Home) espera a página confirmar (até 2 s) | `http` |
| R13 | Velocidade do preset perdida na rajada | A nova tentativa manda velocidade + preset juntos (também na câmera de fora) | `p5-preset` |
| R14 | Suporte parcial deixava a câmera rastreando sem aviso | Tenta desligar de novo; se não desligar, aviso para usar o controle remoto (F4); sem estado, pergunta se desligou | `p10-teste-falha` |
| R15 | Teste não devolvia a posição (só IA) nem avisava as mudanças | Devolve e confere a posição; avisa o que mudou; A3 avisa para religar | `p10-teste-falha` |
| R16 | Página web que muda sozinha contava como prova | Prova = o texto muda ao ligar e volta ao de antes ao desligar | `p10-teste-falha` |
| R17 | "Desligar IA" da cena esperava a câmera sair do ar | Vale na hora | `plugin-state.cpp` (leitura) |
| R20 | IA ligada por fora com o operador movendo | O movimento dele termina (STOP) antes de a câmera passar a mandar | `p8-externo` |
| R21 | Mensagens do teste levavam a falso negativo | Esperas acompanham a câmera lenta; erro 03 = "ocupada, teste de novo"; mensagem de viagem longa corrigida | `p10-teste-falha` |
| R22 | Ligar/desligar a IA e gravar o estado não eram uma operação só | Uma trava única para comando + estado; a câmera que desligou é a registrada pelo controlador | `p12-corrida` (TSan) |
| R23 | Reforços de STOP iam para a nova câmera depois da troca | Vão para a antiga ("despedida") | mapa do STOP |
| R24 | Parar com o analógico inclinado voltava a mover | Exige voltar ao centro | mapa do STOP |
| R25 | Câmera calada na consulta de estado atrasava a leitura do zoom | Depois de 3 consultas sem resposta, lê a cada 30 s e avisa | (medição de desempenho) |
| — | Achado depois da auditoria, ao repetir o ThreadSanitizer 6 vezes (já existia na 1.1.1): na troca de câmera, a conexão antiga podia ser fechada enquanto outra thread ainda enviava por ela (o número do socket podia ser reaproveitado) | O fechamento espera o envio terminar e o envio nunca usa um socket já fechado | `engine-safety-test` com ThreadSanitizer, 10 repetições sem aviso |

Não corrigidos nesta versão: **R18** (mais de uma fonte por câmera, pendente desde a 1.1.0) e **R26** (comandos de
sondagem fora do padrão: só a câmera real dirá). Itens que dependem da LJ510 real continuam na seção 3 (35 a 42).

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

**Lógica (Linux e Windows), 27 testes, 308 verificações, todos aprovados** (inclui guardião, ciclo adaptativo, lista de presets, funções de velocidade, zoom em qualquer %, combinações em qualquer ordem, vigia, confirmação da gravação, soltar/reabrir o controle e o centro do analógico com
piso de 2%):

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

**Recursos, rastreamento por IA e velocidade do preset (câmeras simuladas de vários tipos), 11 cenários:**
`tests/features-test.cpp`, com AddressSanitizer e ThreadSanitizer.

**Segurança da IA, das paradas, do teste de recursos e do joystick ativo/desativado (cenários das auditorias da
1.2.0, da 1.2.1 e da 1.2.3), 174 verificações:** GameSir caindo e Parar com
a IA ligada, rede caindo com a IA (inclusive comando perdido), fechar e abrir o OBS com a câmera rastreando, Home e
preset com a IA, IA agendada pela cena contra o operador e contra o "no ar", troca de câmera, IA mudada pelo controle
remoto, velocidade do preset no teste, teste de recursos com câmera desligada, lenta, ocupada, com suporte parcial e
página web enganosa, teste interrompido (Parar, no ar, GameSir), IA pela página web e corrida entre IA e operador;
da 1.2.1: IA agendada contra troca de câmera e foco, mensagens do Parar (rede caída, página travada, outra câmera
rastreando), limite de velocidade sem saber do no ar, pergunta do teste com a câmera entrando no ar, página web fora
do ar e de volta, velocidade original do preset, teste pela página cancelado e "Aplicar configurações" com o analógico
inclinado; da 1.2.3: joystick desativado no meio do movimento, com a IA ligada, com setas e atalhos, reativado
inclinado ou no centro, sem controle, controle que cai e volta e 20 alternâncias; da 1.2.4: zona morta 0% e 1% em
Pan, Tilt e Zoom e os limites do piso de 2%, e o controle que cai enquanto o plug-in espera o centro
(`tests/ia-safety-test.cpp`, com AddressSanitizer e ThreadSanitizer).

**Lado OBS/Qt fora do OBS (funções do OBS simuladas), 17 grupos, 57 verificações:** proteção de cena na Prévia (com e
sem fonte, fonte renomeada), preset esperando a câmera sair do ar, Home só segurando, seta segurada com perda de foco,
janela por cima e tela travada, confirmação no ar, foco automático, arquivo de configurações, "no ar" e "sem saber"
passados ao motor, "desligar IA" da cena com a câmera no ar e o botão do joystick (`tests/plugin-tests`).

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
| 35 | Parar com a IA ligada | Com o rastreamento ligado, apertar X no GameSir (e depois o atalho Parar) | O rastreamento desliga e a câmera para |
| 36 | Cena com IA + Parar | Cena preset + "Ligar"; apertar Parar durante a ida ao preset | A câmera para e a IA não liga depois ("IA agendada ... cancelada") |
| 37 | Cena com IA + corte rápido | Cena preset + "Ligar" na Prévia; cortar para o Programa antes de a câmera chegar | A IA não liga sozinha; o painel avisa; o botão IA pede confirmação |
| 38 | Abrir o OBS com a câmera rastreando | Ligar a IA, fechar o OBS, abrir de novo | A câmera continua seguindo; o botão mostra IA? e depois IA roxo (se ela informa o estado) |
| 39 | STOP e IA (anotar) | Com a IA ligada pelo controle remoto, mandar uma parada (soltar uma seta não serve: use Parar) | Anotar se a câmera sai do rastreamento com um STOP (decide o peso dos itens R09 e rede C da auditoria) |
| 40 | Parar o teste de recursos | Durante o teste, clicar em Parar teste; repetir fechando a janela | A câmera para onde está, sem voltar ao Home |
| 41 | Teste e câmera no ar | Durante o teste, pôr a cena da câmera no Programa | O teste para sozinho com a câmera parada |
| 42 | Velocidade depois do teste | Depois do teste, acionar um preset longe | A velocidade é a da barra Preset |

## 4. Limitações conhecidas

* Só VISCA (UDP puro e VISCA over IP). VISCA por TCP, serial, Pelco e ONVIF PTZ não estão incluídos.
* A pesquisa automática depende do ONVIF. Câmeras que não anunciam na rede precisam do IP digitado.
* O OBS 31 ou mais antigo não é suportado (Windows 7 também não).
* O brilho usa o comando de "ajuste de vídeo" (04 A1) do PTZ Studio. Se a câmera não responder à consulta, só a
  exposição funciona.
