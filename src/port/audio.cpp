// SlyCooperDefinitive — áudio: substituto do driver de som do IOP (989snd) e da SPU2.
//
// Os formatos e a semântica seguem a reimplementação aberta do 989snd do projeto OpenGOAL
// (game/sound/989snd, licença ISC), conferidos contra os bancos da ISO americana:
// - Arquivo de banco: u32 tipo, u32 número de pedaços, {u32 posição, u32 tamanho} por pedaço;
//   pedaço 0 = cabeçalho SBlk/SBv2, 1 = amostras ADPCM (VAG), 2 = MIDI (só SBv2).
// - SBlk versão 1 (efeitos): som = {s8 vol, s8 grupo, s16 pan, s8 grãos, s8 limite, u16 flags,
//   u32 posição do 1º grão em bytes}; grão = 0x28 bytes {u32 tipo, s32 atraso em tiques, dados}.
//   Os grãos formam um pequeno programa (tons, sorteios, laços, registradores).
// - SBv2 (música): programas {s8 tons, s8 vol, s16 pan, u32 1º tom} que mapeiam faixas de notas
//   em tons; a sequência é MMID (segmentos MIDI) tocada pelo AME, a música interativa do 989snd,
//   com comandos em SysEx 0xF0 0x75 ... 0xF7 que pulam entre segmentos conforme registradores.
// - Tom (24 bytes): prioridade, volume, nota/fino central, pan, faixa de notas, faixa de pitch
//   bend, ADSR1/ADSR2 da SPU, flags, posição da amostra.
// - Tom de efeito: nota 60; nota central negativa = sem a escala 44100/48000 (confere: o tom do
//   som 0 do banco 1 dá 11 017 Hz, uma amostra de 11 025 Hz).
// Tiques de 240 Hz (o jogo converte ms em tiques com * 0,24); saída a 48 kHz, estéreo.
//
// LFO dos efeitos (grão 4): alvo 1 volume, 2 pan, 3 modulação de tom, 4 pitch bend; formas 1 seno,
// 2 quadrada, 3 triângulo, 4 dente de serra, 5 aleatória; ciclo de 2^27, fase em 2048 passos,
// atualizado a cada 2 tiques. Os alvos 5 e 6 (um LFO modulando outro) ficam sem efeito, como no
// OpenGOAL.
// Volume, pan, grupos, tom e envio ao reverb conferidos no 989SND.IRX do disco (desmontado): só os
// grupos 0 a 6 escalam a voz (e elevam ao quadrado); o 8 é o volume da saída, linear; atrás do ouvinte
// um dos lados sai com a fase invertida (surround de matriz); só tom com a flag 1 vai ao reverb.
#include <xmmintrin.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <memory>
#include <mutex>
#include <vector>

#include <SDL3/SDL.h>

#include "port_audio.h"
#include "port_cdvd.h"

namespace {

constexpr int kRate = 48000;
constexpr int kTaps = 32;  // amostras que o som nítido pesa (SndSetClear)
constexpr int kSamplesPerTick = kRate / 240;
constexpr int kVoices = 48;  // 2 núcleos x 24 vozes
constexpr int kMasterGroup = 8;
constexpr int kScaledGroups = 7;       // grupos 0..6 escalam a voz
constexpr int kBasePitch = 60 << 7;    // nota 60: o tom de todo som de um banco de efeitos
constexpr int kToneReverb = 1;         // Tone::flags

std::recursive_mutex g_mu;
bool g_trace = [] { const char* v = std::getenv("SLY_AUDIO_TRACE"); return v && *v == '1'; }();

uint32_t g_seed = 12345;
int Rand() { g_seed = g_seed * 1103515245u + 12345u; return int((g_seed >> 16) & 0x7FFF); }

template <class T> T Rd(const uint8_t* p) { T v; std::memcpy(&v, p, sizeof(T)); return v; }

// ---- bancos ------------------------------------------------------------------------------------

struct Tone {
    int8_t prio, vol, centerNote, centerFine;
    int16_t pan;
    int8_t mapLow, mapHigh, pbLow, pbHigh;
    uint16_t adsr1, adsr2, flags;
    uint32_t sample;
};
Tone ReadTone(const uint8_t* p)
{
    Tone t;
    t.prio = int8_t(p[0]); t.vol = int8_t(p[1]); t.centerNote = int8_t(p[2]); t.centerFine = int8_t(p[3]);
    t.pan = Rd<int16_t>(p + 4);
    t.mapLow = int8_t(p[6]); t.mapHigh = int8_t(p[7]); t.pbLow = int8_t(p[8]); t.pbHigh = int8_t(p[9]);
    t.adsr1 = Rd<uint16_t>(p + 0xA); t.adsr2 = Rd<uint16_t>(p + 0xC); t.flags = Rd<uint16_t>(p + 0xE);
    t.sample = Rd<uint32_t>(p + 0x10);
    return t;
}

struct Bank {
    std::vector<uint8_t> file;
    uint8_t* head = nullptr;  // pedaço 0 (gravável: RAND_PLAY guarda o último sorteio no grão)
    uint32_t headSize = 0;
    const uint8_t* samples = nullptr;
    uint32_t samplesSize = 0;
    const uint8_t* midi = nullptr;
    uint32_t midiSize = 0;
    bool music = false;
    int sector = 0;
};
std::map<int32_t, std::shared_ptr<Bank>> g_banks;
int32_t g_nextBank = 1;

// ---- vozes da SPU ------------------------------------------------------------------------------

struct Envelope {
    enum Phase { Off, Attack, Decay, Sustain, Release } phase = Off;
    int32_t level = 0;
    uint32_t counter = 0;
    uint16_t a1 = 0, a2 = 0;
    bool exp = false, dec = false;
    int shift = 0, step = 0;
    int32_t target = 0;

    void Enter(Phase p)
    {
        phase = p;
        counter = 0;
        switch (p) {
        case Attack: exp = a1 >> 15; dec = false; shift = (a1 >> 10) & 31; step = 7 - ((a1 >> 8) & 3); target = 0x7FFF; break;
        case Decay: exp = true; dec = true; shift = (a1 >> 4) & 15; step = -8; target = ((a1 & 15) + 1) << 11; break;
        case Sustain:
            exp = a2 >> 15; dec = (a2 >> 14) & 1; shift = (a2 >> 8) & 31;
            step = dec ? -8 + ((a2 >> 6) & 3) : 7 - ((a2 >> 6) & 3);
            target = 0;
            break;
        case Release: exp = (a2 >> 5) & 1; dec = true; shift = a2 & 31; step = -8; target = 0; break;
        case Off: break;
        }
    }
    void Step()
    {
        uint32_t cStep = 0x800000;
        if (shift > 11) cStep >>= (shift - 11);
        int32_t st = int16_t(step << std::max(0, 11 - shift));
        if (exp) {
            if (!dec && level > 0x6000) cStep >>= 2;
            if (dec) st = (st * level) >> 15;
        }
        counter += cStep;
        if (counter >= 0x800000) {
            counter = 0;
            level = std::clamp(level + st, 0, 0x7FFF);
        }
    }
    void Run()
    {
        switch (phase) {
        case Attack: Step(); if (level >= target) Enter(Decay); break;
        case Decay: Step(); if (level <= target) Enter(Sustain); break;
        case Sustain: Step(); break;
        case Release: Step(); if (level <= 0) { level = 0; phase = Off; } break;
        case Off: break;
        }
    }
};

struct Voice {
    bool on = false;
    bool paused = false;
    bool fixedLevel = false;  // fluxo: sem envelope
    std::shared_ptr<const void> keep;  // banco ou fluxo que contém as amostras
    const uint8_t* data = nullptr;
    uint32_t size = 0;
    uint32_t addr = 0, loopAddr = 0;
    bool endAfterBlock = false, repeatAfterBlock = false;
    int16_t block[28] = {};
    int blockPos = 28;
    int32_t h1 = 0, h2 = 0;
    float hist[4] = {};
    float line[2 * kTaps] = {};  // as últimas kTaps, gravadas duas vezes para serem lidas em sequência
    int lineAt = 0;
    int tail = 0;                // o som acabou, mas o filtro nítido ainda tem estas amostras a soltar
    uint32_t counter = 0;
    uint16_t pitch = 0x1000;
    Envelope env;
    float volL = 0, volR = 0;
    int bus = PORT_VOLUME_EFFECTS;  // qual volume do jogador vale (SndSetUserVolume)
    // dono e o que é preciso para refazer volume e tom
    int32_t owner = 0;
    int chan = -1, note = -1;
    int prio = 0;
    uint32_t age = 0;
    Tone tone{};
    int startNote = 60, startFine = 0;
    float baseFrac = 1.0f;
    int basePan = 0;
};
Voice g_voice[kVoices];
uint32_t g_age = 0;
float g_userVol[PORT_VOLUME_COUNT] = {1, 1, 1};
float g_groupVol[16] = {1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1};
bool g_mono = false;
int g_excite = 0;

constexpr int32_t kAdpcm[5][2] = {{0, 0}, {60, 0}, {115, -52}, {98, -55}, {122, -60}};

void DecodeBlock(Voice& v)
{
    if (v.endAfterBlock) {
        if (v.repeatAfterBlock) {
            v.addr = v.loopAddr;
        } else {
            v.on = false;
            v.tail = kTaps;
            return;
        }
    }
    if (v.addr + 16 > v.size) { v.on = false; v.tail = kTaps; return; }
    const uint8_t* b = v.data + v.addr;
    const int shift = b[0] & 15, filter = std::min((b[0] >> 4) & 7, 4);
    const uint8_t flags = b[1];
    if (flags & 4) v.loopAddr = v.addr;
    v.endAfterBlock = flags & 1;
    v.repeatAfterBlock = flags & 2;
    for (int i = 0; i < 28; i++) {
        const int nib = (b[2 + i / 2] >> ((i & 1) * 4)) & 15;
        int32_t s = int16_t(nib << 12) >> shift;
        s += (kAdpcm[filter][0] * v.h1 + kAdpcm[filter][1] * v.h2) >> 6;
        s = std::clamp(s, -32768, 32767);
        v.h2 = v.h1;
        v.h1 = s;
        v.block[i] = int16_t(s);
    }
    v.addr += 16;
    v.blockPos = 0;
}

float NextSample(Voice& v)
{
    if (!v.on) return 0.0f;  // cauda
    if (v.blockPos >= 28) {
        DecodeBlock(v);
        if (!v.on) return 0.0f;
    }
    return float(v.block[v.blockPos++]);
}

// Interpolação da SPU: quatro amostras pesadas pela tabela gaussiana do hardware (documentação
// psx-spx). SLY_AUDIO_INTERP=cubic usa a cúbica, mais brilhante que o console.
constexpr int16_t kGauss[512] = {
    -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1,
    0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 3, 3,
    3, 4, 4, 5, 5, 6, 7, 7, 8, 9, 9, 10, 11, 12, 13, 14,
    15, 16, 17, 18, 19, 21, 22, 24, 25, 27, 28, 30, 32, 33, 35, 37,
    39, 41, 44, 46, 48, 51, 53, 56, 58, 61, 64, 67, 70, 73, 77, 80,
    84, 87, 91, 95, 99, 103, 107, 111, 116, 120, 125, 130, 135, 140, 145, 150,
    156, 161, 167, 173, 179, 186, 192, 199, 205, 212, 219, 227, 234, 242, 250, 257,
    266, 274, 283, 291, 300, 309, 319, 328, 338, 348, 358, 369, 379, 390, 401, 412,
    424, 436, 448, 460, 473, 485, 498, 512, 525, 539, 553, 567, 582, 597, 612, 627,
    643, 659, 675, 692, 708, 726, 743, 761, 779, 797, 816, 835, 854, 874, 894, 914,
    935, 956, 977, 999, 1020, 1043, 1066, 1089, 1112, 1136, 1160, 1184, 1209, 1234, 1260, 1286,
    1312, 1339, 1366, 1394, 1422, 1450, 1479, 1508, 1537, 1567, 1598, 1628, 1660, 1691, 1723, 1756,
    1789, 1822, 1856, 1890, 1924, 1959, 1995, 2031, 2067, 2104, 2141, 2179, 2217, 2256, 2295, 2334,
    2374, 2415, 2456, 2497, 2539, 2582, 2624, 2668, 2712, 2756, 2801, 2846, 2892, 2938, 2985, 3032,
    3079, 3128, 3176, 3225, 3275, 3325, 3376, 3427, 3479, 3531, 3584, 3637, 3691, 3745, 3799, 3855,
    3910, 3967, 4023, 4081, 4138, 4197, 4255, 4315, 4374, 4435, 4495, 4557, 4619, 4681, 4744, 4807,
    4871, 4935, 5000, 5065, 5131, 5197, 5264, 5332, 5399, 5468, 5536, 5606, 5676, 5746, 5817, 5888,
    5959, 6032, 6104, 6177, 6251, 6325, 6400, 6475, 6550, 6626, 6702, 6779, 6856, 6934, 7012, 7091,
    7170, 7249, 7329, 7409, 7490, 7571, 7653, 7735, 7817, 7900, 7983, 8066, 8150, 8234, 8319, 8404,
    8489, 8575, 8661, 8748, 8834, 8922, 9009, 9097, 9185, 9273, 9362, 9451, 9541, 9630, 9720, 9811,
    9901, 9992, 10083, 10174, 10266, 10358, 10450, 10542, 10635, 10727, 10820, 10913, 11007, 11100, 11194, 11288,
    11382, 11476, 11571, 11665, 11760, 11855, 11950, 12045, 12140, 12236, 12331, 12427, 12522, 12618, 12714, 12809,
    12905, 13001, 13097, 13193, 13289, 13385, 13481, 13577, 13673, 13769, 13865, 13961, 14056, 14152, 14248, 14343,
    14439, 14534, 14630, 14725, 14820, 14915, 15010, 15104, 15199, 15293, 15387, 15481, 15575, 15669, 15762, 15855,
    15948, 16041, 16133, 16226, 16317, 16409, 16500, 16592, 16682, 16773, 16863, 16953, 17042, 17131, 17220, 17308,
    17396, 17484, 17571, 17658, 17744, 17830, 17916, 18001, 18086, 18170, 18254, 18337, 18420, 18502, 18584, 18665,
    18746, 18826, 18905, 18985, 19063, 19141, 19219, 19295, 19372, 19447, 19522, 19597, 19671, 19744, 19816, 19888,
    19959, 20030, 20100, 20169, 20238, 20306, 20373, 20439, 20505, 20570, 20634, 20698, 20760, 20822, 20884, 20944,
    21004, 21063, 21121, 21178, 21235, 21290, 21345, 21399, 21452, 21505, 21556, 21607, 21657, 21706, 21754, 21801,
    21848, 21893, 21938, 21982, 22025, 22066, 22107, 22148, 22187, 22225, 22262, 22299, 22334, 22369, 22402, 22435,
    22467, 22498, 22527, 22556, 22584, 22611, 22637, 22662, 22686, 22709, 22731, 22752, 22772, 22791, 22809, 22826,
    22842, 22857, 22872, 22885, 22897, 22908, 22918, 22927, 22935, 22942, 22948, 22953, 22957, 22960, 22962, 22963,
};
const char* const g_interp = [] { const char* v = std::getenv("SLY_AUDIO_INTERP"); return v ? v : ""; }();
const bool g_cubic = std::strcmp(g_interp, "cubic") == 0;
bool g_clear = std::strcmp(g_interp, "sinc") == 0;

// Som nítido: seno cardinal com janela de Kaiser. Mantém os agudos que a gravação tem (a gaussiana os abafa) e tira os que ela não tem (a
// gaussiana deixa passar cópias espelhadas). Uma tabela por faixa de tom: um som acelerado perde antes o que não cabe em 48 kHz.
struct ClearFilter {
    static constexpr int kPhases = 512;
    static constexpr float kRatios[] = {1.0f, 1.19f, 1.41f, 1.68f, 2.0f, 2.52f, 3.17f, 4.0f};
    float weight[std::size(kRatios)][kPhases + 1][kTaps];
    static double Bessel(double x)
    {
        double sum = 1, term = 1;
        for (int k = 1; k < 30; k++) sum += term *= (x / (2 * k)) * (x / (2 * k));
        return sum;
    }
    ClearFilter()
    {
        constexpr double kPi = 3.14159265358979323846, kBeta = 7.0;
        for (size_t r = 0; r < std::size(kRatios); r++) {
            const double cut = 0.92 / kRatios[r];
            for (int p = 0; p <= kPhases; p++) {
                double sum = 0, w[kTaps];
                for (int i = 0; i < kTaps; i++) {
                    const double x = i - (kTaps / 2 - 1) - double(p) / kPhases, u = x / (kTaps / 2);
                    const double sinc = std::abs(x) < 1e-9 ? cut : std::sin(kPi * cut * x) / (kPi * x);
                    sum += w[i] = std::abs(u) >= 1 ? 0 : sinc * Bessel(kBeta * std::sqrt(1 - u * u));
                }
                for (int i = 0; i < kTaps; i++) weight[r][p][i] = float(w[i] / sum);
            }
        }
    }
    float Run(const float* line, uint32_t counter, uint32_t pitch) const
    {
        size_t r = 0;
        while (r + 1 < std::size(kRatios) && float(pitch) > kRatios[r] * 4096.0f) r++;
        const uint32_t p = (counter & 0xFFF) >> 3;
        const float t = float(counter & 7) / 8.0f;
        const float *a = weight[r][p], *b = weight[r][p + 1];
        const __m128 mix = _mm_set1_ps(t);
        __m128 sum = _mm_setzero_ps();
        for (int i = 0; i < kTaps; i += 4) {
            const __m128 low = _mm_loadu_ps(a + i), high = _mm_loadu_ps(b + i);
            sum = _mm_add_ps(sum, _mm_mul_ps(_mm_loadu_ps(line + i), _mm_add_ps(low, _mm_mul_ps(_mm_sub_ps(high, low), mix))));
        }
        float part[4];
        _mm_storeu_ps(part, sum);
        return part[0] + part[1] + part[2] + part[3];
    }
};
const ClearFilter g_clearFilter;

// Perto do limite de 16 bits, aperta em vez de cortar.
float SoftLimit(float x)
{
    constexpr float knee = 27000, room = 32767 - knee;
    const float a = std::abs(x);
    return a <= knee ? x : std::copysign(knee + room * std::tanh((a - knee) / room), x);
}

float Interpolate(const float* h, uint32_t counter)
{
    if (g_cubic) {
        const float t = float(counter & 0xFFF) / 4096.0f;
        return h[1] + 0.5f * t * (h[2] - h[0] + t * (2.0f * h[0] - 5.0f * h[1] + 4.0f * h[2] - h[3] + t * (3.0f * (h[1] - h[2]) + h[3] - h[0])));
    }
    const uint32_t i = (counter >> 4) & 0xFF;
    return (kGauss[0xFF - i] * h[0] + kGauss[0x1FF - i] * h[1] + kGauss[0x100 + i] * h[2] + kGauss[i] * h[3]) / 32768.0f;
}

// Volume final de uma voz: fração 0..1, pan em graus (0 = frente, 90 = direita, 270 = esquerda),
// fator do grupo, e a curva quadrática com sinal. Os grupos a partir de 7 passam direto.
void SetVoiceVolume(Voice& v, float frac, int pan, int group)
{
    v.bus = group == 1 ? PORT_VOLUME_MUSIC : group == 2 ? PORT_VOLUME_VOICES : PORT_VOLUME_EFFECTS;  // sound_volume_channel.h
    frac = std::clamp(frac, 0.0f, 1.0f);
    float l = frac, r = frac;
    if (!g_mono) {
        int p = ((pan % 360) + 360) % 360;
        p = p >= 270 ? p - 270 : p + 90;
        const bool swap = p >= 180;
        if (swap) p -= 180;
        const float a = float(p) / 180.0f * 1.5707963f;
        float pl = std::cos(a), pr = std::sin(a);
        if (swap) {  // atrás: lados trocados, um deles invertido: o que já estava, ou o mais fraco
            std::swap(pl, pr);
            const bool invertLeft = v.volL < 0 || (v.volR >= 0 && pl <= pr);
            (invertLeft ? pl : pr) *= -1.0f;
        }
        l = frac * pl;
        r = frac * pr;
    }
    if (group < kScaledGroups) {
        const float g = group >= 0 ? g_groupVol[group] : 1.0f;
        l *= g;
        r *= g;
        l *= std::abs(l);
        r *= std::abs(r);
    }
    v.volL = l;
    v.volR = r;
}

uint16_t TonePitch(const Tone& t, int pb, int pm, int note, int fine)
{
    const int v9 = (note << 7) + fine + pm;
    const int v7 = pb >= 0 ? t.pbHigh * (pb << 7) / 0x7FFF + v9 : t.pbLow * (pb << 7) / 0x8000 + v9;
    const bool ps1 = t.centerNote >= 0;
    const int center = ps1 ? t.centerNote : -t.centerNote;
    const double semis = (double(v7) + double(t.centerFine)) / 128.0 - center;
    double pitch = 4096.0 * std::exp2(semis / 12.0);
    if (ps1) pitch = pitch * 44100.0 / 48000.0;
    return uint16_t(std::clamp(pitch, 0.0, double(0x3FFF)));
}

Voice* AllocVoice(int prio)
{
    Voice* best = nullptr;
    for (Voice& v : g_voice)
        if (!v.on) return &v;
    for (Voice& v : g_voice) {
        if (v.prio > prio) continue;
        if (!best || v.prio < best->prio || (v.prio == best->prio && v.age < best->age)) best = &v;
    }
    return best;
}

Voice* StartToneVoice(const std::shared_ptr<Bank>& bank, const Tone& t, int32_t owner)
{
    if (t.sample >= bank->samplesSize) return nullptr;
    Voice* v = AllocVoice(t.prio);
    if (!v) return nullptr;
    *v = Voice{};
    v->on = true;
    v->keep = bank;
    v->data = bank->samples + t.sample;
    v->size = bank->samplesSize - t.sample;
    v->env.a1 = t.adsr1;
    v->env.a2 = t.adsr2;
    v->env.Enter(Envelope::Attack);
    v->owner = owner;
    v->prio = t.prio;
    v->age = ++g_age;
    v->tone = t;
    return v;
}

void KeyOff(Voice& v)
{
    if (v.fixedLevel) { v.on = false; return; }
    if (v.env.phase != Envelope::Off) v.env.Enter(Envelope::Release);
}

void KeyOffOwner(int32_t owner)
{
    for (Voice& v : g_voice)
        if (v.on && v.owner == owner) { KeyOff(v); v.owner = 0; }
}

bool OwnerHasVoices(int32_t owner)
{
    for (const Voice& v : g_voice)
        if (v.on && v.owner == owner) return true;
    return false;
}

// ---- sons (handlers) ---------------------------------------------------------------------------

struct Handler {
    int32_t id = 0;
    std::shared_ptr<Bank> bank;
    int group = 0;
    int32_t appVol = 1024;
    int appPan = 0, defPan = 0;  // defPan: o pan do próprio som
    int appPm = 0, appPb = 0;
    int notePm = 0;  // nota pedida pelo comando 0x1E, relativa à nota 60
    bool paused = false;
    int fadeTicks = 0, fadeTotal = 0, fadeFrom = 0;
    virtual ~Handler() = default;
    virtual bool Tick() = 0;  // true: terminou
    virtual void Stop() { KeyOffOwner(id); }
    virtual void Refresh() = 0;  // volume e tom das vozes
    virtual void SetParam(int, int) {}
    virtual int GetParam(int) { return 0; }
    // Volume 0x7FFFFFFF: mantém; negativo: em 1/127. Pan -1: o do som; -2: mantém.
    virtual void SetVolPan(int32_t volume, int32_t pan)
    {
        if (volume != 0x7FFFFFFF) appVol = volume >= 0 ? volume : -1024 * volume / 127;
        if (pan == -1) appPan = defPan;
        else if (pan != -2) appPan = ((pan % 360) + 360) % 360;
        Refresh();
    }
    virtual void SetPaused(bool p) { paused = p; }
    bool TickFade()
    {
        if (fadeTotal <= 0) return false;
        if (--fadeTicks <= 0) return true;
        SetVolPan(fadeFrom * fadeTicks / fadeTotal, -2);
        return false;
    }
};
std::map<int32_t, std::unique_ptr<Handler>> g_handlers;
int32_t g_nextHandler = 1;

void RefreshVoices(int32_t owner, float frac, int pan, int group, int pb, int pm, const int* chanPb = nullptr)
{
    for (Voice& v : g_voice) {
        if (!v.on || v.owner != owner || v.fixedLevel) continue;
        SetVoiceVolume(v, frac * v.baseFrac, pan + v.basePan, group);
        const int bend = chanPb && v.chan >= 0 ? chanPb[v.chan] : pb;
        v.pitch = TonePitch(v.tone, bend, pm, v.startNote, v.startFine);
    }
}

struct Lfo {
    int type = 0, target = 0, flags = 0;
    int depth = 0, hold = 0;
    uint32_t step = 0, next = 0;
    int randValue = 0;
    bool randHigh = false;

    int Value()
    {
        const int ph = int(next >> 16) & 2047;
        int v = 0;
        switch (type) {
        case 1: v = int(std::lround(32767.0 * std::sin(ph * (6.283185307179586 / 2048.0)))); break;
        case 2: v = ph >= hold ? -32767 : 32767; break;
        case 3:
            if (ph < 512) v = 0x7FFF * ph / 512;
            else if (ph >= 1536) v = 0x7FFF * (ph - 1536) / 512 - 0x7FFF;
            else v = 0x7FFF - 65534 * (ph - 512) / 1024;
            break;
        case 4: v = ph >= 1024 ? 0x7FFF * (ph - 1024) / 1024 - 0x7FFF : 0x7FFF * ph / 1023; break;
        case 5:
            if ((ph >= 1024) != randHigh) {
                randHigh = ph >= 1024;
                randValue = Rand() * 2 - 32767;
            }
            v = randValue;
            break;
        }
        next += 2 * step;
        if (next > 0x7FFFFFF) next -= 0x8000000;
        return (flags & 1) ? -v : v;
    }
};

// Efeitos: programa de grãos (SBlk).
struct SfxHandler : Handler {
    Lfo lfo[4];
    int lfoVol = 0, lfoPan = 0, lfoPm = 0, lfoPb = 0;
    uint32_t tickCount = 0;
    const uint8_t* sfx = nullptr;
    const uint8_t* grains = nullptr;
    int count = 0;
    int next = 0;
    int countdown = 0;
    bool done = false;
    int origVol = 0;
    int8_t regs[4] = {};
    bool skipGrains = false;
    int toPlay = 0, toSkip = 0;
    std::vector<int32_t> children;

    int CurVol() const { return std::clamp(((appVol * origVol) >> 10) + lfoVol, 0, 127); }
    int CurPb() const { return std::clamp(appPb + lfoPb, -0x8000, 0x7FFF); }
    void Refresh() override { RefreshVoices(id, CurVol() / 127.0f, appPan + lfoPan, group, CurPb(), appPm + notePm + lfoPm); }
    void SetVolPan(int32_t volume, int32_t pan) override;  // também nos sons filhos
    void SetPaused(bool p) override;
    void SetupLfo(const uint8_t* d)
    {
        Lfo& l = lfo[d[0] & 3];
        l = Lfo{};
        l.target = d[1];
        if (l.target == 0) return;
        l.type = d[3];
        l.depth = Rd<uint16_t>(d + 6);
        l.flags = Rd<uint16_t>(d + 8);
        l.step = Rd<uint32_t>(d + 0xC);
        if (l.type == 2) l.hold = Rd<uint16_t>(d + 4);
        l.next = (l.flags & 2) ? uint32_t(Rand() & 0x7FF) << 16 : uint32_t(Rd<uint16_t>(d + 0xA)) << 16;
    }
    void TickLfo()
    {
        if (++tickCount & 1) return;
        bool changed = false;
        for (Lfo& l : lfo) {
            if (l.type == 0 || l.target < 1 || l.target > 4) continue;
            const int v = l.Value();
            switch (l.target) {
            case 1: lfoVol = ((origVol * l.depth >> 10) * (v - 0x7FFF)) >> 16; break;
            case 2: lfoPan = ((180 * l.depth >> 10) * v) >> 15; break;
            case 3: lfoPm = (v * (6096 * l.depth >> 10)) >> 15; break;
            case 4: lfoPb = (v * (0x7FFF * l.depth >> 10)) >> 15; break;
            }
            changed = true;
        }
        if (changed) Refresh();
    }
    const uint8_t* Grain(int i) const { return grains + i * 0x28; }

    void Begin()
    {
        countdown = count > 0 ? Rd<int32_t>(Grain(0) + 4) : 0;
        if (count == 0) done = true;
        while (countdown <= 0 && !done) DoGrain();
    }
    int RegValue(int v)
    {
        if (v >= -4) return regs[-v - 1];
        if (v == -5) return -1;  // sorteio, tratado por quem chama
        return 0;
    }
    int8_t& Reg(int r)
    {
        static int8_t global[32];
        return r < 0 ? global[std::min(-r - 1, 31)] : regs[r & 3];
    }
    void DoGrain()
    {
        if (skipGrains && --toPlay == 0) {
            next += toSkip;
            skipGrains = false;
        }
        if (next >= count) { done = true; return; }
        const int ret = RunGrain(next);
        next++;
        if (next >= count || next < 0) { done = true; return; }
        countdown = Rd<int32_t>(Grain(next) + 4) + ret;
    }
    int RunGrain(int i)
    {
        uint8_t* g = const_cast<uint8_t*>(Grain(i));
        const uint32_t type = Rd<uint32_t>(g);
        uint8_t* d = g + 8;
        int16_t prm[4];
        std::memcpy(prm, d, 8);
        switch (type) {
        case 1: case 9: PlayTone(ReadTone(d)); return 0;
        case 5: {  // som filho
            const int32_t sid = Rd<int32_t>(d + 0xC);
            if (sid < 0) return 0;
            const int32_t h = StartChild(sid);
            if (h) children.push_back(h);
            return 0;
        }
        case 4: SetupLfo(d); return 0;
        case 21: case 20: case 35: return 0;
        case 22:  // fim de laço: volta ao início
            for (int k = next - 1; k >= 0; k--)
                if (Rd<uint32_t>(Grain(k)) == 21) { next = k - 1; break; }
            return 0;
        case 23:  // sai do laço
            for (int k = next + 1; k < count; k++)
                if (Rd<uint32_t>(Grain(k)) == 22) { next = k; break; }
            return 0;
        case 24: done = true; return 0;
        case 25: case 39: {  // sorteio / ciclo entre grupos de grãos
            const int options = prm[0], cnt = prm[1];
            if (options <= 0) return 0;
            int pick;
            if (type == 25) {
                pick = Rand() % options;
                if (pick == prm[2]) pick = (pick + 1) % options;
            } else {
                pick = prm[2] % options;
            }
            const int16_t store = int16_t(type == 25 ? pick : (pick + 1) % options);
            std::memcpy(d + 4, &store, 2);
            next += pick * cnt;
            toPlay = cnt + 1;
            toSkip = (options - 1 - pick) * cnt;
            skipGrains = true;
            return 0;
        }
        case 26: { const int32_t amount = Rd<int32_t>(d); return amount > 0 ? Rand() % amount : 0; }
        case 27: {
            const int pb = prm[0];
            SetPb(pb * ((0xFFFF * (Rand() % 0x7FFF)) / 0x7FFF - 0x8000) / 100);
            return 0;
        }
        case 28: SetPb(prm[0] >= 0 ? 0x7FFF * prm[0] / 127 : -0x8000 * prm[0] / -128); return 0;
        case 29: SetPb(CurPb() + 0x7FFF * prm[0] / 127); return 0;
        case 30: Reg(prm[0]) = int8_t(prm[1]); return 0;
        case 31: { const int range = prm[2] - prm[1] + 1; Reg(prm[0]) = int8_t(range > 0 ? Rand() % range + prm[1] : prm[1]); return 0; }
        case 32: { int8_t& r = Reg(prm[0]); if (r < 127) r++; return 0; }
        case 33: { int8_t& r = Reg(prm[0]); if (r > -128) r--; return 0; }
        case 34: {
            const int v = Reg(prm[0]), act = prm[1], cmp = prm[2];
            if ((act == 0 && v >= cmp) || (act == 1 && v != cmp) || (act >= 2 && cmp >= v)) next++;
            return 0;
        }
        case 36: case 37: {
            const int mark = type == 36 ? prm[0] : prm[0] + Rand() % std::max(1, prm[1] - prm[0] + 1);
            for (int k = 0; k < count; k++) {
                const uint8_t* o = Grain(k);
                if (Rd<uint32_t>(o) == 35 && Rd<int16_t>(o + 8) == mark) { next = k - 1; break; }
            }
            return 0;
        }
        case 38: if (OwnerHasVoices(id)) { next--; return 1; } return 0;
        case 40: { int8_t& r = Reg(prm[1]); r = int8_t(std::clamp(r + prm[0], -128, 127)); return 0; }
        case 41: KeyOffOwnerKeep(); return 0;
        case 42: for (Voice& v : g_voice) if (v.on && v.owner == id) v.on = false; return 0;
        case 43: next = count - 1; return 0;
        case 44: Reg(prm[1]) = Reg(prm[0]); return 0;
        default: return 0;  // 0, 2, 3, 6, 7, 8...
        }
    }
    void KeyOffOwnerKeep()
    {
        for (Voice& v : g_voice)
            if (v.on && v.owner == id) KeyOff(v);
    }
    void SetPb(int pb)
    {
        appPb = std::clamp(pb, -0x8000, 0x7FFF);  // o grão 29 soma ao bend atual (aplicação + LFO)
        Refresh();
    }
    void PlayTone(const Tone& t)
    {
        if (t.flags & 8) return;  // ruído: não usado pelo jogo
        int vol = t.vol;
        if (vol < 0) vol = vol == -5 ? Rand() % 0x7F : RegValue(vol);
        vol = std::max(vol, 0);
        int pan = t.pan;
        if (pan < 0) pan = pan == -5 ? Rand() % 360 : 360 * RegValue(pan) / 127;
        Voice* v = StartToneVoice(bank, t, id);
        if (!v) return;
        v->startNote = 60;
        v->startFine = 0;
        v->baseFrac = vol / 127.0f;
        v->basePan = pan;
        v->paused = paused;
        SetVoiceVolume(*v, CurVol() / 127.0f * v->baseFrac, appPan + lfoPan + pan, group);
        v->pitch = TonePitch(t, CurPb(), appPm + notePm + lfoPm, 60, 0);
    }
    int32_t StartChild(int32_t sound);
    bool Tick() override
    {
        for (size_t i = 0; i < children.size();) {
            if (!g_handlers.count(children[i])) children.erase(children.begin() + long(i));
            else i++;
        }
        if (!paused) TickLfo();
        if (!done && !paused) {
            countdown--;
            while (countdown <= 0 && !done) DoGrain();
        }
        return done && children.empty() && !OwnerHasVoices(id);
    }
    void Stop() override
    {
        KeyOffOwner(id);
        for (int32_t c : children) {
            auto it = g_handlers.find(c);
            if (it != g_handlers.end()) { it->second->Stop(); g_handlers.erase(it); }
        }
        children.clear();
    }
};

std::unique_ptr<SfxHandler> MakeSfx(const std::shared_ptr<Bank>& bank, int sound)
{
    const uint8_t* h = bank->head;
    const int16_t nsounds = Rd<int16_t>(h + 0x16);
    if (sound < 0 || sound >= nsounds) return nullptr;
    const uint32_t firstSound = Rd<uint32_t>(h + 0x1C), firstGrain = Rd<uint32_t>(h + 0x20);
    const uint8_t* s = h + firstSound + sound * 12;
    auto hd = std::make_unique<SfxHandler>();
    hd->bank = bank;
    hd->sfx = s;
    hd->origVol = int8_t(s[0]);
    hd->group = int8_t(s[1]);
    hd->appPan = hd->defPan = Rd<int16_t>(s + 2);
    hd->count = std::max<int>(int8_t(s[4]), 0);
    const uint32_t first = Rd<uint32_t>(s + 8);
    if (hd->count > 0 && uint64_t(firstGrain) + first + uint64_t(hd->count) * 0x28 > bank->headSize) return nullptr;
    hd->grains = h + firstGrain + (hd->count > 0 ? first : 0);
    return hd;
}

int32_t SfxHandler::StartChild(int32_t sound)
{
    auto c = MakeSfx(bank, sound);
    if (!c) return 0;
    const uint8_t* d = Grain(next) + 8;
    int vol = Rd<int32_t>(d), pan = Rd<int32_t>(d + 4);
    c->id = g_nextHandler++;
    c->appVol = appVol * origVol / 127;
    if (vol >= 0 && vol <= 127) c->origVol = c->origVol * vol / 127;
    c->appPan = pan >= 0 ? pan : appPan;
    c->appPm = appPm;
    c->appPb = appPb;
    const int32_t id2 = c->id;
    SfxHandler* raw = c.get();
    g_handlers[id2] = std::move(c);
    raw->Begin();
    return id2;
}

void SfxHandler::SetVolPan(int32_t volume, int32_t pan)
{
    Handler::SetVolPan(volume, pan);
    for (int32_t c : children) {
        auto it = g_handlers.find(c);
        if (it != g_handlers.end()) it->second->SetVolPan(appVol * origVol / 127, pan);
    }
}

void SfxHandler::SetPaused(bool p)
{
    paused = p;
    for (Voice& v : g_voice)
        if (v.on && v.owner == id) v.paused = p;
    for (int32_t c : children) {
        auto it = g_handlers.find(c);
        if (it != g_handlers.end()) it->second->SetPaused(p);
    }
}

// Música: segmentos MIDI tocados pelo AME.
struct MusicHandler;
struct MidiSeg {
    MusicHandler* owner = nullptr;
    const uint8_t* start = nullptr;
    const uint8_t* end = nullptr;
    const uint8_t* p = nullptr;
    uint8_t status = 0;
    double tempo = 500000, ppq = 480;
    double waitUs = 0;
    int repeats = 0;
    bool complete = false;
    int segId = 0;
    int program[16] = {};
    int chanVol[16];
    int chanPan[16] = {};
    int chanPb[16] = {};
    bool mute[16] = {};
    MidiSeg() { std::fill(std::begin(chanVol), std::end(chanVol), 127); }

    uint32_t Vlq()
    {
        uint32_t v = 0;
        while (p < end) {
            const uint8_t b = *p++;
            v = (v << 7) | (b & 0x7F);
            if (!(b & 0x80)) break;
        }
        return v;
    }
    void NewDelta() { waitUs += double(Vlq()) * tempo / ppq; }
    void Tick();
    void Step();
};

struct MusicHandler : Handler {
    const uint8_t* soundEntry = nullptr;
    int soundVol = 127;
    int repeats = 0;
    std::vector<const uint8_t*> segHeaders;
    std::vector<std::unique_ptr<MidiSeg>> segs;
    bool ame = false;
    uint8_t reg[16] = {};
    const uint8_t* macro[16] = {};
    struct Group { int n = 0, basis = 0; int8_t chan[16], lo[16], hi[16]; } groups[16];

    int Vol() const { return std::clamp((appVol * soundVol) >> 10, 0, 127); }
    void Refresh() override
    {
        for (auto& s : segs)
            if (s) RefreshVoices(SegOwner(*s), Vol() / 127.0f, appPan, group, 0, appPm, s->chanPb);
    }
    // Vozes de um segmento: dono negativo, -(handle * 64 + segmento + 1).
    int32_t SegOwner(const MidiSeg& s) const { return -(id * 64 + s.segId + 1); }

    void StartSegment(int idx)
    {
        if (idx < 0 || idx >= int(segHeaders.size()) || segs[idx]) return;
        const uint8_t* h = segHeaders[idx];
        const uint32_t handle = Rd<uint32_t>(h + 0x28);
        const uint32_t type = (handle >> 24) & 15;
        if (ame && type != 1 && type != 3) return;
        auto s = std::make_unique<MidiSeg>();
        s->owner = this;
        s->segId = idx;
        s->start = h + Rd<uint32_t>(h + 0x18);
        s->end = bank->midi + bank->midiSize;
        s->p = s->start;
        s->tempo = Rd<uint32_t>(h + 0x20);
        s->ppq = std::max(1, Rd<int32_t>(h + 0x24));
        s->repeats = repeats;
        if (g_trace) std::fprintf(stderr, "[audio] música %d: segmento %d\n", id, idx);
        MidiSeg* raw = s.get();
        segs[idx] = std::move(s);
        raw->NewDelta();
    }
    void StopSegment(int idx)
    {
        if (idx < 0 || idx >= int(segs.size()) || !segs[idx]) return;
        segs[idx]->complete = true;
    }

    bool Cond(int op, const uint8_t* a)
    {
        switch (op) {
        case 0x00: return g_excite > a[0] + 1;
        case 0x01: return g_excite == a[0] + 1;
        case 0x02: return g_excite <= a[0] + 1;
        case 0x06: return reg[a[0] & 15] < a[1];
        case 0x07: return reg[a[0] & 15] > a[1];
        case 0x16: return reg[a[0] & 15] == a[1];
        }
        return true;
    }
    // Comandos do AME até 0xF7. Devolve false quando o segmento que os leu deve terminar.
    bool RunAme(MidiSeg& seg, const uint8_t*& p, int depth = 0)
    {
        static const int8_t kArgs[0x17] = {1, 1, 1, 1, 0, 0, 2, 2, -2, -2, -2, -1, 1, 1, 1, -1, 1, 1, 1, 2, 1, 1, 2};
        const uint8_t* end = bank->midi + bank->midiSize;
        int skip = 0;
        bool cont = true;
        bool done = false;
        while (!done && p < end) {
            const uint8_t op = *p++;
            if (op > 0x16 || kArgs[op] == -2) {
                std::fprintf(stderr, "[audio] AME: comando 0x%02X desconhecido\n", op);
                while (p < end && *p != 0xF7) p++;
                if (p < end) p++;
                return cont;
            }
            if (op == 0x04) { if (skip == 1) skip = 2; }
            else if (op == 0x05) { if (skip == 2) skip = 0; }
            else if (op == 0x0B || op == 0x0F) {
                const uint8_t* body = p;
                while (p < end && *p != 0xF7) p++;
                if (skip) { if (skip == 1) skip = 0; }
                else if (op == 0x0B) macro[body[0] & 15] = body + 1;
                else {
                    Group& g = groups[body[0] & 15];
                    g.basis = body[1];
                    g.n = 0;
                    for (const uint8_t* q = body + 2; q + 2 < p && g.n < 16; q += 3, g.n++) {
                        g.chan[g.n] = int8_t(q[0]); g.lo[g.n] = int8_t(q[1]); g.hi[g.n] = int8_t(q[2]);
                    }
                }
                if (p < end) p++;  // 0xF7 do corpo
            } else {
                const uint8_t* a = p;
                p += kArgs[op];
                if (skip) {
                    if (skip == 1) skip = 0;
                } else {
                    switch (op) {
                    case 0x00: case 0x01: case 0x02: case 0x06: case 0x07: case 0x16:
                        if (!Cond(op, a)) skip = 1;
                        break;
                    case 0x03: StopSegment(a[0]); break;
                    case 0x0C:
                        if (depth < 8 && macro[a[0] & 15]) {
                            const uint8_t* m = macro[a[0] & 15];
                            if (!RunAme(seg, m, depth + 1)) { cont = false; done = true; }
                        }
                        break;
                    case 0x0D: cont = false; done = true; StartSegment(reg[a[0] & 15] - 1); break;
                    case 0x0E: StartSegment(reg[a[0] & 15] - 1); break;
                    case 0x10: {
                        const Group& g = groups[a[0] & 15];
                        const int comp = g.basis == 0 ? g_excite : reg[(g.basis - 1) & 15];
                        for (int i = 0; i < g.n; i++) {
                            const int ch = g.chan[i] & 15;
                            const bool m = comp < g.lo[i] || comp > g.hi[i];
                            if (m && !seg.mute[ch]) {
                                for (Voice& v : g_voice)
                                    if (v.on && v.owner == SegOwner(seg) && v.chan == ch) KeyOff(v);
                            }
                            seg.mute[ch] = m;
                        }
                        break;
                    }
                    case 0x11: done = true; cont = false; StartSegment(a[0]); break;
                    case 0x12: StartSegment(a[0]); break;
                    case 0x13: reg[a[0] & 15] = a[1]; break;
                    case 0x14: if (reg[a[0] & 15] < 0x7F) reg[a[0] & 15]++; break;
                    case 0x15: if (reg[a[0] & 15] > 0) reg[a[0] & 15]--; break;
                    }
                }
            }
            if (p < end && *p == 0xF7) { p++; done = true; }
        }
        return cont;
    }

    bool Tick() override
    {
        if (!paused) {
            for (size_t i = 0; i < segs.size(); i++) {
                MidiSeg* s = segs[i].get();
                if (!s) continue;
                if (!s->complete) s->Tick();
                if (s->complete) {
                    KeyOffOwner(SegOwner(*s));
                    segs[i].reset();
                }
            }
        }
        for (auto& s : segs)
            if (s) return false;
        return true;
    }
    void Stop() override
    {
        for (auto& s : segs)
            if (s) KeyOffOwner(SegOwner(*s));
        for (auto& s : segs) s.reset();
    }
    void SetParam(int i, int v) override { reg[i & 15] = uint8_t(v); }
    int GetParam(int i) override { return reg[i & 15]; }

    void NoteOn(MidiSeg& s, int ch, int note, int vel)
    {
        if (s.mute[ch]) return;
        const uint8_t* h = bank->head;
        const int16_t nprogs = Rd<int16_t>(h + 0x16);
        const int pi = s.program[ch];
        if (pi < 0 || pi >= nprogs) return;
        const uint8_t* prog = h + Rd<uint32_t>(h + 0x20) + pi * 8;
        const int ntones = int8_t(prog[0]), progVol = int8_t(prog[1]), progPan = Rd<int16_t>(prog + 2);
        const uint32_t firstTone = Rd<uint32_t>(prog + 4);
        for (int k = 0; k < ntones; k++) {
            if (firstTone + (k + 1) * 24 > bank->headSize) break;
            const Tone t = ReadTone(h + firstTone + k * 24);
            if (note < t.mapLow || note > t.mapHigh) continue;
            Voice* v = StartToneVoice(bank, t, SegOwner(s));
            if (!v) continue;
            v->chan = ch;
            v->note = note;
            v->startNote = note;
            v->startFine = 0;
            v->paused = paused;
            v->baseFrac = (vel * s.chanVol[ch] / 127) / 127.0f * (progVol / 127.0f) * (t.vol / 127.0f);
            v->basePan = s.chanPan[ch] + progPan + t.pan;
            SetVoiceVolume(*v, Vol() / 127.0f * v->baseFrac, appPan + v->basePan, group);
            v->pitch = TonePitch(t, s.chanPb[ch], appPm, note, 0);
        }
    }
    void NoteOff(MidiSeg& s, int ch, int note)
    {
        for (Voice& v : g_voice)
            if (v.on && v.owner == SegOwner(s) && v.chan == ch && v.note == note) KeyOff(v);
    }
};

void MidiSeg::Tick()
{
    waitUs -= 1e6 / 240.0;
    int guard = 0;
    while (waitUs <= 0 && !complete && guard++ < 10000) Step();
}

void MidiSeg::Step()
{
    if (p >= end) { complete = true; return; }
    uint8_t st = *p;
    if (st & 0x80) {
        p++;
        if (st < 0xF0) status = st;
    } else {
        st = status;
    }
    const int ch = st & 15;
    switch (st >> 4) {
    case 0x8: owner->NoteOff(*this, ch, p[0]); p += 2; break;
    case 0x9:
        if (p[1] == 0) owner->NoteOff(*this, ch, p[0]);
        else owner->NoteOn(*this, ch, p[0], p[1]);
        p += 2;
        break;
    case 0xA: p += 2; break;
    case 0xB:
        if (p[0] == 7) chanVol[ch] = p[1];
        else if (p[0] == 10) chanPan[ch] = p[1] >= 64 ? 90 * (p[1] - 64) / 63 : 90 * p[1] / 64 + 270;
        p += 2;
        break;
    case 0xC: program[ch] = p[0]; p += 1; break;
    case 0xD: owner->NoteOff(*this, ch, p[0]); p += 1; break;  // note-off compacto do 989snd
    case 0xE: {
        const int raw = (p[0] & 0x7F) | ((p[1] & 0x7F) << 7);
        chanPb[ch] = 0xFFFF * raw / 0x3FFF - 0x8000;
        p += 2;
        for (Voice& v : g_voice)
            if (v.on && v.owner == owner->SegOwner(*this) && v.chan == ch)
                v.pitch = TonePitch(v.tone, chanPb[ch], owner->appPm, v.startNote, v.startFine);
        break;
    }
    case 0xF:
        if (st == 0xF0) {
            if (p < end && *p == 0x75) {
                p++;
                if (!owner->RunAme(*this, p)) { complete = true; return; }
            } else {
                while (p < end && *p != 0xF7) p++;
                if (p < end) p++;
            }
        } else if (st == 0xFF) {
            const uint8_t type = p[0], len = p[1];
            if (type == 0x2F) {
                p = start;
                if (--repeats == 0) { complete = true; return; }
                if (repeats < 0) repeats = 0;
                NewDelta();
                return;
            }
            if (type == 0x51) {
                tempo = (p[2] << 16) | (p[3] << 8) | p[4];
            }
            p += len + 2;
        } else {
            complete = true;
            return;
        }
        break;
    default: complete = true; return;
    }
    NewDelta();
}

std::unique_ptr<MusicHandler> MakeMusic(const std::shared_ptr<Bank>& bank, int sound)
{
    const uint8_t* h = bank->head;
    const int16_t nsounds = Rd<int16_t>(h + 0x14);
    if (sound < 0 || sound >= nsounds || !bank->midi || bank->midiSize < 16) return nullptr;
    const uint8_t* s = h + Rd<uint32_t>(h + 0x1C) + sound * 0x1C;
    auto m = std::make_unique<MusicHandler>();
    m->bank = bank;
    m->soundEntry = s;
    m->soundVol = Rd<int16_t>(s + 0x10);
    m->repeats = int8_t(s[0x12]);
    m->group = int8_t(s[0x13]);
    m->appPan = Rd<int16_t>(s + 0x14);
    const uint8_t* blk = bank->midi + Rd<uint32_t>(bank->midi + 8);
    if (std::memcmp(blk, "MMID", 4) == 0) {
        m->ame = true;
        const int n = blk[7];
        for (int i = 0; i < n; i++) m->segHeaders.push_back(blk + Rd<uint32_t>(blk + 0x10 + 4 * i));
    } else if (std::memcmp(blk, "MID ", 4) == 0) {
        m->segHeaders.push_back(blk);
    } else {
        return nullptr;
    }
    m->segs.resize(m->segHeaders.size());
    return m;
}

// Fluxo do disco (VAGp mono): falas.
struct StreamHandler : Handler {
    std::shared_ptr<std::vector<uint8_t>> data;
    int32_t sector = 0;
    uint32_t rate = 0;
    void Refresh() override
    {
        for (Voice& v : g_voice)
            if (v.on && v.owner == id) SetVoiceVolume(v, std::min(appVol, 1024) / 1024.0f, appPan, group);
    }
    bool Tick() override { return !OwnerHasVoices(id); }
};

// ---- reverb -------------------------------------------------------------------------------------
// O reverb da SPU2 a 24 kHz, com as contas do hardware (documentação psx-spx) e os presets lidos do
// LIBSD.IRX do disco do usuário: 32 registradores por tipo (0 desligado, 1 sala, 2 a 4 estúdio A/B/C,
// 5 salão, 6 espaço, 7 eco, 8 atraso, 9 cano) e o tamanho da área de trabalho. Os dois núcleos usam o
// mesmo tipo, então um só reverb com a soma das vozes equivale. O filtro de 39 pontos do hardware
// converte 48 <-> 24 kHz; aqui os dois lados são calculados juntos (lá, em amostras alternadas).
constexpr int kReverbTypes = 10;
constexpr int kFirTaps = 39;
constexpr int16_t kFir[kFirTaps] = {
    -1, 0, 2, 0, -10, 0, 35, 0, -103, 0, 266, 0, -616, 0, 1332, 0, -2960, 0, 10246, 16384,
    10246, 0, -2960, 0, 1332, 0, -616, 0, 266, 0, -103, 0, 35, 0, -10, 0, 2, 0, -1,
};

struct ReverbPreset {
    uint16_t dApf1, dApf2;
    int16_t vIir, vComb1, vComb2, vComb3, vComb4, vWall, vApf1, vApf2;
    uint16_t mSame[2], mComb1[2], mComb2[2], dSame[2], mDiff[2], mComb3[2], mComb4[2], dDiff[2], mApf1[2], mApf2[2];
    int16_t vIn[2];
};
static_assert(sizeof(ReverbPreset) == 64);
struct ReverbPresets {
    bool ok = false;
    ReverbPreset preset[kReverbTypes];
    uint32_t bytes[kReverbTypes];
};

// Arquivo da pasta raiz do disco (ISO 9660).
bool ReadRootFile(const char* name, std::vector<uint8_t>& out)
{
    std::vector<uint8_t> vol, dir;
    if (!PortDiscReadBytes(16, 2048, vol) || vol.size() < 2048 || std::memcmp(vol.data() + 1, "CD001", 5) != 0) return false;
    const uint32_t bytes = Rd<uint32_t>(vol.data() + 156 + 10);
    if (bytes > (1u << 20) || !PortDiscReadBytes(Rd<uint32_t>(vol.data() + 156 + 2), bytes, dir)) return false;
    const size_t len = std::strlen(name);
    for (size_t i = 0; i + 33 < dir.size();) {
        const uint8_t* e = dir.data() + i;
        if (e[0] == 0) { i = (i / 2048 + 1) * 2048; continue; }  // resto do setor vazio
        if (i + 33 + e[32] > dir.size()) return false;
        if (e[32] >= len && std::memcmp(e + 33, name, len) == 0) {
            const uint32_t size = Rd<uint32_t>(e + 10);
            return size <= (4u << 20) && PortDiscReadBytes(Rd<uint32_t>(e + 2), size, out) && out.size() >= size;
        }
        i += e[0];
    }
    return false;
}

const ReverbPresets& Presets()
{
    static const ReverbPresets presets = [] {
        // Endereços no módulo da versão americana: tamanhos / 8, e {u32 máscara, 32 registradores}.
        constexpr uint32_t kSizes = 0x4158, kTable = 0x4180, kEntry = 0x44;
        ReverbPresets p{};
        std::vector<uint8_t> f;
        if (ReadRootFile("LIBSD.IRX", f) && f.size() > 52 && std::memcmp(f.data(), "\x7F" "ELF", 4) == 0) {
            const uint32_t ph = Rd<uint32_t>(f.data() + 28);
            const uint16_t phSize = Rd<uint16_t>(f.data() + 42), phCount = Rd<uint16_t>(f.data() + 44);
            for (uint32_t i = 0; i < phCount && uint64_t(ph) + (i + 1) * phSize <= f.size(); i++) {
                const uint8_t* h = f.data() + ph + i * phSize;
                const uint32_t off = Rd<uint32_t>(h + 4), addr = Rd<uint32_t>(h + 8), size = Rd<uint32_t>(h + 16);
                if (Rd<uint32_t>(h) != 1 || addr > kSizes || kTable + kEntry * kReverbTypes > addr + size || uint64_t(off) + size > f.size()) continue;
                const uint8_t* base = f.data() + off - addr;
                for (int t = 0; t < kReverbTypes; t++) {
                    std::memcpy(&p.preset[t], base + kTable + kEntry * t + 4, sizeof(ReverbPreset));
                    p.bytes[t] = Rd<uint32_t>(base + kSizes + 4 * t) * 8;
                }
                p.ok = p.bytes[1] == 0x26C0 && p.preset[1].dApf1 == 0x7D && p.bytes[4] == 0x6FE0;
            }
        }
        if (!p.ok) std::fprintf(stderr, "[audio] LIBSD.IRX sem os presets esperados: reverb desligado\n");
        return p;
    }();
    return presets;
}

struct Reverb {
    int type = 0;
    float depthL = 0, depthR = 0;
    int muteTicks = 0;  // o driver espera 10 tiques com a profundidade em 0 depois de trocar o tipo
    ReverbPreset p{};
    std::vector<int16_t> work;
    uint32_t pos = 0;
    // Histórico dobrado: as últimas 39 amostras sempre contíguas.
    float in[2][2 * kFirTaps] = {}, wet[2][2 * kFirTaps] = {};
    int at = 0;
    bool odd = false;

    void Configure(int t)
    {
        type = 0;
        std::memset(in, 0, sizeof(in));
        std::memset(wet, 0, sizeof(wet));
        if (t <= 0 || t >= kReverbTypes || !Presets().ok) return;
        type = t;
        p = Presets().preset[t];
        work.assign(Presets().bytes[t] / 2, 0);
        pos = 0;
        muteTicks = 10;
    }

    static int Sat(int v) { return std::clamp(v, -32768, 32767); }
    static int Mul(int a, int b) { return (a * b) >> 15; }
    // Endereço em unidades de 8 bytes (4 amostras), mais um deslocamento em amostras.
    int16_t& Mem(int reg, int samples = 0)
    {
        const int n = int(work.size());
        const int i = (int(pos) + reg * 4 + samples) % n;
        return work[size_t(i < 0 ? i + n : i)];
    }

    // Um passo a 24 kHz. As escritas são feitas na ordem do hardware.
    void Step(const int (&input)[2], int (&output)[2])
    {
        for (int c = 0; c < 2; c++) {
            const int x = Mul(p.vIn[c], input[c]);
            const int same = Mem(p.mSame[c], -1), diff = Mem(p.mDiff[c], -1);
            const int toSame = Sat(x + Mul(Mem(p.dSame[c]), p.vWall) - same);
            const int toDiff = Sat(x + Mul(Mem(p.dDiff[1 - c]), p.vWall) - diff);
            Mem(p.mSame[c]) = int16_t(Sat(Mul(toSame, p.vIir) + same));
            Mem(p.mDiff[c]) = int16_t(Sat(Mul(toDiff, p.vIir) + diff));
            int o = Sat(Mul(p.vComb1, Mem(p.mComb1[c])) + Mul(p.vComb2, Mem(p.mComb2[c])) + Mul(p.vComb3, Mem(p.mComb3[c])) + Mul(p.vComb4, Mem(p.mComb4[c])));
            const int a1 = Mem(int(p.mApf1[c]) - p.dApf1);
            o = Sat(o - Mul(p.vApf1, a1));
            Mem(p.mApf1[c]) = int16_t(o);
            o = Sat(Mul(o, p.vApf1) + a1);
            const int a2 = Mem(int(p.mApf2[c]) - p.dApf2);
            o = Sat(o - Mul(p.vApf2, a2));
            Mem(p.mApf2[c]) = int16_t(o);
            output[c] = Sat(Mul(o, p.vApf2) + a2);
        }
        if (++pos == work.size()) pos = 0;
    }

    static float Filter(const float* h)
    {
        float acc = 0;
        for (int i = 0; i < kFirTaps; i++) acc += h[i] * kFir[i];
        return acc / 32768.0f;
    }

    void Run(float inL, float inR, float& l, float& r)
    {
        if (type <= 0) return;
        const float x[2] = {inL, inR};
        for (int c = 0; c < 2; c++) in[c][at] = in[c][at + kFirTaps] = std::clamp(x[c], -32768.0f, 32767.0f);
        int out[2] = {0, 0};
        odd = !odd;
        if (odd) {
            const int s[2] = {Sat(int(std::lround(Filter(in[0] + at + 1)))), Sat(int(std::lround(Filter(in[1] + at + 1))))};
            Step(s, out);
        }
        for (int c = 0; c < 2; c++) wet[c][at] = wet[c][at + kFirTaps] = float(out[c]);
        if (muteTicks == 0) {
            // uma amostra em cada duas é zero: o ganho do filtro é dobrado
            l += Filter(wet[0] + at + 1) * 2.0f * depthL;
            r += Filter(wet[1] + at + 1) * 2.0f * depthR;
        }
        if (++at == kFirTaps) at = 0;
    }
} g_reverb;

// ---- áudio dos vídeos -----------------------------------------------------------------------------
// O jogo copia o som do vídeo para um anel na memória do IOP (DMA, src/port/iop.cpp) e o IOP o toca:
// PCM de 16 bits, 48 kHz, cada canal em blocos de `interleave` bytes um depois do outro (L, R, L, R...).
// A posição de leitura volta ao jogo (comando 0x40), que só escreve atrás dela.
struct MovieRing {
    const uint8_t* ring = nullptr;
    uint32_t capacity = 0, interleave = 0x400, channels = 2;
    bool playing = false;
    uint32_t chunk = 0;   // início do grupo de blocos em leitura (um por canal)
    uint32_t offset = 0;  // bytes já lidos do bloco de cada canal
    uint64_t samples = 0; // tocadas desde o começo
} g_movie;

int16_t MovieSample(uint32_t channel)
{
    const MovieRing& m = g_movie;
    const uint32_t at = (m.chunk + channel * m.interleave + m.offset) % m.capacity;
    return int16_t(m.ring[at] | (m.ring[(at + 1) % m.capacity] << 8));
}

void MixMovie(float& l, float& r)
{
    MovieRing& m = g_movie;
    if (!m.playing || !m.ring || m.capacity == 0) return;
    const int16_t left = MovieSample(0);
    const int16_t right = m.channels > 1 ? MovieSample(1) : left;
    l += left * g_userVol[PORT_VOLUME_VOICES];  // a trilha do vídeo vem misturada; o jogo a põe no canal das falas
    r += right * g_userVol[PORT_VOLUME_VOICES];
    m.offset += 2;
    m.samples++;
    if (m.offset >= m.interleave) {
        m.offset = 0;
        m.chunk = (m.chunk + m.interleave * m.channels) % m.capacity;
    }
}

// ---- saída -------------------------------------------------------------------------------------

int g_tickPhase = 0;
FILE* g_wav = nullptr;
uint32_t g_wavBytes = 0;

void TickAll()
{
    if (g_reverb.muteTicks > 0) g_reverb.muteTicks--;
    static int n = 0;
    if (g_trace && ++n % 480 == 0) {
        int sfx = 0, mus = 0, str = 0;
        float peak = 0;
        for (const Voice& v : g_voice) {
            if (!v.on) continue;
            (v.owner < 0 ? mus : v.fixedLevel ? str : sfx)++;
            peak = std::max(peak, std::max(std::abs(v.volL), std::abs(v.volR)) * v.env.level / 32767.0f);
        }
        std::fprintf(stderr, "[audio] %ds: vozes efeito %d música %d fluxo %d, maior ganho %.3f, sons %zu\n", n / 240, sfx, mus, str, peak, g_handlers.size());
        int ph[5] = {};
        for (const Voice& v : g_voice)
            if (v.on && v.owner < 0) ph[v.env.phase]++;
        std::fprintf(stderr, "[audio]   música por fase: ataque %d decaimento %d sustentação %d soltura %d\n", ph[1], ph[2], ph[3], ph[4]);
        for (const Voice& v : g_voice)
            if (v.on && v.owner < 0 && v.env.phase == Envelope::Release && n % 2400 == 0)
                std::fprintf(stderr, "[audio]   soltura: adsr %04X %04X nível %d vol %.3f/%.3f\n", v.tone.adsr1, v.tone.adsr2, v.env.level, v.volL, v.volR);
    }
    for (auto it = g_handlers.begin(); it != g_handlers.end();) {
        Handler& h = *it->second;
        const bool fadeDone = h.TickFade();
        if (fadeDone || h.Tick()) {
            if (fadeDone) h.Stop();
            if (g_trace) std::fprintf(stderr, "[audio] voz %d terminou\n", it->first);
            it = g_handlers.erase(it);
        } else {
            ++it;
        }
    }
}

void Render(int16_t* out, int frames)
{
    std::lock_guard<std::recursive_mutex> lock(g_mu);
    for (int i = 0; i < frames; i++) {
        if (g_tickPhase-- <= 0) {
            g_tickPhase = kSamplesPerTick - 1;
            TickAll();
        }
        float l = 0, r = 0, sendL = 0, sendR = 0;
        for (Voice& v : g_voice) {
            if ((!v.on && !(g_clear && v.tail > 0)) || v.paused) continue;
            const float s = g_clear ? g_clearFilter.Run(v.line + v.lineAt, v.counter, v.pitch) : Interpolate(v.hist, v.counter);
            float gain = 1.0f;
            if (!v.fixedLevel) {
                gain = float(v.env.level) / 32767.0f;
                v.env.Run();
                if (v.env.phase == Envelope::Off) v.on = false;
            }
            gain *= g_userVol[v.bus];
            l += s * gain * v.volL;
            r += s * gain * v.volR;
            if (!v.fixedLevel && (v.tone.flags & kToneReverb)) {
                sendL += s * gain * v.volL;
                sendR += s * gain * v.volR;
            }
            v.counter += std::min<uint32_t>(v.pitch, 0x3FFF);
            while (v.counter >= 0x1000 && (v.on || v.tail > 0)) {
                v.counter -= 0x1000;
                if (v.tail > 0) v.tail--;
                v.hist[0] = v.hist[1]; v.hist[1] = v.hist[2]; v.hist[2] = v.hist[3];
                v.hist[3] = NextSample(v);
                v.line[v.lineAt] = v.line[v.lineAt + kTaps] = v.hist[3];
                v.lineAt = (v.lineAt + 1) % kTaps;
            }
        }
        g_reverb.Run(sendL, sendR, l, r);
        MixMovie(l, r);
        l *= g_groupVol[kMasterGroup];
        r *= g_groupVol[kMasterGroup];
        if (g_clear) {
            l = SoftLimit(l);
            r = SoftLimit(r);
        }
        out[2 * i] = int16_t(std::clamp(l, -32768.0f, 32767.0f));
        out[2 * i + 1] = int16_t(std::clamp(r, -32768.0f, 32767.0f));
    }
    if (g_wav) {
        std::fwrite(out, 4, size_t(frames), g_wav);
        g_wavBytes += uint32_t(frames) * 4;
        const uint32_t riff = 36 + g_wavBytes;
        std::fseek(g_wav, 4, SEEK_SET); std::fwrite(&riff, 4, 1, g_wav);
        std::fseek(g_wav, 40, SEEK_SET); std::fwrite(&g_wavBytes, 4, 1, g_wav);
        std::fseek(g_wav, 0, SEEK_END);
        std::fflush(g_wav);
    }
}

void SDLCALL AudioCallback(void*, SDL_AudioStream* stream, int additional, int)
{
    static std::vector<int16_t> buf;
    const int frames = additional / 4;
    if (frames <= 0) return;
    buf.resize(size_t(frames) * 2);
    Render(buf.data(), frames);
    SDL_PutAudioStreamData(stream, buf.data(), frames * 4);
}

void EnsureOutput()
{
    static bool done = false;
    if (done) return;
    done = true;
    const char* off = std::getenv("SLY_AUDIO");
    if (off && *off == '0') return;
    if (const char* wav = std::getenv("SLY_AUDIO_WAV")) {
        g_wav = std::fopen(wav, "wb");
        if (g_wav) {
            const uint32_t hdr[11] = {0x46464952, 36, 0x45564157, 0x20746D66, 16, 0x00020001, kRate, kRate * 4, 0x00100004, 0x61746164, 0};
            std::fwrite(hdr, 4, 11, g_wav);
        }
    }
    if (!SDL_InitSubSystem(SDL_INIT_AUDIO)) {
        std::fprintf(stderr, "[audio] SDL sem áudio: %s\n", SDL_GetError());
        return;
    }
    SDL_AudioSpec spec{SDL_AUDIO_S16, 2, kRate};
    SDL_AudioStream* s = SDL_OpenAudioDeviceStream(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &spec, AudioCallback, nullptr);
    if (!s) {
        std::fprintf(stderr, "[audio] sem dispositivo de áudio: %s\n", SDL_GetError());
        return;
    }
    SDL_ResumeAudioStreamDevice(s);
    std::fprintf(stderr, "[audio] saída: %s, %d Hz\n", SDL_GetCurrentAudioDriver(), kRate);
}

Handler* Find(int32_t h)
{
    auto it = g_handlers.find(h);
    return it == g_handlers.end() ? nullptr : it->second.get();
}

}  // namespace

// ---- interface do IOP --------------------------------------------------------------------------

int32_t SndLoadBank(int32_t sector)
{
    std::lock_guard<std::recursive_mutex> lock(g_mu);
    std::vector<uint8_t> head;
    if (!PortDiscReadBytes(uint32_t(sector), 2048, head)) return 0;
    const uint32_t nchunks = Rd<uint32_t>(head.data() + 4);
    if (nchunks < 2 || nchunks > 3) return 0;
    uint32_t total = 0;
    for (uint32_t i = 0; i < nchunks; i++)
        total = std::max(total, Rd<uint32_t>(head.data() + 8 + 8 * i) + Rd<uint32_t>(head.data() + 12 + 8 * i));
    auto bank = std::make_shared<Bank>();
    bank->sector = sector;
    if (total > (64u << 20) || !PortDiscReadBytes(uint32_t(sector), total, bank->file)) return 0;
    uint8_t* f = bank->file.data();
    auto chunk = [&](uint32_t i, uint32_t& size) { size = Rd<uint32_t>(f + 12 + 8 * i); return f + Rd<uint32_t>(f + 8 + 8 * i); };
    bank->head = chunk(0, bank->headSize);
    bank->samples = chunk(1, bank->samplesSize);
    if (nchunks == 3) bank->midi = chunk(2, bank->midiSize);
    if (std::memcmp(bank->head, "SBv2", 4) == 0) bank->music = true;
    else if (std::memcmp(bank->head, "SBlk", 4) != 0) {
        std::fprintf(stderr, "[audio] banco no setor %d: formato desconhecido\n", sector);
        return 0;
    }
    const int32_t handle = g_nextBank++;
    g_banks[handle] = bank;
    EnsureOutput();
    if (g_trace) std::fprintf(stderr, "[audio] banco %d (%s) setor %d, %u bytes\n", handle, bank->music ? "música" : "efeitos", sector, total);
    return handle;
}

void SndUnloadBank(int32_t bank)
{
    std::lock_guard<std::recursive_mutex> lock(g_mu);
    for (auto it = g_handlers.begin(); it != g_handlers.end();) {
        auto b = g_banks.find(bank);
        if (b != g_banks.end() && it->second->bank == b->second) { it->second->Stop(); it = g_handlers.erase(it); }
        else ++it;
    }
    g_banks.erase(bank);
}

int32_t SndPlay(int32_t bankHandle, int32_t sound, int32_t volume, int32_t pan, int32_t pitchMod, int32_t pitchBend)
{
    std::lock_guard<std::recursive_mutex> lock(g_mu);
    auto b = g_banks.find(bankHandle);
    if (b == g_banks.end()) return 0;
    std::unique_ptr<Handler> h;
    SfxHandler* sfx = nullptr;
    if (b->second->music) {
        auto m = MakeMusic(b->second, sound);
        if (!m) return 0;
        h = std::move(m);
    } else {
        auto s = MakeSfx(b->second, sound);
        if (!s) return 0;
        sfx = s.get();
        h = std::move(s);
    }
    h->id = g_nextHandler++;
    h->appVol = volume;
    if (pan >= 0) h->appPan = pan;
    h->appPm = pitchMod;
    h->appPb = pitchBend;
    const int32_t id = h->id;
    Handler* raw = h.get();
    g_handlers[id] = std::move(h);
    if (sfx) sfx->Begin();
    else static_cast<MusicHandler*>(raw)->StartSegment(0);
    if (g_trace) std::fprintf(stderr, "[audio] voz %d: banco %d som %d vol %d pan %d\n", id, bankHandle, sound, volume, pan);
    return id;
}

int32_t SndPlayStream(int32_t sector, int32_t volume, int32_t pan, int32_t group)
{
    std::lock_guard<std::recursive_mutex> lock(g_mu);
    std::vector<uint8_t> head;
    if (!PortDiscReadBytes(uint32_t(sector), 2048, head) || std::memcmp(head.data(), "VAGp", 4) != 0) return 0;
    auto be32 = [&](int o) { return uint32_t(head[o]) << 24 | uint32_t(head[o + 1]) << 16 | uint32_t(head[o + 2]) << 8 | head[o + 3]; };
    const uint32_t size = be32(12), rate = be32(16);
    auto data = std::make_shared<std::vector<uint8_t>>();
    if (size == 0 || size > (32u << 20) || !PortDiscReadBytes(uint32_t(sector), 0x30 + size, *data)) return 0;
    auto h = std::make_unique<StreamHandler>();
    h->id = g_nextHandler++;
    h->data = data;
    h->sector = sector;
    h->rate = rate;
    h->appVol = volume;
    h->appPan = pan;
    h->group = group;
    Voice* v = AllocVoice(127);
    if (!v) return 0;
    *v = Voice{};
    v->on = true;
    v->fixedLevel = true;
    v->keep = data;
    v->data = data->data() + 0x30;
    v->size = size;
    v->owner = h->id;
    v->prio = 127;
    v->age = ++g_age;
    v->pitch = uint16_t(std::min<uint32_t>(0x3FFF, rate * 4096u / kRate));
    const int32_t id = h->id;
    g_handlers[id] = std::move(h);
    g_handlers[id]->Refresh();
    if (g_trace) std::fprintf(stderr, "[audio] fluxo %d: setor %d, %u bytes a %u Hz\n", id, sector, size, rate);
    return id;
}

void SndStop(int32_t voice)
{
    std::lock_guard<std::recursive_mutex> lock(g_mu);
    auto it = g_handlers.find(voice);
    if (it == g_handlers.end()) return;
    it->second->Stop();
    g_handlers.erase(it);
}

void SndStopAll()
{
    std::lock_guard<std::recursive_mutex> lock(g_mu);
    for (auto& [id, h] : g_handlers) h->Stop();
    g_handlers.clear();
}

void SndPause(int32_t voice, bool paused)
{
    std::lock_guard<std::recursive_mutex> lock(g_mu);
    Handler* h = Find(voice);
    if (!h) return;
    h->SetPaused(paused);
    for (Voice& v : g_voice)
        if (v.on && (v.owner == voice || (v.owner < 0 && (-v.owner - 1) / 64 == voice))) v.paused = paused;
}

bool SndBusy(int32_t voice)
{
    std::lock_guard<std::recursive_mutex> lock(g_mu);
    return Find(voice) != nullptr;
}

bool SndLoops(int32_t bankHandle, int32_t sound)
{
    std::lock_guard<std::recursive_mutex> lock(g_mu);
    auto b = g_banks.find(bankHandle);
    if (b == g_banks.end()) return false;
    if (b->second->music) return true;
    const uint8_t* h = b->second->head;
    if (sound < 0 || sound >= Rd<int16_t>(h + 0x16)) return false;
    return Rd<uint16_t>(h + Rd<uint32_t>(h + 0x1C) + sound * 12 + 6) & 1;
}

void SndSetVolPan(int32_t voice, int32_t volume, int32_t pan)
{
    std::lock_guard<std::recursive_mutex> lock(g_mu);
    Handler* h = Find(voice);
    if (!h) return;
    h->SetVolPan(volume, pan);
}

int32_t SndBasePitch(int32_t bankHandle, int32_t)
{
    std::lock_guard<std::recursive_mutex> lock(g_mu);
    auto b = g_banks.find(bankHandle);
    return b != g_banks.end() && !b->second->music ? kBasePitch : 0;
}

void SndSetPitch(int32_t voice, int32_t pitch)
{
    std::lock_guard<std::recursive_mutex> lock(g_mu);
    Handler* h = Find(voice);
    if (!h) return;
    // O driver guarda nota (8 bits com sinal) e fração separadas.
    h->notePm = int8_t(pitch / 128) * 128 + pitch % 128 - kBasePitch;
    h->Refresh();
}

void SndFadeOut(int32_t voice, int32_t ticks)
{
    std::lock_guard<std::recursive_mutex> lock(g_mu);
    Handler* h = Find(voice);
    if (!h) return;
    if (ticks <= 0) { SndStop(voice); return; }
    h->fadeTotal = h->fadeTicks = ticks;
    h->fadeFrom = h->appVol;
}

void SndSetParam(int32_t voice, int32_t index, int32_t value)
{
    std::lock_guard<std::recursive_mutex> lock(g_mu);
    if (Handler* h = Find(voice)) h->SetParam(index, value);
}

int32_t SndGetParam(int32_t voice, int32_t index)
{
    std::lock_guard<std::recursive_mutex> lock(g_mu);
    Handler* h = Find(voice);
    return h ? h->GetParam(index) : 0;
}

void SndSetGroupVolume(int32_t group, int32_t volume)
{
    std::lock_guard<std::recursive_mutex> lock(g_mu);
    if (group < 0 || group >= 16) return;
    g_groupVol[group] = std::clamp(volume, 0, 0x400) / 1024.0f;
    if (g_trace) std::fprintf(stderr, "[audio] grupo %d: volume %d\n", group, volume);
    for (auto& [id, h] : g_handlers) h->Refresh();
}

void SndSetUserVolume(int kind, float gain)
{
    std::lock_guard<std::recursive_mutex> lock(g_mu);
    if (kind >= 0 && kind < PORT_VOLUME_COUNT) g_userVol[kind] = std::clamp(gain, 0.0f, 1.0f);
}

void SndSetClear(bool on)
{
    std::lock_guard<std::recursive_mutex> lock(g_mu);
    if (!*g_interp) g_clear = on;
}

void SndSetExcite(int32_t value)
{
    std::lock_guard<std::recursive_mutex> lock(g_mu);
    if (g_trace && value != g_excite) std::fprintf(stderr, "[audio] excite %d\n", value);
    g_excite = value;
}

void SndRender(int16_t* out, int frames) { Render(out, frames); }

void SndSetReverb(int32_t type)
{
    std::lock_guard<std::recursive_mutex> lock(g_mu);
    if (type != g_reverb.type) g_reverb.Configure(type);
    if (g_trace) std::fprintf(stderr, "[audio] reverb tipo %d\n", type);
}

void SndSetReverbDepth(int32_t left, int32_t right)
{
    std::lock_guard<std::recursive_mutex> lock(g_mu);
    g_reverb.depthL = std::clamp(left, 0, 0x7FFF) / 32767.0f;
    g_reverb.depthR = std::clamp(right, 0, 0x7FFF) / 32767.0f;
}

void SndMovieStart(const uint8_t* ring, uint32_t capacity, uint32_t interleave, uint32_t channels)
{
    std::lock_guard<std::recursive_mutex> lock(g_mu);
    g_movie = MovieRing{};
    g_movie.ring = ring;
    g_movie.capacity = capacity;
    g_movie.interleave = interleave ? interleave : 0x400;
    g_movie.channels = std::clamp<uint32_t>(channels, 1, 2);
    g_movie.playing = ring && capacity >= g_movie.interleave * g_movie.channels;
    if (g_movie.playing) EnsureOutput();
    if (g_trace) std::fprintf(stderr, "[audio] vídeo: anel de %u bytes, blocos de %u, %u canais\n", capacity, interleave, channels);
}

void SndMovieStop()
{
    std::lock_guard<std::recursive_mutex> lock(g_mu);
    g_movie.playing = false;
}

uint32_t SndMoviePosition()
{
    std::lock_guard<std::recursive_mutex> lock(g_mu);
    return g_movie.playing ? g_movie.chunk : 0;
}

double SndMovieSeconds()
{
    std::lock_guard<std::recursive_mutex> lock(g_mu);
    return g_movie.samples / 48000.0;
}

bool SndStreamPosition(int32_t* sector, double* seconds)
{
    std::lock_guard<std::recursive_mutex> lock(g_mu);
    const StreamHandler* last = nullptr;
    for (const Voice& v : g_voice) {
        if (!v.on || !v.fixedLevel) continue;
        const auto it = g_handlers.find(v.owner);
        const auto* h = it == g_handlers.end() ? nullptr : dynamic_cast<const StreamHandler*>(it->second.get());
        if (!h || h->rate == 0 || (last && last->id > h->id)) continue;
        last = h;
        *sector = h->sector;
        *seconds = std::max(0.0, (v.addr / 16 * 28.0 - 28 + v.blockPos) / h->rate);
    }
    return last != nullptr;
}

int SndActiveVoices()
{
    std::lock_guard<std::recursive_mutex> lock(g_mu);
    int n = 0;
    for (const Voice& v : g_voice) n += v.on;
    return n;
}

void SndSetMono(bool mono)
{
    std::lock_guard<std::recursive_mutex> lock(g_mu);
    g_mono = mono;
    for (auto& [id, h] : g_handlers) h->Refresh();
}
