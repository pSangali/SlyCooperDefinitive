// SlyCooperDefinitive — os saves lidos por fora do jogo (port_saves.h).
#include "port_saves.h"

#include <sys/stat.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <fstream>
#include <iterator>
#include <string>

#include "port_memcard.h"

namespace fs = std::filesystem;

// g_levelInfos (global_tables.cpp do jogo). 2 chave, 4 cofre, 8 corrida.
const PortLevel kPortLevels[] = {
    {0x002, "Splash", 0},
    {0x003, "Paris, France", 0},
    {0x004, "The Hideout", 0},
    {0x100, "A Stealthy Approach", 14},
    {0x101, "Prowling the Grounds", 0},
    {0x102, "High Class Heist", 14},
    {0x103, "Into the Machine", 14},
    {0x104, "A Cunning Disguise", 14},
    {0x105, "The Fire Down Below", 14},
    {0x106, "Treasure in the Depths", 2},
    {0x107, "The Gunboat Graveyard", 14},
    {0x108, "The Eye of the Storm", 0},
    {0x200, "A Rocky Start", 14},
    {0x201, "Muggshot's Turf", 0},
    {0x202, "Boneyard Casino", 14},
    {0x203, "Murray's Big Gamble", 2},
    {0x204, "At the Dog Track", 2},
    {0x205, "Two to Tango", 14},
    {0x206, "Straight to the Top", 14},
    {0x207, "Back Alley Heist", 14},
    {0x208, "Last Call", 0},
    {0x300, "The Dread Swamp Path", 14},
    {0x301, "The Swamp's Dark Center", 0},
    {0x302, "The Lair of the Beast", 14},
    {0x303, "A Grave Undertaking", 14},
    {0x304, "Piranha Lake", 2},
    {0x305, "Descent into Danger", 14},
    {0x306, "A Ghastly Voyage", 2},
    {0x307, "Down Home Cooking", 2},
    {0x308, "A Deadly Dance", 0},
    {0x400, "A Perilous Ascent", 14},
    {0x401, "Inside the Stronghold", 0},
    {0x402, "Flaming Temple of Flame", 14},
    {0x403, "The Unseen Foe", 14},
    {0x404, "The King of the Hill", 2},
    {0x405, "Rapid Fire Assault", 2},
    {0x406, "Duel by the Dragon", 14},
    {0x407, "A Desperate Race", 2},
    {0x408, "Flame Fu!", 0},
    {0x500, "A Hazardous Path", 0},
    {0x502, "Burning Rubber", 0},
    {0x503, "A Daring Rescue", 0},
    {0x504, "Bentley Comes Through", 0},
    {0x505, "A Temporary Truce", 0},
    {0x506, "Sinking Peril", 0},
    {0x508, "A Strange Reunion", 0},
};
const int kPortLevelCount = int(std::size(kPortLevels));

namespace {
constexpr const char* kFolder = "BASCUS-97198YAOTWTD!";
constexpr size_t kEpisodes = 0x10, kEpisodeBytes = 0x44C, kLevelBytes = 0x78, kEpisodeFlags = 0x448;
constexpr int kFormat = 0x12, kBossBeaten = 0x20;

template <class T> T At(const uint8_t* p) { T v; std::memcpy(&v, p, sizeof v); return v; }

std::vector<uint8_t> ReadAll(const fs::path& path)
{
    std::ifstream f(path, std::ios::binary);
    std::vector<uint8_t> d(kPortSaveBytes + 1);  // um byte a mais denuncia o arquivo comprido
    if (!f) return {};
    f.read(reinterpret_cast<char*>(d.data()), std::streamsize(d.size()));
    d.resize(size_t(f.gcount()));
    return d;
}

std::time_t FileTime(const fs::path& path)
{
    struct _stat64 st{};
    return _wstat64(path.c_str(), &st) == 0 ? std::time_t(st.st_mtime) : 0;
}
}  // namespace

int PortSaveGoals(int what)
{
    int n = 0;
    for (const PortLevel& l : kPortLevels) n += (l.has & what) != 0;
    return n;
}

PortSave PortSaveParse(const uint8_t* d, size_t size, bool checkSum)
{
    PortSave s;
    if (size != kPortSaveBytes || At<int32_t>(d) != kFormat || At<int32_t>(d + 4) != int32_t(kPortSaveBytes)) return s;
    if (checkSum) {  // ChecksumGameProgress
        int32_t sum = 0;
        for (size_t i = 0x0C; i < size; i++) sum += d[i];
        if (sum != At<int32_t>(d + 8)) return s;
    }
    s.valid = true;
    s.seconds = At<float>(d + 0x0C);
    if (!std::isfinite(s.seconds) || s.seconds < 0) s.seconds = 0;
    s.empty = s.seconds == 0;
    s.level = At<int32_t>(d + 0x19D8) << 8 | At<int32_t>(d + 0x19DC);
    s.lives = At<int32_t>(d + 0x19E0);
    s.charms = At<int32_t>(d + 0x19E4);
    s.coins = At<int32_t>(d + 0x19E8);
    int total = 0, done = 0;  // ComputeCompletionPercent
    for (const PortLevel& l : kPortLevels) {
        const uint8_t* r = d + kEpisodes + size_t(l.id >> 8) * kEpisodeBytes + size_t(l.id & 0xFF) * kLevelBytes;
        PortLevelProgress p;
        p.done = At<int32_t>(r) & (PORT_LEVEL_VISITED | l.has);
        p.seconds = At<float>(r + 4);
        p.sprintLeft = At<float>(r + 8);
        p.bottles = At<int32_t>(r + 0x64);
        s.keys += (p.done & PORT_LEVEL_KEY) != 0;
        s.vaults += (p.done & PORT_LEVEL_VAULT) != 0;
        s.sprints += (p.done & PORT_LEVEL_SPRINT) != 0;
        s.bottles += p.bottles;
        if (l.id >> 8)
            for (int bit = 1; bit <= PORT_LEVEL_SPRINT; bit <<= 1) {
                total += bit == PORT_LEVEL_VISITED || (l.has & bit);
                done += (p.done & bit) != 0;
            }
        s.levels.push_back(p);
    }
    for (int episode = 1; episode <= 5; episode++) {
        total++;
        if (At<int32_t>(d + kEpisodes + size_t(episode) * kEpisodeBytes + kEpisodeFlags) & kBossBeaten) { done++; s.bosses |= 1 << episode; }
    }
    s.percent = done == 0 ? 0 : done == total ? 100 : std::clamp(done * 100 / total, 1, 99);
    return s;
}

PortSave PortSaveRead(const fs::path& file)
{
    const std::vector<uint8_t> d = ReadAll(file);
    PortSave s = PortSaveParse(d.data(), d.size(), true);
    s.when = FileTime(file);
    return s;
}

fs::path PortSaveFile(int slot) { return PortCardRoot() / kFolder / ("save" + std::to_string(slot + 1)); }

std::vector<PortSaveCopy> PortSaveCopies(int slot)
{
    std::vector<PortSaveCopy> out;
    const fs::path file = PortSaveFile(slot);
    const std::wstring prefix = file.filename().wstring() + L"_";
    std::error_code ec;
    for (fs::directory_iterator it(PortCardBackups(file), ec), end; !ec && it != end; it.increment(ec)) {
        if (it->path().filename().wstring().rfind(prefix, 0) != 0) continue;
        PortSave s = PortSaveRead(it->path());
        if (s.valid && !s.empty) out.push_back({it->path(), std::move(s)});
    }
    std::sort(out.begin(), out.end(), [](const PortSaveCopy& a, const PortSaveCopy& b) { return a.file.filename() > b.file.filename(); });  // o nome tem a data
    return out;
}

PortSaveResult PortSaveReplace(int slot, const fs::path& from)
{
    const std::vector<uint8_t> d = ReadAll(from);
    if (!PortSaveParse(d.data(), d.size(), true).valid) return PortSaveResult::NotASave;
    const fs::path to = PortSaveFile(slot);
    std::error_code ec;
    if (!fs::exists(to, ec)) return PortSaveResult::NoCard;  // os três nascem juntos, com o ícone e o cabeçalho do cartão
    return PortCardReplaceFile(to, d) ? PortSaveResult::Done : PortSaveResult::Failed;
}

bool PortSaveExport(int slot, const fs::path& to)
{
    const std::vector<uint8_t> d = ReadAll(PortSaveFile(slot));
    if (!PortSaveParse(d.data(), d.size(), true).valid) return false;
    std::ofstream f(to, std::ios::binary);
    f.write(reinterpret_cast<const char*>(d.data()), std::streamsize(d.size()));
    f.close();
    return bool(f);
}

static std::atomic<int> g_continue{-1};
extern "C" int PortContinueSlot(void) { return g_continue; }
extern "C" void PortContinueDone(void)
{
    std::fprintf(stderr, "[saves] continuando no save %d\n", g_continue + 1);
    g_continue = -1;
}
void PortContinueSet(int slot) { g_continue = slot; }
