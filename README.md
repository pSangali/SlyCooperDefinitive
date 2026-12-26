<p align="center">
  <img src="docs/img/capa-mesa-city.jpg" alt="Sly Cooper and the Thievius Raccoonus: Definitive Edition, port nativo para Windows" width="100%">
</p>

<p align="center">
  <b>O primeiro Sly Cooper, do PlayStation 2, rodando direto no PC, sem emulador.</b>
  <br>Windows 10 e 11 · Vulkan · 60 FPS · português e inglês
</p>

<p align="center">
  <a href="../../releases/latest">Baixar</a> &nbsp;·&nbsp;
  <a href="#como-jogar">Como jogar</a> &nbsp;·&nbsp;
  <a href="#controles">Controles</a> &nbsp;·&nbsp;
  <a href="#english">English</a>
</p>

> [!IMPORTANT]
> **O jogo não vem aqui.** Você precisa da imagem (`.iso`) do **seu próprio disco**, na versão americana (**SCUS-97198**). Fases, texturas, sons e vídeos são lidos dela. Não peça nem compartilhe ISOs neste repositório.

<p align="center">
  <img src="docs/img/jogo.webp" alt="Trechos do jogo: Paris, Mesa City, o pântano e o vulcão" width="80%">
</p>

## Por que fiz

Esse jogo marcou a minha infância, na época do PS2. Eu queria jogar de novo no PC, em português, em tela larga e com a imagem mais limpa, sem perder o jeito do original. Foi daí que saiu este port.

O que deu mais trabalho foi a imagem, porque o PS2 desenha de um jeito bem diferente de uma placa de vídeo de hoje. No caminho teve de tudo: cenário invisível, Sly invisível e uma fase que já abria jogando ele para fora do mapa.

Se o Sly também fez parte da sua infância, espero que você goste de voltar para Paris com ele.

## O que é

Este é um port: o código do jogo foi compilado para Windows, e as partes que conversavam com o PlayStation 2 (imagem, som, controle, disco e memory card) foram reescritas para o PC. A física, a câmera, as fases e os inimigos seguem a lógica do original.

Este port usa como base a decompilação do jogo feita pela equipe OpenThievius ([sly1-decomp](https://github.com/OpenThievius/sly1-decomp)). A parte que faz o jogo rodar no Windows foi escrita neste projeto.

<p align="center">
  <img src="docs/img/comparacao.jpg" alt="A mesma cena no modo Original do PS2 e na Definitive Edition" width="100%">
  <br><sub>A mesma cena, no mesmo instante. À esquerda, a predefinição "Original do PS2" deste port; à direita, a predefinição "Máxima".</sub>
</p>

<p align="center">
  <img src="docs/img/detalhe.jpg" alt="Detalhe do Sly nos dois modos" width="100%">
</p>

## O que tem de novo

| | |
|---|---|
| Imagem | Resolução interna até 1920x1120 ou 2560x896, tela larga de verdade (16:10, 16:9, 21:9 e 32:9, com mais cenário dos lados), bordas e sombras lisas, nitidez e filtro CRT |
| Texturas 4K e vídeos HD | Feitos no seu PC, a partir do seu disco, com um botão e sem internet |
| Som nítido | Um filtro melhor que o do PS2: mais agudos e menos chiado |
| Português | Menus, dicas e conversas, com legendas nas falas e nos vídeos da história |
| Mouse e teclado | Câmera, miras e menus. As dicas do jogo mostram a tecla certa. Controles de Xbox, PlayStation e Switch também funcionam |
| Saves | Continuar direto no último save, com cópias automáticas, exportar e importar |
| Modo Foto | Câmera livre, zoom, brilho e cores |
| 22 conquistas | Incluindo uma platina |

Prefere como era? A predefinição "Original do PS2" desliga tudo isso de uma vez.

## Galeria

<table>
  <tr>
    <td width="50%"><img src="docs/img/paris.jpg" alt="Sly diante da fonte"></td>
    <td width="50%"><img src="docs/img/mesa_city.jpg" alt="Sly e um cão de guarda em Mesa City"></td>
  </tr>
  <tr>
    <td><img src="docs/img/pantano.jpg" alt="O pântano à noite"></td>
    <td><img src="docs/img/kunlun.jpg" alt="As montanhas nevadas"></td>
  </tr>
  <tr>
    <td><img src="docs/img/vulcao.jpg" alt="A van entre rios de lava"></td>
    <td><img src="docs/img/submarino.jpg" alt="O submarino e os caranguejos"></td>
  </tr>
  <tr>
    <td><img src="docs/img/binocucom.jpg" alt="Conversa no Binocucom, em português"></td>
    <td><img src="docs/img/gales.jpg" alt="Sly na grama, na chuva"></td>
  </tr>
</table>

## Como jogar

Você precisa de: Windows 10 ou 11, uma placa de vídeo com Vulkan e a `.iso` do seu disco americano (SCUS-97198).

1. Baixe o **`Sly.Cooper.zip`** em [Releases](../../releases/latest) e extraia a pasta inteira.
2. Coloque a sua `.iso` dentro dela. O jogo também procura em Downloads, e dá para arrastar o arquivo para a janela.
3. Abra **`Sly Cooper.exe`**. Na primeira vez, ele ajuda a escolher o idioma, o disco e a qualidade.
4. Clique em **Jogar**.

<p align="center"><img src="docs/img/launcher.jpg" alt="A tela inicial do launcher" width="80%"></p>

> [!NOTE]
> O Windows pode mostrar um aviso do SmartScreen, porque o programa não tem assinatura digital. Para abrir, clique em "Mais informações" e depois em "Executar assim mesmo".

### Texturas 4K e vídeos HD (opcional)

Deixe o visual mais nítido com um clique: na tela inicial, escolha "Instalar tudo em HD". O launcher amplia as texturas e os vídeos do seu próprio disco, direto no seu PC e sem internet.

| | |
|---|---|
| Tempo | Cerca de 15 minutos para as texturas e meia hora para os vídeos. Varia conforme a placa de vídeo |
| Espaço | 10 GB livres |
| Pode parar | Se fechar no meio, continua de onde estava |
| Liga e desliga | Volte ao visual original quando quiser, em Configurações |

### Configurações

<table>
  <tr>
    <td width="50%"><img src="docs/img/configuracoes.jpg" alt="Configurações"></td>
    <td width="50%"><img src="docs/img/conquistas.jpg" alt="Conquistas"></td>
  </tr>
</table>

Comece por uma predefinição (PC Fraco, Recomendada, Máxima ou Original do PS2) e ajuste o resto se quiser. Quase tudo também muda com o jogo aberto, em Opções.

## Controles

| Ação | Teclado e mouse | Botão do PS2 |
|---|---|---|
| Andar | `W` `A` `S` `D` | Analógico esquerdo |
| Andar devagar | `Shift` esquerdo + direção | Analógico, de leve |
| Câmera | Mouse ou `I` `J` `K` `L` | Analógico direito |
| Pular | `Espaço` | ✕ |
| Bengala | Botão esquerdo ou `U` | □ |
| Movimento de ladrão | Botão direito ou `O` | ○ |
| Poder | Botão do meio ou `P` | △ |
| Ombros | `Q` `E` / `1` `3` | L1 R1 / L2 R2 |
| Zoom do Binocucom | Roda do mouse | Analógico direito |
| Pausa | `Enter` ou `Esc` | START |
| SELECT | `Backspace` | SELECT |
| Modo Foto | `F10` | L3 + R3 |
| Tirar foto | `F12` | |
| Tela cheia | `F11` | |

Teclas e botões se trocam em Opções > Controles.

## Perguntas frequentes

<details>
<summary><b>O Windows ou o antivírus avisou que o programa é desconhecido. É seguro?</b></summary>
<br>

O aviso aparece porque o programa não tem assinatura digital, que é paga. Baixe só pela página de [Releases](../../releases/latest) e confira o SHA-256 que está nas notas da versão. O código está todo neste repositório.
</details>

<details>
<summary><b>O jogo não aceita a minha ISO</b></summary>
<br>

Precisa ser um arquivo `.iso` da versão americana (SCUS-97198). Formatos como `.bin`, `.chd` e `.cso` não são lidos. Se a versão estiver certa, use Configurações > Jogo e arquivos > Conferir os arquivos para saber se a cópia está estragada.
</details>

<details>
<summary><b>Por que a versão europeia ou japonesa não funciona?</b></summary>
<br>

As fases, os sons e os vídeos ficam em posições do disco que mudam de uma versão para a outra, e o port foi feito para as da americana.
</details>

<details>
<summary><b>Está lento no meu PC</b></summary>
<br>

Em Configurações, escolha a predefinição PC Fraco. Também vale atualizar o driver da placa de vídeo.
</details>

<details>
<summary><b>Funciona no Linux ou no Steam Deck?</b></summary>
<br>

Ainda não foi testado. O programa é feito para Windows 10 e 11.
</details>

<details>
<summary><b>Vai ter Sly 2 ou Sly 3?</b></summary>
<br>

Este projeto é só do primeiro jogo.
</details>

## Achou um defeito?

[Conte aqui](../../issues/new/choose). Ajuda muito dizer a fase, a sua placa de vídeo e mandar uma foto (`F12`). Se o jogo fechou por erro, anexe o `falhas.txt`, que fica ao lado do executável.

## Créditos

- **Port para Windows:** [pSangali](https://github.com/pSangali)
- **Código base do jogo (decompilação):** equipe OpenThievius, no projeto [sly1-decomp](https://github.com/OpenThievius/sly1-decomp)
- **Pesquisa e documentação do jogo:** projeto [sly1](https://github.com/TheOnlyZac/sly1), de TheOnlyZac e colaboradores
- **Bibliotecas:** [SDL3](https://github.com/libsdl-org/SDL), [Real-ESRGAN](https://github.com/xinntao/Real-ESRGAN), stb, xxHash e bcdec
- **Jogo original:** Sucker Punch Productions e Sony Interactive Entertainment, 2002

## Aviso

Projeto de fã, gratuito e não oficial. *Sly Cooper* é marca da Sony Interactive Entertainment, dona do jogo original. A Sony e a Sucker Punch Productions não participam deste projeto nem o aprovam.

O código escrito para este port está sob a licença [MIT](LICENSE). Ela não vale para o que é da Sony (nome, logotipo, personagens e imagens) nem para as bibliotecas de outros autores, que têm as suas próprias licenças.

---

## English

**A native Windows port of the first Sly Cooper (PS2). No emulator.** It runs at 60 FPS with true widescreen, higher resolution, 4K textures and HD videos made on your own PC, clearer sound, mouse and keyboard, a photo mode and achievements, in English or Portuguese.

This game was a big part of my childhood, back in the PS2 days. I wanted to play it again on PC, in widescreen and with a cleaner picture, without losing the feel of the original.

This port is based on the decompilation of the game made by the **OpenThievius** team ([sly1-decomp](https://github.com/OpenThievius/sly1-decomp)). The part that makes it run on Windows was written in this project.

**The game is not included.** You need an `.iso` of your own US disc (**SCUS-97198**), Windows 10 or 11, and a graphics card with Vulkan.

1. Download **`Sly.Cooper.zip`** from [**Releases**](../../releases/latest) and extract the whole folder.
2. Put your `.iso` inside it.
3. Open **`Sly Cooper.exe`**, pick your language and select **Play**.

All 46 levels load and run at 58-60 FPS on the test PC, but nobody has played the whole campaign from start to finish yet, and AMD and Intel cards are untested. Bug reports are welcome in [Issues](../../issues).

The code written for this port is under the [MIT license](LICENSE). It does not cover anything owned by Sony, or third-party libraries.

Fan-made, free and unofficial. *Sly Cooper* is a trademark of Sony Interactive Entertainment. Neither Sony nor Sucker Punch Productions is affiliated with or endorses this project.
