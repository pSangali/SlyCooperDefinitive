// SlyCooperDefinitive — IOP em alto nível: chamadas remotas (SIF RPC) e o driver de som.
//
// O jogo conversa com dois serviços (src/game/iop_commands.cpp):
//   0x123456: comandos do driver de som, um a um ou em buffer (0x4D), respostas com marcadores;
//   0x123457: carregamento de bancos de som (função 3), resposta = handle do banco.
// As chamadas terminam na hora (IsRemoteCallPending = 0) e as respostas seguem o formato que
// IsIopReplyReady espera: marcador 0xFFFFFFFF, uma palavra por comando, marcador de fechamento.
//
// Driver de som: src/port/audio.cpp (port_audio.h) toca os bancos lidos da ISO. Os argumentos de
// cada comando seguem os embrulhos de src/game/iop_commands.cpp.
// - Leitura de disco pelo IOP (0x38): feita de verdade; o pacote compartilhado é liberado.
// - Som dos vídeos (0x3B-0x40): o anel fica em g_iopRam, preenchido por StartIopDma; audio.cpp o toca.
// - TEMPORÁRIO: suspender/retomar vozes por máscara (0x16/0x17) sem efeito.
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <vector>

#include <algorithm>

#include "port_audio.h"

extern "C" int ReadDiscSectors(int lsn, int sectors, void* buffer, void* mode);
extern "C" int GetDiscError(void);

extern float g_volumeChannelFactors[11][4] __attribute__((weak));  // diagnóstico (SLY_IOP_TRACE)

namespace {

// Espelho de include/remote_call_client.h.
struct RemoteCallClient {
    int32_t packet, id, sema, fC, f10, callAddr, f18;
    uint32_t callback;
    int32_t callbackArg, server;
};
static_assert(sizeof(RemoteCallClient) == 0x28, "RemoteCallClient do jogo tem 0x28 bytes");

constexpr uint32_t kCommandService = 0x123456;
constexpr uint32_t kBankLoadService = 0x123457;
constexpr int32_t kBankLoadFunction = 3;
constexpr uint32_t kMarker = 0xFFFFFFFFu;

enum Command : int32_t {
    kSetSharedPacket = 0x00, kUnloadBank = 0x06, kSetVolumeChannel = 0x09, kGetVolumeChannel = 0x0A,
    kSetMono = 0x0B, kSetReverbType = 0x0E, kSetReverbDepth = 0x0F, kStartVoice = 0x11, kPauseVoice = 0x13, kResumeVoice = 0x14, kStopVoice = 0x15,
    kVoiceBusy = 0x19, kSoundLoops = 0x1A, kSetVoiceVolumePan = 0x1B,
    kGetSoundPitchBase = 0x1C, kSetVoicePitch = 0x1E, kFadeOutVoice = 0x22, kSetSoundLevel = 0x27,
    kGetVoiceParam = 0x28, kSetVoiceParam = 0x29,
    kEnableDiscAccess = 0x2A, kStartStreamedVoice = 0x2C, kQueryStreamVoice = 0x2E, kStopAllSounds = 0x34,
    kCloseDiscStream = 0x37, kReadDisc = 0x38, kOpenRing = 0x3B, kStopMovieStream = 0x3C, kResetRing = 0x3D,
    kStartMovieStream = 0x3E, kGetRingPosition = 0x40, kRunBuffer = 0x4D, kStreamCallback = 0x4F,
};


// Memória do IOP (2 MiB): destino das DMAs do EE para o IOP (StartIopDma), hoje só o anel de áudio
// dos vídeos, que fica num endereço fixo.
std::vector<uint8_t> g_iopRam(2u << 20);
constexpr uint32_t kRingBase = 0x100000;
uint32_t g_ringSize = 0, g_ringInterleave = 0x200, g_ringChannels = 2;

int32_t* g_sharedPacket = nullptr;  // IopSharedPacket: busy em +0, result em +0x10
std::map<int32_t, int32_t> g_banks;  // handle -> setor
std::map<int32_t, int32_t> g_volumeChannels;
int32_t g_fakeBank = 0x10000;  // banco que não pôde ser lido: handle sem som
bool g_trace = [] { const char* v = std::getenv("SLY_IOP_TRACE"); return v && *v == '1'; }();

uint16_t Le16(const uint8_t* p) { uint16_t v; std::memcpy(&v, p, 2); return v; }

int32_t LoadBank(int32_t sector)
{
    int32_t handle = SndLoadBank(sector);
    if (handle == 0) handle = g_fakeBank++;
    g_banks[handle] = sector;
    if (g_trace) std::fprintf(stderr, "[iop] banco %d: setor %d\n", handle, sector);
    return handle;
}

int32_t RunCommand(int32_t cmd, const int32_t* a, int32_t len)
{
    auto arg = [&](int i) { return (i + 1) * 4 <= len ? a[i] : 0; };
    switch (cmd) {
    case kSetSharedPacket: g_sharedPacket = reinterpret_cast<int32_t*>(intptr_t(arg(0))); return 0;
    case kEnableDiscAccess: return 1;
    case kCloseDiscStream: return 1;
    case kReadDisc: {
        unsigned char mode[3] = {};
        ReadDiscSectors(arg(0), arg(1), reinterpret_cast<void*>(intptr_t(arg(2))), mode);
        if (g_sharedPacket) {
            g_sharedPacket[4] = GetDiscError();  // result em +0x10
            g_sharedPacket[0] = 0;               // busy
        }
        return 0;
    }
    case kUnloadBank: g_banks.erase(arg(0)); SndUnloadBank(arg(0)); return 0;
    case kSetVolumeChannel:
        if (g_trace) {
            std::fprintf(stderr, "[iop] canal %d = %d; fatores:", arg(0), arg(1));
            for (int r = 0; r < 11 && arg(0) < 4 && &g_volumeChannelFactors[0][0]; r++) std::fprintf(stderr, " %.2f", g_volumeChannelFactors[r][arg(0) & 3]);
            std::fprintf(stderr, "\n");
        }
        g_volumeChannels[arg(0)] = arg(1); SndSetGroupVolume(arg(0), arg(1)); return 0;
    case kSetMono: SndSetMono(arg(0) != 0); return 0;
    case kSetReverbType: SndSetReverb(arg(1)); return 0;            // núcleo (2: os dois), tipo
    case kSetReverbDepth: SndSetReverbDepth(arg(1), arg(2)); return 0;  // núcleo, esquerda, direita
    case kGetVolumeChannel: { auto it = g_volumeChannels.find(arg(0)); return it == g_volumeChannels.end() ? 0 : it->second; }
    case kStartVoice: return SndPlay(arg(0), arg(1), arg(2), arg(3), arg(4), arg(5));  // banco, som, vol, pan, tom, bend
    case kStartStreamedVoice:  // setor, _, vol << 16, _, canal de volume
        return SndPlayStream(arg(0), arg(2) >> 16, 0, arg(4));
    case kPauseVoice: if (g_trace) std::fprintf(stderr, "[iop] pausa a voz %d\n", arg(0)); SndPause(arg(0), true); return 0;
    case kResumeVoice: if (g_trace) std::fprintf(stderr, "[iop] retoma a voz %d\n", arg(0)); SndPause(arg(0), false); return 0;
    case kStopVoice: SndStop(arg(0)); return 0;
    case kStopAllSounds: SndStopAll(); return 0;
    case kVoiceBusy: return SndBusy(arg(0)) ? 1 : 0;
    case kQueryStreamVoice: case kStreamCallback: return SndBusy(arg(0)) ? 1 : 0;
    case kSoundLoops: return SndLoops(arg(0), arg(1)) ? 1 : 0;
    case kSetVoiceVolumePan: SndSetVolPan(arg(0), arg(1), arg(2)); return 0;
    case kOpenRing:  // tamanho, bloco, _, canais, _ (versão americana)
        g_ringSize = uint32_t(arg(0));
        // O bloco é o da SPU2 (1024 bytes) para todos os canais juntos: 512 de cada um, como diz o cabeçalho SShd do disco.
        g_ringChannels = std::max(uint32_t(arg(3)), 1u);
        g_ringInterleave = uint32_t(arg(1)) / g_ringChannels;
        if (g_ringSize == 0 || kRingBase + g_ringSize > g_iopRam.size()) return -1;
        std::memset(g_iopRam.data() + kRingBase, 0, g_ringSize);
        return int32_t(kRingBase);
    case kResetRing: SndMovieStop(); return 0;
    case kStopMovieStream: SndMovieStop(); return 0;
    case kStartMovieStream: {  // base, capacidade, ...
        const uint32_t base = uint32_t(arg(0)) & 0x1FFFFF, size = uint32_t(arg(1));
        if (base + size > g_iopRam.size()) return 0;
        SndMovieStart(g_iopRam.data() + base, size, g_ringInterleave, g_ringChannels);
        return 0;
    }
    case kGetRingPosition: {
        const uint32_t pos = SndMoviePosition();
        static int n = 0;
        if (g_trace && n++ % 50 == 0) std::fprintf(stderr, "[iop] anel do vídeo: posição 0x%X (consulta %d)\n", pos, n);
        return int32_t(kRingBase + pos);
    }
    case kGetSoundPitchBase: return SndBasePitch(arg(0), arg(1));
    case kSetVoicePitch: SndSetPitch(arg(0), arg(1)); return 0;
    case kFadeOutVoice: SndFadeOut(arg(0), arg(2)); return 0;
    case kSetSoundLevel: SndSetExcite(arg(0)); return 0;
    case kSetVoiceParam: SndSetParam(arg(0), arg(1), arg(2)); return 0;
    case kGetVoiceParam: return SndGetParam(arg(0), arg(1));
    default:
        if (g_trace) std::fprintf(stderr, "[iop] comando 0x%X sem efeito (%d bytes): %d %d %d\n", cmd, len, arg(0), arg(1), arg(2));
        return 0;
    }
}

void WriteReply(void* recv, int32_t recvSize, const std::vector<int32_t>& results)
{
    if (!recv) return;
    std::vector<uint32_t> words;
    words.push_back(kMarker);
    for (int32_t r : results) words.push_back(uint32_t(r));
    words.push_back(kMarker);
    const size_t bytes = std::min(words.size() * 4, size_t(recvSize < 0 ? 0 : recvSize));
    std::memcpy(recv, words.data(), bytes);
}

}  // namespace

void PortIopSetTrace(bool on) { g_trace = on; }

// DMA do EE para a memória do IOP: termina na hora.
extern "C" void* StartIopDma(void* spans, int count)
{
    struct Span { int32_t src, dst, size, mode; };
    const auto* s = static_cast<const Span*>(spans);
    for (int i = 0; i < count; i++) {
        const uint32_t dst = uint32_t(s[i].dst) & 0x1FFFFF, size = uint32_t(s[i].size);
        if (dst + size > g_iopRam.size()) {
            std::fprintf(stderr, "[iop] DMA além da memória do IOP: 0x%X + %u\n", dst, size);
            std::abort();
        }
        std::memcpy(g_iopRam.data() + dst, reinterpret_cast<const void*>(intptr_t(s[i].src)), size);
    }
    return g_iopRam.data();
}

extern "C" int GetIopDmaStatus(void*) { return -1; }

extern "C" {

void InitRemoteCalls(int mode) { (void)mode; }

int BindRemoteService(void* self, unsigned cmd, int mode)
{
    (void)mode;
    auto* c = static_cast<RemoteCallClient*>(self);
    std::memset(c, 0, sizeof(*c));
    c->sema = -1;
    c->server = int32_t(cmd);  // diferente de 0: o jogo espera por isso depois do bind
    return 0;
}

int IsRemoteCallPending(void* self)
{
    (void)self;
    return 0;
}

int CallRemoteService(void* self, int cmd, int mode, void* send, int sendSize, void* recv, int recvSize,
                      void (*callback)(void*), void* callbackArg)
{
    (void)mode;
    auto* c = static_cast<RemoteCallClient*>(self);
    const auto* in = static_cast<const int32_t*>(send);
    if (uint32_t(c->server) == kBankLoadService && cmd == kBankLoadFunction) {
        const int32_t handle = LoadBank(sendSize >= 4 ? in[0] : 0);
        if (recv && recvSize >= 4) std::memcpy(recv, &handle, 4);
    } else if (uint32_t(c->server) == kCommandService && cmd == kRunBuffer) {
        // Buffer: contador, depois {u16 id, u16 tamanho, dados alinhados a 4}.
        const auto* bytes = static_cast<const uint8_t*>(send);
        const int32_t count = in ? in[0] : 0;
        std::vector<int32_t> results;
        size_t pos = 4;
        for (int32_t i = 0; i < count && pos + 4 <= size_t(sendSize); i++) {
            const uint16_t id = Le16(bytes + pos);
            const uint16_t len = Le16(bytes + pos + 2);
            int32_t args[80] = {};
            std::memcpy(args, bytes + pos + 4, std::min<size_t>(len, sizeof(args)));
            results.push_back(RunCommand(id, args, len));
            pos += (4 + size_t(len) + 3) & ~size_t(3);
        }
        WriteReply(recv, recvSize, results);
    } else if (uint32_t(c->server) == kCommandService) {
        int32_t args[80] = {};
        if (in && sendSize > 0) std::memcpy(args, in, std::min<size_t>(size_t(sendSize), sizeof(args)));
        WriteReply(recv, recvSize, {RunCommand(cmd, args, sendSize)});
    } else {
        std::fprintf(stderr, "[iop] serviço desconhecido 0x%X, comando %d\n", unsigned(c->server), cmd);
    }
    if (callback) callback(callbackArg);
    return 0;
}

}  // extern "C"
