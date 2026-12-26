#pragma once
// LZSS das fases, como UnpackBufferedStream (sly1-decomp src/game/buffered_stream.cpp):
// janela circular de 0x2000 indexada pela posição de saída; um byte de flags para 8 itens
// (bit 1 = literal); a cópia usa 2 bytes: 13 bits de posição e 3 bits de (comprimento - 3).
#include <cstdint>
#include <span>
#include <vector>

namespace sly::disc {

std::vector<uint8_t> unpackLzss(std::span<const uint8_t> src);

}  // namespace sly::disc
