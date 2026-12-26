// Teste do IOP em alto nível (src/port/iop.cpp): o protocolo de iop_commands.cpp do jeito que o jogo o usa.
#include <cstdint>
#include <cstdio>
#include <cstring>

#include "port_audio.h"

struct Client { int32_t w[10]; };
struct IopSpan { int32_t src, dst, size, mode; };
extern "C" {
void* StartIopDma(void* transfers, int count);
int BindRemoteService(void* self, unsigned cmd, int mode);
int IsRemoteCallPending(void* self);
int CallRemoteService(void* self, int cmd, int mode, void* send, int sendSize, void* recv, int recvSize,
                      void (*callback)(void*), void* callbackArg);
}

int main()
{
    int fails = 0;
    auto check = [&](bool ok, const char* what) { if (!ok) { std::printf("FALHA: %s\n", what); ++fails; } };
    Client cmd{}, bank{};
    check(BindRemoteService(&cmd, 0x123456, 0) >= 0 && cmd.w[9] != 0, "bind do serviço de comandos");
    check(BindRemoteService(&bank, 0x123457, 0) >= 0 && bank.w[9] != 0, "bind do serviço de bancos");
    check(IsRemoteCallPending(&cmd) == 0, "nada pendente");

    // Comando único 0x2A (acesso ao disco): resposta marcador, resultado, marcador.
    int32_t args[4] = {0, 0, 0, 0};
    uint32_t reply[16]; std::memset(reply, 0, sizeof reply);
    CallRemoteService(&cmd, 0x2A, 1, args, sizeof args, reply, 12, nullptr, nullptr);
    check(reply[0] == 0xFFFFFFFFu && reply[1] == 1 && reply[2] == reply[0], "resposta de comando único");

    // Banco: handle não nulo e diferente a cada carga.
    int32_t loc[2] = {12345, 0}; int32_t h1 = -1, h2 = -1;
    CallRemoteService(&bank, 3, 1, loc, 8, &h1, 4, nullptr, nullptr);
    CallRemoteService(&bank, 3, 1, loc, 8, &h2, 4, nullptr, nullptr);
    check(h1 > 0 && h2 > 0 && h1 != h2, "handles de banco");

    // Buffer 0x4D com dois comandos: 0x09 (canal 2 = 77, 8 bytes) e 0x0A (lê o canal 2, 4 bytes).
    int32_t buf[16] = {};
    buf[0] = 2;
    buf[1] = 0x09 | (8 << 16); buf[2] = 2; buf[3] = 77;
    buf[4] = 0x0A | (4 << 16); buf[5] = 2;
    uint32_t table[8]; std::memset(table, 0, sizeof table);
    CallRemoteService(&cmd, 0x4D, 1, buf, 6 * 4, table, 4 * 4, nullptr, nullptr);
    check(table[0] == 0xFFFFFFFFu && table[1] == 0 && table[2] == 77 && table[3] == table[0], "buffer: respostas por comando");

    // Leitura de disco pelo IOP sem ISO: o pacote compartilhado é liberado e o erro registrado.
    int32_t packet[16] = {1, 0, 0, 0, 0};
    int32_t sp = int32_t(intptr_t(packet));
    CallRemoteService(&cmd, 0x00, 1, &sp, 4, reply, 12, nullptr, nullptr);
    int32_t rd[3] = {276, 1, int32_t(intptr_t(reply))};
    CallRemoteService(&cmd, 0x38, 1, rd, 12, reply, 12, nullptr, nullptr);
    check(packet[0] == 0 && packet[4] != 0, "pacote compartilhado liberado com erro sem ISO");

    // Som dos vídeos: 0x3B abre o anel com blocos de 1024 bytes para os dois canais, 512 de cada um (o SShd do disco).
    int32_t open[5] = {0x6000, 0x400, 0, 2, 2};
    CallRemoteService(&cmd, 0x3B, 1, open, sizeof open, reply, 12, nullptr, nullptr);
    const int32_t ring = int32_t(reply[1]);
    check(ring > 0, "anel do vídeo aberto");
    static int16_t pcm[0x6000 / 2];
    for (int i = 0; i < 0x6000 / 2; i++) pcm[i] = (i / 256) % 2 ? -3000 : 1000;
    IopSpan span{int32_t(intptr_t(pcm)), ring, 0x6000, 0};
    StartIopDma(&span, 1);
    int32_t play[2] = {ring, 0x6000};
    CallRemoteService(&cmd, 0x3E, 1, play, sizeof play, reply, 12, nullptr, nullptr);
    static int16_t out[2048 * 2];
    SndRender(out, 2048);
    bool apart = out[0] > 0 && out[1] < 0;
    for (int i = 0; i < 2048; i++) apart = apart && out[2 * i] == out[0] && out[2 * i + 1] == out[1];
    check(apart, "canais do vídeo separados, em blocos de 512 bytes");
    CallRemoteService(&cmd, 0x3C, 1, play, 0, reply, 12, nullptr, nullptr);

    std::printf("iop: %s\n", fails ? "FALHOU" : "ok");
    return fails ? 1 : 0;
}
