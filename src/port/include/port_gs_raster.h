// SlyCooperDefinitive — memória de vídeo do GS e rasterizador de referência em CPU
// (src/port/gs_memory.cpp, src/port/gs_raster.cpp).
//
// A VRAM tem 4 MB no arranjo do PS2 (páginas de 8 KB, blocos de 256 bytes e colunas, com as tabelas
// de cada formato). O rasterizador segue a especificação do GS (GS User's Manual) e serve de
// referência para o backend Vulkan: lento, mas direto.
#ifndef PORT_GS_RASTER_H
#define PORT_GS_RASTER_H

#include <cstddef>
#include <cstdint>

// Formatos de pixel (campo PSM).
enum : uint32_t {
    kPsmCt32 = 0x00, kPsmCt24 = 0x01, kPsmCt16 = 0x02, kPsmCt16S = 0x0A,
    kPsmT8 = 0x13, kPsmT4 = 0x14, kPsmT8H = 0x1B, kPsmT4HL = 0x24, kPsmT4HH = 0x2C,
    kPsmZ32 = 0x30, kPsmZ24 = 0x31, kPsmZ16 = 0x32, kPsmZ16S = 0x3A,
};

// ---- memória (gs_memory.cpp) ----
extern uint32_t g_gsVram[1024 * 1024];  // 4 MB em palavras de 32 bits

// bp em blocos (256 bytes), bw em unidades de 64 pixels. Endereços já com a volta dos 4 MB.
bool GsWriteBlocks(uint32_t psm, uint32_t bp, uint32_t bw, uint32_t x0, uint32_t y0, uint32_t w, uint32_t h, const uint8_t* data, size_t bytes);
uint32_t GsBlockOf(uint32_t psm, uint32_t bp, uint32_t bw, uint32_t x, uint32_t y);  // bloco de 256 bytes (0..16383)
// Os blocos de um retângulo de pixels (inclusivo) em out (até max); devolve quantos são (pode passar de max).
size_t GsCollectBlocks(uint32_t psm, uint32_t bp, uint32_t bw, int x0, int y0, int x1, int y1, uint16_t* out, size_t max);
uint32_t GsAddr32(uint32_t bp, uint32_t bw, uint32_t x, uint32_t y);    // palavra (PSMCT32/24, T8H, T4HL/HH)
uint32_t GsAddr32Z(uint32_t bp, uint32_t bw, uint32_t x, uint32_t y);   // palavra (PSMZ32/24)
uint32_t GsAddr16(uint32_t bp, uint32_t bw, uint32_t x, uint32_t y);    // meia palavra (PSMCT16)
uint32_t GsAddr16S(uint32_t bp, uint32_t bw, uint32_t x, uint32_t y);
uint32_t GsAddr16Z(uint32_t bp, uint32_t bw, uint32_t x, uint32_t y);
uint32_t GsAddr16SZ(uint32_t bp, uint32_t bw, uint32_t x, uint32_t y);
uint32_t GsAddr8(uint32_t bp, uint32_t bw, uint32_t x, uint32_t y);     // byte
uint32_t GsAddr4(uint32_t bp, uint32_t bw, uint32_t x, uint32_t y);     // nibble

// Valor cru de um pixel no formato psm (24 bits para CT24/Z24, 16 para os de 16, índice para T8/T4).
// Quem escreve g_gsVram direto (testes) avisa aqui: com o Vulkan a cópia da GPU é refeita.
void GsRasterVramChanged();
uint32_t GsReadPixel(uint32_t psm, uint32_t bp, uint32_t bw, uint32_t x, uint32_t y);
// O mesmo, lendo de outra cópia da VRAM (instantâneo para desenhos que leem o que escrevem).
uint32_t GsReadPixelFrom(const uint32_t* vram, uint32_t psm, uint32_t bp, uint32_t bw, uint32_t x, uint32_t y);
void GsWritePixel(uint32_t psm, uint32_t bp, uint32_t bw, uint32_t x, uint32_t y, uint32_t value);
// Verdadeiro se o formato é conhecido.
bool GsPsmKnown(uint32_t psm);

// ---- registradores e desenho (gs_raster.cpp) ----
// Escrita de um registrador geral (endereço 0x00..0x63) como no A+D ou no REGLIST.
void GsRasterWriteReg(uint8_t address, uint64_t data);
// Um qword do modo PACKED com o descritor de registrador (0x0..0xD, 0xF; 0xE é tratado antes).
void GsRasterWritePacked(uint8_t descriptor, const uint8_t* qword);
// Um qword de dados IMAGE (transferência do EE para a VRAM).
void GsRasterWriteImage(const uint8_t* qword);
void GsRasterReset();
// Desenha o que está na fila (o desenho é adiado e dividido entre threads; ver gs_raster.cpp).
void GsRasterFlush();
// Só garante (e, com a GPU, traz de volta) as palavras [firstWord, firstWord + words) da VRAM.
void GsRasterFlushRange(uint32_t firstWord, uint32_t words);
// Liga o desenho (sem isso só as transferências para a VRAM são feitas).
void GsRasterEnable(bool on);
bool GsRasterEnabled();

struct GsRasterStats {
    uint64_t primitives;
    uint64_t pixelsTested;
    uint64_t pixelsWritten;
    uint64_t transfers;
    uint64_t transferBytes;
    uint64_t localCopies;
    uint64_t unsupported;    // formatos ou modos sem suporte (contados, não param)
    uint64_t flushes;        // esvaziamentos da fila (e quantos por cada motivo)
    uint64_t flushByHazard, flushByTransfer, flushByFull, flushByRead;
    double flushSeconds;
    uint64_t culled;  // triângulos e sprites que não cobrem nenhum pixel
    uint64_t clutLoads, clutReused;  // cargas de paleta feitas e reaproveitadas
    uint64_t feedbackDraws;
    double gpuBuildSeconds, gpuRunSeconds;
    uint64_t blocksVisited;
    uint64_t gpuChunks;  // envios antecipados à GPU no meio do quadro  // Vulkan: montar a lista na CPU / enviar e esperar a GPU  // desenhos que leem a própria saída (textura do instantâneo)     // tempo de desenho (a thread do jogo espera as outras)
};
const GsRasterStats& GsRasterGetStats();
// Diagnóstico: FRAME/ZBUF/TEST dos dois contextos e o último PRIM, em texto.
const char* GsRasterDescribe();

// Quadro exibido (PMODE, DISPFB, DISPLAY dos registradores privilegiados) em RGBA8, linhas de cima
// para baixo. Retorna falso se nenhum circuito de leitura estiver ligado.
bool GsReadDisplay(uint32_t* rgba, uint32_t maxPixels, uint32_t* width, uint32_t* height);
// Desenho na GPU (backend Vulkan sem verify): o quadro exibido pode ser composto lá.
bool GsRasterOnGpu();
// Envia o que está na fila (na GPU, sem esperar).
void GsRasterSubmit();
// Entre dois quadros, com a fila vazia, na thread que desenha: troca a resolução interna se o menu pediu outra.
void GsRasterApplyScale();
// Compõe o quadro exibido agora na GPU, sem esperar (falso se não está na GPU ou nada ligado).
// Com SLY_DISPLAY_VERIFY=1 espera e compara com GsReadDisplay.
bool GsDisplaySubmit();
// Quadro mais novo composto na GPU e já pronto (pode ser chamada de outra thread); falso se nenhum novo.
uint32_t GsDisplayMaxPixels();  // maior quadro que GsDisplayFetch devolve (depende da resolução interna)
bool GsDisplayFetch(uint32_t* rgba, uint32_t maxPixels, uint32_t* width, uint32_t* height);
// BMP de 24 bits a partir de RGBA8 (linhas de cima para baixo).
bool GsWriteBmp(const char* path, const uint32_t* rgba, uint32_t width, uint32_t height);
// Grava o quadro exibido num BMP de 24 bits.
bool GsDumpDisplayBmp(const char* path);
// Grava uma região da VRAM num BMP (diagnóstico): bp em blocos, bw em 64 pixels.
bool GsDumpVramBmp(const char* path, uint32_t psm, uint32_t bp, uint32_t bw, uint32_t width, uint32_t height);

#endif
