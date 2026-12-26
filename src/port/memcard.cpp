// SlyCooperDefinitive — memory card em arquivos do PC (substitui src/sdk/memory_card_client.cpp).
//
// Mesma interface do cliente original: cada chamada "envia" um pedido (0 = aceito, -200 = outro
// pedido em andamento) e SyncCardRequest entrega o tag da operação e o resultado do servidor. Os
// resultados seguem o que MapMemoryCardErrorCode (src/game/memory_card.cpp) interpreta:
//   info: -1 na primeira consulta (cartão inserido, formatado), depois 0; tipo 2 (PS2), formatado 1;
//   abrir: descritor >= 0, -4 caminho inexistente; criar diretório: 0, -4 já existe;
//   ler/escrever: bytes transferidos; listar: número de entradas; espaço: entradas livres na raiz.
// Só a porta 0, slot 0 tem cartão (as outras respondem -5, "sem cartão").
// O cartão é a pasta definida por PortCardSetRoot; "/DIR/ARQ" vira <raiz>/DIR/ARQ.
//
// Proteção dos saves: um arquivo criado é escrito em <raiz>/_copias/DIR/ARQ.gravando e só troca o antigo
// ao fechar, já no disco: se o jogo ou o PC cair no meio, o save anterior continua inteiro. A versão
// trocada fica em <raiz>/_copias/DIR/ARQ_AAAA-MM-DD_HH-MM-SS (a hora em que foi gravada). O jogo não vê _copias.
#include <io.h>
#include <sys/stat.h>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <map>
#include <string>
#include <system_error>
#include <thread>
#include <vector>

#include "port_memcard.h"

namespace fs = std::filesystem;

namespace {

enum Op : int32_t {
    kNone = 0, kGetInfo = 1, kOpen = 2, kClose = 3, kRead = 5, kWrite = 6,
    kMakeDirectory = 0xB, kReadDirectory = 0xD, kFormat = 0x10, kGetSpace = 0x12,
};
constexpr int32_t kErrorBusy = -200;
constexpr int32_t kErrorNoName = -210;
constexpr int32_t kNoCard = -5;
constexpr int32_t kNotFound = -4;
constexpr int32_t kOpenWrite = 0x2, kOpenDirectory = 0x40, kOpenCreate = 0x200;
constexpr int32_t kCardType = 2;
constexpr int32_t kFreeBlocks = 8000;  // cartão de 8 MB quase vazio
constexpr int32_t kRootFreeEntries = 15;
constexpr size_t kBackupsPerFile = 200;  // 6,5 KB cada save
const char* const kBackupFolder = "_copias";
constexpr uint16_t kAttrFile = 0x8497;  // leitura, escrita, execução, fechado, existe
constexpr uint16_t kAttrDirectory = 0x8427;

struct Entry {  // CardDirEntry (0x40 bytes no cartão)
    uint8_t pad0;
    uint8_t created[7];  // s, min, h, dia, mês, u16 ano (FillTime)
    uint8_t pad8;
    uint8_t modified[7];
    int32_t size;
    uint16_t attributes;
    uint8_t pad16[0x20 - 0x16];
    char name[0x20];
};
static_assert(sizeof(Entry) == 0x40, "entrada de diretório do cartão tem 0x40 bytes");

fs::path g_root;
int32_t g_inFlight = kNone;
int32_t g_result = 0;
bool g_infoSeen = false;
struct OpenFile {
    std::FILE* file = nullptr;
    fs::path target, temp;  // só nos arquivos criados: temp vira target ao fechar
    bool failed = false;
};
std::map<int32_t, OpenFile> g_files;
int32_t g_nextFd = 1;
std::vector<Entry> g_listing;  // a listagem em curso (continueListing)
size_t g_listingPos = 0;

bool Begin(int32_t op)
{
    if (g_inFlight != kNone) return false;
    g_inFlight = op;
    return true;
}

// "/A/B" -> <raiz>/A/B, recusando componentes vazios, "." e "..".
bool HostPath(const char* card, fs::path& out)
{
    out = g_root;
    std::string part;
    for (const char* p = card;; p++) {
        if (*p == '/' || *p == 0) {
            if (!part.empty()) {
                if (_stricmp(part.c_str(), kBackupFolder) == 0) return false;
                if (part == "." || part == ".." || part.find_first_of("\\:") != std::string::npos) return false;
                out /= part;
                part.clear();
            }
            if (*p == 0) break;
        } else {
            part += *p;
        }
    }
    return true;
}

bool Match(const char* pat, const char* s)
{
    if (*pat == 0) return *s == 0;
    if (*pat == '*') return Match(pat + 1, s) || (*s && Match(pat, s + 1));
    if (*s == 0) return false;
    return (*pat == '?' || *pat == *s) && Match(pat + 1, s + 1);
}

void FillTime(uint8_t* t, std::time_t when)
{
    std::tm tm{};
    localtime_s(&tm, &when);
    t[0] = uint8_t(tm.tm_sec);
    t[1] = uint8_t(tm.tm_min);
    t[2] = uint8_t(tm.tm_hour);
    t[3] = uint8_t(tm.tm_mday);
    t[4] = uint8_t(tm.tm_mon + 1);
    const uint16_t year = uint16_t(tm.tm_year + 1900);
    std::memcpy(t + 5, &year, 2);
}

Entry MakeEntry(const fs::path& path, const std::string& name)
{
    Entry e{};
    struct _stat64 st{};
    const bool ok = _wstat64(path.c_str(), &st) == 0;
    const bool dir = ok && (st.st_mode & _S_IFDIR);
    FillTime(e.created, ok ? std::time_t(st.st_ctime) : std::time(nullptr));
    FillTime(e.modified, ok ? std::time_t(st.st_mtime) : std::time(nullptr));
    e.size = dir || !ok ? 0 : int32_t(st.st_size);
    e.attributes = dir ? kAttrDirectory : kAttrFile;
    std::strncpy(e.name, name.c_str(), sizeof(e.name) - 1);
    return e;
}

// Lista "/DIR/padrão" ou "/DIR" (a própria entrada), como o servidor de cartão.
std::vector<Entry> List(const char* name)
{
    std::vector<Entry> out;
    std::string s(name);
    const size_t slash = s.find_last_of('/');
    const std::string dir = slash == std::string::npos ? "" : s.substr(0, slash);
    const std::string pattern = slash == std::string::npos ? s : s.substr(slash + 1);
    fs::path parent;
    if (!HostPath(dir.c_str(), parent)) return out;
    std::error_code ec;
    if (!fs::is_directory(parent, ec)) return out;
    const bool wildcard = pattern.find_first_of("*?") != std::string::npos;
    if (wildcard && !dir.empty()) {
        for (const char* dot : {".", ".."})
            if (Match(pattern.c_str(), dot)) out.push_back(MakeEntry(parent, dot));
    }
    for (const auto& item : fs::directory_iterator(parent, ec)) {
        const std::string n = item.path().filename().string();
        if (_stricmp(n.c_str(), kBackupFolder) == 0) continue;
        if (n.size() < 0x20 && Match(pattern.c_str(), n.c_str())) out.push_back(MakeEntry(item.path(), n));
    }
    return out;
}

bool SameContents(const fs::path& a, const fs::path& b)
{
    std::FILE* fa = _wfopen(a.c_str(), L"rb");
    std::FILE* fb = _wfopen(b.c_str(), L"rb");
    bool same = fa && fb;
    while (same) {
        char ba[4096], bb[4096];
        const size_t na = std::fread(ba, 1, sizeof ba, fa), nb = std::fread(bb, 1, sizeof bb, fb);
        same = na == nb && std::memcmp(ba, bb, na) == 0;
        if (na == 0) break;
    }
    if (fa) std::fclose(fa);
    if (fb) std::fclose(fb);
    return same;
}

// Guarda a versão atual de um save antes da troca e apaga as mais antigas além de kBackupsPerFile. false: não guardou.
bool BackUp(const fs::path& target, const fs::path& folder)
{
    struct _stat64 st{};
    if (_wstat64(target.c_str(), &st) != 0 || st.st_size == 0) return true;
    const std::time_t when = std::time_t(st.st_mtime);
    std::tm tm{};
    localtime_s(&tm, &when);
    char stamp[32];
    std::strftime(stamp, sizeof stamp, "_%Y-%m-%d_%H-%M-%S", &tm);
    const std::string prefix = target.filename().string() + "_";
    std::error_code ec;
    fs::path copy = folder / (target.filename().string() + stamp);
    for (int i = 2; fs::exists(copy, ec) && i < 100; i++)  // dois saves no mesmo segundo
        copy = folder / (target.filename().string() + stamp + "_" + std::to_string(i));
    fs::copy_file(target, copy, ec);
    if (ec) {
        std::fprintf(stderr, "[cartão] cópia de segurança falhou: %s\n", ec.message().c_str());
        return false;
    }
    std::vector<fs::path> copies;
    for (const auto& item : fs::directory_iterator(folder, ec)) {
        const std::string n = item.path().filename().string();
        // só o que tem a forma ARQ_AAAA-MM-DD_...: nada que o jogador tenha posto aqui
        if (Match((prefix + "????-??-??_??-??-??*").c_str(), n.c_str())) copies.push_back(item.path());
    }
    std::sort(copies.begin(), copies.end());  // o nome ordena pela data
    for (size_t i = 0; i + kBackupsPerFile < copies.size(); i++) fs::remove(copies[i], ec);
    return true;
}

// Fecha um arquivo; o criado só agora toma o lugar do antigo.
int32_t Finish(OpenFile& f)
{
    if (f.temp.empty()) return std::fclose(f.file) == 0 ? 0 : kNotFound;
    bool ok = !f.failed && std::fflush(f.file) == 0 && _commit(_fileno(f.file)) == 0;
    ok = std::fclose(f.file) == 0 && ok;
    std::error_code ec;
    if (!ok) {
        std::fprintf(stderr, "[cartão] gravação incompleta: o save anterior foi mantido\n");
        fs::remove(f.temp, ec);
        return kNotFound;
    }
    if (fs::exists(f.target, ec) && !SameContents(f.temp, f.target)) BackUp(f.target, f.temp.parent_path());
    // Um antivírus pode segurar o arquivo por um instante.
    for (int i = 0; i < 20; i++) {
        fs::rename(f.temp, f.target, ec);
        if (!ec) return 0;
        std::this_thread::sleep_for(std::chrono::milliseconds(25));
    }
    std::fprintf(stderr, "[cartão] o save novo não pôde trocar o antigo (%s); ficou em %s\n", ec.message().c_str(),
                 f.temp.string().c_str());
    return kNotFound;
}

}  // namespace

void PortCardSetRoot(const char* hostDirectory)
{
    g_root = fs::path(reinterpret_cast<const char8_t*>(hostDirectory));
    std::error_code ec;
    fs::create_directories(g_root, ec);
}

std::filesystem::path PortCardRoot() { return g_root; }
std::filesystem::path PortCardBackups(const std::filesystem::path& file) { return g_root / kBackupFolder / file.parent_path().lexically_relative(g_root); }

bool PortCardReplaceFile(const std::filesystem::path& file, const std::vector<uint8_t>& data)
{
    std::error_code ec;
    const fs::path folder = PortCardBackups(file);
    fs::create_directories(folder, ec);
    if (!BackUp(file, folder)) return false;  // sem a cópia do save atual não se troca nada
    OpenFile f;
    f.target = file;
    f.temp = folder / file.filename();
    f.temp += ".trocando";
    f.file = _wfopen(f.temp.c_str(), L"wb");
    if (!f.file) return false;
    f.failed = std::fwrite(data.data(), 1, data.size(), f.file) != data.size();
    bool ok = !f.failed && std::fflush(f.file) == 0 && _commit(_fileno(f.file)) == 0;
    ok = std::fclose(f.file) == 0 && ok;
    if (ok) fs::rename(f.temp, file, ec);
    if (ok && !ec) return true;
    fs::remove(f.temp, ec);
    return false;
}

// Linkagem C++, como o jogo as declara (include/functions/memory_card_client.h); GetCardInfo é C.
int InitMemoryCardClient(void) { return 0; }

extern "C" int GetCardInfo(int port, int slot, int* outType, int* outFreeBlocks, int* outFormatted)
{
    if (!Begin(kGetInfo)) return kErrorBusy;
    if (port != 0 || slot != 0 || g_root.empty()) {
        g_result = kNoCard;
        return 0;
    }
    if (outType) *outType = kCardType;
    if (outFreeBlocks) *outFreeBlocks = kFreeBlocks;
    if (outFormatted) *outFormatted = 1;
    g_result = g_infoSeen ? 0 : -1;
    g_infoSeen = true;
    return 0;
}

int OpenCardFile(int port, int slot, const char* path, int openFlags)
{
    if (path == nullptr || *path == 0) return kErrorNoName;
    if (!Begin(kOpen)) return kErrorBusy;
    fs::path host;
    if (port != 0 || slot != 0) { g_result = kNoCard; return 0; }
    if (!HostPath(path, host)) { g_result = kNotFound; return 0; }
    std::error_code ec;
    if (openFlags & kOpenDirectory) {
        g_result = fs::exists(host, ec) ? kNotFound : (fs::create_directory(host, ec) ? 0 : kNotFound);
        return 0;
    }
    const bool exists = fs::is_regular_file(host, ec);
    if (!exists && !(openFlags & kOpenCreate)) { g_result = kNotFound; return 0; }
    OpenFile f;
    if (openFlags & kOpenCreate) {
        // O diretório do cartão precisa existir, como no cartão de verdade.
        if (!fs::is_directory(host.parent_path(), ec)) { g_result = kNotFound; return 0; }
        const fs::path folder = g_root / kBackupFolder / host.parent_path().lexically_relative(g_root);
        fs::create_directories(folder, ec);
        f.target = host;
        f.temp = folder / host.filename();
        f.temp += ".gravando";
        f.file = _wfopen(f.temp.c_str(), L"w+b");
    } else {
        f.file = _wfopen(host.c_str(), (openFlags & kOpenWrite) ? L"r+b" : L"rb");
    }
    if (!f.file) { g_result = kNotFound; return 0; }
    const int32_t fd = g_nextFd++;
    g_files[fd] = f;
    g_result = fd;
    return 0;
}

int MakeCardDirectory(int port, int slot, const char* path)
{
    const int r = OpenCardFile(port, slot, path, kOpenDirectory);
    if (r == 0) g_inFlight = kMakeDirectory;
    return r;
}

int CloseCardFile(int fd)
{
    if (!Begin(kClose)) return kErrorBusy;
    auto it = g_files.find(fd);
    if (it == g_files.end()) { g_result = kNotFound; return 0; }
    g_result = Finish(it->second);
    g_files.erase(it);
    return 0;
}

int ReadCardFile(int fd, void* buf, int size)
{
    if (!Begin(kRead)) return kErrorBusy;
    auto it = g_files.find(fd);
    g_result = it == g_files.end() || size < 0 ? kNotFound : int32_t(std::fread(buf, 1, size_t(size), it->second.file));
    return 0;
}

int WriteCardFile(int fd, const void* src, int size)
{
    if (!Begin(kWrite)) return kErrorBusy;
    auto it = g_files.find(fd);
    if (it == g_files.end() || size < 0) { g_result = kNotFound; return 0; }
    g_result = int32_t(std::fwrite(src, 1, size_t(size), it->second.file));
    if (std::fflush(it->second.file) != 0 || g_result != size) it->second.failed = true;
    return 0;
}

int ReadCardDirectory(int port, int slot, const char* name, int continueListing, int entryCount, void* entries)
{
    if (name == nullptr || *name == 0) return kErrorNoName;
    if (!Begin(kReadDirectory)) return kErrorBusy;
    if (port != 0 || slot != 0) { g_result = kNoCard; return 0; }
    if (!continueListing) {
        g_listing = List(name);
        g_listingPos = 0;
    }
    const size_t left = g_listing.size() - g_listingPos;
    if (entries == nullptr || entryCount < 0) {
        g_result = int32_t(left);  // só a contagem
        return 0;
    }
    const size_t n = std::min(left, size_t(entryCount));
    std::memcpy(entries, g_listing.data() + g_listingPos, n * sizeof(Entry));
    g_listingPos += n;
    g_result = int32_t(n);
    return 0;
}

int RequestCardFormat(int port, int slot)
{
    // Não apaga os saves do PC: o cartão em arquivos já está formatado.
    if (!Begin(kFormat)) return kErrorBusy;
    g_result = port == 0 && slot == 0 ? 0 : kNoCard;
    return 0;
}

int RequestCardSpaceForPath(int port, int slot, const char* path)
{
    (void)path;
    if (!Begin(kGetSpace)) return kErrorBusy;
    g_result = port == 0 && slot == 0 ? kRootFreeEntries : kNoCard;
    return 0;
}

int SyncCardRequest(int noWait, int* outRequest, int* outResult)
{
    (void)noWait;  // os pedidos terminam na hora
    if (g_inFlight == kNone) return -1;
    if (outRequest) *outRequest = g_inFlight;
    if (outResult) *outResult = g_result;
    g_inFlight = kNone;
    return 1;
}
