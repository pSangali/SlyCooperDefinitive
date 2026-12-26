# Arquitetura técnica

## Estratégia escolhida: C (reimplementação), sobre a decompilação
O código C++ do OpenThievius/sly1-decomp (todas as funções do SCUS_971.98) será compilado
nativamente para x86-64. A lógica original (física, câmera, scripts, IA) é mantida como está, e a camada
de hardware do PS2 é substituída por backends modernos. Os dados vêm **sempre da ISO do usuário**;
nenhum recurso do jogo é distribuído.

Por que não as outras opções:
- A, recompilação estática do MIPS (PS2Recomp/NativeEE): gera tradução literal de VU1/GS. Isso
  dificulta widescreen, 60 FPS e HD, e o Sly 2 por essa via ainda roda abaixo de 60 FPS. Fica como
  oráculo de comparação.
- B, recompilação dinâmica: na prática é um emulador, o que contraria o objetivo.

## Build do código do jogo (caminho A: 32 bits primeiro, aprovado em 2026-12-20)
- `tools/port/prepare_decomp.py` gera `build/decomp/` a partir de `third_party/sly1-decomp`, que nunca é alterado:
  valores de retorno nomeados → C++ padrão; `<?`/`>?` → `<=> PortMin() <=>`, que tem a mesma precedência;
  `mode(TI)` → `PortQuad`; patches pontuais de varargs (`tools/port/patches.py`); headers do PS2 trocados
  pelos de `src/port/include/`.
- Compilador: Clang 19 com **`--target=i686-w64-windows-gnu -mno-ms-bitfields`**. Motivo: o ABI do
  MSVC (e o padrão do MinGW) não empacota bitfields de tipos diferentes no mesmo bloco. Com isso a
  `PlacedObject` ficava com 0x2E0 bytes em vez de 0x2D0, e 2.427 checagens de tamanho falhavam. O MSVC ignora
  `-mno-ms-bitfields`; só o alvo GNU o respeita, e aí todos os layouts batem com o PS2.
  Como os dados das fases são lidos para dentro dessas structs, um layout idêntico é obrigatório.
- `u128` = `PortQuad`, um agregado de 16 bytes alinhado a 16 (o i686 não tem inteiro de 128 bits).
- Varargs: no PS2 cada argumento ocupa um slot de 8 bytes. O port lê com `va_arg` e reempacota nesse
  layout (`src/port/include/port_varargs.h`).

## Camadas
- `src/game`: fonte do decomp adaptada (vetores via `vu0.h` portátil em C++; `sptr/uptr` de 32 bits na build i686 e de 64 bits na migração futura)
- `src/ps2`: substitutos do SDK (CD → leitor de ISO, pad → SDL3, memcard → saves em arquivo, IOP)
- `src/graphics`: o renderizador Vulkan recebe as listas de desenho que hoje viram pacotes GIF/VIF.
  O microcódigo VU1 é reescrito em shaders/CPU a partir de `docs/VU_MICROCODE.md` do decomp.
- `src/audio`: substituto do 989snd (bancos e SPU-ADPCM) e streams VAG
- `tools/`: extratores e visualizadores (Python agora, C++ quando houver toolchain)

## Tecnologias
- C++20, CMake + Ninja. Código do jogo: Clang 19, alvo i686-w64-windows-gnu (ver acima). Ferramentas: MSVC.
- Vulkan 1.3: recomendado em vez de D3D12 por portabilidade, RenderDoc e SPIR-V. A GPU do PC é uma RTX 3060.
- SDL3 para janela, entrada (XInput/DS4/DualSense) e áudio.
- Python 3.11 para as ferramentas de extração (já instalado).

## Camada SDK (src/sdk do decomp, 53 arquivos), classificada em 2026-12-20
- **Compilados do decomp sem mudança (computação pura):** a libm inteira (35 arquivos, 35/35 compilam), o ponto
  flutuante em software (soft_float*, conversões s64/double), divisão e resto de 64 bits, sort, substring,
  random, char_class_table, errno, signal, abort, new_handler e o decodificador MPEG em software
  (bit reader, macroblocos, demux). Isso preserva os resultados numéricos exatos do jogo.
- **Trocados pelo runtime C++ do host:** allocate, exception, throw, unwind, type_info*, frame_info_registration,
  global_constructors.
- **Trocados por backends de PC (src/port):**
  - cdvd: leitor de ISO (`sly_disc`)
  - pad: SDL3
  - memory_card_client: arquivos de save
  - graph, dma, ipu_*, mpeg_ipu_decode: renderizador e decodificador de vídeo
  - command_channel, iop_*, remote_call, request_thread, system_calls, tlb, patch_installer_*: IOP/kernel emulados em alto nível
- **src/asm (12 arquivos):** memória e strings → C em `src/port/asm_replacements.c`, com a mesma semântica
  (CopyBytes copia para frente mesmo com sobreposição); entry/constructors → main do port; caminhos do GS,
  cache e compensação de movimento do MPEG → backends.

## Kernel do EE (threads, semáforos, interrupções): desenho
O jogo usa threads do kernel do EE:
- a thread principal e a de render, sincronizadas pelos semáforos frame ready/done (render_frame.cpp);
- o job em segundo plano do memory card, cuja prioridade sobe quando há urgência;
- a thread de decodificação de vídeo.

Usa também handlers de interrupção para VBLANK, fim de desenho do GS e VIF1 (display.cpp, render_frame.cpp).
O kernel do PS2 é de um núcleo, por prioridade e sem preempção entre threads: uma thread roda até
bloquear, e uma interrupção pode acordar uma thread de prioridade maior.

Port: **fibras do Windows** (CreateFiber/SwitchToFiber) sobre uma única thread do host.
- O escalonador escolhe sempre a fibra pronta de maior prioridade, como o kernel original. Isso mantém
  a ordem de execução determinística e dispensa locks no código do jogo.
- Semáforos são contadores com fila de espera.
- A VBLANK de 59,94 Hz vem de um relógio do host. É entregue nas chamadas ao kernel e quando todas as
  fibras estão bloqueadas.
- O fim de desenho do GS e a VIF1 são sinalizados pelo backend gráfico.

Limitação a validar: no PS2 uma interrupção pode preemptar uma thread no meio de um laço sem chamadas ao
kernel. Aqui ela só é entregue na próxima chamada ao kernel. Se algum laço do jogo esperar por uma flag
escrita num handler sem chamar o kernel, isso trava e precisa de um ponto de entrega explícito.

## Diferenças de ABI EE × x86 (achadas rodando o jogo, 2026-12-20)
Cada uma é tratada de forma sistemática em `tools/port/prepare_decomp.py`, não caso a caso:

| Diferença | No PS2 | No PC | Tratamento |
|---|---|---|---|
| Ordem de argumentos em ponteiros de função | a EABI põe ints e floats em bancos separados: `f(int,int,float)` chamada como `(*)(int,float,int)` funciona | tudo na pilha, na ordem escrita | `tools/port/abi_scan.py` compara cada cast de função com a assinatura e gera adaptadores (23); o build falha se sobrar algum |
| Retorno de struct por valor visto como `void(out, ...)` | o ponteiro escondido vai em a0 | idem, mas o chamado desempilha 4 bytes | adaptador `sret` (3 casos de `MultiplyMatrices`) |
| Função não-void sem `return` | o resultado já estava no lugar | comportamento indefinido (o clang descarta o caminho) | `MISSING_RETURNS` (10); `-Werror=return-type` impede novos |
| Alinhamento de 16 | o GCC do EE alinha a 16 agregados ≥16 bytes; `lq`/`sq` ignoram os 4 bits baixos | `movaps` falha em endereço desalinhado | arrays globais ≥16 bytes ganham `aligned(16)` (501); tipos com `aligned(16)` explícito viram alinhamento implícito (`PortAlignVec`, 30 tipos e `PortQuad`) + `-fmax-type-align=4`: objetos continuam alinhados, acessos por ponteiro/referência usam `movups` |
| Agregados locais | também alinhados a 16 pelo GCC do EE | alinhamento do tipo (4) | `align_local_aggregates`: locais de tipo agregado ou array ganham `aligned(16)` (1.834); sem isso `CloseGifTag`, que completa o cursor pelo endereço, punha a tag IMAGE na metade alta do qword |
| Agregados locais curtos | um local alinhado ocupa um bloco de 16 bytes; o jogo lê/escreve o bloco (Vec3 como Vec4, u16[3] mandado como 8 bytes) | o tamanho do tipo | locais de arrays de escalares e Vec2/Vec3 viram união anônima com um membro de preenchimento (`sizeof` igual, 187 casos) |
| Ordem de argumentos em slots de método | inteiros e floats em bancos separados: `(obj, dt, pad)` e `(obj, pad, dt)` são a mesma chamada | posicional | `abi_scan.slot_adapters`: adaptadores nas tabelas de `class_descriptors.cpp` para os slots 27, 35, 69 e 73 (101 entradas); chamadas avulsas corrigidas em patches.py; `tools/port/slot_scan.py --slots` lista os pares |
| Região de sobreposição | 0x2C3B00..0x604700 é um bloco só (pacotes de render, filmes, luz, pedidos adiados; o buffer de leitura de fase usa a região inteira) | arrays separados | `contiguous_globals.s` declara o bloco com os deslocamentos do PS2; `overlay_globals` troca as definições por extern |
| Globais vizinhas lidas como bloco | o linker as põe em sequência | sem garantia | `merge_contiguous_globals`: um struct com os inicializadores originais e os nomes como símbolos nos deslocamentos do PS2 (`.set`), conferidos por static_assert |
| Laços de espera ativa | uma interrupção interrompe o laço e pode passar a vez a outra thread | kernel cooperativo: o laço nunca cede | `spin_waits`: laços `while` de corpo vazio chamam `PortSpinWait()` (20) |
| Cadeia de destino do scratchpad | tags que não são CNT/END transferem como CNT | — | `dma.cpp`: só END termina; cópia qword a qword em ordem crescente (sobreposição como no DMAC) |
| Leitura por ponteiro nulo | o endereço 0+n é RAM (kernel) e não falha | falha de acesso | tratado caso a caso, documentado (por enquanto um: blend sem animação) |
| Escrita em literais | o EE não protege memória | `.rdata` só leitura | `PortMakeConstantsWritable` (VirtualProtect na partida); `WrapTextLines` quebra linhas no próprio texto |
| Globais vizinhas usadas como um bloco | o linker as põe em sequência | ordem e lacunas livres | `src/port/contiguous_globals.s` (bloco do display, `Counter` do sprint) e a fusão da FlagTable em `patches.py` |
| `new` | `__builtin_new` → `AllocateObjectMemory` (memória zerada do heap do jogo) | `malloc` | `llvm-objcopy --redefine-sym` em `libsly_game.a` (só o `new` do jogo; o do port segue no `malloc`) |
| Endereços fixos do scratchpad (0x70000000) | memória do EE | inexistente | patches para `g_portScratchpad` |
| vtable | GCC 2.95 põe o ponteiro no fim dos dados da base (ex.: `FontBase` em 0x4C) | Itanium põe em 0x00 | só `FontBase`, `PacketWriter` e `TransferSink` usam `virtual`; os objetos são criados pelo código e acessados por campo, então os offsets diferentes não importam. Atenção se algum passar a ser lido de arquivo |

Ferramentas de diagnóstico: `tools/port/asan_run.sh` (build com AddressSanitizer em `build/game32-asan`),
`SLY_TRACE=1` (quadros, setores, mundo; amostra da pilha da thread principal quando nada avança),
`SLY_LEVEL=n` / `SLY_LEVEL=all` (banco de testes de carga de fases, `level_harness.cpp`),
Entrada do PC: `port_input.h` separa o mapeamento puro (`PortInputMap`, testado sem hardware) do backend
(XInput carregado com LoadLibrary; o SDL3 entra pela mesma interface); o mapa fica em `input.ini`.
`SLY_INPUT=arquivo` (roteiro de entradas, formato em `port_input_script.h`; `SLY_INPUT_VBLANK=1` conta VBLANKs, para apertar durante os vídeos; com `SLY_INPUT_EXIT` encerra 120
quadros depois do fim; os botões seguem o enum PadButton do jogo: o primeiro byte de botões do relatório na
parte alta), `SLY_SKIP_MOVIES=1` (temporário: vídeos terminam na hora),
`SLY_TRACE=2` (cada leitura do disco), `SLY_TRACE=3` (cada cadeia de DMA e FINISH; no primeiro pacote GIF
desalinhado, as últimas tags e qwords do caminho), e o filtro de falhas (`PortInstallCrashHandler`: registradores e cadeia EBP;
o jogo compila com `-fno-omit-frame-pointer`).

## Limitações conhecidas da camada portátil
- Matemática VU0/FPU em IEEE do host, não o arredondamento para zero nem a saturação da VU0. Só os casos
  documentados pelo decomp (divisão por zero e raiz de negativo) são reproduzidos.
- Microprogramas VU0 (luzes 0x60/0x168, partículas 0x10): `Vu0::RunMicro` ainda não foi implementado (TEMPORÁRIO).

## Riscos conhecidos
- Ponteiros de 32 bits nos dados das fases e nos `ScriptValue`, e checagens de `sizeof`
- O caminho de renderização VU1 → GS tem fidelidade difícil (blending, alpha 0x80, CLUT CSM1)
- O 989snd não foi decompilado; o comportamento precisa ser inferido das chamadas
- Dependências de tempo fixas em 60 Hz e campos NTSC

## Dependências instaladas
Python 3.11, Git, 7-Zip, VS 2022 Build Tools (MSVC + Clang 19.1.5), CMake 4.4.4, Ninja, Vulkan SDK 1.4.370.
llvm-mingw 20261215 (Clang 23.1.8, UCRT) em `toolchain/`, SHA-256 conferido com o digest do GitHub (3a8a99a5…2797).
**Falta:** SDL3 (via FetchContent).
