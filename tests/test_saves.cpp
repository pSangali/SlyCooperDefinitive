// Teste dos saves lidos por fora do jogo (src/port/saves.cpp) e das estatísticas (src/port/stats.cpp): numa pasta própria.
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

#include "port_input.h"
#include "port_memcard.h"
#include "port_saves.h"
#include "port_stats.h"

namespace fs = std::filesystem;
static int g_failed = 0;
#define CHECK(x) do { if (!(x)) { std::printf("falhou, linha %d: %s\n", __LINE__, #x); g_failed++; } } while (0)

static void Put(std::vector<uint8_t>& d, size_t at, int32_t v) { std::memcpy(&d[at], &v, 4); }
static void PutF(std::vector<uint8_t>& d, size_t at, float v) { std::memcpy(&d[at], &v, 4); }
static void Sum(std::vector<uint8_t>& d) { int32_t s = 0; for (size_t i = 12; i < d.size(); i++) s += d[i]; Put(d, 8, s); }
static std::vector<uint8_t> Save(float seconds, bool everything)
{
    std::vector<uint8_t> d(kPortSaveBytes);
    Put(d, 0, 0x12);
    Put(d, 4, int(kPortSaveBytes));
    PutF(d, 0x0C, seconds);
    if (everything) {
        for (int i = 0; i < kPortLevelCount; i++) Put(d, 0x10 + size_t(kPortLevels[i].id >> 8) * 0x44C + size_t(kPortLevels[i].id & 255) * 0x78, 1 | kPortLevels[i].has);
        for (size_t e = 1; e <= 5; e++) Put(d, 0x10 + e * 0x44C + 0x448, 0x20);
    }
    Sum(d);
    return d;
}
static void Write(const fs::path& p, const std::vector<uint8_t>& d) { std::ofstream f(p, std::ios::binary); f.write(reinterpret_cast<const char*>(d.data()), std::streamsize(d.size())); }
static std::vector<uint8_t> Read(const fs::path& p) { std::ifstream f(p, std::ios::binary); return {std::istreambuf_iterator<char>(f), {}}; }

int main(int argc, char** argv)
{
    const fs::path root = fs::path(argc > 1 ? argv[1] : ".") / "test_saves_root";
    std::error_code ec;
    fs::remove_all(root, ec);
    PortCardSetRoot(root.string().c_str());
    const std::vector<uint8_t> fresh = Save(0, false), some = Save(120, false), full = Save(36000, true);

    PortSave s = PortSaveParse(full.data(), full.size(), true);
    CHECK(s.valid && !s.empty && s.percent == 100 && s.bosses == 0x3E);
    CHECK(s.keys == PortSaveGoals(PORT_LEVEL_KEY) && s.vaults == 19 && s.sprints == 19);
    std::vector<uint8_t> almost = full;
    Put(almost, 0x10 + 5 * 0x44C + 0x448, 0);
    Sum(almost);
    CHECK(PortSaveParse(almost.data(), almost.size(), true).percent == 99);
    CHECK(PortSaveParse(some.data(), some.size(), true).percent == 0);
    CHECK(PortSaveParse(fresh.data(), fresh.size(), true).empty);
    std::vector<uint8_t> broken = full;
    broken[100] ^= 1;
    CHECK(!PortSaveParse(broken.data(), broken.size(), true).valid);
    CHECK(!PortSaveParse(full.data(), full.size() - 1, true).valid);

    // Sem a pasta que o jogo cria, não se importa nada.
    const fs::path other = root / "vindo de fora";
    fs::create_directories(root, ec);
    Write(other, full);
    CHECK(PortSaveReplace(0, other) == PortSaveResult::NoCard);
    fs::create_directories(PortSaveFile(0).parent_path(), ec);
    Write(PortSaveFile(0), some);
    Write(PortSaveFile(1), fresh);
    // Um arquivo estragado não entra, e o save fica como estava.
    Write(root / "estragado", broken);
    CHECK(PortSaveReplace(0, root / "estragado") == PortSaveResult::NotASave);
    CHECK(PortSaveReplace(0, root / "nenhum") == PortSaveResult::NotASave);
    CHECK(Read(PortSaveFile(0)) == some && PortSaveCopies(0).empty());
    // Importar guarda o de antes; restaurar a cópia traz o de antes e guarda o importado.
    CHECK(PortSaveReplace(0, other) == PortSaveResult::Done);
    CHECK(Read(PortSaveFile(0)) == full && PortSaveCopies(0).size() == 1);
    CHECK(PortSaveCopies(0).size() == 1 && PortSaveReplace(0, PortSaveCopies(0)[0].file) == PortSaveResult::Done);
    CHECK(Read(PortSaveFile(0)) == some && PortSaveCopies(0).size() == 2 && PortSaveCopies(1).empty());
    CHECK(PortSaveExport(0, root / "levado.slysave") && Read(root / "levado.slysave") == some);

    // Estatísticas: contam, gravam e voltam; sem arquivo, não gravam.
    const fs::path stats = root / "estatisticas.ini";
    PortStatsOpen(stats);
    PortStatsStart();
    PortStatEvent(PORT_STAT_ENEMIES);
    PortStatEvent(PORT_STAT_DEATHS);
    PortStatEvent(99);
    for (int i = 0; i < 60; i++) PortStatsTick(full.data(), true);
    PortStatsSave();
    PortStatsOpen(stats);
    const PortStats st = PortStatsGet();
    CHECK(st.counts[PORT_STAT_ENEMIES] == 1 && st.counts[PORT_STAT_DEATHS] == 1 && st.counts[PORT_STAT_COINS] == 0 && st.sessions == 1 && st.last != 0);
    for (int i = 0; i < kPortAchievementCount; i++) {
        const std::string id = kPortAchievements[i].id;
        const bool expected = id != "garrafas_100" && id != "vidas" && id != "ferraduras" && id != "moedas_1000" && id != "inimigos_100" && id != "foto" && id != "platina";
        if ((PortAchievementWhen(i) != 0) != expected) { std::printf("conquista %s: %d\n", id.c_str(), int(!expected)); g_failed++; }
    }

    // A platina: só depois da última das outras, e volta do arquivo.
    std::vector<uint8_t> rich = full;
    Put(rich, 0x19E0, 20);
    Put(rich, 0x19E4, 2);
    Put(rich, 0x10 + 0x44C + 0x64, 100);
    for (int i = 0; i < 1000; i++) { PortStatEvent(PORT_STAT_COINS); PortStatEvent(PORT_STAT_ENEMIES); }
    for (int i = 0; i < 60; i++) PortStatsTick(rich.data(), true);
    const int last = kPortAchievementCount - 1;
    CHECK(std::string(kPortAchievements[last].id) == "platina" && PortAchievementGoal(last) == last);
    CHECK(PortAchievementWhen(last - 1) == 0 && PortAchievementWhen(last - 2) != 0 && PortAchievementWhen(last) == 0);  // falta a foto
    PortStatEvent(PORT_STAT_PHOTOS);
    for (int i = 0; i < 60; i++) PortStatsTick(rich.data(), true);
    CHECK(PortAchievementWhen(last - 1) != 0 && PortAchievementWhen(last) != 0);
    PortStatsSave();
    PortStatsOpen(stats);
    CHECK(PortAchievementWhen(last) != 0);

    // As opções novas dos controles: vão e voltam, um arquivo antigo não as tem, e a inversão chega ao limite sem virar.
    PortInputBindings b = PortInputDefaultBindings(), back;
    std::string error;
    CHECK(PortInputParseBindings("CROSS = A\n", &back, &error) && back.vibration == 10 && !back.invertCameraX);
    b.vibration = 3;
    b.invertCameraY = true;
    CHECK(PortInputParseBindings(PortInputFormatBindings(b), &back, &error) && back.vibration == 3 && back.invertCameraY && !back.invertCameraX);
    CHECK(!PortInputParseBindings("VIBRATION = 11\n", &back, &error));
    PortHostPad pad;
    pad.connected = pad.gamepad = true;
    pad.rightY = -32768;
    CHECK(PortInputMap(pad, PortInputDefaultBindings()).axes[1] == 255 && PortInputMap(pad, b).axes[1] == 0);

    std::printf(g_failed ? "saves: %d falhas\n" : "saves: tudo certo\n", g_failed);
    return g_failed != 0;
}
