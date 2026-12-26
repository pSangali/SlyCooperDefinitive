// SlyCooperDefinitive — pacotes de texturas HD (src/port/gs_textures.cpp), com os nomes de arquivo do PCSX2.
#ifndef PORT_GS_TEXTURES_H
#define PORT_GS_TEXTURES_H

#include <cstddef>
#include <cstdint>

// Identidade de uma textura: XXH3 dos dados na VRAM, XXH3 da paleta e formato/tamanho.
struct GsTexName {
    uint64_t data = 0, clut = 0;
    uint32_t bits = 0;  // PSM | TW << 6 | TH << 10 | TEXA << 15 (TA0, AEM, TA1; só nos formatos que a usam)
    bool operator==(const GsTexName& o) const { return data == o.data && clut == o.clut && bits == o.bits; }
};
struct GsTexSource {
    uint32_t tbp, tbw, psm, tw, th;  // tw e th em log2
    uint64_t texa;
    const uint32_t* clut;  // as 16 ou 256 cores que a textura usa (nulo sem paleta)
};

// SLY_TEXTURES=<pasta com as texturas novas> ou SLY_DUMP_TEX=<pasta para gravar as originais>.
bool GsTexturesActive();
bool GsTexturesDumping();
// Há um pacote (SLY_TEXTURES com ao menos uma textura reconhecível)? Lê a lista de arquivos na primeira chamada.
bool GsTexturesHavePack();
// Liga ou desliga as texturas do pacote com o jogo aberto (menu Options > Video).
void GsTexturesShow(bool on);
bool GsTexturesShown();
// Índice + 1 da textura nova na placa, ou 0: não existe no pacote, ou ainda está carregando (segue a original).
uint32_t GsTextureReplacement(const GsTexSource& s, const GsTexName& name);
void GsTexturesPump();   // antes de cada envio: manda para a placa o que as threads de leitura já prepararam
void GsTexturesFrame();  // a cada quadro exibido: idade de uso, para liberar as mais antigas quando enche
void GsTexturesDescribe(char* out, size_t size);
// Impressão digital dos dados, lida da VRAM da CPU (g_gsVram).
// Marca em used[256] os índices que a textura (com paleta) usa.
void GsTextureColorsUsed(const GsTexSource& s, bool* used);
uint64_t GsTextureDataHash(const GsTexSource& s);
GsTexName GsTextureName(const GsTexSource& s, uint64_t dataHash);
// Grava a textura (uma vez) em PNG com o nome do PCSX2; alfa como no PS2 (128 = opaco).
void GsTextureDump(const GsTexSource& s, const GsTexName& name);

#endif
