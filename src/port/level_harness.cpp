// SlyCooperDefinitive — banco de testes de carga de fases (diagnóstico, não faz parte do jogo).
//
// SLY_LEVEL=n   : depois que o primeiro mundo roda 60 quadros, pede a fase n da tabela do jogo
//                 (g_levelInfos) com a mesma função que o jogo usa (QueueWorldLoad).
// SLY_LEVEL=all : percorre as 46 entradas: pede uma, espera a carga terminar e 120 quadros rodarem,
//                 imprime uma linha e pede a próxima; no fim imprime o resumo e encerra (código 0 se
//                 todas carregaram).
// O pedido é feito num tratador de VBLANK, que roda na thread do jogo entre quadros (o mesmo lugar
// de onde o jogo aceita o pedido: RunMainLoop o atende no começo do laço).
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include <chrono>
#include <string>

#include "port_cdvd.h"
#include "port_input_script.h"
#include "port_mouse.h"
#include "port_pad.h"
#include "port_host.h"
#include "port_stats.h"

struct WorldLoadRequest;
struct IdentityKey;
struct KeyRecord;
void QueueMovieByIndex(int movie);       // movie_player.cpp
void StartStreamVoice(KeyRecord* self);  // sound_system.cpp
void QueueWorldLoad(WorldLoadRequest* self, IdentityKey* key, int arrivalKeyA, int arrivalKeyB, int flags);

extern WorldLoadRequest g_worldLoadRequest;      // camera_zone.cpp (o primeiro campo é o estado)
extern const unsigned char g_levelInfos[];       // global_tables.cpp: 46 LevelInfo de 0x2C bytes
extern "C" int g_frameCount;
struct PadRecord;
extern PadRecord g_padRecord;                    // pad_input.cpp
struct PauseMenu;
extern PauseMenu g_pauseMenuElement;             // screen_element.h: want[3] em +0x268
extern "C" void* g_currentWorld;
extern void* g_player;                           // player.cpp (Player*): worldPos em +0x140
struct GameProgress;
extern GameProgress* g_saveData;                 // game_progress.cpp
struct World;
int GatherObjectsOfClass(World* world, unsigned flags, int id, void* scope, int max, void* found);  // object_finder.h
int GetLevelRecordFlags(int id);                 // game_progress.cpp: LEVEL_FLAG_* da fase
struct BaseObject;
struct ScriptScope;
struct ScriptValue;
struct EntryPool;
extern EntryPool g_functionRecordPool;  // value.cpp: as funções dos roteiros
int LookupScriptVariable(ScriptScope* scope, int key, int parents, ScriptValue* out);  // script_machine.cpp
struct TreasureKey;
void* GetActiveSwitchedCollider();              // switched_collider.cpp: o objeto sob controle
void SetTreasureKeyState(TreasureKey* self, int state);  // pickup.cpp: 1 = coletada (liga LEVEL_FLAG_KEY)
extern "C" int AddInterruptHandler(int cause, void (*fn)(void), int next);

// Estado do fluxo da fase ao fim de LoadWorld (chamado por camera_zone.cpp, patch de diagnóstico).
// Campos de BufferedStream (sly1-decomp include/buffered_stream.h): 0x10 totalSize, 0x14 bytesToRead,
// 0x1C remaining, 0x24 nextCount.
struct WorldStreamEnd {
    int totalSize, bytesToRead, remaining, nextCount;
    bool seen;
};
static WorldStreamEnd g_streamEnd;

struct BufferedStream;
void PortNoteWorldStreamEnd(const BufferedStream* stream)
{
    const auto* b = reinterpret_cast<const unsigned char*>(stream);
    std::memcpy(&g_streamEnd.totalSize, b + 0x10, 4);
    std::memcpy(&g_streamEnd.bytesToRead, b + 0x14, 4);
    std::memcpy(&g_streamEnd.remaining, b + 0x1C, 4);
    std::memcpy(&g_streamEnd.nextCount, b + 0x24, 4);
    g_streamEnd.seen = true;
}

namespace {

constexpr int kLevelCount = 46;
constexpr int kLevelInfoSize = 0x2C;
constexpr int kLevelIdOffset = 0x20;
constexpr int kCauseVblank = 2;
constexpr int kSettleFrames = 60;
constexpr int kRunFrames = 120;

enum class Phase { WaitFirstWorld, Loading, Running, Done };

struct Harness {
    bool all = false;
    int target = -1;           // próxima entrada a pedir
    Phase phase = Phase::WaitFirstWorld;
    int markFrame = 0;
    unsigned markSectors = 0;
    int loaded = 0;
    int readToEnd = 0;  // fases cujo fluxo terminou na faixa do DISC.md
    std::chrono::steady_clock::time_point runStart;
    int slow = 0;       // fases abaixo de 58 q/s
} g_h;

int LoadState() { return *reinterpret_cast<const int*>(&g_worldLoadRequest); }

void Request(int index)
{
    auto* key = reinterpret_cast<IdentityKey*>(const_cast<unsigned char*>(g_levelInfos + index * kLevelInfoSize));
    QueueWorldLoad(&g_worldLoadRequest, key, -1, -1, 0);
    g_h.phase = Phase::Loading;
    g_h.markSectors = PortDiscSectorsRead();
    g_h.markFrame = g_frameCount;
}

void OnVblank()
{
    switch (g_h.phase) {
    case Phase::WaitFirstWorld:
        if (g_currentWorld && LoadState() == 0) {
            if (!g_h.markFrame) g_h.markFrame = g_frameCount;
            if (g_frameCount - g_h.markFrame >= kSettleFrames) Request(g_h.target);
        }
        return;
    case Phase::Loading:
        if (LoadState() == 0 && g_currentWorld) {
            int id;
            std::memcpy(&id, g_levelInfos + g_h.target * kLevelInfoSize + kLevelIdOffset, 4);
            // DISC.md: os objetos e as texturas são lidos até o fim; sobram de 26 a 747 bytes nunca
            // lidos. Aqui: bytes não entregues ao leitor + os do buffer não consumidos.
            const WorldStreamEnd e = g_streamEnd;
            const int unread = e.seen ? e.bytesToRead + (e.remaining > 0 ? e.remaining : 0) : -1;
            const bool ok = e.seen && unread >= 26 && unread <= 747;
            std::fprintf(stderr, "[fase] %2d id 0x%04X carregada: %u setores lidos, %d quadros até concluir; "
                         "fluxo %d bytes, %d sem ler (%s)\n",
                         g_h.target, id, PortDiscSectorsRead() - g_h.markSectors, g_frameCount - g_h.markFrame,
                         e.totalSize, unread, ok ? "ok" : "FORA da faixa 26..747 do DISC.md");
            if (ok) g_h.readToEnd++;
            g_streamEnd = WorldStreamEnd{};
            g_h.loaded++;
            g_h.phase = Phase::Running;
            g_h.markFrame = g_frameCount;
            g_h.runStart = std::chrono::steady_clock::now();
        }
        return;
    case Phase::Running:
        if (g_frameCount - g_h.markFrame < kRunFrames) return;
        {
            const double secs = std::chrono::duration<double>(std::chrono::steady_clock::now() - g_h.runStart).count();
            const double fps = secs > 0 ? (g_frameCount - g_h.markFrame) / secs : 0;
            if (fps < 58.0) g_h.slow++;
            std::fprintf(stderr, "[fase] %2d: %.1f quadros/s nos %d quadros seguintes%s\n", g_h.target, fps, kRunFrames,
                         fps < 58.0 ? " (LENTA)" : "");
        }
        if (g_h.all && g_h.target + 1 < kLevelCount) {
            Request(++g_h.target);
            return;
        }
        g_h.phase = Phase::Done;
        std::fprintf(stderr, "[fase] concluído: %d de %d fases carregaram e rodaram %d quadros cada; "
                     "%d leram o arquivo até a faixa final do DISC.md; %d abaixo de 58 q/s\n", g_h.loaded,
                     g_h.all ? kLevelCount : 1, kRunFrames, g_h.readToEnd, g_h.slow);
        if (g_h.all) PortExit(g_h.loaded == kLevelCount && g_h.readToEnd == kLevelCount ? 0 : 1);
        return;
    case Phase::Done:
        return;
    }
}

}  // namespace

// --- Roteiro de entradas (SLY_INPUT) e observador de cargas de mundo -----------------------------
namespace {

bool g_inputActive = false;
int g_inputStartFrame = 0;
int g_lastLoadState = 0;
unsigned g_loadStartSectors = 0;
int g_loadStartFrame = 0;
int g_loads = 0;

// A entrada de g_levelInfos com a chave da fase carregada por último (g_worldLoadRequest.current,
// +0x14), comparada pelas palavras 2 e 6 como SameIdentityKey; -1 se nenhuma.
int CurrentLevelIndex()
{
    const auto* req = reinterpret_cast<const unsigned char*>(&g_worldLoadRequest);
    unsigned cur[8];
    std::memcpy(cur, req + 0x14, sizeof cur);
    for (int i = 0; i < kLevelCount; i++) {
        unsigned k[8];
        std::memcpy(k, g_levelInfos + i * kLevelInfoSize, sizeof k);
        if (((k[2] ^ k[6]) ^ (cur[2] ^ cur[6])) == 0) return i;
    }
    return -1;
}

int LevelId(int index)
{
    int id = -1;
    if (index >= 0) std::memcpy(&id, g_levelInfos + index * kLevelInfoSize + kLevelIdOffset, 4);
    return id;
}

// Páginas do menu que cada camada pede (PauseMenuPage de pause_menu_page.h, -1 = nenhuma).
int g_lastWant[3] = {-2, -2, -2};

int g_lastMenu[4] = {-2, -2, -2, -2};

// PauseMenu (screen_element.h): 0x250 modo (0 escondido, 1 entrando, 2 mostrado, 3 saindo), 0x254 desde
// quando, 0x260 página na tela, 0x264 cursor, 0x274 fila.
void WatchMenuPages()
{
    const auto* m = reinterpret_cast<const unsigned char*>(&g_pauseMenuElement);
    int want[3], cur[4];
    std::memcpy(want, m + 0x268, sizeof want);
    std::memcpy(&cur[0], m + 0x260, 4);
    std::memcpy(&cur[1], m + 0x250, 4);
    std::memcpy(&cur[2], m + 0x274, 4);
    std::memcpy(&cur[3], m + 0x264, 4);
    if (std::memcmp(want, g_lastWant, sizeof want) == 0 && std::memcmp(cur, g_lastMenu, sizeof cur) == 0) return;
    std::memcpy(g_lastWant, want, sizeof want);
    std::memcpy(g_lastMenu, cur, sizeof cur);
    float since;
    std::memcpy(&since, m + 0x254, 4);
    std::fprintf(stderr, "[menu] quadro %d: pedidas menu=%d cartão=%d disco=%d | na tela %d, modo %d desde %.2f s, "
                 "fila %d, cursor %d\n", g_frameCount, want[0], want[1], want[2], cur[0], cur[1], since, cur[2], cur[3]);
}

// SLY_POS_LOG=n: a cada n quadros, a posição do jogador no mundo (worldPos, +0x140) e a fase atual.
void LogPlayerPosition()
{
    static const int every = [] { const char* v = std::getenv("SLY_POS_LOG"); return v ? std::atoi(v) : 0; }();
    if (every <= 0 || g_frameCount % every) return;
    void* who = GetActiveSwitchedCollider();
    if (!who) who = g_player;
    if (!who) return;
    float p[3];
    std::memcpy(p, static_cast<const unsigned char*>(who) + 0x140, sizeof p);
    std::fprintf(stderr, "[pos] quadro %d: %.0f %.0f %.0f (entrada %d)\n", g_frameCount, p[0], p[1], p[2], CurrentLevelIndex());
    // SLY_POS_DETAIL=1: também a velocidade (+0x150) e o PlayerState (+0x2220) com as palavras seguintes.
    static const bool detail = std::getenv("SLY_POS_DETAIL") != nullptr;
    if (detail) {
        float v[3];
        int st[4];
        std::memcpy(v, static_cast<const unsigned char*>(who) + 0x150, sizeof v);
        std::memcpy(st, static_cast<const unsigned char*>(who) + 0x2220, sizeof st);
        std::fprintf(stderr, "[vel] quadro %d: %.1f %.1f %.1f estado %d %d %d %d\n", g_frameCount, v[0], v[1], v[2], st[0],
                     st[1], st[2], st[3]);
    }
}

// SLY_GOTO=quadro:classe[:n[:altura]],... (diagnóstico): no quadro, o jogador vai para o n-ésimo objeto (0 se
// omitido) da classe (hex) no mundo atual, pelo método de posição do próprio jogo (vtable +0x84,
// setPosition, com o worldPos do objeto, +0x140).
void ApplyGoto()
{
    static const char* spec = std::getenv("SLY_GOTO");
    static int lastFrame = -1;
    // Quem está sob controle: o Sly ou, nos minijogos, o veículo ou a torre.
    void* who = GetActiveSwitchedCollider();
    if (!who) who = g_player;
    if (!spec || !who || !g_currentWorld || g_frameCount == lastFrame) return;
    lastFrame = g_frameCount;  // o mesmo quadro pode ver dois VBLANKs
    for (const char* p = spec; *p;) {
        int frame = 0, n = 0;
        unsigned cls = 0;
        int used = 0;
        if (std::sscanf(p, "%d:%x%n", &frame, &cls, &used) < 2) return;
        p += used;
        static const float dzAll = [] { const char* v = std::getenv("SLY_GOTO_DZ"); return v ? float(std::atof(v)) : 0.0f; }();
        float dz = dzAll;
        if (*p == ':') { p++; n = std::atoi(p); while (*p && *p != ',' && *p != ':') p++; }
        if (*p == ':') { p++; dz = float(std::atof(p)); while (*p && *p != ',') p++; }
        if (*p == ',') p++;
        if (frame != g_frameCount) continue;
        void* found[256];
        const int count = GatherObjectsOfClass(static_cast<World*>(g_currentWorld), 0x05 | 0x200, int(cls), nullptr, 256, found);
        if (n >= count || n >= 256) {
            std::fprintf(stderr, "[goto] quadro %d: classe 0x%X tem %d objetos (pedido %d)\n", frame, cls, count, n);
            continue;
        }
        float target[4];
        std::memcpy(target, static_cast<const unsigned char*>(found[n]) + 0x140, sizeof target);
        target[2] += dz;  // SLY_GOTO_DZ ou o 4º campo: solta acima do alvo (z é o vertical), para entrar nele caindo
        using SetPosition = void (*)(void* self, const float* pos);
        void** vtable = *static_cast<void***>(who);
        reinterpret_cast<SetPosition>(vtable[0x84 / 4])(who, target);
        std::fprintf(stderr, "[goto] quadro %d: jogador (classe 0x%X) para o objeto %d de %d da classe 0x%X em %.0f %.0f %.0f\n", frame,
                     (*static_cast<int**>(who))[1], n,
                     count, cls, target[0], target[1], target[2]);
    }
}

// SLY_COLLECT_KEY=quadro (diagnóstico): no quadro, a chave da fase (classe 0x59) passa a coletada pela
// função do próprio jogo, como quando o jogador a toca. Roda na thread do jogo (PortGameThreadTick): a
// coleta toca som e espera semáforos, o que um tratador de interrupção não pode.
void ApplyCollectKey()
{
    static const int at = [] { const char* v = std::getenv("SLY_COLLECT_KEY"); return v ? std::atoi(v) : -1; }();
    static bool done = false;
    if (done || at < 0 || g_frameCount < at || !g_currentWorld) return;
    done = true;
    void* found[8];
    const int n = GatherObjectsOfClass(static_cast<World*>(g_currentWorld), 0x05 | 0x200, 0x59, nullptr, 8, found);
    if (n <= 0) {
        std::fprintf(stderr, "[chave] quadro %d: a fase não tem chave\n", g_frameCount);
        return;
    }
    SetTreasureKeyState(static_cast<TreasureKey*>(found[0]), 1);
    std::fprintf(stderr, "[chave] quadro %d: chave marcada como coletada\n", g_frameCount);
}

// Flags da fase atual (visitada 1, chave 2, cofre 4, corrida 8) a cada mudança.
void LogProgress()
{
    static int lastId = -2, lastFlags = -1;
    const int id = LevelId(CurrentLevelIndex());
    if (id < 0) return;
    const int flags = GetLevelRecordFlags(id);
    if (id == lastId && flags == lastFlags) return;
    std::fprintf(stderr, "[progresso] quadro %d: fase id 0x%04X, flags 0x%X%s%s%s%s\n", g_frameCount, id, flags,
                 flags & 1 ? " visitada" : "", flags & 2 ? " chave" : "", flags & 4 ? " cofre" : "", flags & 8 ? " corrida" : "");
    lastId = id;
    lastFlags = flags;
}

// SLY_OBJECTS=quadro:classe[-classe],... (diagnóstico, classes em hex): no quadro, lista os objetos vivos dessas
// classes: id e posição. GatherObjectsOfClass inclui as subclasses; aqui só a classe exata.
void ListObjects()
{
    static const char* spec = std::getenv("SLY_OBJECTS");
    static int lastFrame = -1;
    if (!spec || !g_currentWorld || g_frameCount == lastFrame) return;
    lastFrame = g_frameCount;
    for (const char* p = spec; *p;) {
        int frame = 0, used = 0;
        unsigned lo = 0, hi = 0;
        if (std::sscanf(p, "%d:%x%n", &frame, &lo, &used) < 2) return;
        p += used;
        hi = lo;
        if (*p == '-') { p++; char* end; hi = unsigned(std::strtoul(p, &end, 16)); p = end; }
        if (*p == ',') p++;
        if (frame != g_frameCount) continue;
        for (unsigned cls = lo; cls <= hi; cls++) {
            static void* found[1024];
            const int n = GatherObjectsOfClass(static_cast<World*>(g_currentWorld), 0x05 | 0x300, int(cls), nullptr, 1024, found);
            for (int i = 0, k = 0; i < n && i < 1024; i++) {
                const auto* o = static_cast<const unsigned char*>(found[i]);
                const int* desc = *reinterpret_cast<int* const*>(o);
                if (desc[1] != int(cls)) continue;
                float at[3];
                std::memcpy(at, o + 0x140, sizeof at);
                std::fprintf(stderr, "[lista] quadro %d: classe 0x%X nº %d (busca %d) id %d em %.0f %.0f %.0f", frame, cls, k++, i,
                             reinterpret_cast<const int*>(o)[2], at[0], at[1], at[2]);
                const auto word = [o](int at) { return *reinterpret_cast<const int*>(o + at); };
                if (cls == 0x29) {  // TriggerVolume::zone (+0x5C0): modo, sequência que dispara e clipes de cada lado
                    std::fprintf(stderr, " modo %d sequência %d", word(0x6EC), word(0x700));
                    for (int side : {0x60C, 0x694})
                        for (int c = 0; c < word(side) && c < 16; c++)
                            std::fprintf(stderr, " %s%d", side == 0x60C ? "clipe+" : "clipe-", reinterpret_cast<const int*>(word(side + 4 + 4 * c))[2]);
                }
                if (cls == 0x65)  // StepSequence: estado, se já foi vista e se começa sozinha
                    std::fprintf(stderr, " estado %d vista %d pendente %d", word(0x2D4), word(0x304) ? *reinterpret_cast<const int*>(word(0x304)) : -1, word(0x324));
                if (cls == 0x83)  // Animation: duração, em quem toca, se começa sozinha, tocadores
                    std::fprintf(stderr, " duração %.2f alvo %d sozinha %d tocadores %d", double(*reinterpret_cast<const float*>(o + 0x34)), word(0x40), word(0x48), word(0x6C) != 0);
                static const char* wanted = std::getenv("SLY_OBJECTS_WORD");  // onde o objeto guarda este número (um id)
                if (wanted)
                    for (int at4 = 0x34; at4 < desc[3]; at4 += 4)
                        if (word(at4) == std::atoi(wanted)) std::fprintf(stderr, " <guarda em +0x%X>", at4);
                for (const int* up = reinterpret_cast<const int*>(word(0x18)); up; up = reinterpret_cast<const int*>(up[6]))
                    std::fprintf(stderr, "%s%X:%d", up == reinterpret_cast<const int*>(word(0x18)) ? " em " : "/", reinterpret_cast<const int*>(up[0])[1], up[2]);
                std::fputc('\n', stderr);
            }
        }
    }
}

// SLY_SCRIPTS=quadro (diagnóstico): no quadro, os tratadores de evento dos objetos vivos, como listas: s = símbolo ou
// propriedade, b = função interna, f = formas especiais. Só para investigar em casa: é conteúdo do jogo, não publicar.
struct RawValue { int tag; union { int i; float f; const int* p; }; };  // ScriptValue; o nó tem mais uma palavra: o próximo
void PrintScriptValue(const RawValue& v, int depth, std::string& out)
{
    char b[48] = "";
    switch (v.tag) {
    case 0x14: std::snprintf(b, sizeof b, "%d", v.i); break;
    case 0x15: std::snprintf(b, sizeof b, "%g", double(v.f)); break;
    case 0x1B: std::snprintf(b, sizeof b, v.i ? "sim" : "não"); break;
    case 0x1C: std::snprintf(b, sizeof b, "s%d", v.i); break;
    case 0x1D: std::snprintf(b, sizeof b, "b%d", v.i); break;
    case 0x1E:
        out += "(";
        for (const int* n = v.p; n && depth < 40; n = reinterpret_cast<const int*>(n[2])) {
            RawValue c;
            std::memcpy(&c, n, 8);
            PrintScriptValue(c, depth + 1, out);
            if (n[2]) out += " ";
        }
        out += ")";
        return;
    default: std::snprintf(b, sizeof b, v.tag < 0x14 ? "f%d" : "?%d", v.tag);
    }
    out += b;
}
std::string FunctionText(const int* record)  // ScriptFunctionRecord: +4 parâmetros, +0x10 corpo
{
    std::string text;
    RawValue params{0x1E, {record[1]}}, body{0x1E, {record[4]}};
    PrintScriptValue(params, 0, text);
    text += " ";
    PrintScriptValue(body, 0, text);
    return text;
}
void DumpScripts()
{
    static const int at = [] { const char* v = std::getenv("SLY_SCRIPTS"); return v ? std::atoi(v) : -1; }();
    static bool done = false;
    if (done || at < 0 || g_frameCount < at || !g_currentWorld) return;
    done = true;
    for (int cls = 1; cls < 0x92; cls++) {
        static void* found[2048];
        const int n = GatherObjectsOfClass(static_cast<World*>(g_currentWorld), 0x05 | 0x300, cls, nullptr, 2048, found);
        for (int i = 0; i < n && i < 2048; i++) {
            const int* o = static_cast<const int*>(found[i]);
            if (reinterpret_cast<const int*>(o[0])[1] != cls || !o[11]) continue;
            for (int key = 0; key < 49; key++) {
                RawValue h{-1, {0}};
                if (!LookupScriptVariable(reinterpret_cast<ScriptScope*>(o[11]), key, 0, reinterpret_cast<ScriptValue*>(&h)) || h.tag != 0x1F) continue;
                std::fprintf(stderr, "[roteiro] classe 0x%X nº %d id %d evento %d: %s\n", cls, i, o[2], key, FunctionText(h.p).c_str());
            }
        }
    }
    // Todas as funções, com o endereço do escopo onde foram definidas. EntryPool: +0x10 a primeira viva; cada
    // entrada tem 8 bytes de cabeçalho (próxima, estado).
    for (const int* e = reinterpret_cast<const int* const*>(&g_functionRecordPool)[4]; e; e = reinterpret_cast<const int*>(e[0]))
        std::fprintf(stderr, "[função] escopo %X: %s\n", e[2], FunctionText(e + 2).c_str());
}

// Com SLY_GOTO: estado das chaves (classe 0x59, +0x2D0: 0 parada, 1 coletada, 2 sumida) e das saídas
// (classe 0x7D, +0x2E4: 0 começou dentro, 1 saiu, 3 armada, 4 anunciando, 5 saindo) a cada mudança.
void LogObjectStates()
{
    if ((!std::getenv("SLY_GOTO") && !std::getenv("SLY_COLLECT_KEY")) || !g_currentWorld) return;
    static std::string last;
    std::string now;
    char buf[32];
    const struct { unsigned cls, off; const char* name; } kinds[] = {{0x59, 0x2D0, "chave"}, {0x7D, 0x2E4, "saída"}};
    for (const auto& k : kinds) {
        void* found[64];
        const int n = GatherObjectsOfClass(static_cast<World*>(g_currentWorld), 0x05 | 0x200, int(k.cls), nullptr, 64, found);
        for (int i = 0; i < n && i < 64; i++) {
            int st;
            std::memcpy(&st, static_cast<const unsigned char*>(found[i]) + k.off, 4);
            std::snprintf(buf, sizeof buf, " %s%d=%d", k.name, i, st);
            now += buf;
            if (k.cls == 0x59) {  // Pickup::collectible (+0x340): só então o toque a coleta
                std::memcpy(&st, static_cast<const unsigned char*>(found[i]) + 0x340, 4);
                now += st ? "(tocável)" : "(presa)";
            }
        }
    }
    if (now == last) return;
    std::fprintf(stderr, "[objetos] quadro %d:%s\n", g_frameCount, now.c_str());
    last = now;
}

void OnVblankInput()
{
    LogPlayerPosition();
    LogProgress();
    LogObjectStates();
    ListObjects();
    DumpScripts();
    WatchMenuPages();
    const int state = LoadState();
    if (state != 0 && g_lastLoadState == 0) {
        g_loadStartSectors = PortDiscSectorsRead();
        g_loadStartFrame = g_frameCount;
    } else if (state == 0 && g_lastLoadState != 0) {
        const int index = CurrentLevelIndex();
        g_loads++;
        std::fprintf(stderr, "[mundo] quadro %d: carga concluída, entrada %d (id 0x%04X), %u setores, %d quadros\n",
                     g_frameCount, index, LevelId(index), PortDiscSectorsRead() - g_loadStartSectors,
                     g_frameCount - g_loadStartFrame);
    }
    g_lastLoadState = state;
    // SLY_PLAY_MOVIE=n: põe o vídeo n na fila; SLY_PLAY_VOICE=setor: toca a fala do disco. Ambos no quadro 150 da fase.
    static int playAt = -1;
    if (g_currentWorld && playAt < 0) playAt = g_frameCount + 150;
    if (playAt > 0 && g_frameCount >= playAt) {
        playAt = 0;
        if (const char* m = std::getenv("SLY_PLAY_MOVIE")) QueueMovieByIndex(std::atoi(m));
        if (const char* v = std::getenv("SLY_PLAY_VOICE")) {
            static int key[8] = {};
            key[0] = std::atoi(v);
            key[1] = 1;
            StartStreamVoice(reinterpret_cast<KeyRecord*>(key));
        }
    }
    if (!g_inputActive) return;
    // SLY_INPUT_VBLANK=1: o roteiro conta VBLANKs, que seguem durante os vídeos (os quadros do jogo param).
    static const bool byVblank = [] { const char* v = std::getenv("SLY_INPUT_VBLANK"); return v && *v == '1'; }();
    static int vblanks = 0;
    const int frame = byVblank ? vblanks++ : g_frameCount - g_inputStartFrame;
    PortPadState st = PortInputScriptStateAt(frame);
    static int mouseFrame = -1;  // um quadro do jogo pode levar mais de um VBLANK: o movimento conta uma vez
    PortHostPad mouse = PortInputScriptMouseAt(frame);
    if (frame == mouseFrame) mouse.mouseX = mouse.mouseY = mouse.wheel = 0;
    mouseFrame = frame;
    PortMouseStep(mouse, &st);
    PortWalkSet(PortInputScriptWalkAt(frame));
    PortPadSetState(&st);
    if (frame >= PortInputScriptEnd() + kRunFrames) {
        g_inputActive = false;
        const int index = CurrentLevelIndex();
        std::fprintf(stderr, "[entrada] roteiro terminou no quadro %d: %d cargas de mundo, fase atual entrada %d "
                     "(id 0x%04X)\n", g_frameCount, g_loads, index, LevelId(index));
        // PadRecord (pad_record.h): 0x10 tipo do relatório, 0x14 modo de conexão, 0x20 última leitura,
        // 0x24 última leitura com botão apertado.
        const auto* pr = reinterpret_cast<const unsigned char*>(&g_padRecord);
        int type, mode;
        float lastRead, lastActive;
        std::memcpy(&type, pr + 0x10, 4);
        std::memcpy(&mode, pr + 0x14, 4);
        std::memcpy(&lastRead, pr + 0x20, 4);
        std::memcpy(&lastActive, pr + 0x24, 4);
        std::fprintf(stderr, "[entrada] controle do jogo: tipo 0x%X, modo %d, última leitura %.2f s, última com botão %.2f s\n",
                     type, mode, lastRead, lastActive);
        if (std::getenv("SLY_INPUT_EXIT")) PortExit(0);
    }
}

}  // namespace

// Chamado por RunScriptEventHandler (tools/port/patches.py). SLY_EVENTS=1 (diagnóstico): cada tratador de evento
// executado, menos os de início (0) e atualização (1): classe, id, evento e os argumentos.
void PortTraceScriptEvent(const void* object, int event, const void* arguments)
{
    static const bool on = std::getenv("SLY_EVENTS") != nullptr;
    if (!on || event < 2) return;
    const int* o = static_cast<const int*>(object);
    std::string text;
    RawValue list{0x1E, {0}};
    list.p = static_cast<const int*>(arguments);
    PrintScriptValue(list, 0, text);
    std::fprintf(stderr, "[evento] quadro %d: classe 0x%X id %d evento %d %s\n", g_frameCount, reinterpret_cast<const int*>(o[0])[1], o[2], event, text.c_str());
}

// SLY_INPUT=arquivo: aplica o roteiro de entradas a partir do primeiro quadro; com SLY_INPUT_EXIT,
// encerra 120 quadros depois do fim do roteiro. As cargas de mundo são sempre anunciadas com
// SLY_INPUT, SLY_TRACE ou SLY_GOTO.
void PortInstallInputScript()
{
    const char* path = std::getenv("SLY_INPUT");
    if (path && *path) {
        std::string err;
        if (!PortInputScriptLoad(path, &err)) {
            std::fprintf(stderr, "SLY_INPUT: %s\n", err.c_str());
            PortExit(2);
        }
        g_inputActive = true;
        g_inputStartFrame = g_frameCount;
        std::fprintf(stderr, "[entrada] roteiro %s: %d quadros\n", path, PortInputScriptEnd());
    } else if (!std::getenv("SLY_TRACE") && !std::getenv("SLY_GOTO") && !std::getenv("SLY_COLLECT_KEY")) {
        return;
    }
    AddInterruptHandler(kCauseVblank, OnVblankInput, 0);
}

void PortInstallLevelHarness()
{
    const char* v = std::getenv("SLY_LEVEL");
    if (!v || !*v) return;
    if (std::strcmp(v, "all") == 0) {
        g_h.all = true;
        g_h.target = 0;
    } else {
        g_h.target = std::atoi(v);
        if (g_h.target < 0 || g_h.target >= kLevelCount) {
            std::fprintf(stderr, "SLY_LEVEL fora de 0..%d\n", kLevelCount - 1);
            PortExit(2);
        }
    }
    AddInterruptHandler(kCauseVblank, OnVblank, 0);
}

// Chamado pelo laço principal do jogo (patch em main_loop.cpp) uma vez por quadro, na thread do jogo.
extern "C" void PortGameThreadTick()
{
    ApplyGoto();  // o setPosition de alguns veículos toca som e espera semáforo
    ApplyCollectKey();
    PortStatsTick(reinterpret_cast<const uint8_t*>(g_saveData), g_currentWorld != nullptr);
}
