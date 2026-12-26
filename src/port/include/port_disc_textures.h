// SlyCooperDefinitive — as texturas de uma fase, lidas direto do arquivo dela no disco (src/port/disc_textures.cpp).
#ifndef PORT_DISC_TEXTURES_H
#define PORT_DISC_TEXTURES_H

#include <cstdint>
#include <string>
#include <vector>

#include "port_gs_textures.h"

struct DiscTexture {
    GsTexName name;               // o mesmo com que o jogo a reconhece ao desenhar
    uint32_t w = 0, h = 0;
    std::vector<uint32_t> rgba;   // alfa como no PS2 (128 = opaco)
    std::vector<uint8_t> index;   // a cor de cada ponto na paleta, e a paleta (16 ou 256); vazios sem paleta
    std::vector<uint32_t> clut;
    uint32_t colors = 0;          // cores da paleta (0 sem paleta)
    bool font = false;
};
// `level`: o arquivo da fase, já descomprimido. Falso, com o motivo, se as tabelas não batem com os dados.
bool PortReadLevelTextures(const std::vector<uint8_t>& level, std::vector<DiscTexture>* out, std::string* error);

#endif
