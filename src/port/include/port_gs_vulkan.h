// SlyCooperDefinitive — backend Vulkan do GS (src/port/gs_vulkan.cpp): executa na GPU a lista de
// operações que gs_raster.cpp monta (os mesmos lotes, envios, cópias e cargas de CLUT do rasterizador
// em CPU). A VRAM do PS2 (4 MB) mora num buffer da GPU.
#ifndef PORT_GS_VULKAN_H
#define PORT_GS_VULKAN_H

#include <cstddef>
#include <cstdint>

enum GsVkPipeline : uint32_t { kGsVkDraw = 0, kGsVkUpload = 1, kGsVkCopy = 2, kGsVkClut = 3,
                            kGsVkDrawScreen = 4 /* kGsVkDraw, só com cor PSMCT32 e profundidade PSMZ32 */, kGsVkPipelineCount = 5,
                            kGsVkSnapshot = 100 /* sem shader: copia push[1] palavras da VRAM, a partir de push[0], para o rascunho */,
                            // Pelo circuito 3D da placa (GsVkFillReady); as imagens são índices de GsVkSurface.
                            kGsVkFillPass = 101 /* passa a desenhar na cor push[0] e na profundidade push[1] */,
                            kGsVkImport = 102 /* traz da VRAM: push = profundidade?, base, largura, caixa x0 y0 x1 y1 em pixels */,
                            kGsVkFill = 103 /* push = estado (GsVkFillKey), 1o vértice, vértices, primOffset, paramOffset, recorte x0 y0 x1 y1 */,
                            kGsVkExport = 104 /* leva para a VRAM: push = imagem, profundidade?, base, largura, bloco x y, blocos w h */ };

// Estado de um desenho pelo circuito 3D (os bits de push[0] em kGsVkFill).
enum GsVkFillKey : uint32_t {
    kFillQuads = 1u << 0,        // sprites, linhas e pontos; senão triângulos
    kFillGeneral = 1u << 1,      // tem letras da interface (kGlyph)
    kFillDestAlpha = 1u << 2,    // lê o alfa de destino
    kFillAlphaShift = 3,         // 2 bits: kAlphaPass de gs_fill.glsl
    kFillZShift = 5,             // 2 bits: 0 sempre, 1 maior ou igual, 2 maior
    kFillZWrite = 1u << 7, kFillColor = 1u << 8, kFillAlpha = 1u << 9,  // o que grava
    kFillBlend = 1u << 10,
    kFillWeightShift = 11,       // 2 bits, peso do destino: 0 zero, 1 um, 2 k, 3 um menos k
    kFillSubtract = 1u << 13,    // destino menos a cor nova
    kFillScale = 1u << 14,       // destino vezes (1 + cor nova): soma ao destino uma parte dele mesmo
    kFillDestWeight = 1u << 15,  // o peso k é o alfa de destino (vai junto com kFillDestAlpha, que o deixa legível)
    kFillDestTest = 1u << 16,    // testa o alfa de destino (idem)
};

struct GsVkDispatch {
    uint32_t pipeline;
    uint32_t push[16];   // constantes do shader (o formato é o de cada .comp)
    uint32_t groupsX, groupsY;
};

// Abre o Vulkan (vulkan-1.dll carregada em tempo de execução). Falso se não houver GPU utilizável.
// `exact`: o plano 0 fica igual ao desenho da CPU em qualquer resolução interna (modo verify).
bool GsVkInit(bool exact = false, bool textures = false);
bool GsVkReady();
// Resolução interna (SLY_SCALE=LxA, de 1 a 5 cada, até 16 planos): a VRAM da GPU tem L*A planos. 1x1 até o Vulkan abrir.
// Pede outra resolução (de qualquer thread; falso se não é de 1 a 5, até 16 planos). Antes de GsVkInit é a inicial; depois,
// quem desenha a troca em GsVkApplyScale, entre dois quadros: devolve true se mudou.
bool GsVkRequestScale(int x, int y);
void GsVkWantedScale(int* x, int* y);
bool GsVkApplyScale();
uint32_t GsVkScaleX();
uint32_t GsVkScaleY();
const char* GsVkDeviceName();
// Copia a VRAM da CPU para a GPU (sincronização inicial e depois de uma divergência no modo verify).
void GsVkWriteVram(const uint32_t* vram);
// Grava uma vaga de CLUT (256 cores) na GPU (diagnóstico do modo verify).
void GsVkWriteClut(uint32_t slot, const uint32_t* colors);
// Envia os despachos (em ordem, com barreira entre eles) sem esperar a GPU.
void GsVkSubmit(const uint8_t* arena, size_t arenaBytes, const GsVkDispatch* dispatches, size_t count);
// Espera tudo o que foi enviado e copia a VRAM da GPU para out.
void GsVkReadVram(uint32_t* out);
// O mesmo só para um trecho (em palavras de 32 bits; o resto de out fica como está).
void GsVkReadVramRange(uint32_t* out, uint32_t firstWord, uint32_t words);
// Executa os despachos em ordem (com barreira entre eles) lendo os dados do arena; espera a GPU e,
// se vramOut não for nulo, copia a VRAM resultante para lá.
void GsVkRun(const uint8_t* arena, size_t arenaBytes, const GsVkDispatch* dispatches, size_t count, uint32_t* vramOut);

// Desenho pelo circuito 3D: só na resolução interna acima de 1x1 e fora do modo exato. SLY_GS_FILL=0 desliga.
bool GsVkFillReady();
// Imagem de cor (RGBA8) ou de profundidade (24 bits) com `bw` x 64 pixels de largura; -1 se não der. As imagens somem
// quando a resolução interna muda (GsVkSurfaceEpoch muda junto).
int GsVkSurface(bool depth, uint32_t bw, uint32_t bp);
uint32_t GsVkSurfaceEpoch();

// Texturas HD (só com GsVkInit pedindo `textures`): imagens com mipmaps, até kGsVkTextures, desenhadas por índice.
constexpr uint32_t kGsVkTextures = 8192;
struct GsVkImage {
    uint32_t w, h, levels;
    bool bc1;   // BC1; senão BC3
    bool rgba;  // RGBA8 sem compressão, no lugar das duas
    const uint8_t* data;  // os níveis em sequência
    size_t bytes;
};
bool GsVkTexturesReady();
uint64_t GsVkTextureBudget();  // bytes de memória da placa que o pacote pode ocupar
// Cria a imagem no índice e envia os dados (sem esperar). 0 se não couber agora; senão os bytes ocupados na placa.
uint64_t GsVkTextureCreate(uint32_t index, const GsVkImage& image);
// A imagem não pode ter sido usada nos últimos envios (quem chama garante com folga de muitos quadros).
void GsVkTextureDestroy(uint32_t index);

// Quadro exibido composto na GPU (gs_display.comp; push no formato do shader), sem esperar: vai para
// uma de três vagas com fence. GsVkDisplayFetch (pode ser chamada de outra thread) copia o quadro mais
// novo já pronto e ainda não pego; falso se nenhum. Com wait, espera os enviados.
// w e h são do quadro do PS2; o que sai tem GsVkScaleX/Y vezes isso.
// Bordas lisas no quadro exibido (gs_smooth.comp), acima de 1x1.
void GsVkSetSmooth(bool on);
bool GsVkSmooth();
void GsVkDisplaySubmit(const uint32_t push[16], uint32_t w, uint32_t h);
// Um quadro de vídeo (NV12, w x h) no lugar do quadro do GS (gs_movie.comp): x0, y0 e step como em PortMovieView. Falso se não cabe
// no buffer de exibição (resolução interna baixa): mostrar o do GS.
bool GsVkMovieSubmit(const uint8_t* nv12, uint32_t w, uint32_t h, uint32_t outW, uint32_t outH, float x0, float y0, float step);
bool GsVkDisplayFetch(uint32_t* rgba, uint32_t maxPixels, uint32_t* w, uint32_t* h, bool wait);

// Apresentação direta na janela (swapchain), sem o quadro passar pela CPU. As duas são da thread da janela.
// Falso se a placa ou o driver não servem: a janela mostra pelo SDL, com GsVkDisplayFetch. Aberta, GsVkDisplayFetch não devolve mais nada.
bool GsVkPresentOpen(void* hwnd);
// Mostra o quadro mais novo na proporção pedida, com faixas pretas; sem quadro novo só desenha com `redraw`.
// 1 mostrou, 0 nada a fazer, -1 a apresentação falhou e foi fechada (seguir pelo SDL).
int GsVkPresent(float aspect, bool redraw);

// Tempo que a thread do jogo passou esperando a GPU.
double GsVkWaitSeconds();
bool GsVkDescribeTimes(char* out, size_t size);  // SLY_GPU_TIME=1: tempo da GPU por tipo de trabalho

#endif
