<p align="center">
  <img src="docs/img/capa.jpg" alt="Sly Cooper and the Thievius Raccoonus: Definitive Edition, port nativo para Windows" width="100%">
</p>

<p align="center">
  <img src="https://img.shields.io/badge/Windows-10%20%7C%2011-1f6feb?style=for-the-badge" alt="Windows 10 e 11">
  <img src="https://img.shields.io/badge/Vulkan-1.2%2B-a41e22?style=for-the-badge" alt="Vulkan">
  <img src="https://img.shields.io/badge/60-FPS-f5a623?style=for-the-badge" alt="60 FPS">
  <img src="https://img.shields.io/badge/Idioma-Portugu%C3%AAs%20%7C%20English-2ea043?style=for-the-badge" alt="Português e inglês">
</p>

<p align="center">
  <b>O primeiro Sly Cooper, do PlayStation 2, rodando direto no PC, sem emulador.</b>
</p>

<p align="center">
  <a href="../../releases/latest"><b>⬇️ Baixar</b></a> &nbsp;·&nbsp;
  <a href="#como-jogar">Como jogar</a> &nbsp;·&nbsp;
  <a href="#controles">Controles</a> &nbsp;·&nbsp;
  <a href="#como-funciona">Como funciona</a> &nbsp;·&nbsp;
  <a href="#compilar">Compilar</a> &nbsp;·&nbsp;
  <a href="#english">English</a>
</p>

> [!IMPORTANT]
> **O jogo não vem aqui.** Você precisa da imagem (`.iso`) do **seu próprio disco**, na versão americana (**SCUS-97198**). Fases, texturas, sons e vídeos são lidos dela. Não peça nem compartilhe ISOs neste repositório.

## O que é

Este é um **port**: o código do jogo foi compilado para Windows, e as partes que conversavam com o PlayStation 2 (imagem, som, controle, disco e memory card) foram reescritas para o PC. A física, a câmera, as fases e os inimigos seguem a lógica do original.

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
| 🖥️ **Imagem** | Resolução interna até 1920x1120 ou 2560x896, tela larga de verdade (16:10, 16:9, 21:9 e 32:9, com mais cenário dos lados), bordas e sombras lisas, nitidez e filtro CRT |
| 🎨 **Texturas 4K e vídeos HD** | Feitos no seu PC, a partir do seu disco, com um botão e sem internet |
| 🔊 **Som nítido** | Um filtro melhor que o do PS2: mais agudos e menos chiado |
| 🇧🇷 **Português** | Menus, dicas e conversas, com legendas nas falas e nos vídeos da história |
| 🖱️ **Mouse e teclado** | Câmera, miras e menus. As dicas do jogo mostram a tecla certa. Controles de Xbox, PlayStation e Switch também funcionam |
| 💾 **Saves** | Continuar direto no último save, com cópias automáticas, exportar e importar |
| 📷 **Modo Foto** | Câmera livre, zoom, brilho e cores |
| 🏆 **22 conquistas** | Incluindo uma platina |

Prefere como era? A predefinição **Original do PS2** desliga tudo isso de uma vez.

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

**Você precisa de:** Windows 10 ou 11, uma placa de vídeo com Vulkan e a `.iso` do seu disco americano (SCUS-97198).

1. Baixe o **`Sly.Cooper.zip`** em [**Releases**](../../releases/latest) e extraia a pasta inteira.
2. Coloque a sua `.iso` dentro dela. O jogo também procura em Downloads, e dá para arrastar o arquivo para a janela.
3. Abra **`Sly Cooper.exe`**. Na primeira vez, ele ajuda a escolher o idioma, o disco e a qualidade.
4. Clique em **Jogar**.

<p align="center"><img src="docs/img/launcher.jpg" alt="A tela inicial do launcher" width="80%"></p>

> [!NOTE]
> O Windows pode mostrar um aviso do SmartScreen, porque o programa não tem assinatura digital. Se preferir não confiar no executável pronto, o código está todo aqui para [compilar](#compilar).

### Texturas 4K e vídeos HD (opcional)

Na tela inicial, escolha **Instalar tudo em HD**. As texturas e os vídeos são ampliados no seu computador, a partir do seu disco.

- Precisa de **10 GB livres**.
- Numa RTX 3060, as texturas levam uns 15 minutos e os vídeos, meia hora. Placas mais fracas demoram mais.
- Pode parar no meio: continua de onde estava.

### Configurações

<table>
  <tr>
    <td width="50%"><img src="docs/img/configuracoes.jpg" alt="Configurações"></td>
    <td width="50%"><img src="docs/img/conquistas.jpg" alt="Conquistas"></td>
  </tr>
</table>

Comece por uma predefinição (**PC Fraco**, **Recomendada**, **Máxima** ou **Original do PS2**) e ajuste o resto se quiser. Quase tudo também muda com o jogo aberto, em **Opções**.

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

Teclas e botões se trocam em **Opções > Controles**.

## Situação

As 46 fases abrem e rodam a 58-60 FPS numa RTX 3060, e os chefes foram testados. O que ainda falta:

- [ ] Alguém jogar a campanha inteira, do início ao fim
- [ ] Testar em placas AMD e Intel
- [ ] Testar o formato 21:9 em todas as fases

Achou um defeito? Abra uma [issue](../../issues) com a fase, uma foto (`F12`) e, se o jogo fechou, o arquivo `falhas.txt` que fica ao lado do executável.

## Como funciona

```mermaid
flowchart LR
    ISO["💿 Sua ISO<br>fases, sons, vídeos"] --> L["Leitor do disco"]
    D["Código do jogo<br>(decompilação)"] --> P["Port"]
    L --> P
    P --> V["🖥️ Imagem<br>GS e VU1 → Vulkan"]
    P --> A["🔊 Som<br>SPU2 e 989snd → SDL3"]
    P --> C["🎮 Controle, mouse<br>e saves em arquivo"]
```

- **Código do jogo:** vem da decompilação [sly1-decomp](https://github.com/OpenThievius/sly1-decomp). Ela não é copiada para cá: `tools/port/prepare_decomp.py` a adapta na hora de compilar.
- **Imagem:** o chip gráfico (GS) foi refeito em Vulkan, e os microprogramas da VU1 são traduzidos para o processador do PC.
- **Som:** sequências, bancos, reverb e vozes seguem o comportamento do driver original.
- **32 bits:** o programa é de 32 bits de propósito, porque os dados das fases têm ponteiros desse tamanho.

Mais detalhes em [Arquitetura técnica](docs/TECHNICAL_ARCHITECTURE.md) e [Engenharia reversa](docs/REVERSE_ENGINEERING.md).

## Compilar

<details>
<summary><b>Passo a passo</b></summary>

<br>

Instale [CMake](https://cmake.org/download/) 3.25 ou mais novo, [Ninja](https://ninja-build.org/), [Python](https://www.python.org/) 3.11 ou mais novo, Git e o [SDK do Vulkan](https://vulkan.lunarg.com/) (na pasta padrão, `C:\VulkanSDK`). Depois, na raiz do repositório:

1. **Compilador:** baixe o [llvm-mingw 20261215](https://github.com/mstorsjo/llvm-mingw/releases/tag/20261215) (`ucrt-x86_64`) e extraia em `toolchain/llvm-mingw-20261215-ucrt-x86_64`.
2. **SDL3:** baixe o `SDL3-devel-3.4.22-mingw.tar.gz` em [SDL 3.4.22](https://github.com/libsdl-org/SDL/releases/tag/release-3.4.22) e copie a pasta `i686-w64-mingw32` e o `LICENSE.txt` para `third_party/SDL3`.
3. **Decompilação**, na versão usada aqui, e a compilação, no PowerShell:

```powershell
git clone https://github.com/OpenThievius/sly1-decomp.git third_party/sly1-decomp
git -C third_party/sly1-decomp checkout ba65811f65e5bbf8e70cec5fbec7ec554d6fc459

cmake -S game -B build/game32 -G Ninja -DCMAKE_BUILD_TYPE=RelWithDebInfo "-DCMAKE_TOOLCHAIN_FILE=$PWD/cmake/i686-mingw.cmake"
cmake --build build/game32
scripts/montar_jogo.bat
```

O jogo fica em `jogo/Sly Cooper.exe`. Para os testes, aponte `SLY_ISO` para a sua ISO e rode `ctest --test-dir build/game32`.

Para ampliar texturas e vídeos, o launcher usa o [Real-ESRGAN ncnn Vulkan](https://github.com/xinntao/Real-ESRGAN), que já vem no zip de Releases. Sem ele, o jogo funciona e só o botão "Instalar tudo em HD" não aparece.

</details>

## Créditos

- **Port:** [pSangali](https://github.com/pSangali)
- **Decompilação:** equipes de [sly1-decomp](https://github.com/OpenThievius/sly1-decomp) e [sly1](https://github.com/TheOnlyZac/sly1)
- **Bibliotecas:** [SDL3](https://github.com/libsdl-org/SDL), [Real-ESRGAN](https://github.com/xinntao/Real-ESRGAN), stb, xxHash e bcdec
- **Jogo original:** Sucker Punch Productions e Sony Interactive Entertainment, 2002

## Aviso

Projeto de fã, gratuito e não oficial. *Sly Cooper* é marca da Sony Interactive Entertainment, dona do jogo original. A Sony e a Sucker Punch Productions não participam deste projeto nem o aprovam.

---

## English

**A native Windows port of the first Sly Cooper (PS2). No emulator.** It runs at 60 FPS with true widescreen, higher resolution, 4K textures and HD videos made on your own PC, clearer sound, mouse and keyboard, a photo mode and achievements, in English or Portuguese.

**The game is not included.** You need an `.iso` of your own US disc (**SCUS-97198**), Windows 10 or 11, and a graphics card with Vulkan.

1. Download **`Sly.Cooper.zip`** from [**Releases**](../../releases/latest) and extract the whole folder.
2. Put your `.iso` inside it.
3. Open **`Sly Cooper.exe`**, pick your language and select **Play**.

All 46 levels load and run at 58-60 FPS on an RTX 3060, but nobody has played the whole campaign from start to finish yet, and AMD and Intel cards are untested. Bug reports are welcome in [Issues](../../issues).

Fan-made, free and unofficial. *Sly Cooper* is a trademark of Sony Interactive Entertainment. Neither Sony nor Sucker Punch Productions is affiliated with or endorses this project.
