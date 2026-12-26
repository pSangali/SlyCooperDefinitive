# Como compilar

[English below](#building-in-english)

Só é preciso para quem quer mexer no código. Para jogar, baixe o jogo pronto em [Releases](../../../releases/latest).

## O que instalar

- [CMake](https://cmake.org/download/) 3.25 ou mais novo
- [Ninja](https://ninja-build.org/)
- [Python](https://www.python.org/) 3.11 ou mais novo
- Git
- [SDK do Vulkan](https://vulkan.lunarg.com/), na pasta padrão (`C:\VulkanSDK`)

CMake, Ninja, Python e Git precisam estar no `PATH`.

## Preparar as pastas

Baixe o código e entre na pasta:

```powershell
git clone https://github.com/pSangali/SlyCooperDefinitive.git
cd SlyCooperDefinitive
```

1. Compilador: baixe o `llvm-mingw-20261215-ucrt-x86_64.zip` em [llvm-mingw 20261215](https://github.com/mstorsjo/llvm-mingw/releases/tag/20261215) e extraia dentro de `toolchain`.
2. SDL3: baixe o `SDL3-devel-3.4.22-mingw.zip` em [SDL 3.4.22](https://github.com/libsdl-org/SDL/releases/tag/release-3.4.22) e copie a pasta `i686-w64-mingw32` para `third_party/SDL3`.
3. Decompilação, na versão que este port usa:

```powershell
git clone https://github.com/OpenThievius/sly1-decomp.git third_party/sly1-decomp
git -C third_party/sly1-decomp checkout ba65811f65e5bbf8e70cec5fbec7ec554d6fc459
```

No fim, as pastas ficam assim:

```
toolchain/llvm-mingw-20261215-ucrt-x86_64/bin
third_party/SDL3/i686-w64-mingw32/include
third_party/sly1-decomp/src
```

## Compilar

No PowerShell, na raiz do repositório:

```powershell
cmake -S game -B build/game32 -G Ninja -DCMAKE_BUILD_TYPE=RelWithDebInfo "-DCMAKE_TOOLCHAIN_FILE=$PWD/cmake/i686-mingw.cmake"
cmake --build build/game32
scripts/montar_jogo.bat
```

O jogo fica em `jogo/Sly Cooper.exe`. Coloque a sua `.iso` (SCUS-97198) nessa pasta. Depois da primeira vez, basta o `cmake --build`, que já atualiza a pasta `jogo`.

## Testes

```powershell
$env:SLY_ISO = "C:\caminho\do\jogo.iso"
ctest --test-dir build/game32 --output-on-failure
```

Sem a `SLY_ISO`, os testes que leem o disco são pulados.

## Texturas 4K e vídeos HD

O botão "Instalar tudo em HD" usa o [Real-ESRGAN](https://github.com/xinntao/Real-ESRGAN), que não está no repositório. Sem ele o jogo funciona, só que o botão não aparece. Para ter o botão, copie a pasta `ferramentas` do zip de Releases para `third_party/realesrgan` e rode `scripts/montar_jogo.bat` de novo.

## Onde está cada coisa

- `src/port`: a parte escrita para o PC (imagem, som, controles, saves, launcher)
- `tools/port`: os scripts que adaptam a decompilação. O resultado vai para `build/decomp`, e `third_party` não é alterado
- `tests`: os testes
- [TECHNICAL_ARCHITECTURE.md](TECHNICAL_ARCHITECTURE.md): como as partes se encaixam

---

## Building, in English

You only need this to work on the code. To play, get the ready-made build from [Releases](../../../releases/latest).

Install [CMake](https://cmake.org/download/) 3.25+, [Ninja](https://ninja-build.org/), [Python](https://www.python.org/) 3.11+, Git and the [Vulkan SDK](https://vulkan.lunarg.com/) (in the default `C:\VulkanSDK` folder). The first four must be on your `PATH`.

1. Clone this repository and open PowerShell in its folder.
2. Extract `llvm-mingw-20261215-ucrt-x86_64.zip` from [llvm-mingw 20261215](https://github.com/mstorsjo/llvm-mingw/releases/tag/20261215) into `toolchain`.
3. Download `SDL3-devel-3.4.22-mingw.zip` from [SDL 3.4.22](https://github.com/libsdl-org/SDL/releases/tag/release-3.4.22) and copy its `i686-w64-mingw32` folder into `third_party/SDL3`.
4. Get the decompilation at the version this port uses, then build:

```powershell
git clone https://github.com/OpenThievius/sly1-decomp.git third_party/sly1-decomp
git -C third_party/sly1-decomp checkout ba65811f65e5bbf8e70cec5fbec7ec554d6fc459

cmake -S game -B build/game32 -G Ninja -DCMAKE_BUILD_TYPE=RelWithDebInfo "-DCMAKE_TOOLCHAIN_FILE=$PWD/cmake/i686-mingw.cmake"
cmake --build build/game32
scripts/montar_jogo.bat
```

The game ends up in `jogo/Sly Cooper.exe`. Put your `.iso` (SCUS-97198) in that folder.

To run the tests, set `SLY_ISO` to the path of your `.iso` and run `ctest --test-dir build/game32 --output-on-failure`. Without it, the tests that read the disc are skipped.

"Install Everything in HD" needs [Real-ESRGAN](https://github.com/xinntao/Real-ESRGAN), which is not in the repository. Copy the `ferramentas` folder from the Releases zip to `third_party/realesrgan` and run `scripts/montar_jogo.bat` again. Without it the game still works, but the button is hidden.
