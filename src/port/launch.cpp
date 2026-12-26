// SlyCooperDefinitive — abrir o jogo com dois cliques, sem console e sem .bat: acha o disco (ISO), as texturas e os
// vídeos, e mostra numa caixa o que antes só saía no console. Com SLY_LEVEL ou SLY_INPUT (testes) nada disto vale.
#include "port_launch.h"
#include "port_launcher.h"
#include "port_pack.h"
#include "port_texture_make.h"
#include "port_video.h"

#include <windows.h>
#include <commdlg.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

namespace fs = std::filesystem;

namespace {
bool g_player = false;   // alguém jogando, e não um teste
bool g_logFile = false;  // as mensagens vão para jogo.log
fs::path g_dir;

bool Set(const char* name) { const char* v = std::getenv(name); return v && *v; }
bool Portuguese() { return PRIMARYLANGID(GetUserDefaultUILanguage()) == LANG_PORTUGUESE; }
const wchar_t* Say(const wchar_t* pt, const wchar_t* en) { return Portuguese() ? pt : en; }
int Box(const std::wstring& text, UINT flags)
{
    return MessageBoxW(nullptr, text.c_str(), L"Sly Cooper", flags | MB_SETFOREGROUND | MB_TOPMOST);
}
std::string Utf8(const fs::path& p) { const auto s = p.u8string(); return std::string(s.begin(), s.end()); }

// O disco certo: americano, SCUS-97198. O nome do executável está no SYSTEM.CNF e no diretório, no começo da ISO.
bool RightDisc(const fs::path& iso)
{
    std::ifstream f(iso, std::ios::binary);
    std::vector<char> head(4 << 20);
    if (!f || !f.read(head.data(), std::streamsize(head.size()))) return false;
    static const char id[] = "SCUS_971.98";
    return std::search(head.begin(), head.end(), id, id + sizeof id - 1) != head.end();
}

fs::path IsoIn(const fs::path& dir)
{
    std::error_code ec;
    for (fs::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) {
        std::wstring ext = it->path().extension().wstring();
        for (wchar_t& c : ext) c = wchar_t(towlower(c));
        if (ext == L".iso" && RightDisc(it->path())) return it->path();
    }
    return {};
}

// Ao lado do executável, nas duas pastas acima e em Downloads (solta ou numa pasta "Sly Cooper...").
fs::path FindIso()
{
    std::error_code ec;
    fs::path dir = g_dir;
    for (int i = 0; i < 3; i++, dir = dir.parent_path())
        if (fs::path iso = IsoIn(dir); !iso.empty()) return iso;
    const wchar_t* profile = _wgetenv(L"USERPROFILE");
    if (!profile) return {};
    const fs::path downloads = fs::path(profile) / L"Downloads";
    if (fs::path iso = IsoIn(downloads); !iso.empty()) return iso;
    for (fs::directory_iterator it(downloads, ec), end; !ec && it != end; it.increment(ec))
        if (it->path().filename().wstring().rfind(L"Sly Cooper", 0) == 0 && it->is_directory(ec))
            if (fs::path iso = IsoIn(it->path()); !iso.empty()) return iso;
    return {};
}

fs::path AskIso()
{
    if (Box(Say(L"Não achei o disco do jogo.\n\nEscolha o arquivo .iso do Sly Cooper and the Thievius Raccoonus americano (SCUS-97198).",
                L"The game disc was not found.\n\nChoose the .iso file of the US Sly Cooper and the Thievius Raccoonus (SCUS-97198)."),
            MB_OKCANCEL | MB_ICONINFORMATION) != IDOK)
        return {};
    for (;;) {
        wchar_t file[2048] = L"";
        OPENFILENAMEW o = {};
        o.lStructSize = sizeof o;
        o.lpstrFilter = L"ISO\0*.iso\0";
        o.lpstrFile = file;
        o.nMaxFile = 2048;
        o.Flags = OFN_FILEMUSTEXIST | OFN_NOCHANGEDIR | OFN_HIDEREADONLY;
        if (!GetOpenFileNameW(&o)) return {};
        if (RightDisc(file)) return file;
        Box(Say(L"Este arquivo não é o disco certo. Precisa ser a versão americana, SCUS-97198.",
                L"This is not the right disc. It must be the US version, SCUS-97198."), MB_OK | MB_ICONWARNING);
    }
}

// Pacotes opcionais (texturas e vídeos HD), ao lado do executável ou até duas pastas acima, se nada foi pedido.
void FindPack(const char* variable, const fs::path& folder, const wchar_t* proof = L"")
{
    if (Set(variable)) return;
    std::error_code ec;
    fs::path dir = g_dir;
    for (int i = 0; i < 3; i++, dir = dir.parent_path())
        if (const fs::path pack = dir / folder; fs::is_directory(pack, ec) && fs::exists(pack / proof, ec)) {
            _putenv_s(variable, Utf8(pack).c_str());
            return;
        }
}

// Abre pelo launcher, a não ser que o disco já venha pedido ou que o jogador tenha escolhido abrir direto (Shift volta a
// mostrá-lo). SLY_LAUNCHER=0 ou 1 decide por cima.
bool WantLauncher(const char* asked)
{
    if (const char* v = std::getenv("SLY_LAUNCHER"); v && *v) return *v != '0';
    if ((asked && *asked) || Set("SLY_SHOWN_FRAMES")) return false;
    return PortVideoLauncher() || (GetAsyncKeyState(VK_SHIFT) & 0x8000);
}
}  // namespace

std::string PortLaunchFolder()
{
    wchar_t path[2048] = L"";
    GetModuleFileNameW(nullptr, path, 2048);
    g_dir = fs::path(path).parent_path();
    g_player = !Set("SLY_LEVEL") && !Set("SLY_INPUT");
    // Sem console: as mensagens vão para jogo.log (só a última vez que o jogo abriu), a não ser que alguém as leia.
    const DWORD out = GetFileType(GetStdHandle(STD_ERROR_HANDLE));
    if (out != FILE_TYPE_DISK && out != FILE_TYPE_PIPE)
        g_logFile = _wfreopen((g_dir / L"jogo.log").c_str(), L"w", stderr) != nullptr;
    return Utf8(g_dir);
}

std::string PortLaunchDisc(const char* asked)
{
    if (!g_player) return asked ? asked : "";
    std::error_code ec;
    fs::path iso;
    const fs::path note = g_dir / L"iso.txt";  // o caminho escolhido na caixa
    if (asked && *asked) iso = fs::absolute(fs::u8path(asked), ec);
    if (iso.empty()) {
        std::string line;
        std::ifstream f(note);
        if (std::getline(f, line) && !line.empty() && RightDisc(fs::u8path(line))) iso = fs::u8path(line);
    }
    if (iso.empty()) iso = FindIso();
    FindPack("SLY_TEXTURES", fs::path(L"textures") / kPortOwnFolder, kPortOwnIndex);  // só valem completas
    FindPack("SLY_VIDEOS", L"videos/SCUS-97198");
    SetCurrentDirectoryW(g_dir.c_str());
    if (WantLauncher(asked)) {
        PortPackInit(Utf8(g_dir));
        std::string disc = Utf8(iso);
        const std::string before = disc;
        const PortLauncherResult r = PortLauncherRun(&disc, [](const std::string& file) { return RightDisc(fs::u8path(file)); });
        if (r == PortLauncherResult::Quit) std::exit(0);
        if (r == PortLauncherResult::Play) {
            if (disc != before) std::ofstream(note) << disc << "\n";
            return disc;
        }
    }
    if (iso.empty() && g_logFile) {
        iso = AskIso();
        if (iso.empty()) return "";
        std::ofstream(note) << Utf8(iso) << "\n";
    }
    return Utf8(iso);
}

void PortLaunchFailed()
{
    static bool told = false;
    if (!g_player || !g_logFile || told) return;
    told = true;
    std::fflush(nullptr);
    Box(Say(L"O jogo precisou fechar por causa de um erro.\n\nOs detalhes estão em falhas.txt e jogo.log, na pasta do jogo.",
            L"The game had to close because of an error.\n\nDetails are in falhas.txt and jogo.log, in the game's folder."), MB_OK | MB_ICONERROR);
}
