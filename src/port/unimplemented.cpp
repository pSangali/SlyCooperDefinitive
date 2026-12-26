// SlyCooperDefinitive — partes do PS2 ainda sem implementação no PC.
//
// Uma função aqui pararia o processo com uma mensagem que diz o que faltou (PORT_TODO): não há
// comportamento falso. Hoje não resta nenhuma; fica a opção de pular os vídeos.
#include "common.h"
#include "iop_dma_transfer.h"
#include "mpeg_decoder.h"
#include "vu0.h"

extern "C" void PortUnimplemented(const char* what, unsigned value);
extern "C" char* getenv(const char* name);  // compilado com -nostdinc

// SLY_SKIP_MOVIES=1 faz PlayMovie terminar cada vídeo na hora (patch em movie_player.cpp), como um
// vídeo de duração zero: os roteiros de entrada dos testes contam quadros sem os vídeos.
extern "C" int PortContinueSlot(void);  // port_saves.h
extern "C" int PortSkipMovies(void)
{
    static int value = -1;
    if (value < 0) {
        const char* v = getenv("SLY_SKIP_MOVIES");
        value = (v && v[0] == '1') ? 1 : 0;
    }
    return value || PortContinueSlot() >= 0;  // "Continuar" vai direto ao save
}

#define PORT_TODO(what) PortUnimplemented(what, 0)
