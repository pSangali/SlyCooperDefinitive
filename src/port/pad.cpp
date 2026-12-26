// SlyCooperDefinitive — biblioteca de controle do jogo (src/sdk/pad.c) sobre a entrada do PC.
//
// Para o jogo, a porta 0, slot 0 tem um controle analógico com pressão nos botões, já estável. As
// respostas seguem o que UpdatePadConnection (src/game/pad_input.cpp) verifica a cada passo:
//   id 7 (analógico) e modo atual 7; troca de modo, mapa de atuadores e máscara completa aceitos;
//   dois atuadores com os bytes {1,2,0} e {1,1,1} que o jogo exige para ativar a vibração.
// O relatório segue os bytes de PadReportByte: tipo, botões em lógica invertida, analógicos
// direito/esquerdo e as 12 pressões. Quem preenche o estado é a camada de entrada do PC
// (PortPadSetState); sem ela, o controle fica em repouso. A vibração é guardada para essa camada.
#include <cstdint>
#include <cstring>

#include "port_pad.h"

namespace {

constexpr int32_t kStateStable = 6;
constexpr int32_t kStateClosed = 0x63;
constexpr int32_t kStateDisconnect = 0;
constexpr int32_t kRequestComplete = 0;
constexpr int32_t kIdAnalog = 7;
constexpr uint8_t kReportTypeAnalogPressure = 0x79;  // id 7, 9 pares de bytes de dados
constexpr int32_t kReportBytes = 20;                 // status, tipo, 2 de botões, 4 de eixos, 12 de pressão

struct Slot {
    bool open = false;
    bool connected = true;
};

Slot g_slot;
PortPadState g_state = {0, {0x80, 0x80, 0x80, 0x80}, {}};
uint8_t g_actuators[6] = {};

bool IsMain(int32_t port, int32_t slot) { return port == 0 && slot == 0; }

}  // namespace

void PortPadSetState(const PortPadState* state) { g_state = *state; }
void PortPadSetConnected(bool connected) { g_slot.connected = connected; }
void PortPadGetActuators(uint8_t out[6]) { std::memcpy(out, g_actuators, 6); }

extern "C" {

int InitPadLibrary(int mode)
{
    (void)mode;
    return 1;
}

int OpenPadPort(int port, int slot, uint8_t* buffer)
{
    (void)buffer;
    if (!IsMain(port, slot)) return 0;
    g_slot.open = true;
    return 1;
}

int GetPadSlotState(int port, int slot)
{
    if (!IsMain(port, slot) || !g_slot.open) return kStateClosed;
    return g_slot.connected ? kStateStable : kStateDisconnect;
}

int ReadPadFrame(int port, int slot, uint8_t* dst)
{
    if (!IsMain(port, slot) || !g_slot.open || !g_slot.connected) return 0;
    std::memset(dst, 0, kReportBytes);
    const uint16_t activeLow = uint16_t(~g_state.buttons);
    dst[0] = 0;  // status: leitura ok
    dst[1] = kReportTypeAnalogPressure;
    dst[2] = uint8_t(activeLow >> 8);
    dst[3] = uint8_t(activeLow);
    std::memcpy(dst + 4, g_state.axes, 4);
    std::memcpy(dst + 8, g_state.pressure, 12);
    return kReportBytes;
}

int ReadPadCommandResult(int port, int slot)
{
    (void)port;
    (void)slot;
    return kRequestComplete;  // os pedidos ao controle terminam na hora
}

int ReadPadModeTable(int port, int slot, int kind, int index)
{
    if (!IsMain(port, slot) || !g_slot.open) return 0;
    switch (kind) {
    case 1: return kIdAnalog;  // id
    case 2: return kIdAnalog;  // id do modo atual
    case 3: return 1;          // índice do modo atual
    case 4:                    // id do modo no índice (-1: quantos modos)
        if (index == -1) return 2;
        return index == 0 ? 4 : index == 1 ? kIdAnalog : 0;
    }
    return 0;
}

int ReadPadActuatorTable(int port, int slot, int index, int kind)
{
    static const int8_t kTable[2][4] = {{1, 2, 0, 0}, {1, 1, 1, 0}};
    if (!IsMain(port, slot) || !g_slot.open) return 0;
    if (index == -1) return kind == 0 ? 2 : 0;
    if (index < 0 || index > 1 || kind < 1 || kind > 4) return 0;
    return kTable[index][kind - 1];
}

int SendPadSetModeCommand(int port, int slot, int word0, int word1)
{
    (void)word0;
    (void)word1;
    return IsMain(port, slot) && g_slot.open ? 1 : 0;
}

int SendPadActuatorTableCommand(int port, int slot, uint8_t* src)
{
    (void)src;
    return IsMain(port, slot) && g_slot.open ? 1 : 0;
}

int SetPadActuatorBytes(int port, int slot, uint8_t* src)
{
    if (!IsMain(port, slot) || !g_slot.open) return 0;
    std::memcpy(g_actuators, src, 6);
    return 1;
}

int HasFullPadMask(int port, int slot) { return IsMain(port, slot) && g_slot.open ? 1 : 0; }
int SendFullPadMask(int port, int slot) { return IsMain(port, slot) && g_slot.open ? 1 : 0; }

}  // extern "C"
