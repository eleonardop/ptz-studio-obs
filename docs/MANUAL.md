# PTZ Studio para OBS – Manual

O PTZ Studio para OBS é um plug-in que coloca o controle da câmera PTZ dentro do OBS Studio. Ele funciona com o
painel na tela (8 setas, Home, zoom, foco, brilho e presets), com o controle físico GameSir Nova 2 Lite e com as
teclas de atalho do OBS.

Requisitos: Windows 10 ou 11 (64 bits), OBS Studio 32 ou mais novo, câmera PTZ com VISCA pela rede (por exemplo a
LJ510-30X-N).

---

## 1. Instalação

1. Feche o OBS Studio.
2. Execute `PTZ-Studio-OBS-Instalador-1.0.0.exe` e siga o assistente (ele pede permissão de administrador).
3. Abra o OBS. O painel **PTZ Studio** aparece em **Docks** (menu superior). Se não aparecer, marque
   **Docks > PTZ Studio**.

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
  está na transmissão.
* **Velocidade máx.** Pan/Tilt/Zoom: limite da própria câmera (VISCA: Pan 1–24, Tilt 1–20, Zoom 1–8).
* **Maior nº de preset aceito**: muitas câmeras aceitam só uma faixa (por exemplo 0–127). Números acima disso são
  recusados no plug-in, antes de chegar à câmera.

Clique em **Aplicar**. A bolinha no painel fica **verde** quando a câmera responde.

---

## 3. O painel

| Parte | O que faz |
|---|---|
| Bolinha colorida | Verde: conectada · Amarela: conectando · Laranja: falhou uma verificação · Vermelha: sem resposta |
| Lista de câmeras | Escolhe qual câmera o painel e o controle comandam |
| **NO AR** (vermelho) | A câmera controlada está no Programa do OBS |
| 8 setas | Segure para mover; solte para parar. As diagonais movem os dois eixos |
| Casinha (centro) | Posição inicial (Home) |
| Zoom + / − | Segure para aproximar/afastar |
| Pan/Tilt e Zoom (%) | Velocidade de 1% a 100% (fica gravada) |
| Foco − / Foco + | Ajuste manual do foco (segure) |
| AF | Liga/desliga o foco automático |
| Focar | Foco de um toque: a câmera foca uma vez e mantém |
| Brilho − / + e Exp − / + | Imagem da câmera (segure para repetir) |
| Presets | Clique: aciona. Botão direito: acionar, gravar a posição atual ou renomear |
| Gravar posição no próximo preset clicado | Liga o modo de gravação: o próximo preset clicado recebe a posição atual (com confirmação) |

Embaixo aparecem o estado da conexão, o controle conectado e avisos (por exemplo "Indo para preset 3...").

O número embaixo do zoom é a posição do zoom lida da câmera. Quando a redução de velocidade pelo zoom está agindo,
aparece também **P/T ×0,45** (quanto da velocidade de Pan/Tilt sobrou).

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
   * **Ao entrar na Prévia** (recomendado com o Modo Estúdio): a câmera se posiciona antes de a cena ir ao ar.
   * **Ao entrar no Programa**: a câmera se move quando a cena vai ao ar.

Fora do Modo Estúdio não existe Prévia, então vale a troca do Programa.

Proteção: se a câmera da cena colocada na Prévia **já estiver no ar** (a fonte dela no Programa), o preset não é
enviado e o painel avisa. Assim a transmissão nunca mostra a câmera se deslocando. Para isso funcionar, preencha a
**Fonte no OBS** de cada câmera.

---

## 7. Câmera no ar

Com a **Fonte no OBS** escolhida na aba Câmeras:

* o painel mostra **NO AR** quando a câmera controlada está no Programa;
* com **Limitar a velocidade enquanto a câmera estiver no ar** ligado, Pan/Tilt e Zoom ficam mais lentos
  (60% por padrão), para movimentos mais suaves na transmissão.

---

## 8. Teclas de atalho (e Stream Deck)

Em **Arquivo > Configurações > Teclas de atalho**, procure por "PTZ Studio":

* Pan esquerda/direita, Tilt cima/baixo, Zoom aproximar/afastar, Foco próximo/distante (segurar);
* Home, Parar movimentos, Próxima câmera, Câmera anterior, Focar agora, Alternar foco automático;
* Acionar preset 1 a 16.

O Stream Deck (com o plug-in do OBS) consegue acionar esses atalhos.

---

## 9. Problemas comuns

| Sintoma | O que fazer |
|---|---|
| Painel não aparece | Menu **Docks > PTZ Studio**. Confira no **Ajuda > Arquivos de log** se aparece "PTZ Studio carregado" |
| Bolinha vermelha | Confira o IP, se o PC e a câmera estão na mesma rede e use **Descobrir porta e protocolo** |
| Câmera não se move, mas a bolinha está verde | Confira a porta/protocolo e o **Endereço VISCA** (normalmente 1) |
| "Solte o analógico para mover de novo" | Depois de um preset ou de uma parada de segurança, volte o analógico ao centro |
| Controle não encontrado | Ligue o GameSir no modo Windows; veja se ele aparece em **Controle e mapeamento** |
| Câmera sobe ou desce sozinha ao mover na horizontal | Aumente a **Tolerância contra diagonal** ou a **Zona morta** do Tilt |
| Movimento rápido demais com zoom fechado | Ligue **Pan/Tilt mais lento conforme o zoom fecha** e diminua a **Velocidade no zoom máximo** |
| Brilho não muda | A câmera pode não aceitar o ajuste de brilho por VISCA (aviso aparece no painel); use Exp + / − |
| Preset recusado | O número passou do que a câmera aceita; ajuste **Maior nº de preset aceito** |
