"""Substituições pontuais no código do decomp, aplicadas por prepare_decomp.py.
Cada `old` precisa aparecer exatamente uma vez no arquivo (senão a preparação falha).
Grupos: leituras de argumentos variáveis do EABI do PS2 (__builtin_next_arg) trocadas pelo
reempacotamento portátil de src/port/include/port_varargs.h; e os segmentos de endereço do EE
(sem cache, máscara física, scratchpad), que no PC viram ponteiros comuns do processo."""

import re

VARARGS_INCLUDE = '#include "port_varargs.h"\n'

PATCHES = [
    # (arquivo, antigo, novo)
    # SLY_EVENTS=1: um registro por tratador de evento dos roteiros executado (level_harness.cpp).
    ("src/game/base_object.cpp",
     "    MarkPoolLiveEnds(&g_markStacks);\n"
     "    if (LookupScriptVariable(self->scriptScope, key, 1, &handler) == 0) {\n"
     "        return;\n"
     "    }\n"
     "    // A fresh scope",
     "    MarkPoolLiveEnds(&g_markStacks);\n"
     "    if (LookupScriptVariable(self->scriptScope, key, 1, &handler) == 0) {\n"
     "        return;\n"
     "    }\n"
     "    extern void PortTraceScriptEvent(const void*, int, const void*);  /* PORT */\n"
     "    PortTraceScriptEvent(self, key, list);\n"
     "    // A fresh scope"),
    # Um EffectOwner sem efeito iniciado tem a caixa invertida (min = +F32_MAX, max = -F32_MAX,
    # MoveEffectsAndBounds): ordenado o eixo, a entrada de fim fica antes da de início e a busca, que
    # espera o início primeiro, usava `start` sem valor (no PS2, o que estivesse no registrador). Aqui
    # as duas entradas do colisor saem em qualquer ordem (com o início primeiro, o mesmo resultado); a
    # busca não passa das entradas existentes. Achado pela varredura de jogo bruto (8 fases caíam).
    ("src/game/world_contacts.cpp",
     "        cur = entries;\n"
     "        for (;;) {\n"
     "            if (cur->body != owner) {\n"
     "                cur++;\n"
     "                continue;\n"
     "            }\n"
     "            if (cur->end == 0) {\n"
     "                start = cur;\n"
     "            } else {\n"
     "                break;\n"
     "            }\n"
     "            cur++;\n"
     "        }\n",
     "        cur = entries;\n"
     "        start = NULL;  /* PORT: as duas entradas do colisor, em qualquer ordem */\n"
     "        for (;;) {\n"
     "            if (cur - entries >= self->bodyCount * 2) return;\n"
     "            if (cur->body == owner) {\n"
     "                if (start == NULL) start = cur;\n"
     "                else break;\n"
     "            }\n"
     "            cur++;\n"
     "        }\n"),
    # O pacote dos registradores de desenho (FRAME/ZBUF/XYOFFSET/SCISSOR/TEST...) sai pelo canal GIF em
    # modo normal, iniciado com uma escrita em CHCR. No PC os registradores são memória: a escrita não
    # inicia nada, então o patch chama o DMA do port logo depois (src/port/dma.cpp).
    ("src/sdk/graph.c",
     "    EE_REGISTER(DMA_GIF_CHCR) = DMA_CHCR_STR | DMA_CHCR_FROM_MEMORY;\n    return 0;\n",
     "    EE_REGISTER(DMA_GIF_CHCR) = DMA_CHCR_STR | DMA_CHCR_FROM_MEMORY;\n"
     "    { extern void PortDmaStartNormal(unsigned); PortDmaStartNormal(2); }  /* PORT: CHCR não é hardware */\n"
     "    return 0;\n"),
    # Com SLY_SKIP_MOVIES=1 cada vídeo termina na hora, como um vídeo de duração zero (marca o logo como
    # visto e libera a tela): os roteiros de entrada dos testes contam quadros sem os vídeos.
    # src/port/unimplemented.cpp, PortSkipMovies.
    ("src/game/movie_player.cpp",
     "    SetScreenOwner(MOVIE_SCREEN_OWNER);\n    self->movieIndex = FindKeyIndex(key);\n",
     "    SetScreenOwner(MOVIE_SCREEN_OWNER);\n    self->movieIndex = FindKeyIndex(key);\n"
     "    if (PortSkipMovies()) {  /* PORT: SLY_SKIP_MOVIES=1 */\n"
     "        if (SameIdentityKey::Of(key, &g_logoMovieKey)) g_logoMovieWatched = 1;\n"
     "        ClearScreenOwner(MOVIE_SCREEN_OWNER);\n"
     "        return;\n"
     "    }\n"),
    # O jogo ignorava o resultado de fechar o arquivo do save. No PC é ao fechar que o save novo troca o antigo
    # (src/port/memcard.cpp): uma falha ali precisa chegar ao aviso de erro do jogo.
    ("src/game/memory_card.cpp",
     "    CloseMemoryCardFile(self, file.id);\n    return status;\n",
     "    { s32 closed = CloseMemoryCardFile(self, file.id); if (status == MEMORY_CARD_OK) status = closed; }  /* PORT */\n"
     "    return status;\n"),
    # O jogo só deixa pular vídeos já vistos. No PC, START pula também na primeira vez; os outros botões não, para
    # quem passa as falas com X não perder um vídeo da história sem querer.
    ("src/game/movie_player.cpp",
     "            if (g_saveData->watchedMovies & watchedBit) maySkip = 1;\n",
     "            if (g_saveData->watchedMovies & watchedBit) maySkip = 1;\n"
     "            if (!maySkip && (g_padRecord.pressed & PAD_BUTTON_START)) {  /* PORT: START pula na primeira vez */\n"
     "                ClearPadPressedBits(&g_padRecord, PAD_BUTTON_START);\n"
     "                break;\n"
     "            }\n"),
    ("src/game/movie_player.cpp",
     "void PlayMovie(MoviePlayer* self, IdentityKey* key)\n{",
     "extern \"C\" int PortSkipMovies(void);  /* PORT: src/port/unimplemented.cpp */\n"
     "void PlayMovie(MoviePlayer* self, IdentityKey* key)\n{"),
    # Os laços de StepMovieFrame e FinishMovie esperam a thread de vídeo (RunMovieDecodeThread) enviar
    # e desenhar o quadro. No PS2 ela tem prioridade maior e toma a CPU nas interrupções; no PC as threads
    # do jogo são fibers e só trocam quando a atual cede: PortSpinWait cede a vez a cada volta.
    ("src/game/movie_player.cpp",
     "            FeedMovieDecoder(self, 0);\n        } while (self->threadStep == MOVIE_THREAD_UPLOADING);",
     "            FeedMovieDecoder(self, 0);\n            PortSpinWait();  /* PORT: deixa a thread de vídeo rodar */\n"
     "        } while (self->threadStep == MOVIE_THREAD_UPLOADING);"),
    ("src/game/movie_player.cpp",
     "            AdvanceCodeChecksum(self);\n        } while (self->threadStep != MOVIE_THREAD_IDLE);",
     "            AdvanceCodeChecksum(self);\n            PortSpinWait();  /* PORT: deixa a thread de vídeo rodar */\n"
     "        } while (self->threadStep != MOVIE_THREAD_IDLE);"),
    ("src/game/movie_player.cpp",
     "    DeleteMpegDecoder(&self->decoder);\n    if (self->threadStep != MOVIE_THREAD_IDLE) {\n        do {\n        } while",
     "    DeleteMpegDecoder(&self->decoder);\n    if (self->threadStep != MOVIE_THREAD_IDLE) {\n        do {\n"
     "            PortSpinWait();  /* PORT: deixa a thread de vídeo rodar */\n        } while"),
    # Diagnóstico: o estado do fluxo da fase ao fim de LoadWorld (o banco de testes SLY_LEVEL confere
    # que a carga leu o arquivo até onde o DISC.md diz; level_harness.cpp).
    ("src/game/camera_zone.cpp",
     "            g_currentWorld->desc->load(g_currentWorld, &stream);\n",
     "            g_currentWorld->desc->load(g_currentWorld, &stream);\n"
     "            { extern void PortNoteWorldStreamEnd(const BufferedStream*); PortNoteWorldStreamEnd(&stream); }  /* PORT: diagnóstico */\n"),
    # findNearestNearTime tem a ordem (self, t, pos, ...) na tabela e na implementação; a chamada
    # passava pelo tipo (self, pos, t, ...). Na EABI do EE as duas coincidem; no x86 não.
    ("src/game/path_curve.cpp",
     "        fn(self, pos, time, anchor, outPos, outDir, outTime, outLength);\n",
     "        self->vt->findNearestNearTime((PathCurve*)self, time, pos, anchor, outPos, outDir, outTime, outLength);  /* PORT: ordem do campo */\n"),
    # Um item de blend sem animação ("fica de fora", switched_collider.h) e com peso diferente de 0:
    # no PS2 item->clip->length lia o endereço físico 0x34 (memória do kernel da BIOS, valor que não
    # se reproduz) e só desviava a fase do blend. Aqui o item fica fora da média da fase.
    ("src/game/blend_animation.cpp",
     "        if (item->weight != 0.0f) {\n            BlendKeyRange* key",
     "        if (item->weight != 0.0f && item->clip != NULL) {  /* PORT: item sem animação fica de fora */\n            BlendKeyRange* key"),
    # BuildPlacedObjectTransform escreve um ScaledTransform inteiro (matriz + os dois fades) num
    # Vec4[4]; no PS2 os fades caíam na pilha vizinha sem uso. Aqui o local tem o tipo inteiro.
    ("src/game/rat.cpp",
     "    Vec4 transform[4];\n",
     "    ScaledTransform transform[1];  /* PORT: era Vec4[4], menor que o ScaledTransform escrito nele */\n"),
    ("src/game/rat.cpp",
     "void ApplyRatTransform(",
     "#include \"scaled_transform.h\"  /* PORT: ScaledTransform completo (ApplyRatTransform) */\nvoid ApplyRatTransform("),
    # O eval das curvas de rotação tem a ordem (self, owner, flags, outRot, outSpin, key, scale); aqui
    # era chamado pelo tipo das de posição (floats antes). Na EABI do EE floats e inteiros vão em
    # bancos de registradores separados e as duas ordens coincidem; no x86 não.
    ("src/game/placed_object.cpp",
     "            (*(PoseSampleFn*)*(void**)rotationSource)(rotationSource, object, t, speed, 0, &localRot, &localSpin);\n",
     "            (*(RotationCurveEval*)*(void**)rotationSource)((RotationCurve*)rotationSource, object, 0, &localRot, &localSpin, t, speed);  /* PORT: ordem do eval de rotação */\n"),
    ("src/game/curve_segment.cpp",
     "    char* args = (char*)__builtin_next_arg(curveCount) - 56;\n",
     "    // PORT: pares (coeficientes, escala) e o ponteiro de saída, em slots de 8 bytes.\n"
     "    if (curveCount > 16) __builtin_trap();\n"
     "    u64 port_slots[2 * 16 + 1];\n"
     "    {\n"
     "        PortVaList va;\n"
     "        PORT_VA_START(va, curveCount);\n"
     "        for (s32 k = 0; k < curveCount; k++) {\n"
     "            port_slots[2 * k] = PortSlotPtr(PORT_VA_ARG(va, void*));\n"
     "            port_slots[2 * k + 1] = PortSlotDouble(PORT_VA_ARG(va, double));\n"
     "        }\n"
     "        port_slots[2 * curveCount] = PortSlotPtr(PORT_VA_ARG(va, void*));\n"
     "        PORT_VA_END(va);\n"
     "    }\n"
     "    char* args = (char*)port_slots;\n"),
    ("src/game/player_blend.cpp",
     "    double* argument = (double*)((char*)__builtin_next_arg(out) - 32);\n",
     "    // PORT: (rowCount - 1) + (columnCount - 1) pesos double.\n"
     "    if (rowCount > 16 || columnCount > 16) __builtin_trap();\n"
     "    double port_weights[32];\n"
     "    {\n"
     "        PortVaList va;\n"
     "        PORT_VA_START(va, out);\n"
     "        s32 total = (rowCount > 1 ? rowCount - 1 : 0) + (columnCount > 1 ? columnCount - 1 : 0);\n"
     "        for (s32 k = 0; k < total; k++) port_weights[k] = PORT_VA_ARG(va, double);\n"
     "        PORT_VA_END(va);\n"
     "    }\n"
     "    double* argument = port_weights;\n"),
    ("src/game/object_properties.cpp",
     "    char* ap = (char*)__builtin_next_arg(kinds) - 32;\n",
     "    // PORT: count ponteiros.\n"
     "    if (count > 32) __builtin_trap();\n"
     "    u64 port_slots[32];\n"
     "    {\n"
     "        PortVaList va;\n"
     "        PORT_VA_START(va, kinds);\n"
     "        for (s32 k = 0; k < count; k++) port_slots[k] = PortSlotPtr(PORT_VA_ARG(va, void*));\n"
     "        PORT_VA_END(va);\n"
     "    }\n"
     "    char* ap = (char*)port_slots;\n"),
    ("src/game/object_properties.cpp",
     "    ap = (char*)__builtin_next_arg(size) - (8 - __builtin_args_info(0)) * 8;\n",
     "    // PORT (TEMPORÁRIO: DMA da scratchpad será substituída): source, depois pares\n"
     "    // (nextSize, nextSource) até um tamanho 0, como o laço abaixo os lê.\n"
     "    u64 port_slots[2 * 32 + 1];\n"
     "    {\n"
     "        PortVaList va;\n"
     "        PORT_VA_START(va, size);\n"
     "        s32 k = 0;\n"
     "        port_slots[k++] = PortSlotInt(PORT_VA_ARG(va, s32));\n"
     "        for (s32 cur = size; cur != 0;) {\n"
     "            if (k + 2 > 2 * 32 + 1) __builtin_trap();\n"
     "            cur = PORT_VA_ARG(va, s32);\n"
     "            port_slots[k++] = PortSlotInt(cur);\n"
     "            port_slots[k++] = PortSlotInt(PORT_VA_ARG(va, s32));\n"
     "        }\n"
     "        PORT_VA_END(va);\n"
     "    }\n"
     "    ap = (char*)port_slots;\n"),
    ("src/game/object_properties.cpp",
     "    char* ap = (char*)__builtin_next_arg(first) - 56;\n",
     "    // PORT (TEMPORÁRIO: DMA da scratchpad será substituída): destinos até um 0.\n"
     "    u64 port_slots[SPR_TRANSFER_MAX_BLOCKS + 1];\n"
     "    {\n"
     "        PortVaList va;\n"
     "        PORT_VA_START(va, first);\n"
     "        s32 k = 0;\n"
     "        for (s32 cur = (s32)(uptr)first; cur != 0;) {\n"
     "            if (k >= SPR_TRANSFER_MAX_BLOCKS + 1) __builtin_trap();\n"
     "            cur = PORT_VA_ARG(va, s32);\n"
     "            port_slots[k++] = PortSlotInt(cur);\n"
     "        }\n"
     "        PORT_VA_END(va);\n"
     "    }\n"
     "    char* ap = (char*)port_slots;\n"),
    ("src/game/text_format.cpp",
     "    void* ap = (char*)__builtin_next_arg(fmt) - 56;\n",
     "    u64 port_slots[PORT_FORMAT_SLOTS];\n"
     "    PORT_PACK_FORMAT(port_slots, fmt, fmt);\n"
     "    void* ap = port_slots;\n"),
    ("src/game/text_format.cpp",
     "    void* ap = (char*)__builtin_next_arg(fmt) - 48;\n",
     "    u64 port_slots[PORT_FORMAT_SLOTS];\n"
     "    PORT_PACK_FORMAT(port_slots, fmt, fmt);\n"
     "    void* ap = port_slots;\n"),
    ("src/game/text_format.cpp",
     "    void* ap = (char*)__builtin_next_arg(fmt) - 40;\n",
     "    u64 port_slots[PORT_FORMAT_SLOTS];\n"
     "    PORT_PACK_FORMAT(port_slots, fmt, fmt);\n"
     "    void* ap = port_slots;\n"),
    ("src/sdk/formatted_output.cpp",
     "void PrintToOutputHook(const char* fmt, ...)\n{\n    char* ap = (char*)__builtin_next_arg(fmt) - 56;\n",
     "void PrintToOutputHook(const char* fmt, ...)\n{\n    u64 port_slots[PORT_FORMAT_SLOTS];\n"
     "    PORT_PACK_FORMAT(port_slots, fmt, fmt);\n    char* ap = (char*)port_slots;\n"),
    ("src/sdk/formatted_output.cpp",
     "extern \"C\" void PrintBuffered(const char* fmt, ...)\n{\n    char* ap = (char*)__builtin_next_arg(fmt) - 56;\n",
     "extern \"C\" void PrintBuffered(const char* fmt, ...)\n{\n    u64 port_slots[PORT_FORMAT_SLOTS];\n"
     "    PORT_PACK_FORMAT(port_slots, fmt, fmt);\n    char* ap = (char*)port_slots;\n"),
    # Segmentos de endereço do EE. No PC a memória é coerente (sem cache = o próprio endereço), não
    # há bits de segmento a tirar, e o scratchpad de 16 KiB é um buffer do processo (src/port/dma.cpp).
    # O bit 31 (DMA_MADR_SPR) continua livre: o executável de 32 bits não é "large address aware".
    ("include/ee_registers.h",
     "#define EE_PHYSICAL_MASK 0x0FFFFFFF         // an address without its segment bits\n"
     "#define EE_UNCACHED 0x20000000              // the uncached segment\n"
     "#define EE_SCRATCHPAD 0x70000000            // the scratchpad's address\n",
     "// PORT: segmentos do EE como ponteiros do processo (tools/port/patches.py).\n"
     "#ifdef __cplusplus\n"
     "extern \"C\" unsigned char g_portScratchpad[];\n"
     "#else\n"
     "extern unsigned char g_portScratchpad[];\n"
     "#endif\n"
     "#define EE_PHYSICAL_MASK 0xFFFFFFFFu\n"
     "#define EE_UNCACHED 0\n"
     "#define EE_SCRATCHPAD ((u32)g_portScratchpad)\n"),
    ("src/game/movie_player.cpp",
     "#define UNCACHED_ADDRESS(address) ((s32)(address) | 0x20000000)\n",
     "#define UNCACHED_ADDRESS(address) ((s32)(address))  // PORT: memória coerente no PC\n"),
    # Símbolos que o script de linker do PS2 define como apelidos de campos (link/aliases.ld): no
    # COFF não existe "símbolo externo + deslocamento", então viram o próprio campo. Os deslocamentos
    # (GameClock::time 0x04, PadRecord::connectionMode 0x14, MemoryCard::newestSlot 0x4F48) são
    # conferidos por static_assert em src/port/layout_checks.cpp.
    ("include/game_clock.h",
     "extern f32 g_gameTime;\n",
     "#define g_gameTime (g_gameClock.time)  // PORT: apelido de link/aliases.ld\n"),
    ("src/game/screen_element.cpp",
     "extern s32 g_padConnectionMode;\nextern CardSlot* g_memoryCardNewestSlot;\n",
     "#define g_padConnectionMode (g_padRecord.connectionMode)    // PORT: apelido de link/aliases.ld\n"
     "#define g_memoryCardNewestSlot (g_memoryCard.newestSlot)   // PORT: apelido de link/aliases.ld\n"),
    # O heap ia do fim do executável (g_heapBaseRoundUp = _end + 0xF) ao topo dos 32 MB do EE; no PC
    # é uma arena do processo do mesmo tamanho (src/port/memory_image.cpp).
    ("src/game/heap.cpp",
     "extern u8 g_heapBaseRoundUp[];\n",
     "extern \"C\" u8 g_portHeap[];  // PORT: arena do heap (src/port/memory_image.cpp)\n"
     "#define g_heapBaseRoundUp (g_portHeap + 0xF)\n"),
    ("src/game/heap.cpp",
     "#define HEAP_TOP 0x2000000\n",
     "#define HEAP_TOP ((s32)(g_portHeap + 0x2000000))  // PORT: fim da arena de 32 MB\n"),
    # As verificações de CRC-32 leem o executável carregado em 0x100000. No PC elas leem a imagem do
    # executável da ISO do usuário, carregada como o PS2 a carrega (src/port/memory_image.cpp).
    ("include/crc32.h",
     "#define CODE_START_ADDRESS 0x00100000   // where the executable is loaded: the checksummed code's base\n",
     "#ifdef __cplusplus\nextern \"C\"\n#endif\n"
     "unsigned char g_portCodeImage[];  /* PORT: o executável da ISO a partir de 0x100000 */\n"
     "#define CODE_START_ADDRESS ((u32)g_portCodeImage)\n"),
    # A FlagTable (0x430 bytes) é definida como dois arrays que o linker do PS2 põe colados; os
    # outros arquivos a declaram inteira. No PC nada garante a contiguidade: vira um objeto só.
    ("src/game/signal_repeater.cpp",
     "u8 g_flagTable[528] = {0};\nu8 g_flagTableSaved[544] = {0};\n",
     "// PORT: um objeto só (a contiguidade dos dois arrays não é garantida fora do PS2).\n"
     "u8 g_flagTable[528 + 544] __attribute__((aligned(16))) = {0};\n"
     "#define g_flagTableSaved (g_flagTable + 528)\n"),
    # Usos do scratchpad pelo endereço literal 0x70000000: a janela de 8 KiB da descompressão das
    # fases e o rascunho do decodificador MPEG. No PC, o buffer do processo (src/port/dma.cpp).
    ("src/game/buffered_stream.cpp",
     "#define UNPACK_WINDOW ((u8*)0x70000000)\n#define UNPACK_WINDOW_OVERFLOW ((u8*)0x70002000)\n",
     "extern \"C\" unsigned char g_portScratchpad[];  // PORT: o scratchpad (src/port/dma.cpp)\n"
     "#define UNPACK_WINDOW ((u8*)g_portScratchpad)\n#define UNPACK_WINDOW_OVERFLOW ((u8*)g_portScratchpad + 0x2000)\n"),
    ("src/sdk/mpeg_decoder.cpp",
     "#define MPEG_SCRATCHPAD 0x70000000\n",
     "extern \"C\" unsigned char g_portScratchpad[];  // PORT: o scratchpad (src/port/dma.cpp)\n"
     "#define MPEG_SCRATCHPAD ((u32)g_portScratchpad)\n"),
    # O DisplayDoubleBuffer (0x230 bytes) que FillDisplayDoubleBuffer preenche a partir de
    # g_displayRegisters atravessa sete globais que o linker do PS2 põe em sequência; no PC elas
    # ficam numa seção só em src/port/contiguous_globals.s.
    ("src/game/display.cpp",
     "DisplayRegs g_displayRegisters[2] __attribute__((aligned(16))) = { { 0 } };\n"
     "u8 g_drawRegistersTag0[16] = { 0 };\n"
     "u8 g_drawRegisters0[16] = { 0 };\n"
     "u8 g_drawRegisters0Zbuf[208] = { 0 };\n"
     "u8 g_drawRegistersTag1[16] = { 0 };\n"
     "u8 g_drawRegisters1[16] = { 0 };\n"
     "u8 g_drawRegisters1Zbuf[208] = { 0 };\n",
     "// PORT: definidos em sequência numa seção só (src/port/contiguous_globals.s).\n"
     "extern DisplayRegs g_displayRegisters[2];\n"
     "extern u8 g_drawRegistersTag0[16];\n"
     "extern u8 g_drawRegisters0[16];\n"
     "extern u8 g_drawRegisters0Zbuf[208];\n"
     "extern u8 g_drawRegistersTag1[16];\n"
     "extern u8 g_drawRegisters1[16];\n"
     "extern u8 g_drawRegisters1Zbuf[208];\n"
     "static_assert(sizeof(DisplayRegs) * 2 + 16 * 4 + 208 * 2 == 0x230, \"DisplayDoubleBuffer: 0x230 bytes\");\n"),
    # O slot move é (objeto, f32 dt, s32 flag); aqui ele era chamado como (objeto, flag, dt). Na EABI do
    # EE dá no mesmo (int e float em bancos separados); no x86 o dt chegava como "o pai já se moveu" e a
    # posição no mundo dos corpos ancorados com animação (a van da abertura da fase 3, plataformas) não
    # era recalculada.
    ("src/game/collider.cpp",
     "typedef void (*ColliderStepFn)(Collider* self, s32 flag, f32 dt);",
     "typedef void (*ColliderStepFn)(Collider* self, f32 dt, s32 flag);  // PORT: ordem do slot move"),
    ("src/game/collider.cpp",
     "((ColliderStepFn)node->desc->move)(node, 0, g_gameClock.dt);",
     "((ColliderStepFn)node->desc->move)(node, g_gameClock.dt, 0);"),
    ("src/game/collider.cpp",
     "((ColliderStepFn)queue[i]->desc->move)(queue[i], 0, g_gameClock.dt);",
     "((ColliderStepFn)queue[i]->desc->move)(queue[i], g_gameClock.dt, 0);"),
    # Gancho de diagnóstico na thread do jogo, uma vez por quadro, antes do quadro do mundo
    # (level_harness.cpp: SLY_COLLECT_KEY chama funções do jogo que podem esperar semáforos).
    ("src/game/main_loop.cpp",
     "        AddElapsedTime(g_gameClock.dt);\n",
     "        AddElapsedTime(g_gameClock.dt);\n"
     "        { extern void PortGameThreadTick(void); PortGameThreadTick(); }  // PORT: diagnóstico\n"),
    # As contas de double por software devolvem u64 na definição e double na declaração: no EE é o mesmo
    # registrador, no x86 não (port_doubles.h). Os pesos das animações do Sly saíam infinitos.
    ("src/game/player_blend.cpp",
     'extern "C" double ConvertFloatToDouble(f32 x);\n',
     'extern "C" double ConvertFloatToDouble(f32 x);\n#include "port_doubles.h"\n'),
    ("src/game/math_helpers.cpp",
     'extern "C" double AddDoubles(double a, double b);\n',
     'extern "C" double AddDoubles(double a, double b);\n#include "port_doubles.h"\n'),
    ("src/game/text_format.cpp",
     'extern "C" s32 CompareDoubles(double a, double b);\n',
     'extern "C" s32 CompareDoubles(double a, double b);\n#include "port_doubles.h"\n'),
    ("src/sdk/formatted_output.cpp",
     'extern "C" double ConvertDoubleToU64(double a);\n',
     'extern "C" double ConvertDoubleToU64(double a);\n#include "port_doubles.h"\n'),
    # Quadro adiantado: a thread de desenho não espera o GS (src/port/gs.cpp, PortAhead*).
    ("src/game/display.cpp",
     "void FlipDisplayFrame(void);\n",
     "void FlipDisplayFrame(void);\n"
     'extern "C" int PortAheadPending(void);\n'
     'extern "C" void PortAheadSent(void);\n'),
    ("src/game/display.cpp",
     'void SendGsPacketAndWait(DmaChannel* channel, void* chain)\n'
     '{\n'
     '    g_gsFinishWaiting = 1;\n',
     '// PORT: dorme até restarem no máximo `limit` envios adiantados sem FINISH.\n'
     'void PortAheadWait(s32 limit)\n'
     '{\n'
     '    while (PortAheadPending() > limit) {\n'
     '        g_gsFinishWaiting = 1;\n'
     '        SwapGsInterruptMask(GetGsInterruptMask() & ~GS_IMR_FINISH_MASK);\n'
     '        AwaitSemaphore(g_gsFinishSemaphore);\n'
     '    }\n'
     '}\n'
     '// PORT: envia sem esperar o GS (os dados são copiados no disparo).\n'
     'void PortAheadSend(DmaChannel* channel, void* chain)\n'
     '{\n'
     '    PortAheadSent();\n'
     '    SyncDataCache(0);\n'
     '    StartDmaChain(channel, chain);\n'
     '}\n'
     '// PORT: cópias de luz da VU1 (CaptureStaticLighting) que faltam no quadro enviado. O quadro só é liberado\n'
     '// depois delas: leem os registros dele, e o quadro seguinte usa o cache que elas preenchem.\n'
     'static volatile s32 g_portCapturesLeft = 0;\n'
     'static volatile s32 g_portCaptureWaiting = 0;\n'
     'void PortCapturesBegin(s32 count) { g_portCapturesLeft = count; }\n'
     'void PortCaptureDone(void)\n'
     '{\n'
     '    if (g_portCapturesLeft > 0 && --g_portCapturesLeft == 0 && g_portCaptureWaiting != 0) {\n'
     '        g_portCaptureWaiting = 0;\n'
     '        PostSemaphoreFromInterrupt(g_gsFinishSemaphore);\n'
     '    }\n'
     '}\n'
     'void PortCapturesWait(void)\n'
     '{\n'
     '    while (g_portCapturesLeft > 0) {\n'
     '        g_portCaptureWaiting = 1;\n'
     '        AwaitSemaphore(g_gsFinishSemaphore);\n'
     '    }\n'
     '}\n'
     'void SendGsPacketAndWait(DmaChannel* channel, void* chain)\n'
     '{\n'
     '    PortAheadWait(0);\n'
     '    g_gsFinishWaiting = 1;\n'),
    ("src/game/display.cpp",
     '        ApplyFieldDisplayOffset();\n'
     '    }\n'
     '    WaitGsPaths(0, 0);\n',
     '        ApplyFieldDisplayOffset();\n'
     '    }\n'
     '    if (PortAheadPending() == 0) WaitGsPaths(0, 0);  // PORT: com quadro adiantado, a fila segue\n'),
    ("src/game/render_frame.cpp",
     'void SubmitRenderFrame(void)\n'
     '{\n',
     'static s32 g_portFrameCaptures[RENDER_FRAME_COUNT];  // PORT: cópias de luz da VU1 no quadro (CaptureStaticLighting)\n'
     'void SubmitRenderFrame(void)\n'
     '{\n'
     '    g_portFrameCaptures[g_buildFrame - g_renderFrames] = g_buildLightCaptures - (LightCaptureRecord*)g_buildFrame->lightCaptures;\n'),
    ("src/game/render_frame.cpp",
     '        ActivateRenderFrame(g_drawingFrame);\n'
     '        ApplyPendingDisplayFlip();\n'
     '        SendGsPacketAndWait(g_vif1Channel, g_drawingFrame->vifPacket);\n'
     '        *(volatile s32*)GIF_MODE = 0;\n'
     '        SendGsPacketAndWait(g_gifChannel, g_drawingFrame->gsPacket);\n'
     '        BlendPreviousFrame();\n',
     '        // PORT: no PS2 a thread espera o GS a cada envio. Aqui os dados são copiados no disparo: o quadro\n'
     '        // vai para a fila e o jogo segue, poucos quadros à frente do desenho. Um quadro que copia\n'
     '        // luz da VU1 para o cache só é liberado depois das cópias (PortCapturesWait).\n'
     '        g_portAhead = PortAheadAllowed();\n'
     '        PortAheadWait(3 * g_portAhead);  // 3 envios por quadro\n'
     '        ActivateRenderFrame(g_drawingFrame);\n'
     '        ApplyPendingDisplayFlip();\n'
     '        PortCapturesBegin(g_portFrameCaptures[g_drawingFrame - g_renderFrames]);\n'
     '        PortRenderSend(g_vif1Channel, g_drawingFrame->vifPacket);\n'
     '        *(volatile s32*)GIF_MODE = 0;\n'
     '        PortRenderSend(g_gifChannel, g_drawingFrame->gsPacket);\n'
     '        BlendPreviousFrame();\n'
     '        g_portAhead = 0;\n'
     '        PortCapturesWait();\n'),
    ("src/game/render_frame.cpp",
     '    g_drawLightCaptures += sizeof(LightCaptureRecord);\n',
     '    g_drawLightCaptures += sizeof(LightCaptureRecord);\n'
     '    PortCaptureDone();  // PORT\n'),
    ("src/game/render_frame.cpp",
     's32 CaptureStaticLighting(s32 cause)\n'
     '{\n',
     'void PortCapturesBegin(s32 count);\n'
     'void PortCaptureDone(void);\n'
     'void PortCapturesWait(void);\n'
     's32 CaptureStaticLighting(s32 cause)\n'
     '{\n'),
    ("src/game/render_frame.cpp",
     'void RunRenderThread(void)\n'
     '{\n',
     'extern "C" int PortAheadAllowed(void);\n'
     'void PortAheadWait(s32 limit);\n'
     'void PortAheadSend(DmaChannel* channel, void* chain);\n'
     'static s32 g_portAhead = 0;\n'
     'static void PortRenderSend(DmaChannel* channel, void* chain)\n'
     '{\n'
     '    if (g_portAhead) PortAheadSend(channel, chain);\n'
     '    else SendGsPacketAndWait(channel, chain);\n'
     '}\n'
     'void RunRenderThread(void)\n'
     '{\n'),
    ("src/game/render_frame.cpp",
     '    SendGsPacketAndWait(g_gifChannel, packet);\n',
     '    PortRenderSend(g_gifChannel, packet);\n'),
    # g_sprintSpeedUpCounter é um Counter de 8 bytes cuja segunda palavra é g_timerRateExponent:
    # as duas em sequência em src/port/contiguous_globals.s.
    ("src/game/game_progress.cpp",
     "u8 g_sprintSpeedUpCounter[4] = { 0 };\ns32 g_timerRateExponent = 0;\n",
     "// PORT: em sequência em src/port/contiguous_globals.s (um Counter de 8 bytes).\n"
     "extern u8 g_sprintSpeedUpCounter[];\nextern s32 g_timerRateExponent;\n"),
    ("src/game/player_hurt.cpp",
     "void DrawAngleSortedRing(Vec4* at,",
     "extern \"C\" int PortRingInvalid(const f32* at, const f32* cameraPos, const f32* rotation, f32 scaleX, f32 scaleY, int anchors);\n"
     "extern \"C\" void PortRingAnchor(int id, const f32* pos, f32 reach);\n"
     "void DrawAngleSortedRing(Vec4* at,"),
    # Mz. Ruby: no primeiro quadro, antes de a música começar, a batida ainda dura 0 s. No PS2 x / 0 dá o maior
    # número finito; no PC dava infinito, a animação dela ficava com tempo NaN e a posição dela com ele a luta toda.
    ("src/game/mz_ruby_boss.cpp",
     "    self->barPosition = (f32)self->beatInBar + (g_gameClock.time - self->lastBeatTime) / self->beatLength;\n",
     "    self->barPosition = (f32)self->beatInBar;\n"
     "    if (self->beatLength != 0.0f) self->barPosition += (g_gameClock.time - self->lastBeatTime) / self->beatLength;  /* PORT */\n"),
    # O anel de fogo ou choque sem nenhum ponto válido: o jogo lia o endereço 0, inofensivo no PS2.
    ("src/game/player_hurt.cpp",
     "    // The lowest point first, the rest sorted by their angle about it\n",
     "    if (lowestEntry == NULL) {  /* PORT: não sai neste quadro; o motivo vai para falhas.txt */\n"
     "        if (PortRingInvalid(&at->x, &g_camera->position.x, &g_camera->rotationMatrix.r[0].x, g_camera->projectionScaleX, g_camera->projectionScaleY, nAnchors))\n"
     "            for (s32 j = 0; j < nAnchors; j++) PortRingAnchor(anchors[j].objectId, &anchors[j].obj->worldPos.x, anchors[j].scale);\n"
     "        return;\n"
     "    }\n"
     "    // The lowest point first, the rest sorted by their angle about it\n"),
]


# Tela larga (SLY_ASPECT, src/port/main.cpp). PortWide::Scale() é a largura da tela pedida sobre a de
# 4:3 (1 = como o PS2). O 2D ganha um espaço virtual mais largo, de PortWide::Left() a Right() em vez
# de 0 a 640, e ScreenToGs::X o comprime nos 640 pixels do quadro, que a janela depois estica: nada
# muda de forma, o HUD vai às bordas e os menus ficam no centro. (arquivo ou None = todos, padrão,
# troca, quantas vezes): a quantidade é conferida.
WIDE_HEADER = """// Tela larga (tools/port/patches.py): Scale() = largura da tela sobre a de 4:3.
#ifdef __cplusplus
extern "C" f32 g_portWideScale;     // src/port/main.cpp
struct PortWide {
    static f32 Scale() { return g_portWideScale; }
    static f32 Left() { return 320.0f - 320.0f * g_portWideScale; }
    static f32 Right() { return 320.0f + 320.0f * g_portWideScale; }
    // Da unidade do desenho 2D ao pixel do quadro (0 a 640).
    static f32 Pixel(f32 x) { return g_portWideScale == 1.0f ? x : (x - 320.0f) / g_portWideScale + 320.0f; }
    // Um lugar de -1 a 1 da tela 4:3, à mesma distância do contador do HUD: os do meio ficam no meio, os outros vão com a borda.
    static f32 Place(f32 x)
    {
        if (g_portWideScale == 1.0f) return x;
        if (-0.5f < x && x < 0.5f) return x / g_portWideScale;
        return x < 0.0f ? (x + 1.0f) / g_portWideScale - 1.0f : (x - 1.0f) / g_portWideScale + 1.0f;
    }
};
#endif

// A point of the screen in the GS's fixed-point coordinates"""

WIDE_EDITS = [
    ("include/screen_to_gs.h", r"// A point of the screen in the GS's fixed-point coordinates", WIDE_HEADER, 1),
    ("include/screen_to_gs.h", r"return \(s32\)\(\(x \+ GS_FIELD_LEFT\) \* GS_SUBPIXELS\);\n    \}",
     "return (s32)((PortWide::Pixel(x) + GS_FIELD_LEFT) * GS_SUBPIXELS);\n    }\n\n"
     "    // Uma borda da tela inteira: 0 e 640 são os lados do quadro.\n"
     "    static s32 Edge(f32 x)\n    {\n        return (s32)((x + GS_FIELD_LEFT) * GS_SUBPIXELS);\n    }", 1),
    # Faixas e preenchimentos de lado a lado.
    (None, r"ScreenToGs::X\((0\.0f|640\.0f|SCREEN_WIDTH)\)", r"ScreenToGs::Edge(\1)", 37),
    ("src/game/binocucom.cpp", r"f32 x = u \* SCREEN_WIDTH;",
     "f32 x = PortWide::Left() + u * (PortWide::Right() - PortWide::Left());", 6),
    ("src/game/group_marker.cpp", r"ScreenToGs::X\(x0\), (ScreenToGs::Y\(y0\), 0, 0\);)\n(.*)ScreenToGs::X\(x1\)",
     r"wholeWidth ? ScreenToGs::Edge(x0) : ScreenToGs::X(x0), \1\n\2wholeWidth ? ScreenToGs::Edge(x1) : ScreenToGs::X(x1)", 1),
    ("src/game/group_marker.cpp", r"(PacketWriter\* writer\)\n\{\n    u32 color;\n)",
     r"\1    s32 wholeWidth = x0 == 0.0f && x1 == SCREEN_WIDTH;\n", 1),
    # De -1..1 da projeção para a tela 2D, e de volta.
    (None, r"\* SCREEN_CENTER_X \+ SCREEN_CENTER_X", "* (SCREEN_CENTER_X * PortWide::Scale()) + SCREEN_CENTER_X", 6),
    ("src/game/warp_menu.cpp", r"\* 320\.0f \+ 320\.0f", "* (320.0f * PortWide::Scale()) + 320.0f", 2),
    (None, r"SCREEN_TO_PROJECTION_X - 1\.0f", "(SCREEN_TO_PROJECTION_X / PortWide::Scale()) - 1.0f / PortWide::Scale()", 3),
    ("src/game/camera.cpp", r"= CAMERA_DEFAULT_ASPECT;", "= CAMERA_DEFAULT_ASPECT * PortWide::Scale();", 1),
    ("src/game/colored_triangle_set.cpp", r"10\.0f, SCREEN_WIDTH - 10\.0f\)", "PortWide::Left() + 10.0f, PortWide::Right() - 10.0f)", 1),
    ("src/game/aim_reticle.cpp", r"\(s32\)\(\(corner\.x \+ left\) \* GS_SUBPIXELS\)", "(s32)((PortWide::Pixel(corner.x) + left) * GS_SUBPIXELS)", 1),
    # A mira da van: mesma velocidade e mesma escolha de alvo de 4:3 (-1..1 é a tela toda, mais larga).
    ("src/game/aim_reticle.cpp", r"u128 offset = Vu0::Sub\(Vu0::Q\(screen\), Vu0::Q\(self->aim\)\);",
     "Vec4 apart;\n        Vu0::Q(apart) = Vu0::Sub(Vu0::Q(screen), Vu0::Q(self->aim));\n"
     "        apart.x *= PortWide::Scale();  /* PORT */\n        u128 offset = Vu0::Q(apart);", 1),
    ("src/game/aim_reticle.cpp", r"= spot->radius / \(", "= spot->radius * PortWide::Scale() / (", 1),
    ("src/game/aim_reticle.cpp", r"self->rateX \* g_turretVanAimRateScale", "self->rateX * g_turretVanAimRateScale / PortWide::Scale()", 1),
    # A mira de torre move a câmera por um ponto da tela.
    ("src/game/camera_controller.cpp", r"push\.x = pad->stickX;", "push.x = pad->stickX / PortWide::Scale();", 1),
    # O analógico contra a direção do cano ou da corda na tela.
    ("src/game/player_climb.cpp", r"(Vu0::Q\(aheadOnScreen\), Vu0::Q\(behindOnScreen\)\)\);\n)", r"\1    dir.x *= PortWide::Scale();  /* PORT */\n", 1),
    ("src/game/entry_queue.cpp", r"(            screenDir\.z = 0\.0f;\n)", r"\1            screenDir.x *= PortWide::Scale();  /* PORT */\n", 1),
    # O que voa até o contador (moeda, vida, garrafa) e o amuleto que sai dele.
    ("src/game/effect.cpp", r"(    timeLeft = timeLeft >\? dt;\n)(    EvaluateHermiteVectorSegment\(timeLeft, dt, 1\.0f, \(const Vec4\*\)&self->cameraPoint, &self->velocity, )\(const Vec4\*\)self->params,",
     r"\1    Vec4 goal = *(const Vec4*)self->params;\n    goal.x = PortWide::Place(goal.x);  /* PORT */\n\2&goal,", 1),
    ("src/game/pickup.cpp", r"        UnprojectCameraPoint\(g_camera, g_awardedCharmScreenPoint, &launchPoint\);",
     "        Vec4 screenPoint = *(const Vec4*)g_awardedCharmScreenPoint;\n        screenPoint.x = PortWide::Place(screenPoint.x);  /* PORT */\n"
     "        UnprojectCameraPoint(g_camera, &screenPoint.x, &launchPoint);", 1),
    # O HUD: lugar à mostra e escondido.
    ("src/game/screen_element.cpp", r"f32 left = 0\.0f;\n    f32 right = SCREEN_WIDTH;", "f32 left = PortWide::Left();\n    f32 right = PortWide::Right();", 1),
    ("src/game/screen_element.cpp", r"self->shownX = \(right - left - self->w\) \* 0\.5f;",
     "self->shownX = ((right == PortWide::Right() ? SCREEN_WIDTH : right) - (left == PortWide::Left() ? 0.0f : left) - self->w) * 0.5f;", 1),
    ("src/game/screen_element.cpp", r"self->hiddenX = -self->w;", "self->hiddenX = PortWide::Left() - self->w;", 1),
    ("src/game/screen_element.cpp", r"self->hiddenX = SCREEN_WIDTH;", "self->hiddenX = PortWide::Right();", 1),
    ("src/game/font.cpp", r"\(0\.0f <= \(right\) && \(left\) <= SCREEN_WIDTH", "(PortWide::Left() <= (right) && (left) <= PortWide::Right()", 1),
    # Recortes, em pixels.
    ("src/game/font.cpp", r"\(s32\)\(rect->x \+ rect->z\) - 1", "(s32)PortWide::Pixel(rect->x + rect->z) - 1", 1),
    ("src/game/font.cpp", r"\(s32\)rect->x;", "(s32)PortWide::Pixel(rect->x);", 1),
    ("src/game/binocucom.cpp", r"GS_SCISSOR\(273, 366,", "GS_SCISSOR((s32)PortWide::Pixel(273.0f), (s32)PortWide::Pixel(367.0f) - 1,", 2),
    ("src/game/portrait_arc.cpp", r"f32 left = screenOrigin >\?", "f32 left = PortWide::Left() >?", 2),
    ("src/game/portrait_arc.cpp", r"f32 screenRight = SCREEN_WIDTH;", "f32 screenRight = PortWide::Right();", 2),
    ("src/game/portrait_arc.cpp", r"\(s32\)left;", "(s32)PortWide::Pixel(left);", 1),
    ("src/game/portrait_arc.cpp", r"\(s32\)boxRight - 1", "(s32)PortWide::Pixel(boxRight) - 1", 1),
    # A página do mapa é um desenho 4:3 (um pouco mais larga que 640): os lados escurecem com ela.
    # Desenhado antes dos elementos da tela, que ficam por cima (o título da fase).
    ("src/game/screen_element_set.cpp", r"(void DrawScreenElements\(void\)\n\{\n)",
     r"\1"
     "    if (PortWide::Left() < -6.0f && g_mapScreenList.mode != 0 && g_mapScreenList.current != NULL) {  /* PORT: tela larga */\n"
     "        f32 shade = g_mapScreenList.blend < 0.0f ? 0.0f : g_mapScreenList.blend > 1.0f ? 1.0f : g_mapScreenList.blend;\n"
     "        WriteColoredSpritePacket(0, 0, 0, (s32)(shade * 255.0f), PortWide::Left(), 0.0f, -6.0f, SCREEN_HEIGHT, &g_gsPacketWriter);\n"
     "        WriteColoredSpritePacket(0, 0, 0, (s32)(shade * 255.0f), 646.0f, 0.0f, PortWide::Right(), SCREEN_HEIGHT, &g_gsPacketWriter);\n"
     "    }\n", 1),
    ("src/game/screen_element_set.cpp", r'#include "functions/screen_fade\.h"\n',
     '#include "functions/screen_fade.h"\n#include "functions/group_marker.h"\n#include "globals.h"\n', 1),
    # A legenda de cutscene ocupa a largura toda.
    ("src/game/portrait_arc.cpp", r"ScreenToGs::X\(left\);(\n        s32 gsTop = ScreenToGs::Y\(top\);)", r"ScreenToGs::Edge(left);\1", 1),
    ("src/game/portrait_arc.cpp", r"ScreenToGs::X\(left \+ self->w\)", "ScreenToGs::Edge(left + self->w)", 2),
    # Os vídeos são 4:3: no centro, com os lados pretos (o pacote ganha lugar para o fundo).
    ("src/game/movie_player.cpp", r"MOVIE_DRAW_PACKET_SIZE 0x12\b", "MOVIE_DRAW_PACKET_SIZE 0x18", 1),
    ("src/game/movie_player.cpp", r"u8 g_movieDrawPacket\[0x120\]", "u8 g_movieDrawPacket[0x180]", 1),
    ("src/game/movie_player.cpp", r"MOVIE_GS_COORD\((-?)320\)", r"(s32)(\g<1>5120.0f / PortWide::Scale()) + (2048 << 4)", 2),
    ("src/game/movie_player.cpp", r"(    // The sprite, then a FINISH\.\n)",
     "    if (PortWide::Scale() != 1.0f) {  /* PORT: tela larga, fundo preto */\n"
     "        BeginGifTag(&packet, GS_PRIM_SPRITE, 3, GIF_REGS3(GIF_REG_RGBAQ, GIF_REG_XYZF2, GIF_REG_XYZF2));\n"
     "        AddGifRgbaEntry(&packet, 0x80000000);\n"
     "        AddGifXyzfEntry(&packet, (2048 - 320) << 4, MOVIE_GS_COORD(-GS_FIELD_HEIGHT / 2), 0, 0);\n"
     "        AddGifXyzfEntry(&packet, (2048 + 320) << 4, MOVIE_GS_COORD(GS_FIELD_HEIGHT / 2), 0, 0);\n"
     "    }\n" + r"\1", 1),
]
_wide_hits = [0] * len(WIDE_EDITS)


def widescreen(rel, text):
    changed = False
    for i, (path, pattern, new, _) in enumerate(WIDE_EDITS):
        if path is not None and path != rel:
            continue
        text, hits = re.subn(pattern, new, text)
        _wide_hits[i] += hits
        changed = changed or hits > 0
    if changed and "PortWide" in text and "screen_to_gs.h" not in text and rel != "include/screen_to_gs.h":
        text = '#include "screen_to_gs.h"\n' + text
    return text


def check_widescreen():
    """Depois de todos os arquivos: cada troca aconteceu o número de vezes esperado."""
    wrong = [f"{p or '(todos)'}: {pat}: esperado {want}, achei {got}"
             for (p, pat, _, want), got in zip(WIDE_EDITS, _wide_hits) if want != got]
    if wrong:
        raise SystemExit("tela larga:\n" + "\n".join(wrong))


# A página "Video" do menu Options: resolução interna, formato da tela, texturas HD e tela cheia
# (src/port/video_settings.cpp). Só na versão americana (o port não prepara a europeia).
VIDEO_MENU = [
    (r"""    PAUSE_MENU_CHOICE_COUNT = 27,
};
""",
     r"""    PAUSE_MENU_CHOICE_COUNT = 27,
    // PORT: as escolhas do PC, depois das do jogo (src/port/include/port_video.h)
    PAUSE_MENU_CHOICE_VIDEO = 27,
    PAUSE_MENU_CHOICE_SOUND = 28,
    PAUSE_MENU_CHOICE_VIDEO_ITEM = 29,      // e as PORT_VIDEO_COUNT - 1 seguintes
    PORT_MENU_CHOICE_COUNT = PAUSE_MENU_CHOICE_VIDEO_ITEM + PORT_VIDEO_COUNT,
};
#define PAUSE_MENU_PAGE_VIDEO 33            // PORT: a página "Video" do menu Options
#define PAUSE_MENU_PAGE_SOUND 34            // PORT: a página "Volume"
"""),
    (r"""s32 g_optionsMenuCandidates[10] = {""",
     r"""s32 g_optionsMenuCandidates[13] = {"""),
    (r"""    PAUSE_MENU_CHOICE_BACK, 0
};
s32 g_controlsMenuItems[4] = {""",
     r"""    PAUSE_MENU_CHOICE_VIDEO, PAUSE_MENU_CHOICE_SOUND, PAUSE_MENU_CHOICE_VIDEO_ITEM + PORT_VIDEO_LANGUAGE, PAUSE_MENU_CHOICE_BACK, 0
};
s32 g_videoMenuItems[9] = {  /* PORT */
    PAUSE_MENU_CHOICE_VIDEO_ITEM + PORT_VIDEO_RESOLUTION, PAUSE_MENU_CHOICE_VIDEO_ITEM + PORT_VIDEO_SCREEN,
    PAUSE_MENU_CHOICE_VIDEO_ITEM + PORT_VIDEO_TEXTURES, PAUSE_MENU_CHOICE_VIDEO_ITEM + PORT_VIDEO_SMOOTH,
    PAUSE_MENU_CHOICE_VIDEO_ITEM + PORT_VIDEO_TRAIL, PAUSE_MENU_CHOICE_VIDEO_ITEM + PORT_VIDEO_BRIGHTNESS,
    PAUSE_MENU_CHOICE_VIDEO_ITEM + PORT_VIDEO_FPS, PAUSE_MENU_CHOICE_VIDEO_ITEM + PORT_VIDEO_FULLSCREEN, PAUSE_MENU_CHOICE_BACK
};
s32 g_soundMenuItems[5] = {
    PAUSE_MENU_CHOICE_VIDEO_ITEM + PORT_VIDEO_MUSIC, PAUSE_MENU_CHOICE_VIDEO_ITEM + PORT_VIDEO_EFFECTS, PAUSE_MENU_CHOICE_VIDEO_ITEM + PORT_VIDEO_VOICES,
    PAUSE_MENU_CHOICE_VIDEO_ITEM + PORT_VIDEO_CLEAR_SOUND, PAUSE_MENU_CHOICE_BACK
};
s32 g_controlsMenuItems[4] = {"""),
    (r"""MenuPage g_pauseMenuPages[33] = {""",
     r"""MenuPage g_pauseMenuPages[36] = {"""),
    (r"""    { "\nPlease insert a Memory Card (PS2) in Memory Card Slot 1 that contains a Sly Cooper Save File\n", 1.0f, 1.0f, 1, 1, g_messagePageItems },
};
""",
     r"""    { "\nPlease insert a Memory Card (PS2) in Memory Card Slot 1 that contains a Sly Cooper Save File\n", 1.0f, 1.0f, 1, 1, g_messagePageItems },
    { "Video", 1.0f, 0.8f, 1, 9, g_videoMenuItems },  /* PORT */
    { "Volume", 1.0f, 0.8f, 1, 5, g_soundMenuItems },
};
"""),
    (r"""char* g_menuChoiceLabels[28] = {""",
     r"""char* g_menuChoiceLabels[PORT_MENU_CHOICE_COUNT] = {"""),
    (r"""    g_jetPackControlChoiceLabel,
    NULL,
};""",
     r"""    g_jetPackControlChoiceLabel,
    "Video...",  /* PORT; depois de Volume: RefreshVideoLabels */
    "Volume...",
};"""),
    (r"""ChoiceLabels g_choiceTextSets[27] = {""",
     r"""ChoiceLabels g_choiceTextSets[PORT_MENU_CHOICE_COUNT] = {"""),
    (r"""char* GetMenuChoiceLabel(s32 index)
{
    return g_menuChoiceLabels[index];
}
""",
     r"""char* GetMenuChoiceLabel(s32 index)
{
    return g_menuChoiceLabels[index];
}

// PORT: os textos da página "Video", com o estado de agora.
static void RefreshVideoLabels(void)
{
    for (s32 i = 0; i < PORT_VIDEO_COUNT; i++) {
        int count = 0;
        const char** labels = PortVideoLabels(i, &count);
        g_choiceTextSets[PAUSE_MENU_CHOICE_VIDEO_ITEM + i].count = count;
        g_choiceTextSets[PAUSE_MENU_CHOICE_VIDEO_ITEM + i].labels = (char**)labels;
        g_menuChoiceLabels[PAUSE_MENU_CHOICE_VIDEO_ITEM + i] = (char*)PortVideoLabel(i);
    }
}
"""),
    (r"""    // Refresh the labels that depend on the state: quit, vibration, music, speakers, the three
""",
     r"""    RefreshVideoLabels();  /* PORT */
    // Refresh the labels that depend on the state: quit, vibration, music, speakers, the three
"""),
    (r"""// Carries out the highlighted choice of the page on view (Cross, UpdatePauseMenu).""",
     r"""// PORT: muda a opção de vídeo sob o cursor. Com outro formato de tela, refaz a projeção da câmera e o lugar
// de cada elemento (duas passagens: uns se apoiam no lugar de outros).
static void StepVideoChoice(PauseMenu* self, s32 step)
{
    s32 item = g_pauseMenuPages[self->page].items[self->cursor] - PAUSE_MENU_CHOICE_VIDEO_ITEM;
    if (item < 0 || item >= PORT_VIDEO_COUNT) return;
    f32 oldScale = PortWide::Scale();
    if (!PortVideoStep(item, step)) {
        StartSoundEffect(SOUND_EFFECT_MENU_REFUSE, NULL, NULL, NULL, 3000.0f, 300.0f, 1.0f, 0.0f, 0.0f, NULL, NULL);
        return;
    }
    if (PortWide::Scale() != oldScale) {
        if (g_camera != NULL) {
            g_camera->aspectRatio = g_camera->aspectRatio / oldScale * PortWide::Scale();
            UpdateCameraProjection(g_camera);
        }
        for (s32 i = 0; i < SCREEN_ELEMENT_COUNT * 2; i++) {
            ScreenElement* element = g_screenElements[i % SCREEN_ELEMENT_COUNT];
            if (element->place != NULL) PlaceScreenElement(element);
        }
    }
    if (item == PORT_VIDEO_LANGUAGE) {  // o convite da tela de título já está escrito; os outros textos são refeitos ao aparecer
        RebuildPromptText(&g_promptElement);
        PlaceScreenElement(&g_promptElement);
    }
    RebuildPauseMenuPageInPlace(self);
}

// Carries out the highlighted choice of the page on view (Cross, UpdatePauseMenu)."""),
    (r"""    // Sprint beaten: play the goal movie once every goal is done, else leave to the map.
    case PAUSE_MENU_PAGE_SPRINT_BEATEN:""",
     r"""    case PAUSE_MENU_PAGE_VIDEO:  /* PORT */
    case PAUSE_MENU_PAGE_SOUND:
        StepVideoChoice(self, 1);
        return;
    // Sprint beaten: play the goal movie once every goal is done, else leave to the map.
    case PAUSE_MENU_PAGE_SPRINT_BEATEN:"""),
    (r"""        case PAUSE_MENU_CHOICE_CENTER_SCREEN:
""",
     r"""        case PAUSE_MENU_CHOICE_VIDEO:  /* PORT */
            SetPauseMenuLayerPage(self, PAUSE_MENU_LAYER_MENU, PAUSE_MENU_PAGE_VIDEO);
            return;
        case PAUSE_MENU_CHOICE_SOUND:
            SetPauseMenuLayerPage(self, PAUSE_MENU_LAYER_MENU, PAUSE_MENU_PAGE_SOUND);
            return;
        case PAUSE_MENU_CHOICE_VIDEO_ITEM + PORT_VIDEO_LANGUAGE:
            StepVideoChoice(self, 1);
            return;
        case PAUSE_MENU_CHOICE_CENTER_SCREEN:
"""),
    (r"""    case PAUSE_MENU_PAGE_LOAD_GAME:
    case PAUSE_MENU_PAGE_CONTROLS:
""",
     r"""    case PAUSE_MENU_PAGE_LOAD_GAME:
    case PAUSE_MENU_PAGE_VIDEO:  /* PORT */
    case PAUSE_MENU_PAGE_SOUND:
    case PAUSE_MENU_PAGE_CONTROLS:
"""),
    (r"""    // Triangle or Start cancels, Square erases the slot under the cursor, Cross accepts.
""",
     r"""    if (self->page == PAUSE_MENU_PAGE_VIDEO || self->page == PAUSE_MENU_PAGE_SOUND || (self->page == PAUSE_MENU_PAGE_OPTIONS && g_pauseMenuPages[self->page].items[self->cursor] ==
                                                    PAUSE_MENU_CHOICE_VIDEO_ITEM + PORT_VIDEO_LANGUAGE)) {  /* PORT: esquerda e direita também mudam a opção */
        s32 change = GetPadHorizontalStep(pad);
        if (change != 0) {
            StepVideoChoice(self, change);
            return;
        }
    }
    // Triangle or Start cancels, Square erases the slot under the cursor, Cross accepts.
"""),
    (r"""void UpdatePauseMenu(PauseMenu* self)
{""",
     r"""static void StepVideoChoice(PauseMenu* self, s32 step);  /* PORT */
void UpdatePauseMenu(PauseMenu* self)
{"""),
    (r"""#include "path_race.h"
""",
     r"""#include "path_race.h"
#include "camera.h"
#include "functions/camera.h"
#include "screen_to_gs.h"
#include "port_video.h"  /* PORT */
extern ScreenElement* const g_screenElements[];
extern PromptElement g_promptElement;
void RebuildPromptText(PromptElement* self);
"""),
]
VIDEO_MENU += [  # com as linhas a mais, a caixa passava da tela
    ("""    { "Options", 1.0f, 1.0f, 1, 9, g_optionsMenuItems },""", """    { "Options", 1.0f, 0.82f, 1, 9, g_optionsMenuItems },  /* PORT: 1.0f */"""),
]
PATCHES += [("src/game/pause_menu.cpp", old, new) for old, new in VIDEO_MENU]
# O rastro de movimento: com peso 0 a cópia do quadro anterior não muda nada.
PATCHES += [("src/game/render_frame.cpp", "    AddGifRegisterWrite(&writer, GS_ALPHA_1, BLIT_ALPHA);\n",
             "    AddGifRegisterWrite(&writer, GS_ALPHA_1, GS_ALPHA_FIX(GS_BLEND_SOURCE, GS_BLEND_DEST, GS_BLEND_FIX, GS_BLEND_DEST, PortVideoFrameBlend()));  /* PORT */\n"),
            ("src/game/render_frame.cpp", "void PortAheadWait(s32 limit);\n", "#include \"port_video.h\"\nvoid PortAheadWait(s32 limit);\n")]


# Os botões do controle e as teclas no menu Options > Controls (src/port/input_host.cpp): três páginas a mais. Sobre VIDEO_MENU.
INPUT_MENU = [
    ("""    PORT_MENU_CHOICE_COUNT = PAUSE_MENU_CHOICE_VIDEO_ITEM + PORT_VIDEO_COUNT,
""", """    PAUSE_MENU_CHOICE_INPUT_ITEM = PAUSE_MENU_CHOICE_VIDEO_ITEM + PORT_VIDEO_COUNT,  // e as seguintes (port_input_menu.h)
    PORT_MENU_CHOICE_COUNT = PAUSE_MENU_CHOICE_INPUT_ITEM + PORT_INPUT_ITEM_COUNT,
"""),
    ("""#define PAUSE_MENU_PAGE_SOUND 34            // PORT: a página "Volume"
""", """#define PAUSE_MENU_PAGE_SOUND 34            // PORT: a página "Volume"
#define PAUSE_MENU_PAGE_INPUT 35            // PORT: controle, teclado (botões) e teclado (direções), do menu Controls
#define INPUT_ROW(n) (PAUSE_MENU_CHOICE_INPUT_ITEM + (n))
#define INPUT_ROWS(n) INPUT_ROW(n), INPUT_ROW((n) + 1), INPUT_ROW((n) + 2), INPUT_ROW((n) + 3), INPUT_ROW((n) + 4), INPUT_ROW((n) + 5), \\
                      INPUT_ROW((n) + 6), INPUT_ROW((n) + 7), INPUT_ROW((n) + 8), INPUT_ROW((n) + 9), INPUT_ROW((n) + 10), INPUT_ROW((n) + 11)
"""),
    ("""s32 g_controlsMenuItems[4] = {
    PAUSE_MENU_CHOICE_LOOK_CONTROL, PAUSE_MENU_CHOICE_TURRET_CONTROL, PAUSE_MENU_CHOICE_JET_PACK_CONTROL, PAUSE_MENU_CHOICE_BACK
};
""", """s32 g_controlsMenuItems[8] = {
    PAUSE_MENU_CHOICE_LOOK_CONTROL, PAUSE_MENU_CHOICE_TURRET_CONTROL, PAUSE_MENU_CHOICE_JET_PACK_CONTROL,
    INPUT_ROW(PORT_INPUT_PAGES), INPUT_ROW(PORT_INPUT_PAGES + 1), INPUT_ROW(PORT_INPUT_PAGES + 2), INPUT_ROW(PORT_INPUT_PAGES + 3), PAUSE_MENU_CHOICE_BACK  /* PORT */
};
s32 g_inputMenuItems[3][15] = {  /* PORT */
    { INPUT_ROWS(PORT_INPUT_PAD), INPUT_ROW(PORT_INPUT_RESTORE_PAD), PAUSE_MENU_CHOICE_BACK },
    { INPUT_ROWS(PORT_INPUT_KEYS), INPUT_ROW(PORT_INPUT_RESTORE_KEYS), PAUSE_MENU_CHOICE_BACK },
    { INPUT_ROWS(PORT_INPUT_MOVES), INPUT_ROW(PORT_INPUT_WALK), INPUT_ROW(PORT_INPUT_RESTORE_KEYS), PAUSE_MENU_CHOICE_BACK },
};
s32 g_mouseMenuItems[12] = {
    INPUT_ROW(PORT_INPUT_MOUSE), INPUT_ROW(PORT_INPUT_MOUSE + 1), INPUT_ROW(PORT_INPUT_MOUSE + 2), INPUT_ROW(PORT_INPUT_MOUSE + 3),
    INPUT_ROW(PORT_INPUT_MOUSE + 4), INPUT_ROW(PORT_INPUT_MOUSE + 5), INPUT_ROW(PORT_INPUT_MOUSE + 6), INPUT_ROW(PORT_INPUT_MOUSE + 7),
    INPUT_ROW(PORT_INPUT_MOUSE + 8), INPUT_ROW(PORT_INPUT_MOUSE + 9), INPUT_ROW(PORT_INPUT_RESTORE_MOUSE), PAUSE_MENU_CHOICE_BACK
};
"""),
    ("""MenuPage g_pauseMenuPages[36] = {""", """MenuPage g_pauseMenuPages[39] = {"""),
    ("""    { "Controls", 1.0f, 0.8f, 1, 4, g_controlsMenuItems },
""", """    { "Controls", 1.0f, 0.8f, 1, 8, g_controlsMenuItems },
"""),
    ("""    { "Volume", 1.0f, 0.8f, 1, 5, g_soundMenuItems },
""", """    { "Volume", 1.0f, 0.8f, 1, 5, g_soundMenuItems },
    { "", 0.8f, 0.68f, 1, 14, g_inputMenuItems[0] },  /* PORT: os títulos vêm de RefreshInputLabels */
    { "", 0.8f, 0.68f, 1, 14, g_inputMenuItems[1] },
    { "", 0.8f, 0.68f, 1, 15, g_inputMenuItems[2] },
    { "", 0.8f, 0.68f, 1, 12, g_mouseMenuItems },
"""),
    ("""// PORT: os textos da página "Video", com o estado de agora.
""", """// PORT: os textos das páginas de botões e teclas.
static void RefreshInputLabels(void)
{
    for (s32 i = 0; i < PORT_INPUT_ITEM_COUNT; i++) g_menuChoiceLabels[INPUT_ROW(i)] = (char*)PortInputItemLabel(i);
    for (s32 i = 0; i < PORT_INPUT_PAGE_COUNT; i++) g_pauseMenuPages[PAUSE_MENU_PAGE_INPUT + i].title = (char*)PortInputPageTitle(i);
}

// PORT: os textos da página "Video", com o estado de agora.
"""),
    ("""    RefreshVideoLabels();  /* PORT */
""", """    RefreshVideoLabels();  /* PORT */
    RefreshInputLabels();
"""),
    ("""    // Controls: the three up/down inversions.
    case PAUSE_MENU_PAGE_CONTROLS:
""", """    // PORT: escolhe o botão ou a tecla da linha, ou restaura o padrão.
    case PAUSE_MENU_PAGE_INPUT:
    case PAUSE_MENU_PAGE_INPUT + 1:
    case PAUSE_MENU_PAGE_INPUT + 2:
    case PAUSE_MENU_PAGE_INPUT + 3:
        if (PortInputItemActivate(choice - PAUSE_MENU_CHOICE_INPUT_ITEM)) {
            RebuildPauseMenuPageInPlace(self);
        } else {
            StartSoundEffect(SOUND_EFFECT_MENU_REFUSE, NULL, NULL, NULL, 3000.0f, 300.0f, 1.0f, 0.0f, 0.0f, NULL, NULL);
        }
        return;
    // Controls: the three up/down inversions.
    case PAUSE_MENU_PAGE_CONTROLS:
        if (choice >= INPUT_ROW(PORT_INPUT_PAGES) && choice < INPUT_ROW(PORT_INPUT_PAGES + PORT_INPUT_PAGE_COUNT)) {  /* PORT */
            SetPauseMenuLayerPage(self, PAUSE_MENU_LAYER_MENU, PAUSE_MENU_PAGE_INPUT + choice - INPUT_ROW(PORT_INPUT_PAGES));
            return;
        }
"""),
    ("""    if (self->page == PAUSE_MENU_PAGE_VIDEO || self->page == PAUSE_MENU_PAGE_SOUND || (self->page == PAUSE_MENU_PAGE_OPTIONS &&""",
     """    if (self->page >= PAUSE_MENU_PAGE_INPUT && PortInputMenuChanged()) {  /* PORT: a espera pelo botão novo terminou */
        RebuildPauseMenuPageInPlace(self);
        return;
    }
    if (self->page >= PAUSE_MENU_PAGE_INPUT) {  /* PORT: esquerda e direita nas linhas do mouse */
        s32 change = GetPadHorizontalStep(pad);
        if (change != 0 && PortInputItemStep(row->items[self->cursor] - PAUSE_MENU_CHOICE_INPUT_ITEM, change)) {
            RebuildPauseMenuPageInPlace(self);
            return;
        }
    }
    if (self->page == PAUSE_MENU_PAGE_VIDEO || self->page == PAUSE_MENU_PAGE_SOUND || (self->page == PAUSE_MENU_PAGE_OPTIONS &&"""),
    ("""    case PAUSE_MENU_PAGE_CONFIRM_QUIT:
        SetPauseMenuLayerPage(self, PAUSE_MENU_LAYER_MENU, PAUSE_MENU_PAGE_PAUSED);
""", """    case PAUSE_MENU_PAGE_INPUT:  /* PORT */
    case PAUSE_MENU_PAGE_INPUT + 1:
    case PAUSE_MENU_PAGE_INPUT + 2:
    case PAUSE_MENU_PAGE_INPUT + 3:
        SetPauseMenuLayerPage(self, PAUSE_MENU_LAYER_MENU, PAUSE_MENU_PAGE_CONTROLS);
        break;
    case PAUSE_MENU_PAGE_CONFIRM_QUIT:
        SetPauseMenuLayerPage(self, PAUSE_MENU_LAYER_MENU, PAUSE_MENU_PAGE_PAUSED);
"""),
    ("""#include "port_video.h"  /* PORT */
""", """#include "port_video.h"  /* PORT */
#include "port_input_menu.h"
#include "port_mouse.h"
"""),
    ("""static void StepVideoChoice(PauseMenu* self, s32 step);  /* PORT */
""", """static void StepVideoChoice(PauseMenu* self, s32 step);  /* PORT */
static inline void RebuildPauseMenuPageInPlace(PauseMenu* self);

// PORT: o item sob o cursor do mouse, nos mesmos lugares de DrawPauseMenu; só um clique sobre um item confirma.
static void HoverPauseMenuItem(PauseMenu* self, MenuPage* row)
{
    f32 x, y;
    s32 moved = PortMousePointer(&x, &y);
    x = PortWide::Left() + x * (PortWide::Right() - PortWide::Left());
    y *= SCREEN_HEIGHT;
    s32 over = -1;
    PushFontScale(self->font, row->itemScale, row->itemScale);
    f32 lineHeight = (f32)self->font->height * self->font->sy;
    f32 top = self->shownY + self->h - lineHeight * (f32)(row->vertical != 0 ? row->count : 1);
    if (self->mode == SCREEN_ELEMENT_MODE_SHOWN && top <= y && y < self->shownY + self->h && self->shownX <= x && x < self->shownX + self->w) {
        if (row->vertical != 0) {
            over = (s32)((y - top) / lineHeight);
        } else {
            f32 gap = (f32)self->font->advance * self->font->sx * 2.0f;
            f32 widths[8];
            f32 total = 0.0f;
            for (s32 i = 0; i < row->count && i < 8; i++) {
                TextReader reader __attribute__((aligned(16)))(GetMenuChoiceLabel(row->items[i]), self->font);
                widths[i] = SumTextWidth(&reader);
                total += widths[i] + (i != 0 ? gap : 0.0f);
            }
            f32 left = self->shownX + (self->w - total) * 0.5f;
            for (s32 i = 0; i < row->count && i < 8; i++) {
                if (left - gap * 0.5f <= x && x < left + widths[i] + gap * 0.5f) over = i;
                left += widths[i] + gap;
            }
        }
    }
    PopFontScale(self->font);
    if (over >= row->count) over = -1;
    PortMouseSetClickable(over >= 0 || row->count == 1);
    if (moved && over >= 0 && over != self->cursor) {
        self->cursor = over;
        StartSoundEffect(SOUND_EFFECT_MENU_MOVE, NULL, NULL, NULL, 3000.0f, 300.0f, 1.0f, 0.0f, 0.0f, NULL, NULL);
    }
}
"""),
    ("""    // The cursor wraps around the page's items.
    if (step > 0) {""", """    HoverPauseMenuItem(self, row);  /* PORT */
    // The cursor wraps around the page's items.
    if (step > 0) {"""),
]
PATCHES += [("src/game/pause_menu.cpp", old, new) for old, new in INPUT_MENU]


# O mouse (src/port/include/port_mouse.h): gira a câmera e as miras direto, nos mesmos lugares em que o jogo lê os analógicos.
# Só com o controle de verdade (g_padRecord): quando o jogo tira o controle do jogador, o mouse também para.
MOUSE_EDITS = [
    ("src/game/element_stack.cpp", """void UpdateElementStack(ElementStack* self)
{
""", """void UpdateElementStack(ElementStack* self)
{
    // PORT: jogando, ou num menu (o cursor aparece e os cliques escolhem)
    PortMouseTick(g_pauseMenuElement.open != 0 ? PORT_MOUSE_MENU : self->state == ELEMENT_STACK_HIDEOUT ? PORT_MOUSE_CHOICE :
                  self->state == ELEMENT_STACK_PLAY || self->state == ELEMENT_STACK_UNPAUSING || self->state == ELEMENT_STACK_SCREEN_FADE ? PORT_MOUSE_PLAY : PORT_MOUSE_MENU);
    if (g_pauseMenuElement.open == 0) PortMouseSetClickable(1);
"""),
    # A câmera que segue o Sly. A volta para trás dele e os trilhos seguem valendo, como depois de um giro com o analógico.
    ("src/game/camera_zone.cpp", """        self->lastTurnTime = g_gameClock.time;
        self->userTurned = 1;
    } else if (!(pad->pressed & PAD_BUTTON_R3) &&""", """        self->lastTurnTime = g_gameClock.time;
        self->userTurned = 1;
    } else if (pad == &g_padRecord && PortMouseTurn() != 0.0f && 0.0f < step && (allowedModes & FOLLOW_CAMERA_MODE_FREE)) {  /* PORT: mouse */
        angle = WrapAngle(self->angle - PortMouseTurn());
        self->angleVelocity = 0.0f;
        self->turningToGoal = 0;
        self->mode = FOLLOW_CAMERA_MODE_FREE;
        self->lastTurnTime = g_gameClock.time;
        self->userTurned = 1;
    } else if (!(pad->pressed & PAD_BUTTON_R3) &&"""),
    # Binocucom: a roda dá zoom com velocidade, como o analógico (é ela que toca o som do zoom).
    ("src/game/camera_controller.cpp", """        self->zoomSpeed = speed;
        self->zoomFraction = ClampFloat(fraction + speed * dt, 0.0f, 1.0f);
        break;""", """        if (pad == &g_padRecord) {  /* PORT: mouse */
            f32 wheel = PortMouseZoomSpeed(fraction, g_cameraStickSpeedCurve[0] + fraction * (g_cameraStickSpeedCurve[1] + fraction * g_cameraStickSpeedCurve[2]), dt);
            if (speed == 0.0f) speed = wheel;
        }
        self->zoomSpeed = speed;
        self->zoomFraction = ClampFloat(fraction + speed * dt, 0.0f, 1.0f);
        break;"""),
    # Binocucom e torres: o giro é menor com zoom; no Binocucom ele é amaciado.
    ("src/game/camera_controller.cpp", """        self->yaw = WrapAngle(self->yaw + self->yawSpeed * dt);
        self->pitch = ClampFloat(self->pitch + self->pitchSpeed * dt, g_cameraPitchMin, g_cameraPitchMax);
""", """        f32 turn = 0.0f;  /* PORT: mouse */
        f32 tilt = 0.0f;
        if (pad == &g_padRecord && !(g_player != NULL && g_player == GetActiveSwitchedCollider() && g_player->subState != PLAYER_SUBSTATE_BINOCUCOM_LOOK)) {
            f32 finer = viewZoom < 1.0f ? viewZoom : 1.0f;
            turn = (mode == TARGET_CAMERA_MODE_FREE_LOOK ? PortMouseLookTurn() : PortMouseTurn()) * finer;
            tilt = (mode == TARGET_CAMERA_MODE_FREE_LOOK ? PortMouseLookTilt() : PortMouseTilt()) * finer;
        }
        self->yaw = WrapAngle(self->yaw + self->yawSpeed * dt - turn);
        self->pitch = ClampFloat(self->pitch + self->pitchSpeed * dt + tilt, g_cameraPitchMin, g_cameraPitchMax);
"""),
    # Mira presa a uma torre: o alvo parte do último alvo, não da câmera, que o segue com atraso.
    ("src/game/camera_controller.cpp", """        VectorToAngles(&basis.r[0], &yaw, &pitch);
        orbitFlag = 1;""", """        VectorToAngles(&basis.r[0], &yaw, &pitch);
        if (pad == &g_padRecord && coll->lookFromKeptObject == 0 && PortMouseAiming() && pad->stickMagnitude == 0.0f) {  /* PORT: mouse */
            yaw = self->yaw - PortMouseTurn();
            pitch = self->pitch + PortMouseTilt();
        }
        orbitFlag = 1;"""),
    ("src/game/aim_reticle.cpp", """    f32 minDepth = 1000.0f;
""", """    if (pad == &g_padRecord) {  /* PORT: mouse */
        self->aim[0] = ClampHelper::Of(self->aim[0] + PortMouseTurn() / PortWide::Scale(), -1.0f, 1.0f);
        self->aim[1] = ClampHelper::Of(self->aim[1] + PortMouseTilt() * 1.3333f, -1.0f, 1.0f);
    }
    f32 minDepth = 1000.0f;
"""),
    # A mira do Binocucom se inclina para o lado do giro, como com o analógico.
    ("src/game/binocucom.cpp", """        target.x = sideways * AIM_REACH;
        target.y = vertical * AIM_REACH;
""", """        f32 leanX = 0.0f;  /* PORT: mouse */
        f32 leanY = 0.0f;
        s32 leaning = pad == &g_padRecord && PortMouseLookLean(&leanX, &leanY);
        target.x = ClampHelper::Of(sideways + leanX, -1.0f, 1.0f) * AIM_REACH;
        target.y = ClampHelper::Of(vertical - leanY, -1.0f, 1.0f) * AIM_REACH;
"""),
    ("src/game/binocucom.cpp", "(RampProfile*)((0.0001f < pad->stickMagnitude + pad->secondStickMagnitude) ?",
     "(RampProfile*)((leaning || 0.0001f < pad->stickMagnitude + pad->secondStickMagnitude) ?"),
    ("src/game/binocucom.cpp", """        self->compassScroll += sideways * -0.08f;
""", """        self->compassScroll += sideways * -0.08f - (pad == &g_padRecord ? PortMouseLookTurn() * 4.0f : 0.0f);  /* PORT: mouse */
"""),
    # Andar devagar no teclado: o analógico esquerdo com menos força, depois de tudo o que o jogo faz com ele.
    ("src/game/pad_input.cpp", """        AdvanceButtonCodes(self, previous);
        self->lastReadTime""", """        if (self == &g_padRecord) {  /* PORT: andar devagar */
            f32 walk = PortWalkScale();
            self->stickX *= walk;
            self->stickY *= walk;
            self->stickMagnitude *= walk;
        }
        AdvanceButtonCodes(self, previous);
        self->lastReadTime"""),
    # Conversa no Binocucom: o analógico direito move a cabeça da direita (o esquerdo, a da esquerda).
    ("src/game/portrait_arc.cpp", """                side = __builtin_fabsf(g_padRecord.secondStickX) * g_padRecord.secondStickX * -150.0f + side;
                height = __builtin_fabsf(g_padRecord.secondStickY) * g_padRecord.secondStickY * 150.0f + height;
""", """                f32 headX, headY;  /* PORT: mouse */
                PortMouseHead(&headX, &headY);
                side = ClampHelper::Of(__builtin_fabsf(g_padRecord.secondStickX) * g_padRecord.secondStickX + headX, -1.0f, 1.0f) * -150.0f + side;
                height = ClampHelper::Of(__builtin_fabsf(g_padRecord.secondStickY) * g_padRecord.secondStickY + headY, -1.0f, 1.0f) * 150.0f + height;
"""),
    # Submarino, hacking e aerobarco: o analógico direito aponta e atira.
    ("src/game/chest_hunt.cpp", """    if (SUBMARINE_AIM_STICK_THRESHOLD < pad->secondStickMagnitude) {""",
     """    if (pad == &g_padRecord) PortMouseAimStick(&pad->secondStickX, &pad->secondStickY, &pad->secondStickMagnitude);  /* PORT: mouse */
    if (SUBMARINE_AIM_STICK_THRESHOLD < pad->secondStickMagnitude) {"""),
    ("src/game/hacking_avatar.cpp", """        if (0.0f < pad->secondStickMagnitude) {""",
     """        if (pad == &g_padRecord) PortMouseAimStick(&pad->secondStickX, &pad->secondStickY, &pad->secondStickMagnitude);  /* PORT: mouse */
        if (0.0f < pad->secondStickMagnitude) {"""),
    ("src/game/hover_blaster.cpp", """    GetStateWalkerCurrentKey(self->walker, &currentKey);
    GetStateWalkerTargetKey(self->walker, &targetKey);
    if (self->state == HOVER_BLASTER_STATE_HIT) {""", """    if (pad == &g_padRecord) PortMouseAimStick(&pad->secondStickX, &pad->secondStickY, &pad->secondStickMagnitude);  /* PORT: mouse */
    GetStateWalkerCurrentKey(self->walker, &currentKey);
    GetStateWalkerTargetKey(self->walker, &targetKey);
    if (self->state == HOVER_BLASTER_STATE_HIT) {"""),
]
MOUSE_FILES = {path for path, _, _ in MOUSE_EDITS}
PATCHES += MOUSE_EDITS


# O idioma (src/port/translation.cpp): todo texto passa por PortText antes de ser copiado, medido ou desenhado; e as letras
# acentuadas que a fonte não tem.
TEXT_EDITS = [
    ("src/game/font.cpp", """TextReader::TextReader(char* string, Font* font)
{
    start = string;""", """TextReader::TextReader(char* string, Font* font)
{
    start = PortText(string);  /* PORT */"""),
    ("src/game/font.cpp", """    return ((FontGlyph* (*)(Font*, s8))FindFontGlyph)(self, key);""",
     """    return FindFontGlyph(self, (u8)key);  /* PORT: o byte sem sinal, para as letras acentuadas */"""),
    ("src/game/font.cpp", """    font->glyphs = (FontGlyph*)AllocateFrontMemory(glyphCount * sizeof(FontGlyph));
    ReadBufferedStreamBytes(stream, font->glyphCount * sizeof(FontGlyph), font->glyphs);
""", """    font->glyphs = (FontGlyph*)AllocateFrontMemory((glyphCount + PORT_FONT_EXTRA) * sizeof(FontGlyph));  /* PORT */
    ReadBufferedStreamBytes(stream, font->glyphCount * sizeof(FontGlyph), font->glyphs);
    if (id == FONT_ID_DEFAULT)  /* PORT */
        font->glyphCount = PortFontGlyphs(font->glyphs, glyphCount, height, font->imgA->width, font->imgA->height, font->imgA->pixelFormat);
"""),
    ("src/game/font.cpp", """// Finds a key's glyph by binary search of the font's glyph table (sorted by key), or 0.""",
     """// PORT: desenha as letras acentuadas na imagem da fonte, que acabou de chegar do disco (LoadWorld).
void PortDrawFontAccents(void)
{
    Font* font = g_fonts[FONT_ID_DEFAULT];
    if (font != NULL)
    {
        PortFontDraw(font->imgA->data, font->imgA->bytes, font->imgA->width, font->imgA->height, font->imgA->pixelFormat, font->height);
        if (font->imgA->pixelFormat == 0x14 && font->imgA->width == font->imgA->height && font->imgB != NULL && font->imgB->colorCount >= 16)
            PortCaptionFont(font->imgA->data, font->imgA->width, font->imgB->data, font->glyphs, font->glyphCount, font->height);
    }
}

// Finds a key's glyph by binary search of the font's glyph table (sorted by key), or 0."""),
    ("src/game/world.cpp", """    ReadLevelImageData(stream);
""", """    ReadLevelImageData(stream);
    extern void PortDrawFontAccents(void);  /* PORT */
    PortDrawFontAccents();
"""),
    # Legendas das falas que só existem em voz (src/port/captions.cpp): nas fases, por cima de tudo menos da transição.
    ("src/game/screen_element_set.cpp", """    DrawScreenFade(&g_screenFade);
    DrawSavingIconElement""", """    PortDrawVoiceCaption();  /* PORT */
    DrawScreenFade(&g_screenFade);
    DrawSavingIconElement"""),
    ("src/game/screen_element_set.cpp", """// Draws every shown screen element (their draw methods), then""", """// PORT: a legenda da fala em curso, embaixo e no centro, com contorno escuro.
static void PortDrawVoiceCaption(void)
{
    Font* font = GetFontById(FONT_ID_DEFAULT);
    if (font == NULL || g_pauseMenuElement.mode != SCREEN_ELEMENT_MODE_HIDDEN) return;
    const f32 width = 560.0f;
    for (s32 pass = 0; pass < 5; pass++) {
        char* text = PortCaptionVoice();
        if (text == NULL) return;
        TextBoxLayout layout __attribute__((aligned(16)));
        PushFontScale(font, 0.7f, 0.7f);
        TextReader reader __attribute__((aligned(16)))(text, font);
        f32 height = MeasureTextHeight(&reader, width);
        s32 color = pass < 4 ? (s32)0xA0000000 : (s32)0xFFFFFFFF;
        f32 dx = pass == 4 ? 0.0f : (pass & 1) ? 1.5f : -1.5f;
        f32 dy = pass == 4 ? 0.0f : (pass & 2) ? 1.5f : -1.5f;
        layout.Pos((SCREEN_WIDTH - width) * 0.5f + dx, SCREEN_HEIGHT - 34.0f - height + dy);
        layout.Size(width, height + 2.0f);
        layout.Color(&color);
        layout.SetHorizontalAlign(TEXT_ALIGN_CENTER);
        layout.SetVerticalAlign(TEXT_ALIGN_START);
        DrawAlignedText(&reader, &layout, NULL, &g_gsPacketWriter);
        PopFontScale(font);
    }
}

// Draws every shown screen element (their draw methods), then"""),
    ("src/game/screen_element_set.cpp", """#include "screen_element.h"
""", """#include "screen_element.h"
#include "text_reader.h"
#include "text_box_layout.h"
#include "functions/font.h"
"""),
    # E nos vídeos, dentro do quadro decodificado.
    ("src/game/movie_player.cpp", """    PostSemaphore(self->frameSemaphore);
    UpdateMovieStream(&self->stream);""", """    PortMoviePicture(self->picture, self->decoder.pictureWidth, self->decoder.pictureHeight, self->decoder.pictureIndex);  /* PORT */
    PortCaptionMovie(self->picture, self->decoder.pictureWidth, self->decoder.pictureHeight, self->decoder.pictureIndex, self->movieIndex);
    PostSemaphore(self->frameSemaphore);
    UpdateMovieStream(&self->stream);"""),
    # Vídeos em alta definição (src/port/movies.cpp).
    ("src/game/movie_player.cpp", """        InitMoviePlayback(self, &reader);
""", """        PortMovieBegin(self->movieIndex);  /* PORT */
        InitMoviePlayback(self, &reader);
"""),
    ("src/game/movie_player.cpp", """        player->threadStep = MOVIE_THREAD_DRAWING;
        ApplyPendingDisplayFlip();
        SendGsPacketAndWait(g_gifChannel, player->drawPacket);
        FlipDisplayFrame();
""", """        player->threadStep = MOVIE_THREAD_DRAWING;
        ApplyPendingDisplayFlip();
        SendGsPacketAndWait(g_gifChannel, player->drawPacket);
        FlipDisplayFrame();
        PortMovieShown();  /* PORT */
"""),
    ("src/game/movie_player.cpp", """        FinishMovie(self);
""", """        FinishMovie(self);
        PortMovieEnd();  /* PORT */
"""),
    # Os textos dos elementos da tela.
    ("src/game/screen_element.cpp", """void SetScreenElementText(ScreenElement* self, const char* text)
{
""", """void SetScreenElementText(ScreenElement* self, const char* text)
{
    text = PortText(text);  /* PORT */
"""),
    ("src/game/screen_element.cpp", """void SetCaptionTextAndSize(ButtonHintElement* self, const char* text)
{
""", """void SetCaptionTextAndSize(ButtonHintElement* self, const char* text)
{
    text = PortText(text);  /* PORT */
"""),
    ("src/game/screen_element.cpp", """void SetElementTextCopiedAfterSlideOut(CopiedTextCaption* self, const char* text)
{
""", """void SetElementTextCopiedAfterSlideOut(CopiedTextCaption* self, const char* text)
{
    text = PortText(text);  /* PORT */
"""),
    ("src/game/screen_element.cpp", """    CopyString(text, g_episodeTitles[episode]);""", """    CopyString(text, PortText(g_episodeTitles[episode]));  /* PORT */"""),
    ("src/game/screen_element.cpp", """        FormatToString(self->text, "%s\\n%s", startLine, g_promptTexts[PROMPT_TEXT_MENU]);""",
     """        FormatToString(self->text, "%s\\n%s", PortText(startLine), PortText(g_promptTexts[PROMPT_TEXT_MENU]));  /* PORT */"""),
    ("src/game/screen_element.cpp", """        CopyString(self->text, g_noControllerText);""", """        CopyString(self->text, PortText(g_noControllerText));  /* PORT */"""),
    ("src/game/screen_element.cpp", """    char glyphs[64];
    char text[64];
    s32 levelId = (episode << 8) | level;""", """    char glyphs[64];
    char text[128];  /* PORT: 64; os nomes em português são mais compridos */
    s32 levelId = (episode << 8) | level;"""),
    ("src/game/game_progress.cpp", """    return (char*)((LevelInfo*)level)->name;""", """    return PortText((char*)((LevelInfo*)level)->name);  /* PORT */"""),
    ("src/game/movie_player.cpp", """        return g_movieTitles[index];
    }
    if (index == MOVIE_NONE) {
        return "Nil";""", """        return PortText(g_movieTitles[index]);  /* PORT */
    }
    if (index == MOVIE_NONE) {
        return PortText("Nil");  /* PORT */"""),
    ("src/game/commentary_best_time.cpp", """"Best time: &10.%d", (s32)""", """PortText("Best time: &10.%d"), (s32)"""),
    ("src/game/commentary_best_time.cpp", """"Best time: &1%d:%02d", minutes""", """PortText("Best time: &1%d:%02d"), minutes"""),
    ("src/game/pad_input.cpp", """FormatToString(text, g_passwordMessageFormat, password);""", """FormatToString(text, PortText(g_passwordMessageFormat), password);  /* PORT */"""),
    # A moldura das fichas dos guardas (recompensa de invadir computadores) lia a vtable no formato do g++ 2.95 e derrubava o jogo.
    ("src/game/binocucom.cpp", """        const FontVtableSlot* vtable =
            *(const FontVtableSlot**)((u8*)style->font + sizeof(FontBase) - sizeof(void*));
        vtable[9].drawFrame((Font*)((u8*)style->font + vtable[9].delta), style, layout, gs);
""", """        style->font->DrawFrame(style, layout, gs);  /* PORT */
"""),
    # O ícone animado do aviso de salvamento é trocado dentro do texto: no texto que aparece.
    ("src/game/pause_menu.cpp", """        icon = FindSubstring(row->title, "&2");""", """        icon = FindSubstring(PortText(row->title), "&2");  /* PORT */"""),
    # O Binocucom: a fala (a velocidade da digitação segue o tamanho do texto mostrado), a bússola e os nomes.
    ("src/game/binocucom.cpp", """    self->lineCount = 0;
    if (text != NULL && GetStringLength(text) != 0) {
""", """    self->lineCount = 0;
    text = PortText(text);  /* PORT */
    if (text != NULL && GetStringLength(text) != 0) {
"""),
    ("src/game/binocucom.cpp", """                self->lineBreaks[self->lineCount++] = index;""",
     """                if (self->lineCount < 16) self->lineBreaks[self->lineCount++] = index;  /* PORT: a lista tem 16 lugares */"""),
    ("src/game/step_sequence.cpp", """GetStringLength((const char*)msg->text) + CAPTION_TYPING_SLACK""", """GetStringLength(PortText((const char*)msg->text)) + CAPTION_TYPING_SLACK"""),
    ("src/game/binocucom.cpp", """        const char* source = (const char*)point->text;""", """        const char* source = PortText((const char*)point->text);  /* PORT */"""),
    ("src/game/binocucom.cpp", """    DrawFontString(textFont, g_moveLabel, &layout, NULL, gs);""", """    DrawFontString(textFont, PortText(g_moveLabel), &layout, NULL, gs);  /* PORT */"""),
    ("src/game/binocucom.cpp", """    DrawFontString(textFont, g_zoomLabel, &layout, NULL, gs);""", """    DrawFontString(textFont, PortText(g_zoomLabel), &layout, NULL, gs);  /* PORT */"""),
] + [("src/game/binocucom.cpp", f"MeasureFontString(self->compassFont, g_binocucomCompassPoints[{i}])", f"MeasureFontString(self->compassFont, PortText(g_binocucomCompassPoints[{i}]))")
     for i in ("faced", "previous", "next")
] + [("src/game/binocucom.cpp", f"DrawFontString(self->compassFont, g_binocucomCompassPoints[{i}],", f"DrawFontString(self->compassFont, PortText(g_binocucomCompassPoints[{i}]),")
     for i in ("faced", "previous", "next")]
TEXT_FILES = {path for path, _, _ in TEXT_EDITS} | {"src/game/pause_menu.cpp"}
PATCHES += TEXT_EDITS

# Teclas e mouse no lugar dos botões do PS2, nas dicas (src/port/key_hints.cpp): a fonte de ícones mede e desenha o símbolo.
KEY_HINT_EDITS = [
    ("src/game/font.cpp", """f32 Font::Width(s32 key)
{
    FontGlyph* glyph""", """// PORT: o símbolo da tecla para uma letra da fonte de ícones, ou NULL.
static float PortTextAdvance(int c)
{
    FontGlyph* glyph = FindGlyphForChar(g_defaultFont, c);
    return glyph == NULL ? (float)g_defaultFont->advance : (float)(glyph->w + 1);
}
static const PortKeyDrawing* PortFontKey(Font* self, s32* key)
{
    if (self->id != FONT_ID_ICONS) return NULL;
    const PortKeyDrawing* drawing = g_defaultFont != NULL ? PortKeyGlyph(*key & 0xFF, PortTextAdvance) : NULL;
    if (drawing == NULL) *key = PortKeyPlainGlyph(*key);
    return drawing;
}

f32 Font::Width(s32 key)
{
    if (const PortKeyDrawing* drawing = PortFontKey(this, &key)) return drawing->width * (f32)height * sx;  /* PORT */
    FontGlyph* glyph"""),
    ("src/game/font.cpp", """f32 Font::Draw(f32 x, f32 y, s32 key, u32 color, PacketWriter* writer)
{
""", """static u32 PortKeyColor(u32 color, s32 r, s32 g, s32 b)  // `color`: 0x80 em cada cor é a do desenho
{
    s32 c[3] = { r * (s32)(color & 0xFF) >> 7, g * (s32)(color >> 8 & 0xFF) >> 7, b * (s32)(color >> 16 & 0xFF) >> 7 };
    for (s32 i = 0; i < 3; i++) if (c[i] > 255) c[i] = 255;
    return FontColorToGs((color & 0xFF000000) | c[2] << 16 | c[1] << 8 | c[0]);
}
// Os retângulos sem textura, depois as letras com a fonte de texto, e a textura dos ícones de volta para o que vier.
static f32 PortDrawKey(Font* self, const PortKeyDrawing* d, f32 x, f32 y, u32 color, PacketWriter* writer)
{
    f32 unitX = (f32)self->height * self->sx;
    f32 unitY = (f32)self->height * self->sy;
    f32 advance = d->width * unitX;
    if (!FONT_IS_ON_SCREEN(x, y, x + advance, y + unitY)) return advance;
    BeginGifTag(writer, 6, 1, GIF_REG_AD);
    AddGifRegisterWrite(writer, GS_PRIM, GS_PRIM_SPRITE | GS_PRIM_BLEND);
    BeginGifRegListTag(writer, 3, GIF_REGS3(GIF_REG_RGBAQ, GIF_REG_XYZF2, GIF_REG_XYZF2));
    for (s32 i = 0; i < d->rectCount; i++) {
        const PortKeyRect& r = d->rects[i];
        AddGifRegListFloat(writer, PortKeyColor(color, r.r, r.g, r.b), 0.0f);
        AddGifXyzfRegListEntry(writer, ScreenToGs::X(x + r.x0 * unitX), ScreenToGs::Y(y + r.y0 * unitY), self->drawZ, 0);
        AddGifXyzfRegListEntry(writer, ScreenToGs::X(x + r.x1 * unitX), ScreenToGs::Y(y + r.y1 * unitY), self->drawZ, 0);
    }
    if (d->letterCount != 0) {
        Font* text = g_defaultFont;
        f32 oldX = text->sx;
        f32 oldY = text->sy;
        s32 oldZ = text->drawZ;
        text->drawZ = self->drawZ;
        text->Flush(writer);
        u32 ink = (color & 0xFF000000) | (((color >> 16 & 0xFF) * 245 / 255) << 16) | (((color >> 8 & 0xFF) * 208 / 255) << 8) | ((color & 0xFF) * 165 / 255);
        for (s32 i = 0; i < d->letterCount; i++) {
            const PortKeyLetter& l = d->letters[i];
            text->sx = l.scale * unitX;
            text->sy = l.scale * unitY;
            text->Draw(x + l.x * unitX, y + l.y * unitY, l.c, ink, writer);
        }
        text->sx = oldX;
        text->sy = oldY;
        text->drawZ = oldZ;
    }
    self->Flush(writer);
    return advance;
}

f32 Font::Draw(f32 x, f32 y, s32 key, u32 color, PacketWriter* writer)
{
    if (const PortKeyDrawing* drawing = PortFontKey(this, &key)) return PortDrawKey(this, drawing, x, y, color, writer);  /* PORT */
"""),
    ("src/game/binocucom.cpp", """    FormatToString(glyph, g_characterFormat, GLYPH_LEFT_STICK);
    CenterScreenLayout(&layout);""", """    FormatToString(glyph, g_characterFormat, PortKeyBinocucomGlyph(GLYPH_LEFT_STICK));  /* PORT */
    CenterScreenLayout(&layout);"""),
    ("src/game/binocucom.cpp", """    FormatToString(glyph, g_characterFormat, GLYPH_RIGHT_STICK);
    glyphScale = 0.4f;
    if (self->open != 0 && pad->secondStickMagnitude != 0.0f) {
        glyphScale = 0.5f;
    }
    PushFontScale(glyphFont, glyphScale, glyphScale);
    layout.x = 375.0f;
    layout.y = rowY;
    DrawFontString(glyphFont, glyph,""", """    FormatToString(glyph, g_characterFormat, PortKeyBinocucomGlyph(GLYPH_RIGHT_STICK));  /* PORT */
    glyphScale = 0.4f;
    if (self->open != 0 && pad->secondStickMagnitude != 0.0f) {
        glyphScale = 0.5f;
    }
    PushFontScale(glyphFont, glyphScale, glyphScale);
    layout.x = 375.0f;
    layout.y = rowY;
    DrawFontString(glyphFont, glyph,"""),
    # O botão que pulsa ao lado da fala fica no centro de x: um símbolo largo cresce só para fora da moldura.
    ("src/game/binocucom.cpp", """        TextBoxLayout* layout = SetPlacedLayout(&at, x, y, 0.0f, 0.0f, glyphColor);""",
     """        f32 wider = MeasureFontString(font, glyph) - (f32)font->height * font->sx * 1.1f;  /* PORT */
        if (wider > 0.0f) x += wider * 0.5f;
        TextBoxLayout* layout = SetPlacedLayout(&at, x, y, 0.0f, 0.0f, glyphColor);"""),
]
# Molduras lisas (src/port/ui_frame.cpp).
FRAME_EDITS = [
    ("src/game/font.cpp", """        Begin(NULL, writer);
        f32 v2 = (f32)vBottom;""", """        Begin(NULL, writer);
        const PortFrameRect* rects;  /* PORT: a moldura por forma, de cantos lisos */
        s32 rectCount = PortFrameRects(style->glyph, glyph->w, height, x1, y1, x2, y2, scaleX * 2.0f, scaleY * 2.0f, &rects);  // meia letra ocupa a letra inteira
        if (rectCount != 0) {
            BeginGifTag(writer, 6, 1, GIF_REG_AD);
            AddGifRegisterWrite(writer, GS_PRIM, GS_PRIM_SPRITE | GS_PRIM_BLEND);
            BeginGifRegListTag(writer, 3, GIF_REGS3(GIF_REG_RGBAQ, GIF_REG_XYZF2, GIF_REG_XYZF2));
            for (s32 i = 0; i < rectCount; i++) {
                const PortFrameRect& r = rects[i];
                u32 alpha = (style->color >> 24) * r.alpha >> 7;
                if (alpha > 255) alpha = 255;
                AddGifRegListFloat(writer, PortKeyColor((style->color & 0xFFFFFF) | alpha << 24, r.gray, r.gray, r.gray), 0.0f);
                AddGifXyzfRegListEntry(writer, ScreenToGs::X(r.x0), ScreenToGs::Y(r.y0), drawZ, 0);
                AddGifXyzfRegListEntry(writer, ScreenToGs::X(r.x1), ScreenToGs::Y(r.y1), drawZ, 0);
            }
            PopFontScale(style->font);
            End(NULL, writer);
            return;
        }
        f32 v2 = (f32)vBottom;"""),
]
PATCHES += FRAME_EDITS
# O que as estatísticas contam (src/port/stats.cpp) e o Modo Foto (src/port/photo_mode.cpp).
STAT = 'extern "C" void PortStatEvent(int);  /* PORT: port_stats.h */\n'
PHOTO_EDITS = [
    ("src/game/game_progress.cpp", "void LoseLife(void)\n{\n", STAT + "void LoseLife(void)\n{\n    PortStatEvent(0);  /* PORT */\n"),
    ("src/game/agent.cpp", "void EnterAgentState(Agent* self, s32 previousState, Animation* clipOverride)\n{\n",
     STAT + "void EnterAgentState(Agent* self, s32 previousState, Animation* clipOverride)\n{\n"
     "    if (self->state == AGENT_STATE_DEFEATED && previousState != AGENT_STATE_DEFEATED && !IsObjectOfKind((BaseObject*)self, CLASS_MURRAY) &&\n"
     "        !IsObjectOfKind((BaseObject*)self, CLASS_CHICKEN_HUNT_AGENT)) PortStatEvent(1);  /* PORT: um inimigo; o Murray e as galinhas não são */\n"),
    ("src/game/pickup.cpp", "void CollectCoin(CoinPickup* coin)\n{\n", STAT + "void CollectCoin(CoinPickup* coin)\n{\n    PortStatEvent(2);  /* PORT */\n"),
    ("src/game/main_loop.cpp", 'extern "C" void RunMainLoop(s32 argumentCount, s32 arguments)\n{',
     'extern "C" s32 PortPhotoModeStep(void);\nextern "C" s32 PortPhotoModeActive(void);\nextern "C" void RunMainLoop(s32 argumentCount, s32 arguments)\n{'),
    ("src/game/main_loop.cpp", "        UpdateElementStack(&g_elementStack);\n", "        if (!PortPhotoModeStep()) UpdateElementStack(&g_elementStack);  /* PORT: no Modo Foto, os menus esperam */\n"),
    ("src/game/main_loop.cpp", "            QueueScreenElementDraws(&g_elementStack);\n", "            if (!PortPhotoModeActive()) QueueScreenElementDraws(&g_elementStack);\n"),
    ("src/game/main_loop.cpp", "            DrawAllScreenElements(&g_elementStack);\n", "            if (!PortPhotoModeActive()) DrawAllScreenElements(&g_elementStack);\n"),
    ("src/game/world_update.cpp", "    UpdateCamera(g_camera, 1, g_gameClock.dt);\n",
     "    if (!PortPhotoModeActive()) UpdateCamera(g_camera, 1, g_gameClock.dt);  /* PORT: no Modo Foto a câmera é de quem fotografa */\n"),
]
PHOTO_EDITS.append(("src/game/world_update.cpp", "void UpdateWorld(World* self, f32 dt)\n{\n", 'extern "C" s32 PortPhotoModeActive(void);\nvoid UpdateWorld(World* self, f32 dt)\n{\n'))
PATCHES += PHOTO_EDITS
# "Continuar", no launcher: carrega o save pedido como o Start na tela de título, sem esperar a cena de abertura acabar.
PATCHES += [
    ("src/game/element_stack.cpp", "void UpdateElementStack(ElementStack* self)\n{\n",
     """extern "C" int PortContinueSlot(void);  /* PORT: port_saves.h */
extern "C" void PortContinueDone(void);
#include "world_load_request.h"
extern WorldLoadRequest g_worldLoadRequest;
static void PortContinue(ElementStack* self)
{
    if (PortContinueSlot() < 0 || g_memoryCard.state != MEMORY_CARD_STATE_SLOTS_LOADED || self->state == ELEMENT_STACK_MEMORY_CARD) return;
    if (g_currentWorld == NULL || g_worldLoadRequest.state != 0 || g_screenFade.mode != SCREEN_FADE_MODE_IDLE) return;
    CardSlot* wanted = &g_memoryCard.slots[PortContinueSlot()];
    PortContinueDone();
    if (wanted->data.totalTime == 0.0f) return;
    g_memoryCard.saveSlot = wanted;
    ApplyMemoryCardImage(&g_memoryCard);
    ResumeAtSavedLevel();
}
void UpdateElementStack(ElementStack* self)
{
    PortContinue(self);
"""),
]
KEY_HINT_FILES = {path for path, _, _ in KEY_HINT_EDITS}
PATCHES += KEY_HINT_EDITS


def apply(rel, text):
    """Aplica os patches de `rel`; devolve (texto, quantidade)."""
    applied = 0
    for path, old, new in PATCHES:
        if path != rel:
            continue
        hits = text.count(old)
        if hits != 1:
            raise ValueError(f"patch em {rel}: esperado 1 ocorrência, achei {hits}:\n{old}")
        text = text.replace(old, new)
        applied += 1
    if applied:
        text = VARARGS_INCLUDE + ('#include "port_text.h"\n#include "port_captions.h"\n#include "port_movies.h"\n' if rel in TEXT_FILES else "") + (
            '#include "port_mouse.h"\n#include "pad_record.h"\nextern PadRecord g_padRecord;\n' if rel in MOUSE_FILES else "") + (
            '#include "port_key_hints.h"\n#include "port_ui_frame.h"\n' if rel in KEY_HINT_FILES else "") + text
    return text, applied
