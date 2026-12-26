# Engenharia reversa — Sly Cooper 1 (NTSC-U)

## ISO de origem (somente leitura, nunca modificada)
- Arquivo: `Downloads\Sly Cooper and the Thievius Raccoonus (USA)\Sly Cooper and the Thievius Raccoonus (USA).iso`
- 2.802.319.360 bytes = 1.368.320 setores de 2048 bytes
- SHA-256 `b7d46b478efd1455f2142c00a0c81c3cf900bf46a72d0808e6d8bc477d25f49a`
- SYSTEM.CNF: `BOOT2=cdrom0:\SCUS_971.98;1`, `VER=1.00`, `VMODE=NTSC`; volume `SLY`, SCEA, 24/08/2002

## Sistema de arquivos ISO 9660
Só 9 arquivos (2,3 MB): SYSTEM.CNF (setor 275), SCUS_971.98 (276), IOPRP243.IMG (1113),
SIO2MAN/PADMAN/MCMAN/MCSERV/LIBSD/989SND .IRX (1237–1401).
Todo o resto (fases, texturas, sons, vídeos) fica em setores **não listados**, de 12345 até o fim.

## Executável SCUS_971.98
- SHA-256 `d4ba3ce30047ffb2a825ef13d37a48c4df63aa57977157a194f66bd0b859796c`, 1.712.328 bytes
- ELF32 MIPS R5900, entrada 0x100008, um único PT_LOAD: arquivo 0x1000 → VA 0x100000 (filesz 0x17B294, memsz 0x52C684)
- Seções: .text 0x100000 (0x111E0C), .vutext 0x211E10 (0x5550), 15 overlays DVP (microcódigo VU1),
  .rodata 0x217380, .data 0x250580, .bss 0x27B380 (0x3B1304), pilha 0x62C700
- Sem símbolos. Bibliotecas do SDK Sony (sceSif/sceCd/pad/mc/IPU) e driver de som 989snd (roda no IOP)

## Índice de dados (verificado com tools/disc/sly_disc.py)
Registros de 32 bytes no executável: setor = w0^w5, tamanho = w1^w7, id = w2^w6.

Os endereços (US) vêm de sly1-decomp `matching/config/names/data.tsv`:
- g_soundBankKeys 0x244F40 (7): 4,5 MiB
- g_levelInfos 0x247AF0 (46 × 0x2C; chave, levelId = episódio<<8|nº, ponteiro do nome, flags): 172,0 MiB comprimidos
- g_streamVoiceKeys 0x2482D8 (7): 0,1 MiB
- g_memoryCardIconKey 0x248470 (1)
- g_logoMovieKey 0x248490 (1): MPEG-PS, 10,7 MiB
- g_levelEntries 0x248748 (33 × 0x2C; chave de comentário em +0x08): 64,9 MiB VAG

## Fases (levels)
- Compressão LZSS: janela de 8 KiB indexada pela posição de saída, 1 byte de flags para 8 itens,
  bit 1 = literal; a referência tem 2 bytes (13 bits de posição, 3 bits de comprimento + 3).
- Resultado da extração: **46/46 fases descomprimidas**, de 0,43 a 8,7 MB cada.
  - Cabeçalho válido: s32 = tamanho dos dados de textura; u32 = timestamp de 25/08/2002 em todas.
  - Flag de debug = 0 em todas.
  - 46/46 têm o trailer documentado (26 a 747 bytes que repetem os bytes 0x1FFF anteriores).
- Layout após o cabeçalho: tabela de scripts → propriedades → comentário → música → tabelas de
  textura (CLUT, imagens PSMT4/PSMT8/32, shaders, fontes) → árvore de objetos → dados de textura
  alinhados em 16. Detalhes em `third_party/sly1-decomp/docs/DISC.md`.

## Fontes de referência
- OpenThievius/sly1-decomp (CC0): decompilação de todas as funções para C/C++, com microcódigo VU próprio,
  formatos do disco e notas de port (`docs/PORTING.md`). É a base do port.
- TheOnlyZac/sly1 (CC0): decomp parcial, documentação e wiki slymods.info.
- ProjectCane (sem licença): port jogável. Fica **só como referência de comportamento**, sem copiar código.

## Pendente
- Parser das tabelas de textura e da árvore de objetos (visualizador)
- Sound banks (989snd) e decodificação SPU-ADPCM/VAG
- Localização do texto do jogo (strings no .rodata e fontes das fases)
