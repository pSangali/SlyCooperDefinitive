// SlyCooperDefinitive — estatísticas e conquistas (port_stats.h).
#include "port_stats.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iterator>
#include <mutex>

#include "port_overlay.h"
#include "port_text.h"

namespace fs = std::filesystem;

using Kind = PortAchievementKind;
const PortAchievement kPortAchievements[] = {
    {"primeira_chave", Kind::Keys, 1, L"Primeira chave", L"First Key", L"Pegue uma chave do tesouro.", L"Get a treasure key."},
    {"todas_chaves", Kind::Keys, 0, L"Chaveiro completo", L"Full Key Ring", L"Pegue todas as chaves do tesouro.", L"Get every treasure key."},
    {"primeiro_cofre", Kind::Vaults, 1, L"Mãos leves", L"Light Fingers", L"Abra um cofre.", L"Open a vault."},
    {"todos_cofres", Kind::Vaults, 0, L"Nenhum cofre resiste", L"No Vault Too Tough", L"Abra todos os cofres.", L"Open every vault."},
    {"primeira_corrida", Kind::Sprints, 1, L"Contra o relógio", L"Against the Clock", L"Vença uma Corrida do Mestre Ladrão.", L"Beat a Master Thief Sprint."},
    {"todas_corridas", Kind::Sprints, 0, L"Mestre Ladrão", L"Master Thief", L"Vença todas as Corridas do Mestre Ladrão.", L"Beat every Master Thief Sprint."},
    {"fase_completa", Kind::Level, 1, L"Serviço completo", L"Clean Sweep", L"Numa mesma fase, pegue a chave, abra o cofre e vença a corrida.", L"Get the key, the vault and the sprint of one level."},
    {"garrafas_100", Kind::Bottles, 100, L"Caçador de pistas", L"Clue Hunter", L"Junte 100 garrafas com pistas no mesmo save.", L"Collect 100 clue bottles in one save."},
    {"raleigh", Kind::Boss1, 1, L"Fim da tempestade", L"Storm's End", L"Vença o Raleigh.", L"Beat Raleigh."},
    {"muggshot", Kind::Boss2, 1, L"Mais esperto que o valentão", L"Brains Over Brawn", L"Vença o Muggshot.", L"Beat Muggshot."},
    {"ruby", Kind::Boss3, 1, L"Feitiço quebrado", L"Broken Spell", L"Vença a Mz. Ruby.", L"Beat Mz. Ruby."},
    {"panda", Kind::Boss4, 1, L"Fogos apagados", L"Fireworks Over", L"Vença o Panda King.", L"Beat the Panda King."},
    {"clockwerk", Kind::Boss5, 1, L"A hora dele chegou", L"His Time Has Come", L"Vença o Clockwerk.", L"Beat Clockwerk."},
    {"metade", Kind::Percent, 50, L"Meio caminho", L"Halfway There", L"Chegue a 50% do jogo.", L"Reach 50% completion."},
    {"tudo", Kind::Percent, 100, L"O livro está completo", L"The Book Is Complete", L"Chegue a 100% do jogo.", L"Reach 100% completion."},
    {"vidas", Kind::Lives, 20, L"Vidas de sobra", L"Lives to Spare", L"Tenha 20 vidas ao mesmo tempo.", L"Have 20 lives at once."},
    {"ferraduras", Kind::Charms, 2, L"Sorte em dobro", L"Double Luck", L"Use duas ferraduras da sorte ao mesmo tempo.", L"Wear two lucky charms at once."},
    {"moedas_1000", Kind::Coins, 1000, L"Bolso cheio", L"Deep Pockets", L"Pegue 1000 moedas.", L"Collect 1000 coins."},
    {"inimigos_1", Kind::Enemies, 1, L"Primeira bengalada", L"First Whack", L"Derrote um inimigo.", L"Defeat an enemy."},
    {"inimigos_100", Kind::Enemies, 100, L"Ninguém no caminho", L"Out of My Way", L"Derrote 100 inimigos.", L"Defeat 100 enemies."},
    {"foto", Kind::Photos, 1, L"Sorria!", L"Say Cheese", L"Tire uma foto.", L"Take a picture."},
    {"platina", Kind::Platinum, 0, L"Ladrão de Platina", L"Platinum Thief", L"Consiga todas as outras conquistas.", L"Earn every other achievement."},
};
const int kPortAchievementCount = int(std::size(kPortAchievements));

namespace {
std::mutex& g_lock = *new std::mutex;
PortStats g_stats;
std::time_t g_done[std::size(kPortAchievements)];
fs::path& g_file = *new fs::path;
bool g_changed = false;
using Clock = std::chrono::steady_clock;

}  // namespace

int PortAchievementGoal(int i)  // 0 na tabela: todas as que o jogo tem
{
    const PortAchievement& a = kPortAchievements[i];
    if (a.goal) return a.goal;
    if (a.kind == Kind::Platinum) return kPortAchievementCount - 1;
    return PortSaveGoals(a.kind == Kind::Keys ? PORT_LEVEL_KEY : a.kind == Kind::Vaults ? PORT_LEVEL_VAULT : PORT_LEVEL_SPRINT);
}

namespace {
const char* const kCountNames[PORT_STAT_COUNT] = {"mortes", "inimigos", "moedas", "fotos"};

void Write()  // com g_lock
{
    if (!g_changed || g_file.empty()) return;
    fs::path part = g_file;
    part += L".parte";
    FILE* f = _wfopen(part.c_str(), L"wb");
    if (!f) return;
    std::fprintf(f, "# Estatisticas e conquistas do SlyCooperDefinitive. Os saves ficam na pasta saves.\n");
    for (int i = 0; i < PORT_STAT_COUNT; i++) std::fprintf(f, "%s=%d\n", kCountNames[i], g_stats.counts[i]);
    std::fprintf(f, "sessoes=%d\nsegundos=%.0f\nultima=%lld\nultima_segundos=%.0f\n", g_stats.sessions, g_stats.seconds, (long long)g_stats.last, g_stats.lastSeconds);
    for (int i = 0; i < kPortAchievementCount; i++)
        if (g_done[i]) std::fprintf(f, "conquista.%s=%lld\n", kPortAchievements[i].id, (long long)g_done[i]);
    const bool ok = std::fflush(f) == 0 && !std::ferror(f);
    std::error_code ec;
    if (std::fclose(f) == 0 && ok) fs::rename(part, g_file, ec);
    if (ok && !ec) g_changed = false;
}

void Evaluate(const PortSave& save)  // com g_lock
{
    std::vector<int> fresh;
    for (int i = 0; i < kPortAchievementCount; i++) {
        if (g_done[i] || PortAchievementValue(i, save, g_stats) < PortAchievementGoal(i)) continue;
        g_done[i] = std::time(nullptr);
        g_changed = true;
        fresh.push_back(i);
    }
    const int platinum = kPortAchievementCount - 1;  // a última: quando todas as outras estão feitas
    const bool crowned = !g_done[platinum] && std::all_of(g_done, g_done + platinum, [](std::time_t t) { return t != 0; });
    if (crowned) {
        g_done[platinum] = std::time(nullptr);
        g_changed = true;
    }
    if (fresh.empty() && !crowned) return;
    const bool pt = PortTextLanguage() != 0;
    if (fresh.size() <= 2) {
        for (int i : fresh) PortToast(i, pt ? L"Conquista!" : L"Achievement!", pt ? kPortAchievements[i].pt : kPortAchievements[i].en);
    } else {  // um save de antes das conquistas: um aviso só
        PortToast(PORT_ICON_TROPHY, std::to_wstring(fresh.size()) + (pt ? L" conquistas" : L" achievements"), pt ? L"Já feitas neste save" : L"Already done in this save");
    }
    if (crowned) PortToast(platinum, pt ? L"Platina!  Todas as conquistas" : L"Platinum!  Every achievement", pt ? L"Ladrão de Platina: o maior de todos os Cooper" : L"Platinum Thief: the greatest Cooper of all");
    Write();
}
}  // namespace

int PortAchievementValue(int index, const PortSave& s, const PortStats& st)
{
    const PortAchievement& a = kPortAchievements[index];
    int v = 0;
    if (a.kind == Kind::Keys) v = s.keys;
    else if (a.kind == Kind::Vaults) v = s.vaults;
    else if (a.kind == Kind::Sprints) v = s.sprints;
    else if (a.kind == Kind::Bottles) v = s.bottles;
    else if (a.kind == Kind::Lives) v = s.lives;
    else if (a.kind == Kind::Charms) v = s.charms;
    else if (a.kind == Kind::Coins) v = st.counts[PORT_STAT_COINS];
    else if (a.kind == Kind::Enemies) v = st.counts[PORT_STAT_ENEMIES];
    else if (a.kind == Kind::Photos) v = st.counts[PORT_STAT_PHOTOS];
    else if (a.kind >= Kind::Boss1 && a.kind <= Kind::Boss5) v = s.bosses >> (int(a.kind) - int(Kind::Boss1) + 1) & 1;
    else if (a.kind == Kind::Level) {
        constexpr int all = PORT_LEVEL_KEY | PORT_LEVEL_VAULT | PORT_LEVEL_SPRINT;
        for (const PortLevelProgress& l : s.levels) if ((l.done & all) == all) v = 1;
    } else if (a.kind == Kind::Percent) v = s.percent;  // a platina depende das outras: Evaluate, e o launcher
    return std::clamp(v, 0, PortAchievementGoal(index));
}

std::time_t PortAchievementWhen(int index)
{
    std::lock_guard<std::mutex> l(g_lock);
    return g_done[index];
}

void PortStatsOpen(const fs::path& file)
{
    std::lock_guard<std::mutex> l(g_lock);
    g_stats = {};
    std::fill(std::begin(g_done), std::end(g_done), 0);
    g_changed = false;
    g_file = file;
    FILE* f = file.empty() ? nullptr : _wfopen(file.c_str(), L"rb");
    if (!f) return;
    char line[256];
    while (std::fgets(line, sizeof line, f)) {
        char* value = std::strchr(line, '=');
        if (line[0] == '#' || !value) continue;
        *value++ = 0;
        const double v = std::strtod(value, nullptr);
        if (!(v >= 0 && v < 1e15)) continue;
        for (int i = 0; i < PORT_STAT_COUNT; i++) if (!std::strcmp(line, kCountNames[i])) g_stats.counts[i] = int(std::min(v, 2e9));
        if (!std::strcmp(line, "sessoes")) g_stats.sessions = int(std::min(v, 2e9));
        else if (!std::strcmp(line, "segundos")) g_stats.seconds = v;
        else if (!std::strcmp(line, "ultima")) g_stats.last = std::time_t(v);
        else if (!std::strcmp(line, "ultima_segundos")) g_stats.lastSeconds = v;
        else if (!std::strncmp(line, "conquista.", 10))
            for (int i = 0; i < kPortAchievementCount; i++) if (!std::strcmp(line + 10, kPortAchievements[i].id)) g_done[i] = std::time_t(v);
    }
    std::fclose(f);
}

void PortStatsStart()
{
    std::lock_guard<std::mutex> l(g_lock);
    g_stats.sessions++;
    g_stats.last = std::time(nullptr);
    g_stats.lastSeconds = 0;
    g_changed = true;
}

void PortStatEvent(int stat)
{
    if (stat < 0 || stat >= PORT_STAT_COUNT) return;
    std::lock_guard<std::mutex> l(g_lock);
    g_stats.counts[stat]++;
    g_changed = true;
}

void PortStatsTick(const uint8_t* save, bool playing)
{
    static int frame = 0;
    static Clock::time_point before = Clock::now(), written = before;
    if (g_file.empty() || ++frame % 30) return;  // duas vezes por segundo basta
    const PortSave s = playing && save ? PortSaveParse(save, kPortSaveBytes, false) : PortSave{};
    std::lock_guard<std::mutex> l(g_lock);
    const Clock::time_point now = Clock::now();
    const double passed = std::min(std::chrono::duration<double>(now - before).count(), 600.0);  // um vídeo conta; o PC suspenso, não
    before = now;
    g_stats.seconds += passed;
    g_stats.lastSeconds += passed;
    g_changed = true;
    if (s.valid && !s.empty) Evaluate(s);
    if (now - written > std::chrono::seconds(30)) {
        written = now;
        Write();
    }
}

void PortStatsSave()
{
    std::lock_guard<std::mutex> l(g_lock);
    Write();
}

PortStats PortStatsGet()
{
    std::lock_guard<std::mutex> l(g_lock);
    return g_stats;
}
