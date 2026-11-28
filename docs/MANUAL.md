# PTZ Studio para OBS – Manual

O PTZ Studio para OBS é um plug-in que coloca o controle da câmera PTZ dentro do OBS Studio. Ele funciona com o
painel na tela (8 setas, Home, zoom, foco, brilho e presets), com o controle físico GameSir Nova 2 Lite e com as
teclas de atalho do OBS.

Requisitos: Windows 10 ou 11 (64 bits), OBS Studio 32 ou mais novo, câmera PTZ com VISCA pela rede (por exemplo a
LJ510-30X-N).

---

## 1. Instalação

1. Feche o OBS Studio.
2. Execute `PTZ-Studio-OBS-Instalador-1.1.1.exe` e siga o assistente (ele pede permissão de administrador).
3. Abra o OBS. Em **Docks** (menu superior) marque **PTZ Studio** e **PTZ Presets** e arraste os dois para onde
   quiser (ver a seção 3).

O plug-in fica em `C:\ProgramData\obs-studio\plugins\ptz-studio-obs`. As configurações ficam em
`%APPDATA%\obs-studio\plugin_config\ptz-studio-obs\config.json` (com uma cópia de segurança `config.json.bak`).

Para desinstalar: **Configurações do Windows > Aplicativos > PTZ Studio para OBS > Desinstalar**.

> **Importante:** não use o PTZ Studio (programa separado) e o plug-in ao mesmo tempo na mesma câmera: os dois
> mandariam comandos e um atrapalharia o outro.

---

## 2. Primeira configuração

Abra **Ferramentas > PTZ Studio – Configurações** (ou o botão ⚙ no painel).

### Aba Câmeras

* **Procurar câmeras na rede**: pergunta na rede local (ONVIF) quais câmeras existem e testa o VISCA em cada uma.
  Selecione o resultado e clique em **Adicionar a câmera encontrada**.
* Se a câmera não aparecer na pesquisa, digite o **Endereço IP** e clique em **Descobrir porta e protocolo**. O
  plug-in testa as portas 1259 e 52381 (e a porta digitada) nos dois protocolos e já preenche a combinação que
  respondeu.
* **Fonte no OBS**: escolha a fonte de vídeo desta câmera no OBS. Com isso o painel mostra **NO AR** quando a câmera
  está na transmissão. **Importante:** sem a fonte, o plug-in não sabe quando a câmera está no ar; por segurança, os
  presets automáticos de cena na Prévia ficam bloqueados e o painel mostra um aviso laranja. Se você renomear a fonte
  no OBS, o plug-in acompanha o novo nome sozinho.
* **Velocidade máx.** Pan/Tilt/Zoom: limite da própria câmera (VISCA: Pan 1–24, Tilt 1–20, Zoom 1–8).
* **Maior nº de preset aceito**: muitas câmeras aceitam só uma faixa (por exemplo 0–127). Números acima disso são
  recusados no plug-in, antes de chegar à câmera.

Clique em **Aplicar**. A bolinha no painel fica **verde** quando a câmera responde.

---

## 3. Os painéis

São dois docks: **PTZ Studio** (controle da câmera) e **PTZ Presets** (lista de presets). Cada um pode ficar onde você
quiser, ou ser fechado.

### Formato automático

O **PTZ Studio** muda de formato sozinho conforme o lugar onde você encaixa o dock:

* **Embaixo (ou em cima)**, junto de Cenas/Fontes/Mixer: **deitado**, em colunas, com ~190 px de altura. No Modo
  Estúdio é a posição que menos diminui a Prévia e o Programa.
* **Na lateral**: **em pé**, com ~280 px de largura.
* **Solto (flutuando)**: segue o formato da janela.

### PTZ Studio

| Parte | O que faz |
|---|---|
| Botões de câmera (no topo) | Um clique escolhe a câmera que o painel, o controle e os atalhos comandam. A **azul** é a controlada agora |
| Bolinha no botão da câmera | Verde: conectada · Amarela: conectando · Laranja: falhou uma verificação · Vermelha: sem resposta |
| **AR** (vermelho) no botão | Essa câmera está no Programa do OBS (no ar) |
| ⚙ | Configurações |
| 8 setas | Segure para mover; solte para parar. As diagonais movem os dois eixos |
| Casinha (centro) | Posição inicial (Home): **segure meio segundo** (um clique rápido não faz nada) |
| Zoom + / − | Segure para aproximar/afastar |
| Velocidade P/T e Zoom | De 1% a 100% (fica gravada; o zoom anda mesmo em 1%, e a % vale também para os gatilhos). Também dá para mudar pelo controle (seção 4) |
| Quadro **Foco**: − / + | Ajuste manual do foco (segure) |
| Quadro **Foco**: AF / Focar | Liga/desliga o foco automático · foco de um toque (foca uma vez e mantém) |
| Quadro **Imagem**: ☀− / ☀+ e E− / E+ | Brilho e exposição da câmera (segure para repetir) |

O quadro de Foco e Imagem fica separado das velocidades de propósito, para evitar cliques sem querer.

Segurança das setas, do zoom e do foco: se a janela do OBS perder o foco (Alt+Tab, um aviso do Windows), se abrir
uma janela por cima do painel ou se a tela do OBS travar, o movimento para sozinho. Para continuar, solte e aperte de
novo.

Embaixo das velocidades aparecem o estado da conexão, o controle e avisos (por exemplo "Indo para preset 3...").
"Z 50%" é a posição do zoom lida da câmera; **P/T ×0,45** aparece quando a redução de velocidade pelo zoom está agindo.

### PTZ Presets

A lista mostra os presets da câmera escolhida (cada câmera tem a sua lista).

| Ação | Como |
|---|---|
| **Acionar** um preset | **Duplo clique** na linha |
| Selecionar | Um clique (só seleciona: a câmera não se move) |
| **+ Novo** | Cria um preset no próximo número livre, já com a posição atual da câmera, e pede o nome |
| **Gravar** | Grava a posição atual no preset selecionado (com confirmação) |
| **Renomear** | Muda o nome do preset selecionado |
| **−** | Tira o preset selecionado da lista (a posição continua guardada na câmera) |
| Botão direito | As mesmas opções |

O último preset acionado pelo painel fica em **negrito**.

---

## 4. Controle físico (GameSir Nova 2 Lite)

O controle funciona por USB ou Bluetooth, no modo Windows (Xbox). O plug-in procura primeiro um controle com
"GameSir" no nome. O OBS não precisa estar em primeiro plano.

**Sugestões iniciais** (confira e ajuste na aba **Controle e mapeamento**):

| Controle | Função |
|---|---|
| Analógico esquerdo | Pan e Tilt, proporcional à inclinação |
| Analógico direito (vertical) | Zoom proporcional |
| RT / LT | Zoom aproximar / afastar, proporcional à pressão; para na hora ao soltar |
| X | Parar movimentos |
| Y (segurar 0,5 s) | Home |
| LB / RB | Foco próximo / distante |
| A | Focar agora (1 toque) |
| Direcional ↑ → ↓ ← | Presets 1, 2, 3, 4 |
| Menu | Próxima câmera |

### Velocidade pelo controle

Na lista **Função** do mapeamento existem estas funções, que vêm **sem botão definido**: você escolhe o botão ou a
combinação com **Detectar entrada** e **Detectar combinação**.

| Função | Parâmetro |
|---|---|
| Velocidade Pan/Tilt + / − | Passo em % (0 = 10%) |
| Velocidade do zoom + / − | Passo em % (0 = 10%) |
| Definir velocidade Pan/Tilt | O valor exato em % (ex.: 30) |
| Definir velocidade do zoom | O valor exato em % |

Com "Definir velocidade" você monta seus níveis: por exemplo, um botão em 30%, outro em 60% e outro em 90%. Uma boa
prática é usar uma **combinação** (segurar um botão e apertar outro), para um toque sem querer não mudar a
velocidade no meio do culto. A barra de velocidade do painel acompanha, e a nova velocidade fica gravada.

### Mapear um botão

1. Na tabela **Mapeamento dos botões**, selecione a linha (ou clique em **Adicionar**).
2. Clique em **Detectar entrada** e aperte o botão no controle.
3. Escolha a **Função** e, para presets, o número no **Parâmetro**.
4. Para uma combinação (por exemplo LB + A), use **Detectar combinação** e aperte o botão que fica segurado.
5. Clique em **Aplicar**.

A área **Leitura ao vivo do controle** mostra os eixos e os botões apertados, para conferir se o Windows está
lendo o controle.

**Segurar para confirmar**: Home e Gravar preset no controle só disparam depois de segurar o botão (500 ms por
padrão). Um toque sem querer não tira a câmera do enquadramento.

**Combinações em qualquer ordem**: com uma combinação (por exemplo View + ↑) e o mesmo botão sozinho ligado a outra
função (↑ = preset 1), não importa qual dos dois botões desce primeiro: vale a combinação. Para isso, a função do
botão sozinho espera um instante (0,15 s, ou até soltar). A função **Parar** nunca espera.

**Soluços do controle**: uma falha rápida de leitura (Bluetooth/USB) não para a câmera. Só depois de 0,15 s sem
leitura o controle conta como desconectado e a câmera para.

---

## 5. Movimento gradual e proteção contra movimentos indevidos

Aba **Movimento** (valores separados para Pan, Tilt e Zoom):

* **Zona morta**: folga no centro do analógico em que nada acontece.
* **Velocidade mínima / máxima**: a faixa usada entre o começo e o fim do curso do analógico.
* **Curva**: *Progressiva* começa bem devagar (bom para ajustes finos), *Linear* é direta, *Suave* é em S,
  *Agressiva* começa rápida.
* **Aceleração / Desaceleração**: quanto a velocidade sobe ou desce por segundo. Valores menores deixam a partida
  mais suave na imagem.
* **Parada suave ao soltar**: desligada (padrão) para a câmera na hora ao soltar.
* **Inverter sentido**: use só se a câmera estiver montada de cabeça para baixo.

Proteções:

* **Tolerância contra diagonal** (18° por padrão): ao mover na horizontal com um pequeno desvio, a câmera NÃO sobe nem
  desce junto.
* **Mover só um eixo por vez**: nunca faz diagonal.
* **Pan/Tilt mais lento conforme o zoom fecha**: com o zoom de 30x, um toque pequeno não faz a imagem "pular".
  **Velocidade no zoom máximo** define quanto sobra (25% por padrão).
* Ao acionar um preset ou o Home, o analógico fica ignorado até voltar ao centro (o deslocamento não é cortado no
  meio).
* A parada é repetida algumas vezes depois de soltar, porque a rede (UDP) pode perder um pacote.
* Se o controle desconectar, a câmera perder a conexão ou o ciclo de controle travar, a câmera recebe a parada.
* O painel e o controle nunca somam: quem começou a mover primeiro comanda até voltar ao centro.

---

## 6. Presets ligados às cenas

Aba **Cenas e ao vivo > Preset ligado à cena**:

1. Clique em **Adicionar cena**.
2. Escolha a **Cena** do OBS, a **Câmera** e o número do **Preset**.
3. Em **Quando**, escolha:
   * **Na Prévia** (recomendado com o Modo Estúdio): a câmera se posiciona antes de a cena ir ao ar.
   * **No Programa**: a câmera se move quando a cena vai ao ar.

Fora do Modo Estúdio não existe Prévia, então vale a troca do Programa.

Proteção: se a câmera da cena colocada na Prévia **já estiver no ar** (a fonte dela no Programa), o preset não é
enviado na hora e o painel avisa. Ele fica esperando: se a câmera sair do ar com a cena ainda na Prévia, o preset vai
nesse momento; se outra cena entrar na Prévia, ele é descartado. Assim a transmissão nunca mostra a câmera se
deslocando. Para isso funcionar, preencha a **Fonte no OBS** de cada câmera: **sem ela, os presets na Prévia não
são enviados** (o plug-in não sabe se a câmera está no ar).

Para uma câmera que não é a controlada no painel, o preset de cena é reenviado se a câmera não confirmar (até 3
envios), e o painel avisa se ela não responder.

---

## 7. Câmera no ar

Com a **Fonte no OBS** escolhida na aba Câmeras:

* o painel mostra **NO AR** quando a câmera controlada está no Programa;
* com **Limitar a velocidade enquanto a câmera estiver no ar** ligado, Pan/Tilt e Zoom ficam mais lentos
  (60% por padrão), para movimentos mais suaves na transmissão;
* **Presets e Home no ar** (eles movem a imagem da transmissão):
  * **Pedir confirmação** (padrão): no painel aparece a pergunta "está no ar... mesmo assim?"; no controle e nos
    atalhos, aperte o mesmo botão de novo em até 2 segundos;
  * **Bloquear**: não deixa acionar presets nem o Home enquanto a câmera estiver no ar;
  * **Permitir sem perguntar**: como na versão 1.1.0.

  Os presets automáticos de cena não pedem confirmação: eles têm a proteção própria da Prévia (seção 6).

**Gravar preset**: a mensagem "Preset N gravado na câmera" só aparece depois de a câmera responder. Sem conexão, o
painel avisa que o preset **NÃO** foi gravado.

---

## 8. Teclas de atalho (e Stream Deck)

Em **Arquivo > Configurações > Teclas de atalho**, procure por "PTZ Studio":

* Pan esquerda/direita, Tilt cima/baixo, Zoom aproximar/afastar, Foco próximo/distante (segurar);
* Home, Parar movimentos, Próxima câmera, Câmera anterior, Focar agora, Alternar foco automático;
* Velocidade Pan/Tilt +10% / −10% e Velocidade do zoom +10% / −10%;
* Acionar preset 1 a 16.

Os atalhos ficam gravados assim que você muda (não só ao fechar o OBS).

O Stream Deck (com o plug-in do OBS) consegue acionar esses atalhos.

---

## 9. Problemas comuns

| Sintoma | O que fazer |
|---|---|
| Painel não aparece | Menu **Docks > PTZ Studio** (e **PTZ Presets**). Confira no **Ajuda > Arquivos de log** se aparece "PTZ Studio carregado" |
| Bolinha vermelha | Confira o IP, se o PC e a câmera estão na mesma rede e use **Descobrir porta e protocolo** |
| Câmera não se move, mas a bolinha está verde | Confira a porta/protocolo e o **Endereço VISCA** (normalmente 1) |
| "Solte o analógico para mover de novo" | Depois de um preset ou de uma parada de segurança, volte o analógico ao centro |
| Controle não encontrado | Ligue o GameSir no modo Windows; veja se ele aparece em **Controle e mapeamento** |
| Câmera sobe ou desce sozinha ao mover na horizontal | Aumente a **Tolerância contra diagonal** ou a **Zona morta** do Tilt |
| Movimento rápido demais com zoom fechado | Ligue **Pan/Tilt mais lento conforme o zoom fecha** e diminua a **Velocidade no zoom máximo** |
| Brilho não muda | A câmera pode não aceitar o ajuste de brilho por VISCA (aviso aparece no painel); use Exp + / − |
| Preset recusado | O número passou do que a câmera aceita; ajuste **Maior nº de preset aceito** |
| Aviso laranja "escolha a Fonte no OBS" | Em **Configurações > Câmeras**, escolha a fonte de vídeo da câmera (sem ela, os presets na Prévia ficam bloqueados) |
| "Câmera no ar: repita em até 2 s" | Proteção da câmera no ar: aperte o mesmo botão de novo para confirmar (ou mude em **Cenas e ao vivo**) |
| "O painel parou de confirmar o botão apertado" | A tela do OBS travou com uma seta apertada e o movimento parou por segurança; solte e aperte de novo |
