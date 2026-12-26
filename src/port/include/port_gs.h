// SlyCooperDefinitive — leitura dos pacotes GIF que chegam ao GS (src/port/gs.cpp).
#ifndef PORT_GS_H
#define PORT_GS_H

#include <cstdint>

struct PortGsStats {
    uint64_t tags;              // GIFtags lidos
    uint64_t adWrites;          // escritas A+D (PACKED)
    uint64_t imageBytes;        // bytes de transferências IMAGE
    uint64_t privilegedWrites;  // escritas em SIGNAL/FINISH/LABEL
    uint64_t finishWrites;
    uint64_t finishInterrupts;  // interrupções do GS levantadas por FINISH (IMR não mascarava)
    uint64_t unalignedChains;   // cadeias GIF que terminaram no meio de um pacote
};

// Bytes do canal GIF, em qualquer partição (um qword pode vir partido entre chamadas).
void PortGsConsume(const uint8_t* data, uint32_t bytes);  // PATH3 (canal GIF)
// path: 1 = XGKICK da VU1, 2 = DIRECT/DIRECTHL do VIF1, 3 = canal GIF. Cada caminho tem seu leitor.
void PortGsConsumePath(int path, const uint8_t* data, uint32_t bytes);
void PortGsReset();
bool PortGsBetweenPackets();  // nenhum caminho no meio de um pacote
const PortGsStats& PortGsGetStats();
// Para PortDmaSetSink: canal GIF ao leitor do PATH3, canal VIF1 ao leitor de códigos VIF (vif.cpp).
// Diagnóstico: o estado do leitor de um caminho, em texto.
void PortGsDescribe(int path, char* out, unsigned size);
// Para PortDmaSetChainEnd: confere o alinhamento dos pacotes no fim de cada cadeia GIF.
void PortGsDmaChainEnd(int channel, uint32_t firstTag);
void PortGsDmaSink(int channel, const uint8_t* data, uint32_t bytes);

#endif
